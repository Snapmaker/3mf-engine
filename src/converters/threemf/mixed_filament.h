// Translates vendor colour mixing into Snapmaker Orca virtual filaments.
// Physical slots stay in the filament list; virtual ones are numbered after them
// from mixed_filament_definitions. Bambu slots and Creality rows are rebuilt.
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/threemf.h"
#include "u1c/json.hpp"
#include "u1c/converters.hpp"

namespace u1c::mixed {

struct Plan {
  int source_slots = 0;
  std::vector<int> removed_slots;  // 0-based source slots that are virtual
  std::vector<std::string> rows;   // canonical mixed_filament_definitions rows
  std::vector<std::pair<std::string, std::string>> settings;
  std::vector<int> numbers;  // source filament number -> output number; empty = no mixing
  bool renumbered = false;   // false: every number maps to itself
  std::vector<std::string> warnings;
};

/** @param slicer Shared source classification; only Unknown permits token-based numbering inference. */
Plan make_plan(const Json& source_cfg, conv::SourceSlicer slicer, int slot_count);

/** @brief Writes definitions and tuning options; narrows flush tables when slots were removed. */
void apply_config(Json& out_cfg, const Json& source_cfg, const Plan& plan);

/** @brief Rewrites paint_color trees and layer G-code extruders when numbers changed. */
void remap_documents(ThreemfDoc& doc, const Plan& plan);

}  // namespace u1c::mixed
