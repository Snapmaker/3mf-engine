// 3mf config modifier (internal) — targeted modification of key values in 3mf configs.
// Extracted from pipeline: write_diff_to_system already took pure parameters;
// remap_model_settings was de-ctx'd (machine_id/template_cfg passed explicitly,
// warnings as an out-param). Grouped with migrate (process whitelist targeted
// writes) and filament (filament section writing / color clustering); shared by
// the STL and 3mf migration converters alike.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/threemf.h"
#include "components/config_modifier/filament.h"
#include "components/config_modifier/migrate.h"
#include "u1c/json.hpp"

namespace u1c::cmod {

/** @return True for feature options that hold a filament number besides extruder. */
bool is_feature_filament_key(std::string_view key);

/** @return The mapped filament number, or nullopt for a default or unknown source number. */
std::optional<int> mapped_filament_number(long long number, const std::vector<int>& source_numbers);

Result<Json> write_diff_to_system(Json& out_cfg, const std::string& process_preset_id, const std::string& machine_id,
                                  const std::vector<std::string>& eff_preset_ids, const Json& base_cfg,
                                  const CraftPlan& plan, Json& events,
                                  const std::vector<std::string>& user_override_keys = {});

Result<void> remap_model_settings(ThreemfDoc& out_doc, const fil::FilamentPlan& plan, const std::string& machine_id,
                                  const Json& template_cfg, std::vector<std::string>& warnings,
                                  bool preserve_unchanged = false);
}
