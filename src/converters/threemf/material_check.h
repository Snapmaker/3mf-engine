// Reports automatic filament preset choices that change the printed material.
#pragma once

#include <string>
#include <vector>

#include "components/config_modifier/filament.h"
#include "u1c/json.hpp"

namespace u1c::material {

/**
 * @brief Warns per slot when the preset differs in base material, reinforcement or support role.
 * Finish and brand variants such as PLA-Silk count as the same material.
 * @param slots Automatically mapped slots, parallel to preset_ids.
 */
void warn_substitutions(const std::vector<fil::SourceSlot>& slots, const std::vector<std::string>& preset_ids,
                        const Json& source_cfg, std::vector<std::string>& warnings);

}  // namespace u1c::material
