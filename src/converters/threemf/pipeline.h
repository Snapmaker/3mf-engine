// Conversion orchestration (template loading → filament generation → process
// migration → geometry carry-over/relocation → packaging).
// For the headless CLI see src/cli/u1c_cli.cpp.
#pragma once

#include <string>
#include <vector>

#include "converters/threemf/context.h"
#include "components/config_modifier/config_modifier.h"
#include "components/config_modifier/filament.h"
#include "components/template_gen/template_gen.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::pipe {

// Parse the source 3mf: filament slots + machine (nozzle detection) + process
// suggestion. Failure (container/config read, no recognizable filament slot) →
// err; no recognizable filament slot = InvalidArgument("source file has no
// recognizable filament slots")
Result<void> open_source(ConversionContext& ctx);

// Load-stripped version of open_source: the caller already holds a
// ThreemfDoc (the single-shot path pre-reads via load_raw and then dispatches,
// avoiding a second zip read; error texts and order are exactly identical to
// open_source)
Result<void> open_source_doc(ConversionContext& ctx, ThreemfDoc doc);

// Build the filament plan 1:1 from source slots (applies type_overrides to
// slots in place, shared by later calls)
fil::FilamentPlan build_plan(ConversionContext& ctx);

// Run the full migration: writes the 3mf; returns the report dict on success,
// err on failure (filament generation/geometry parsing/packaging). out_buf !=
// nullptr → in-memory pack instead of disk write (report output = "<memory>")
Result<Json> convert(ConversionContext& ctx, const std::string& out_path,
                     std::vector<uint8_t>* out_buf = nullptr);

/** @return Migration report after delivery to the selected output destination. */
Result<Json> convert(ConversionContext& ctx, const ThreemfOutput& output);

}  // namespace u1c::pipe
