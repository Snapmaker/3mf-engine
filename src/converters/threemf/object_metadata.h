// Carries per-object layer, brim and cut files from the source project. They are keyed
// by object index or id, which migration preserves; content is checked because
// malformed entries can make the slicer's importer reject or misread the project.
#pragma once

#include <string>
#include <vector>

#include "base/threemf.h"
#include "components/preset_reader/rules.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::object_metadata {

struct CarryContext {
  const Json& target_cfg;                   // supplies min/max_layer_height
  const Rules& rules;                       // aliases and value rules for range options
  const std::vector<int>& source_numbers;   // source filament number -> output; empty = unchanged
};

/**
 * @brief Copies valid layer height, brim and cut files; filters height range options.
 * @return Io error only when the override field table cannot be loaded.
 */
Result<void> carry(const ThreemfDoc& source, ThreemfDoc& out, const CarryContext& context,
                   std::vector<std::string>& warnings);

}  // namespace u1c::object_metadata
