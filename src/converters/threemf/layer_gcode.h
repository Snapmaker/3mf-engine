// Carries per-layer tool, colour and G-code changes from the source project.
#pragma once

#include <string>
#include <vector>

#include "base/threemf.h"

namespace u1c::layer_gcode {

/** @brief Copies the entry verbatim; warns on template and custom G-code items. */
void carry(const ThreemfDoc& source, ThreemfDoc& out, std::vector<std::string>& warnings);

}  // namespace u1c::layer_gcode
