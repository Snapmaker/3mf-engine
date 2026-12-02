// Shared preset loading/resolution machinery + the filament preset table.
// The process/machine tables share load_raw/resolve_chain/overlay_chain.
// All lazily loaded (std::call_once).
#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::presets {

// —— Shared machinery (common to the filament/process/machine directories) ——

// Load raw JSON from a preset directory: profile name -> dict (ordered; drops " copy"/"_old"
// junk profiles, sorted guarantees deterministic load order; bad files skipped)
Json load_raw(const std::string& preset_dir);

// Resolve the final config along the inherits chain (parent lays the base first, child overrides; cycle/missing name → empty object)
Json resolve_chain(const Json& raw, const std::string& name);

// Key-by-key overlay of the whole chain: write resolved into cfg (only keys cfg already has),
// returns the written key list. Shape defense: a len-1 array against a cfg scalar takes the
// scalar; list/scalar mismatch or length mismatch is skipped.
std::vector<std::string> overlay_chain(Json& cfg, const Json& resolved,
                                       const std::set<std::string>& skip);

// Single-value parameter (["220"] -> "220"; missing/None → ""; otherwise str())
std::string scalar(const Json& cfg, const std::string& key);

// float(str) strict semantics: only counts when the whole string is consumed; nullopt on failure
std::optional<double> py_float(std::string_view s);

// float(str(v).strip().rstrip("%")); nullopt on failure
std::optional<double> py_num_percent(const Json& v);

// Fields keeping existing values when backfilling a filament preset (color from source / type from major-category mapping / name and id written separately)
extern const std::set<std::string> PRESET_SKIP_FIELDS;

// —— Filament presets (<presets_dir>/filament; presets_dir designated by u1c::init) ——

struct FilamentPreset {
  std::string id;       // = profile name, written to output filament_settings_id
  std::string label;
  std::string category;  // filament_type (PLA/PETG/...)
  std::string filament_id;
  std::vector<std::string> compatible_printers;  // basis for machine-domain filtering
  Json config = Json::object();                  // full parameter set resolved from the inherits chain

  std::string get(const std::string& key) const { return scalar(config, key); }
  std::string summary() const;
};

// PRESETS (load order = sorted stem order); built on first call (thread-safe)
Result<const std::vector<FilamentPreset>*> fil_presets();
Result<const FilamentPreset*> find_fil_preset(const std::string& id);

// Resolve a filament preset along its inherits chain
Result<Json> resolve_config(const std::string& name);

// Candidate presets under a major category: Snapmaker-branded first, each group sorted by id.
// With printer given, restrict by compatible_printers and drop special-purpose filaments (Support/Breakaway/Benchy)
Result<std::vector<const FilamentPreset*>> presets_for_category(
    const std::string& category, const std::optional<std::string>& printer = std::nullopt);

// Same-family nozzle variant resolution (fallback chain step 2, shared by the mesh and 3mf
// paths): variants whose canonical name (nozzle suffix stripped) equals preset_id, or starts
// with that canonical name + " @" (base name → machine-qualified family, e.g. "Generic PLA" →
// "Generic PLA @U1 0.6 nozzle") and are compatible with printer
// @return first variant id after sorting; none → nullopt
Result<std::optional<std::string>> resolve_compatible(const std::string& preset_id, const std::string& printer);

}  // namespace u1c::presets
