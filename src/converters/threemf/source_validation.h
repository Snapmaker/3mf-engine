// Validates source model data the migration pipeline copies verbatim.
#pragma once

#include <string>
#include <vector>

#include "base/threemf.h"
#include "u1c/result.hpp"

namespace u1c::validation {

/** @brief Warns once when any paint_color state in 3D/ models exceeds slot_count. */
void warn_paint_out_of_range(const ThreemfDoc& doc, int slot_count, std::vector<std::string>& warnings);

/** @return Parse error naming the first NaN/infinite vertex or transform in 3D/ models. */
Result<void> reject_nonfinite_geometry(const ThreemfDoc& doc);

}  // namespace u1c::validation
