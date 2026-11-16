// Whitelist migration plan collection + rule application (115 keys, 7 actions).
#pragma once

#include "u1c/result.hpp"

#include <string>
#include <utility>
#include <vector>

#include "components/preset_reader/rules.h"
#include "u1c/json.hpp"

namespace u1c {

struct CraftKey {
  std::string source_key;      // key read from the source config (after alias resolution)
  std::string target_key;      // key written to the output config (== source_key unless aliased)
  const FieldRule* rule = nullptr;
};

struct CraftPlan {
  std::vector<CraftKey> keys;
  // skipped: off-table source keys grouped by category (ordered by first occurrence)
  std::vector<std::pair<std::string, std::vector<std::string>>> skipped;

  const std::vector<std::string>* find_skipped(const std::string& category) const;
};

// Collect the key set for this migration (whitelist table ∩ source definitions) and the report categories for off-table keys
CraftPlan collect_craft_keys(const Json& source_cfg, const Rules& rules);

// Process migration scope: System = none, Modified = whitelisted keys listed in
// the source's different_settings_to_system, Full = every whitelisted key.
enum class CraftMode { System, Modified, Full };

/**
 * Narrows plan.keys to the mode's scope; dropped keys join a skipped report group.
 * @param warnings receives a warning when Modified finds no source diff list
 */
void scope_craft_plan(CraftPlan& plan, const Json& source_cfg, CraftMode mode,
                      std::vector<std::string>& warnings);

struct FieldDiff {
  std::string field;
  std::string group;
  std::string action;  // copy / remap_enum / fix_zero / fix_negative / enum_guard /
                       // collapse_then_copy / skip / keep_template
  Json source_value = nullptr;
  Json template_value = nullptr;
  Json out_value = nullptr;
  std::string note;
  std::string label;  // Orca Chinese display name (for display)
};

// Migrate a single field per rule (source_key enables key aliasing; template/baseline always read by rule.name)
FieldDiff apply_field(const FieldRule& rule, const Json& source, const Json& tmpl,
                      const std::string& source_key = "");

// FieldDiff → Json (key order = field declaration order; shared by report/diff_craft)
Json diff_to_json(const FieldDiff& d);

// Migrate field by field per the migration key set, returning diff details
// (shared by UI page 3 / report). Write guards: skip is not written;
// keep_template with the target key absent from the template is not written;
// everything else is written to out_cfg
Result<std::vector<FieldDiff>> migrate_craft(const Json& source, const Json& tmpl, Json& out_cfg,
                                             const CraftPlan& plan);

}  // namespace u1c
