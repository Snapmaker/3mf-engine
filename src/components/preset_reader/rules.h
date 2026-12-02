// YAML migration rules table loading (document order preserved — craft_fields key order is the display order).
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c {

struct FieldRule {
  std::string name;
  std::string action = "copy";
  std::string group = "Other";
  Json map = Json::object();  // value mapping for remap_enum / enum_guard (ordered str→str)
  bool has_fallback = false;
  std::string fallback;
  std::vector<std::string> enum_values;
};

struct Rules {
  std::vector<FieldRule> craft_fields;  // YAML document order (collect_craft_keys iteration order)
  const FieldRule* find(const std::string& name) const;

  Json aliases = Json::object();  // source key → output key (registry for Bambu/Orca fork renames)
  Json type_map = Json::object();          // Bambu subtype -> Snapmaker Orca subtype
  Json subtype_categories = Json::object();  // Snapmaker subtype -> major category
  Json material_aliases = Json::object();    // normalized material name -> registered grade
  Json category_presets = Json::object();    // major category -> Snapmaker base family
  Json generic_category_presets = Json::object();  // major category -> Generic base family
  std::vector<std::string> copy_from_source = {"filament_colour"};
  std::string count_target = "template";
  std::string overflow = "cluster_then_ask";
  double cluster_max_delta_e = 40.0;

  // Bambu subtype -> Snapmaker Orca subtype; after normalization, exact first, prefix fallback, default last
  std::string map_type(const std::string& source_type) const;
  // Snapmaker subtype -> major category; unregistered subtypes fall back to the default major (then PLA if missing)
  std::string category_of(const std::string& subtype) const;
  // Whether the name is a major category (the value domain of filament_subtypes)
  bool is_major(const std::string& type) const;
  // When subtype is a major category, promote it via the longest subtype key found in the
  // vendor preset name (filament_settings_id, e.g. "Bambu PLA Silk @BBL H2D");
  // returns the input unchanged on no match
  std::string refine_type(const std::string& subtype, const std::string& preset_name) const;
};

// empty path → <asset_root>/rules/u1_craft_migration.yaml; failure → err (Io/Parse)
Result<Rules> load_rules(const std::string& path = "");

}  // namespace u1c
