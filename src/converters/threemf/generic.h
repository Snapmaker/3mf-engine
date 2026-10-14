// Generic model path (internal) — parsing front end for pure-model 3MF → U1
// project 3MF. single_shot.cpp dispatches here when the source zip has no
// Metadata/project_settings.config; scene parsing and direct Scene scene-tree
// building are in generic.cpp, and the public probing surface probe_3mf is in
// include/u1c/converters.hpp.
#pragma once

#include <string>
#include <utility>

#include "base/threemf.h"
#include "u1c/converters.hpp"
#include "u1c/result.hpp"

namespace u1c::conv::detail {

// doc = the source obtained via load_raw (the caller guarantees no
// project_settings.config; project 3MF takes the migration path and never
// enters this function). Parses the 3MF Core scene (mesh/component tree/build
// item transforms/multiple instances/p:path cross-file/unit conversion) →
// directly builds the Scene scene tree → conv::detail::assemble (default
// Settings + Request re-selection mapping). out_path already includes
// default-value resolution (empty output → converted_u1.3mf). Report =
// assemble in-memory-mode shape + appended mode/source keys.
Result<Json> convert_generic(const Request& req, ThreemfDoc doc, const std::string& out_path);

}  // namespace u1c::conv::detail
