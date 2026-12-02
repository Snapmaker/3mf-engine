// Process key whitelist table loading (rules/orca_override_fields.json, produced by the
// generator tools/gen_orca_override_fields.py — re-run to regenerate after upgrading Orca).
// Key domain/type reference = Snapmaker Orca s_Preset_print_options @ PrintConfig.cpp
// + kernel slot keys (nozzle/filament_preset/process_preset, role marks the destination) —
// "every key is table-controlled": zero key names hardcoded in kernel code, editing the table changes the surface.
// Loading semantics (unlike labels.cpp, which swallows errors for a display table — this is the user-input
// validation surface): missing/bad JSON/key count mismatch → Init (precedent load_rules, message
// includes the path); failure is cached as fail with no disk re-read. Any settings/options
// key triggers the table (the key domain is fully in the table; empty objects don't load it).
// Lazy-loaded static local (C++11 thread-safe, built once, same style as presets.cpp).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "u1c/result.hpp"

namespace u1c {

// Single key entry in the table (classification surface of the PrintConfig definition blocks + kernel slot marks)
struct OverrideField {
  std::string type;  // coFloat / coBool / coEnum / coFloats / coString / ...
  std::string unit;  // sidetext display unit (may be empty)
  std::optional<double> min;
  std::optional<double> max;
  std::vector<std::string> enum_values;  // legal values (always present for coEnum; gui dropdown keys may carry them)
  std::string role;  // slot name (nozzle/filament_preset/process_preset — kernel
                     // slot keys); empty = process key written directly (same for layer_height)
  std::string flow_variant;  // flow variant domain (process/filament/machine — Orca
                             // *_flow_variant_options whitelist keys); empty = non-variant key
};

// Key present → entry; not in the table → nullopt (InvalidArgument decided by the caller);
// table not loaded or corrupted → err (Init). Thread-safe (concurrent use allowed after init).
Result<std::optional<OverrideField>> override_field(const std::string& key);

// Whether the key is a process-domain flow variant whitelist key (speed/acceleration family
// vector keys, arity follows the process_flow_support declaration); table not loaded or
// corrupted → false (caller falls back to the generic rules).
bool is_process_flow_variant(const std::string& key);

}  // namespace u1c
