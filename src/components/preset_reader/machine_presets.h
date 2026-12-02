// Machine presets (printer profiles).
// Source nozzle_diameter / printer_settings_id → detect_nozzle → variant_for_nozzle →
// apply_machine_overlay overwrites the template project config in full.
#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::mpres {

// Keys skipped when overlaying the machine chain (meta keys + printer_settings_id dirty data + version/gcode drift keys)
extern const std::set<std::string> MACHINE_OVERLAY_SKIP;

inline constexpr const char* FAMILY = "Snapmaker U1";
inline constexpr const char* DEFAULT_NOZZLE = "0.4";

std::string default_machine();  // "Snapmaker U1 (0.4 nozzle)"

struct MachinePreset {
  std::string id;      // = system preset name in the snapshot (family included), written to output printer_settings_id
  std::string nozzle;  // normalized nozzle diameter ("0.4")
  std::string label;   // display name without the family (e.g. "0.4 nozzle")
  std::string default_print_profile;
  Json config = Json::object();  // full parameter set resolved from the inherits chain
};

// Nozzle diameter normalization: '0.40'/' 0.4 ' -> '0.4'; returns '' when unparseable
std::string norm_nozzle(std::string_view s);

// Family nozzle variant table (snapshot order = sorted name order); built and validated on first call
// Missing family/default variants return Init failures.
Result<const std::vector<MachinePreset>*> variants();

Result<const MachinePreset*> lookup(const std::string& machine_id);

// Available nozzle diameters (ascending numeric)
Result<std::vector<std::string>> variant_nozzles();

// Full parameter set resolved from a machine preset's inherits chain (empty object for an unknown machine)
Result<Json> resolved_config(const std::string& machine_id);

// Nozzle diameter → machine variant: exact match; unknown diameter takes the nearest variant
// (equidistant takes the smaller); empty/unparseable falls back to default 0.4 (with a warning)
Result<MachinePreset> variant_for_nozzle(const std::string& nozzle, std::vector<std::string>* warnings = nullptr);

// Source project config → nozzle diameter (normalized; returns '' when detection fails)
std::string detect_nozzle(const Json& source_cfg, std::vector<std::string>* warnings = nullptr);

// Overwrite all machine-chain keys onto the project config (template scope), returns the written key list;
// printer_settings_id / print_compatible_printers written explicitly
std::vector<std::string> apply_machine_overlay(Json& cfg, const MachinePreset& machine);

}  // namespace u1c::mpres
