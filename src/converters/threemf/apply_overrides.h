// Session/single-shot shared ctx mutation core (internal) — the "validate +
// mutate" portion extracted from the four setters in engine/api.cpp, shared
// zero-copy by the single-shot path (single_shot.cpp).
// Locking is not in this layer: engine public entry points lock before calling
// (concurrency semantics: see api.cpp).
#pragma once

#include <string>

#include "converters/threemf/context.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::pipe {

// Four re-selection entry points: mutate only after validation passes —
// failure → err (InvalidArgument), ctx stays in its pre-call state.

// Re-select machine: validate existence → machine_id/machine_manual; the
// process suggestion follows the machine, and the filament preset re-selection
// is voided (restored to automatic)
Result<void> apply_machine_selection(ConversionContext& ctx, const std::string& machine_id);

// Re-select process preset: validate it is selectable for the machine → process_preset_id
Result<void> apply_process_selection(ConversionContext& ctx, const std::string& preset_id);

/** @return InvalidArgument for invalid slots or categories; null resets overrides, empty objects preserve state. */
Result<void> apply_filament_overrides(ConversionContext& ctx, const Json& type_overrides);

// Filament preset re-selection: null = restore automatic suggestion; non-null
// is validated item by item + length must equal the output slot count
Result<void> apply_preset_selection(ConversionContext& ctx, const Json& preset_ids);

}  // namespace u1c::pipe
