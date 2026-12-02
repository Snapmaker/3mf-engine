// Generic model path (internal) — parsing front end for pure-model 3MF → U1
// project 3MF. single_shot.cpp dispatches here when the source zip has no
// Metadata/project_settings.config; scene parsing and direct Scene scene-tree
// building are in generic.cpp, and the public probing surface probe_3mf is in
// include/u1c/converters.hpp.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "base/threemf.h"
#include "converters/threemf/options.h"
#include "u1c/converters.hpp"
#include "u1c/result.hpp"

namespace u1c::conv::detail {

/** @return Shared source classification for file probing and in-memory project migration. */
Result<ThreemfProbe> probe_document(const ThreemfDoc& doc);

/** @return Source classification for an editable project supplied as memory entries. */
Result<ThreemfProbe> probe_project_model(std::string_view model, const Json& project_settings);

Result<Json> convert_generic(const ThreemfOptions& req, const ThreemfDoc& doc, const ThreemfOutput& output);
}
