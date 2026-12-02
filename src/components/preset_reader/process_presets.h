// Process presets (print setting profiles).
// A process preset = the slicer's "print settings" profile (0.20mm Standard...), deciding the
// craft migration baseline; a different concept from presets.h (filament presets) — do not confuse.
#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::ppres {

// Keys skipped when overlaying the process chain (profile meta keys + id keys + the two keys owned by the machine chain; purely defensive)
extern const std::set<std::string> PROCESS_OVERLAY_SKIP;

struct ProcessPreset {
  std::string id;                // = system preset name in the snapshot, written to output print_settings_id
  std::string label;             // display name without the machine suffix (e.g. 0.20mm Standard)
  std::string layer_height;
  std::string print_settings_id;
  Json config = Json::object();  // full parameter set resolved from the inherits chain

  std::string summary() const;  // "layer height X · top N layers / bottom M layers"
};

std::string default_printer();    // "Snapmaker U1 (0.4 nozzle)"
std::string default_process_preset();

// Process preset ladder for this machine (sorted by layer height/name; cached after the first
// load). The first load validates that the default ladder contains the default preset,
// otherwise returns an Init failure.
Result<const std::vector<ProcessPreset>*> presets_for(const std::string& printer);

// Lookup by id (accepts legacy sm_* internal ids). With printer given, strictly limited to
// that machine's ladder; without it, search the default ladder, then any other cached machine ladders
Result<const ProcessPreset*> lookup(const std::string& preset_id,
                                    const std::optional<std::string>& printer = std::nullopt);

/** @return A compatible preset or a specific unknown/incompatible failure. */
Result<const ProcessPreset*> require_preset(const std::string& preset_id, const std::string& printer);

// Full parameter set resolved from a process preset's inherits chain (alias compatible; empty object for an unknown preset)
Result<Json> resolved_config(const std::string& preset_id);

/** @return The declared process flow modes, or nullptr for the implicit standard mode. */
const Json* declared_flow_modes(const Json& config);

// Source → suggested process preset for this machine (print_settings_id layer height →
// layer_height field → machine default profile → default process); propagates loading failures.
Result<const ProcessPreset*> suggest_for(const Json& source_cfg, const std::string& printer = "");

// Overwrite all process-chain keys onto the project config (template scope), returns the
// written key list; print_settings_id is written explicitly with the preset name. Flow
// variant arity aligns with this process chain's process_flow_support declaration (no
// declaration = non-variant process; speed whitelist keys squeezed to scalars and leftover
// template declarations removed)
std::vector<std::string> apply_process_overlay(Json& cfg, const ProcessPreset& preset);

}  // namespace u1c::ppres
