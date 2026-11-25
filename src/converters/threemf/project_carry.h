// What the migrated package keeps from the source project: per-layer G-code, per-object
// layer, brim and cut files, and an Application value the slicer treats as a project.
#pragma once

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/threemf.h"
#include "components/preset_reader/rules.h"
#include "u1c/converters.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::mixed {
struct Plan;
}

namespace u1c::project_carry {

struct CarryContext {
  const Json& target_cfg;                  // supplies min/max_layer_height
  const Rules& rules;                      // aliases and value rules for range options
  const std::vector<int>& source_numbers;  // source filament number -> output; empty = unchanged
};

struct ApplicationChange {
  std::string from;  // empty when the source had no Application
  std::string to;
};

/** @return Plate IDs referenced by the project's model settings. */
std::set<std::string> project_plate_ids(std::string_view model_settings);

/** @return Edit for an entry carried by project migration. */
Result<conv::EntryEdit> convert_project_metadata(conv::EntryView source, const CarryContext& context,
                                                 const std::set<std::string>& plate_ids, const mixed::Plan& mix_plan);

/** @brief Carries per-layer G-code after filtering stale plates. */
void carry_layer_gcode(const ThreemfDoc& source, ThreemfDoc& out, std::vector<std::string>& warnings);

/**
 * @brief Copies valid layer height, brim and cut files; filters height range options.
 * These files are keyed by object index or id, which migration preserves.
 * @return Io error only when the override field table cannot be loaded.
 */
Result<void> carry_object_files(const ThreemfDoc& source, ThreemfDoc& out, const CarryContext& context,
                                std::vector<std::string>& warnings);

/**
 * @brief Replaces an Application the importer treats as third-party with the template's.
 * That path splits multi-instance objects, renames single objects and bakes transforms.
 * @return The change made; nullopt when already recognised or the model has no root element.
 */
std::optional<ApplicationChange> normalize_application(ThreemfDoc& doc, const ThreemfDoc& template_doc);

/** @return The change made to one supplied root model, if any. */
std::optional<ApplicationChange> normalize_application(std::string& model, const ThreemfDoc& template_doc);

/** @return Existing recognized Application or the template's compatible fallback. */
std::string normalized_application(std::string_view model, const ThreemfDoc& template_doc);

}  // namespace u1c::project_carry
