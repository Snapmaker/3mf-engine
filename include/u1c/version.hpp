// u1c version query.
#pragma once

#include <string>

namespace u1c {

// Returns a semantic version string, e.g. "0.1.0" (kept in sync with the CMake project VERSION).
std::string version();

}  // namespace u1c
