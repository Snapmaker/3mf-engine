#include "components/preset_reader/rules.h"

#include <yaml-cpp/yaml.h>

#include "base/assets.h"
#include "u1c/error.hpp"
#include "util/fsio.h"
#include "util/text.h"

namespace u1c {

namespace {

// Type name normalization: lowercase, spaces/underscores become hyphens (PLA Silk / PLA_Silk / PLA-Silk are the same key)
std::string canon_type(const std::string& s) {
  std::string out = text::py_lower_ascii(text::py_strip(s));
  for (char& c : out)
    if (c == ' ' || c == '_') c = '-';
  return out;
}

// YAML → Json (scalars all become strings: the only numeric in this table is cluster.max_delta_e, parsed separately)
Json json_from_yaml(const YAML::Node& node) {
  switch (node.Type()) {
    case YAML::NodeType::Map: {
      Json obj = Json::object();
      for (const auto& kv : node) obj[kv.first.as<std::string>()] = json_from_yaml(kv.second);
      return obj;
    }
    case YAML::NodeType::Sequence: {
      Json arr = Json::array();
      for (const auto& item : node) arr.push_back(json_from_yaml(item));
      return arr;
    }
    case YAML::NodeType::Null:
      return nullptr;
    default:
      return node.as<std::string>();
  }
}

}  // namespace

const FieldRule* Rules::find(const std::string& name) const {
  for (const auto& r : craft_fields)
    if (r.name == name) return &r;
  return nullptr;
}

std::string Rules::map_type(const std::string& source_type) const {
  std::string canon = canon_type(source_type);
  for (auto it = type_map.begin(); it != type_map.end(); ++it) {  // normalized exact match
    if (it.key() != "default" && canon_type(it.key()) == canon)
      return it.value().get_ref<const std::string&>();
  }
  for (auto it = type_map.begin(); it != type_map.end(); ++it) {  // normalized prefix (document order)
    if (it.key() == "default") continue;
    if (canon.rfind(canon_type(it.key()), 0) == 0) return it.value().get_ref<const std::string&>();
  }
  if (type_map.contains("default")) return type_map["default"].get_ref<const std::string&>();
  return "PLA";
}

std::string Rules::category_of(const std::string& subtype) const {
  auto it = subtype_categories.find(subtype);
  return it != subtype_categories.end() ? it->get_ref<const std::string&>() : std::string("PLA");
}

bool Rules::is_major(const std::string& type) const {
  std::string c = canon_type(type);
  for (auto it = subtype_categories.begin(); it != subtype_categories.end(); ++it)
    if (canon_type(it.value().get_ref<const std::string&>()) == c) return true;
  return false;
}

std::string Rules::refine_type(const std::string& subtype, const std::string& preset_name) const {
  if (!is_major(subtype) || preset_name.empty()) return subtype;
  std::string hay = canon_type(preset_name);
  std::string best_key;  // longest matching subtype key (major keys/default excluded)
  for (auto it = type_map.begin(); it != type_map.end(); ++it) {
    const std::string& key = it.key();
    if (key == "default" || is_major(key)) continue;
    std::string ck = canon_type(key);
    if (hay.find(ck) != std::string::npos && ck.size() > best_key.size()) best_key = ck;
  }
  return best_key.empty() ? subtype : map_type(best_key);
}

Result<Rules> load_rules(const std::string& path) {
  std::string p = path;
  if (p.empty()) {
    auto root = assets::root();
    if (!root) {
      return fail(root.error());
    }
    p = root.value() + "/rules/u1_craft_migration.yaml";
  }
  std::string text;
  if (!fsio::read_file(p, text)) {
    return fail(fsio::exists(p) ? ErrorCode::RequiredAssetReadFailed : ErrorCode::RequiredAssetMissing,
                "unable to read rules file: " + text::py_path_str(p));
  }
  YAML::Node raw;
  try {
    raw = YAML::Load(text);
  } catch (const YAML::Exception&) {
    return fail(u1c::ErrorCode::RequiredAssetInvalid, "rules file is not valid YAML: " + text::py_path_str(p));
  }
  if (!raw || raw.IsNull()) raw = YAML::Node(YAML::NodeType::Map);

  Rules rules;
  try {
    YAML::Node craft = raw["craft_fields"];
    if (craft && craft.IsMap()) {
      for (const auto& kv : craft) {
        YAML::Node spec = kv.second;
        FieldRule r;
        r.name = kv.first.as<std::string>();
        r.action = spec["action"] ? spec["action"].as<std::string>("copy") : "copy";
        r.group = spec["group"] ? spec["group"].as<std::string>("Other") : "Other";
        YAML::Node m = spec["map"];
        if (m && m.IsMap())
          for (const auto& e : m) r.map[e.first.as<std::string>()] = e.second.as<std::string>();
        YAML::Node fb = spec["fallback"];
        if (fb && !fb.IsNull()) {
          r.has_fallback = true;
          r.fallback = fb.as<std::string>();
        }
        YAML::Node vals = spec["values"];
        if (vals && vals.IsSequence())
          for (const auto& v : vals) r.enum_values.push_back(v.as<std::string>());
        rules.craft_fields.push_back(std::move(r));
      }
    }
    YAML::Node aliases = raw["aliases"];
    if (aliases && aliases.IsMap())
      for (const auto& kv : aliases) rules.aliases[kv.first.as<std::string>()] = kv.second.as<std::string>();
    YAML::Node tm = raw["filament_type_map"];
    if (tm && tm.IsMap())
      for (const auto& kv : tm) rules.type_map[kv.first.as<std::string>()] = kv.second.as<std::string>();
    else
      rules.type_map["default"] = "PLA";
    YAML::Node st = raw["filament_subtypes"];
    if (st && st.IsMap())
      for (const auto& kv : st)
        rules.subtype_categories[kv.first.as<std::string>()] = kv.second.as<std::string>();
    YAML::Node fd = raw["filament_dynamic"];
    if (fd && fd.IsMap()) {
      YAML::Node materials = fd["material_aliases"];
      if (materials && materials.IsMap()) {
        for (const auto& kv : materials) {
          rules.material_aliases[canon_type(kv.first.as<std::string>())] = kv.second.as<std::string>();
        }
      }
      YAML::Node cp = fd["category_presets"];
      if (cp && cp.IsMap())
        for (const auto& kv : cp) rules.category_presets[kv.first.as<std::string>()] = kv.second.as<std::string>();
      YAML::Node gp = fd["generic_category_presets"];
      if (gp && gp.IsMap()) {
        for (const auto& kv : gp) {
          rules.generic_category_presets[kv.first.as<std::string>()] = kv.second.as<std::string>();
        }
      }
      YAML::Node cfs = fd["copy_from_source"];
      if (cfs && cfs.IsSequence() && cfs.size() > 0) {
        rules.copy_from_source.clear();
        for (const auto& v : cfs) rules.copy_from_source.push_back(v.as<std::string>());
      }
    }
    YAML::Node fc = raw["filament_count"];
    if (fc && fc.IsMap()) {
      YAML::Node t = fc["target"];
      if (t && !t.IsNull()) rules.count_target = t.as<std::string>();
      YAML::Node o = fc["overflow"];
      if (o && !o.IsNull()) rules.overflow = o.as<std::string>();
      YAML::Node cl = fc["cluster"];
      if (cl && cl.IsMap()) {
        YAML::Node mde = cl["max_delta_e"];
        if (mde && !mde.IsNull()) rules.cluster_max_delta_e = mde.as<double>(40.0);
      }
    }
  } catch (const YAML::Exception&) {
    // .as<T>() conversion failure (scalar/structure type mismatch in the table) — same
    // message as YAML::Load to keep one surface; this path previously let exceptions escape
    // with no external message (latent defect fix)
    return fail(u1c::ErrorCode::RequiredAssetInvalid, "rules file is not valid YAML: " + text::py_path_str(p));
  }
  return rules;
}

}  // namespace u1c
