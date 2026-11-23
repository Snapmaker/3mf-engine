// Checks on source data: paint range, finite geometry and material substitutions.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "base/threemf.h"
#include "components/config_modifier/filament.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::validation {

/** @brief Warns once when any paint_color state in 3D/ models exceeds slot_count. */
void warn_paint_out_of_range(const ThreemfDoc& doc, int slot_count, std::vector<std::string>& warnings);

/** @brief Warns when one model references unavailable paint slots. */
void warn_model_paint_out_of_range(std::string_view xml, int slot_count, std::vector<std::string>& warnings);

/** @return Parse error naming the first NaN/infinite vertex or transform in 3D/ models. */
Result<void> reject_nonfinite_geometry(const ThreemfDoc& doc);

/** @return An error identifying non-finite coordinates or transforms in one model. */
Result<void> reject_nonfinite_model(std::string_view entry_name, std::string_view xml);

/**
 * @brief Warns per slot when the preset differs in base material, reinforcement or support role.
 * Finish and brand variants such as PLA-Silk count as the same material.
 * @param slots Automatically mapped slots, parallel to preset_ids.
 */
Result<void> warn_material_substitutions(const std::vector<fil::SourceSlot>& slots,
                                         const std::vector<std::string>& preset_ids, const Json& source_cfg,
                                         std::vector<std::string>& warnings);

}  // namespace u1c::validation
