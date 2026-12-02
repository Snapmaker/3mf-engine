#pragma once

#include <string>
#include <vector>

namespace u1c::conv {

/** @brief Owned uncompressed entry; data is binary-safe and path is package-relative UTF-8. */
struct ThreemfEntry {
  std::string path;
  std::string data;
};

using ThreemfEntries = std::vector<ThreemfEntry>;

}  // namespace u1c::conv
