// Orca parameter key → display name (presentational data, missing-tolerant).
#pragma once

#include <string>
#include "u1c/result.hpp"

namespace u1c {

// Config key → English display name (falls back to Chinese when no English;
// empty string for unknown keys)
Result<std::string> display_label(const std::string& key);

}  // namespace u1c
