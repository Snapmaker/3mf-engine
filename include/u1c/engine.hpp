// u1c session engine public interface (namespace u1c::engine, 12 functions;
// asset entry u1c::init is in the umbrella header u1c.hpp).
//
// Session model: the session_id returned by open_project is an int handle; every other
// call carries the handle, and close releases it. All functions are thread-safe:
// handle-table mutex + per-session mutex (same sid serialized, different sids concurrent).
//
// Data shape: success values are u1c::Json (insertion-ordered keys);
// input strings are always UTF-8. Errors are always returned explicitly as Result<Json> —
// business failures (validation/parsing/container/session) → err (u1c::Error, typed code and diagnostic message;
// kind is derived from code); unexpected third-party exceptions are funneled
// into err by guarded() inside the entry points (two-level model in result.hpp).
#pragma once

#include <string>

#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::engine {

// ---- Session (page 1: open) --------------------------------------------------

// C: u1c_open — parse the source 3mf and load the template; success value {session_id, machine, filaments, …}
Result<Json> open_project(const std::string& path,
                          const std::string& template_path = "",
                          const std::string& rules_path = "");

// ---- Machine (page 2: top card) ------------------------------------------------

// C: u1c_get_machine_options — machine (nozzle variant) info + all selectable variants
Result<Json> get_machine_options(int sid);

// C: u1c_set_machine_options — re-select the machine (process suggestions recomputed + filament presets restored to automatic)
Result<Json> set_machine_options(int sid, const std::string& machine_id);

// ---- Filament (page 2) -----------------------------------------------------------

// C: u1c_get_filament_options — suggested category per source slot + 1:1 plan + per-slot preset dropdown
Result<Json> get_filament_options(int sid);

// C: u1c_set_filament_options — user re-selects categories; type_overrides is null or
// {"source slot index": "category"} (keys are numeric strings)
Result<Json> set_filament_options(int sid, const Json& type_overrides);

// ---- Diff (page 3) ---------------------------------------------------------------

// C: u1c_diff_craft — process diff items {total, diffs[], skipped}; key set shared with convert
Result<Json> diff_craft(int sid);

// ---- Process preset (page 4) ------------------------------------------------------

// C: u1c_get_process_options / u1c_set_process_options
Result<Json> get_process_options(int sid);
Result<Json> set_process_options(int sid, const std::string& preset_id);

// ---- Filament preset (reserved interface) -----------------------------------------

// C: u1c_get_preset_options / u1c_set_preset_options (validates length == output slot count)
Result<Json> get_preset_options(int sid);
Result<Json> set_preset_options(int sid, const Json& preset_ids);

// ---- Conversion (pages 5/6) --------------------------------------------------------

// C: u1c_convert — run the full migration pipeline and write out the 3mf; success value is the full report dict
Result<Json> convert(int sid, const std::string& out_path);

// C: u1c_close — release the session (idempotent; success value {"ok": true})
Result<Json> close(int sid);

}  // namespace u1c::engine
