// 3mf config modifier (internal) — targeted modification of key values in 3mf configs.
// Extracted from pipeline: write_diff_to_system already took pure parameters;
// remap_model_settings was de-ctx'd (machine_id/template_cfg passed explicitly,
// warnings as an out-param). Grouped with migrate (process whitelist targeted
// writes) and filament (filament section writing / color clustering); shared by
// the STL and 3mf migration converters alike.
#pragma once

#include <string>
#include <vector>

#include "base/threemf.h"
#include "components/config_modifier/filament.h"
#include "components/config_modifier/migrate.h"
#include "u1c/json.hpp"

namespace u1c::cmod {

// Rebuild different_settings_to_system (shared by migration convert ②½ and
// converters/stl): the real diff of "final config vs selected system presets"
// must be written in full, otherwise diff keys not listed here are silently
// overwritten by system values when Orca opens the file. process_preset_id /
// machine_id are the session's final selections; eff_preset_ids holds the
// per-output-slot filament presets; base_cfg is the baseline after process/
// machine overlays (used by the CraftPlan fall-back branch); user_override_keys
// are user pass-through override keys (settings flattened process keys / Request
// re-selection) — for those keys process_diff_keys unconditionally compares out
// (after override) vs base (before override; caller snapshots it just prior to
// the direct write), off-chain keys and array keys also land in the diff;
// default empty = no overrides (behavior unchanged). Returns {process,
// filaments, printer} diff key details; appends a report event to events.
Json write_diff_to_system(Json& out_cfg, const std::string& process_preset_id,
                          const std::string& machine_id,
                          const std::vector<std::string>& eff_preset_ids,
                          const Json& base_cfg, const CraftPlan& plan, Json& events,
                          const std::vector<std::string>& user_override_keys = {});

// Object extruder remapping (source slot → merged output slot) + paint_color
// out-of-range warning + filament_maps round-robin rebuild. machine_id, toolhead
// count, and template fall-back passed in explicitly.
void remap_model_settings(ThreemfDoc& out_doc, const fil::FilamentPlan& plan,
                          const std::string& machine_id, const Json& template_cfg,
                          std::vector<std::string>& warnings);

}  // namespace u1c::cmod
