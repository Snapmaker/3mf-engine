#include "components/preset_reader/process_presets.h"

#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <mutex>

#include "base/assets.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/override_fields.h"
#include "components/preset_reader/presets.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/scan.h"
#include "util/text.h"

namespace u1c::ppres {

namespace {

// Internal ids from the early demo -> real preset names (CLI -p / legacy script compatibility)
std::string legacy_alias(const std::string& pid) {
  const std::string dp = mpres::default_machine();
  if (pid == "sm_0.12_fine") return "0.12mm Standard @" + dp;
  if (pid == "sm_0.16_optimal") return "0.16mm Standard @" + dp;
  if (pid == "sm_0.20_standard") return "0.20mm Standard @" + dp;
  if (pid == "sm_0.28_draft") return "0.24mm Standard @" + dp;
  return pid;
}

Result<std::vector<ProcessPreset>> load_presets(const std::string& printer) {
  auto directory = assets::presets_dir();
  if (!directory) {
    return fail(directory.error());
  }
  // Snapshot load: standard layer-height profiles instantiated for this machine (nozzle variant), sorted by layer height
  Json raw = presets::load_raw(directory.value() + "/process");
  std::string suffix = "@" + printer;
  std::vector<ProcessPreset> list;
  for (auto it = raw.begin(); it != raw.end(); ++it) {
    const std::string& name = it.key();
    const Json& d = it.value();
    if (!d.is_object()) continue;
    std::string inst;
    auto f = d.find("instantiation");
    if (f != d.end()) inst = text::py_lower_ascii(fmt::py_str(*f));
    if (inst != "true") continue;
    bool compat = false;
    auto cp = d.find("compatible_printers");
    if (cp != d.end() && cp->is_array())
      for (const auto& c : *cp) {
        // c.strip() == printer (snapshot JSON dirtied by CRLF carries \r; only the full whitespace set strips it)
        if (text::py_strip(fmt::py_str(c)) == printer) { compat = true; break; }
      }
    if (!compat) continue;
    // Standard layer-height ladder: names start with a layer height; special-purpose profiles like Support / Benchy stay out of the ladder
    if (!scan::starts_with_digit(name) || name.find("Support") != std::string::npos ||
        name.find("Benchy") != std::string::npos)
      continue;
    ProcessPreset p;
    p.id = name;
    p.label = name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0
                  ? name.substr(0, name.size() - suffix.size())
                  : name;
    // label = name[:-len(suffix)].strip()
    p.label = text::py_strip(p.label);
    p.config = presets::resolve_chain(raw, name);
    p.layer_height = presets::scalar(p.config, "layer_height");
    if (p.layer_height.empty()) p.layer_height = "0.2";
    p.print_settings_id = name;
    list.push_back(std::move(p));
  }
  std::stable_sort(list.begin(), list.end(), [](const ProcessPreset& a, const ProcessPreset& b) {
    double la = presets::py_float(a.layer_height).value_or(0.0);
    double lb = presets::py_float(b.layer_height).value_or(0.0);
    if (la != lb) return la < lb;
    return a.label < b.label;
  });
  return list;
}

// Per-machine cached ladder tables + full-chain resolved cache (thread-shared, read-only)
struct Tables {
  std::map<std::string, std::vector<ProcessPreset>> presets_cache;  // printer → ladder
  std::map<std::string, Json> resolved_cache;                       // preset_id → resolved config
  std::uint64_t built = UINT64_MAX;  // generation the tables were built at (staleness check; force load even without init)
  std::mutex mtx;
};

// Generation invalidation: after init re-points root/presets_dir, clear both caches and rebuild (caller holds t.mtx)
void invalidate_if_stale(Tables& t) {
  if (t.built != assets::generation()) {
    t.presets_cache.clear();
    t.resolved_cache.clear();
    t.built = assets::generation();
  }
}

Tables& tables() {
  static Tables t;
  return t;
}

Result<const std::vector<ProcessPreset>*> default_table() { return presets_for(mpres::default_machine()); }

// Flow variant alignment (post-pass after overlay_chain): the arity authority is this
// process chain's process_flow_support declaration (in the snapshot only 0.20mm Standard 0.4
// declares two variants; other process chains without a declaration = non-variant process).
// N>0: speed whitelist keys are overlaid position-wise into N-element arrays — chain
// scalar values broadcast to every position, multi-element arrays overwrite position by
// position with remaining positions keeping the baseline, and keys undefined in the chain
// reuse the template value to fill positions; the declaration lands along with the chain.
// N=0: whitelist keys are all squeezed to scalars (arrays take their first element), and
// variant declarations left over from the template are removed. Keys actually changed are
// appended to written.
void align_flow_variants(Json& cfg, const Json& resolved,
                         std::vector<std::string>& written) {
  const Json* pfs = declared_flow_modes(resolved);
  size_t n = pfs ? pfs->size() : 0;
  auto push_written = [&](const std::string& k) {
    if (std::find(written.begin(), written.end(), k) == written.end())
      written.push_back(k);
  };
  auto cit = cfg.find("process_flow_support");
  if (pfs) {
    if (cit == cfg.end() || fmt::py_str(*cit) != fmt::py_str(*pfs)) {
      cfg["process_flow_support"] = *pfs;
      push_written("process_flow_support");
    }
  } else if (cit != cfg.end()) {
    cfg.erase("process_flow_support");
    push_written("process_flow_support");
  }
  for (auto it = cfg.begin(); it != cfg.end(); ++it) {
    const std::string& k = it.key();
    if (!is_process_flow_variant(k)) continue;
    const Json& before = it.value();
    auto rit = resolved.find(k);
    Json v = rit != resolved.end() ? *rit : before;  // undefined in the chain: the template value fills the positions itself
    if (v.is_array() && v.size() == 1) v = v[0];
    if (v.is_array() && v.empty()) continue;  // empty array: last-value backfill would index out of bounds; keep the template value
    Json out;
    if (n == 0) {
      out = v.is_array() ? v[0] : v;  // non-variant process: scalar shape (first element = the standard slot)
    } else {
      out = Json::array();
      for (size_t i = 0; i < n; ++i) {
        if (!v.is_array()) out.push_back(v);                                    // scalar broadcast
        else if (i < v.size()) out.push_back(v[i]);                             // per-position overwrite
        else if (before.is_array() && i < before.size()) out.push_back(before[i]);  // remaining positions keep the baseline
        else out.push_back(v[v.size() - 1]);                                    // tail value fills
      }
    }
    if (fmt::py_str(out) != fmt::py_str(before)) {
      it.value() = std::move(out);
      push_written(k);
    }
  }
}

}  // namespace

const Json* declared_flow_modes(const Json& config) {
  auto modes = config.find("process_flow_support");
  return modes != config.end() && modes->is_array() && !modes->empty() ? &*modes : nullptr;
}

const std::set<std::string> PROCESS_OVERLAY_SKIP = {
    "type",           "instantiation",             "setting_id", "from",
    "name",           "renamed_from",              "compatible_printers",
    "compatible_printers_condition",               "compatible_prints",
    "compatible_prints_condition",                 "print_settings_id",
    "printer_settings_id",                         "default_print_profile",
};

std::string ProcessPreset::summary() const {
  const auto nz = [](const std::string& v) { return v.empty() ? "?" : v; };
  return "layer height " + layer_height + " · top " + nz(presets::scalar(config, "top_shell_layers")) +
         " layers / bottom " + nz(presets::scalar(config, "bottom_shell_layers")) + " layers";
}

std::string default_printer() { return mpres::default_machine(); }

std::string default_process_preset() { return "0.20mm Standard @" + mpres::default_machine(); }

Result<const std::vector<ProcessPreset>*> presets_for(const std::string& printer) {
  Tables& t = tables();
  std::lock_guard<std::mutex> lock(t.mtx);
  invalidate_if_stale(t);
  auto it = t.presets_cache.find(printer);
  if (it == t.presets_cache.end()) {
    auto loaded_result = load_presets(printer);
    if (!loaded_result) {
      return fail(loaded_result.error());
    }
    auto loaded = std::move(loaded_result).value();
    // loading the default ladder doubles as its validation
    if (printer == mpres::default_machine()) {
      const std::string def = default_process_preset();
      bool found = false;
      for (const auto& p : loaded) {
        if (p.id == def) {
          found = true;
          break;
        }
      }
      if (!found) {
        auto directory = assets::presets_dir();
        if (!directory) {
          return fail(directory.error());
        }
        return fail(u1c::ErrorCode::RequiredProcessPresetMissing,
                    "process preset snapshot is missing default preset: " + def + " — check the snapshot under " +
                        directory.value());
      }
    }
    it = t.presets_cache.emplace(printer, std::move(loaded)).first;
  }
  return &it->second;
}

Result<const ProcessPreset*> lookup(const std::string& preset_id, const std::optional<std::string>& printer) {
  std::string pid = legacy_alias(preset_id);
  const auto find_in = [&](const std::vector<ProcessPreset>& table) -> const ProcessPreset* {
    for (const auto& p : table)
      if (p.id == pid) return &p;
    return static_cast<const ProcessPreset*>(nullptr);
  };
  if (printer) {
    auto table = presets_for(*printer);
    if (!table) {
      return fail(table.error());
    }
    return find_in(*table.value());
  }
  auto defaults = default_table();
  if (!defaults) {
    return fail(defaults.error());
  }
  if (const ProcessPreset* p = find_in(*defaults.value())) {
    return p;
  }
  Tables& t = tables();
  std::lock_guard<std::mutex> lock(t.mtx);
  for (const auto& [printer_name, table] : t.presets_cache)
    if (const ProcessPreset* p = find_in(table)) return p;
  return static_cast<const ProcessPreset*>(nullptr);
}

Result<const ProcessPreset*> require_preset(const std::string& preset_id, const std::string& printer) {
  auto found = lookup(preset_id, printer);
  if (!found) {
    return fail(found.error());
  }
  if (found.value()) {
    return found.value();
  }
  auto directory = assets::presets_dir();
  if (!directory) {
    return fail(directory.error());
  }
  const Json raw = presets::load_raw(directory.value() + "/process");
  if (!raw.contains(legacy_alias(preset_id))) {
    return fail(ErrorCode::UnknownProcessPreset, "unknown process preset: " + preset_id);
  }
  return fail(ErrorCode::IncompatibleProcessPreset,
              "process preset " + preset_id + " is not available for machine " + printer);
}

Result<Json> resolved_config(const std::string& preset_id) {
  std::string pid = legacy_alias(preset_id);
  // lookup/default_table reach presets_for, which locks t.mtx — must be done before taking our own lock
  auto found = lookup(pid);
  if (!found) {
    return fail(found.error());
  }
  const ProcessPreset* p = found.value();
  Tables& t = tables();
  {
    std::lock_guard<std::mutex> lock(t.mtx);
    invalidate_if_stale(t);
    auto it = t.resolved_cache.find(pid);
    if (it != t.resolved_cache.end()) return it->second;
  }
  auto directory = assets::presets_dir();
  if (!directory) {
    return fail(directory.error());
  }
  Json cfg = p ? p->config : presets::resolve_chain(presets::load_raw(directory.value() + "/process"), pid);
  std::lock_guard<std::mutex> lock(t.mtx);
  return t.resolved_cache.emplace(pid, std::move(cfg)).first->second;
}

Result<const ProcessPreset*> suggest_for(const Json& source_cfg, const std::string& printer) {
  auto loaded = printer.empty() ? default_table() : presets_for(printer);
  if (!loaded) {
    return fail(loaded.error());
  }
  if (loaded.value()->empty()) {
    loaded = default_table();
    if (!loaded) {
      return fail(loaded.error());
    }
  }
  const auto& table = *loaded.value();
  // table contains at least the default process (validated at load time); every branch below is safe
  std::string name;  // str(source_cfg.get("print_settings_id") or "")
  {
    auto it = source_cfg.find("print_settings_id");
    if (it != source_cfg.end() && !it->is_null()) name = fmt::py_str(*it);
  }
  std::optional<double> lh;
  if (auto m = scan::number_unit(name, "mm", /*ignore_case=*/true))
    lh = presets::py_float(*m);
  if (!lh) {
    auto it = source_cfg.find("layer_height");
    if (it != source_cfg.end()) lh = presets::py_num_percent(*it);
  }
  if (!lh) {
    auto selected = mpres::lookup(printer.empty() ? mpres::default_machine() : printer);
    if (!selected) {
      return fail(selected.error());
    }
    const mpres::MachinePreset* machine = selected.value();
    const std::string& default_id = machine ? machine->default_print_profile : std::string();
    for (const auto& p : table)
      if (p.id == default_id) {
        return &p;
      }
    const std::string def = default_process_preset();
    for (const auto& p : table)
      if (p.id == def) {
        return &p;
      }
    return &table.front();
  }
  // nearest layer height wins; equidistant takes the finer one (steadier quality) — first minimum wins
  const ProcessPreset* best = &table.front();
  auto key = [&](const ProcessPreset& p) {
    return std::make_pair(std::abs(presets::py_float(p.layer_height).value_or(0.0) - *lh),
                          presets::py_float(p.layer_height).value_or(0.0));
  };
  auto best_key = key(*best);
  for (const auto& p : table) {
    auto k = key(p);
    if (k < best_key) { best = &p; best_key = k; }
  }
  return best;
}

std::vector<std::string> apply_process_overlay(Json& cfg, const ProcessPreset& preset) {
  std::vector<std::string> written = presets::overlay_chain(cfg, preset.config, PROCESS_OVERLAY_SKIP);
  align_flow_variants(cfg, preset.config, written);  // flow variant arity follows this process chain's declaration
  cfg["print_settings_id"] = preset.print_settings_id;
  return written;
}

}  // namespace u1c::ppres
