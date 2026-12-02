// Targeted project configuration and filament-reference updates.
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

/** @brief Preserve original XML unless an object or part filament reference changes; leave plate mappings untouched. */
Result<void> remap_model_settings(ThreemfDoc& out_doc, const fil::FilamentPlan& plan,
                                  std::vector<std::string>& warnings);
}
