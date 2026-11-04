// Keeps the output recognised as a slicer project. Snapmaker Orca's importer takes
// its third-party path unless Application starts with BambuStudio- or Snapmaker_Orca-:
// it splits multi-instance objects, renames single objects and bakes transforms.
#pragma once

#include <optional>
#include <string>

#include "base/threemf.h"

namespace u1c::identity {

struct ApplicationChange {
  std::string from;  // empty when the source had no Application
  std::string to;
};

/**
 * @brief Replaces an unrecognised Application with the template's; recognised values keep their version.
 * @return The change made; nullopt when already recognised or the model has no root element.
 */
std::optional<ApplicationChange> normalize_application(ThreemfDoc& doc, const ThreemfDoc& template_doc);

}  // namespace u1c::identity
