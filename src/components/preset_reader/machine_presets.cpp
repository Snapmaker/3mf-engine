#include "components/preset_reader/machine_presets.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <map>
#include <mutex>

#include "base/assets.h"
#include "components/preset_reader/presets.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/scan.h"
#include "util/text.h"

namespace u1c::mpres {

const std::set<std::string> MACHINE_OVERLAY_SKIP = {
    "type",
    "instantiation",
    "setting_id",
    "from",
    "name",
    "renamed_from",
    "is_custom_defined",
    "bed_model",
    "bed_texture",
    "compatible_printers",
    "compatible_printers_condition",
    "printer_model",
    "printer_settings_id",
    "version",
    "machine_start_gcode",
    "machine_end_gcode",
    "machine_pause_gcode",
    "change_filament_gcode",
    "before_layer_change_gcode",
    "layer_change_gcode",
};

namespace {

Result<std::vector<MachinePreset>> load_variants() {
  auto directory = assets::presets_dir();
  if (!directory) {
    return fail(directory.error());
  }
  // Family nozzle variant loading: names like 'Snapmaker U1 (0.6 nozzle)' with instantiation:true
  Json raw = presets::load_raw(directory.value() + "/machine");
  std::vector<MachinePreset> out;
  for (auto it = raw.begin(); it != raw.end(); ++it) {  // raw itself is already in sorted name order
    const std::string& name = it.key();
    const Json& d = it.value();
    if (!d.is_object()) {
      continue;
    }
    auto m = scan::family_nozzle(name, FAMILY);
    if (!m) {
      continue;
    }
    std::string inst;
    auto f = d.find("instantiation");
    if (f != d.end()) {
      inst = text::py_lower_ascii(fmt::py_str(*f));
    }
    if (inst != "true") {
      continue;
    }
    std::string nozzle = norm_nozzle(*m);
    MachinePreset p;
    p.id = name;
    p.nozzle = nozzle;
    p.label = nozzle + " nozzle";
    p.config = presets::resolve_chain(raw, name);
    auto dpf = p.config.find("default_print_profile");
    p.default_print_profile = (dpf != p.config.end() && !dpf->is_null()) ? fmt::py_str(*dpf) : "";
    out.push_back(std::move(p));
  }
  if (out.empty()) {
    return fail(u1c::ErrorCode::RequiredMachinePresetMissing,
                "machine preset snapshot has no " + std::string(FAMILY) +
                    " family nozzle variants — check the snapshot under " + directory.value());
  }
  const std::string def = default_machine();
  for (const auto& v : out) {
    if (v.id == def) {
      return out;
    }
  }
  return fail(u1c::ErrorCode::RequiredMachinePresetMissing,
              "machine preset snapshot is missing default variant: " + def + " — check the snapshot under " +
                  directory.value());
}

Result<const std::vector<MachinePreset>*> variants_impl() {
  // Generation invalidation: rebuild from the new snapshot after init re-points root/presets_dir (same convention as presets::fil_tables)
  static std::mutex mtx;
  static std::uint64_t built = UINT64_MAX;  // force load even without init → returns Init
  static std::vector<MachinePreset> v;
  std::lock_guard<std::mutex> lock(mtx);
  if (built != assets::generation()) {
    auto loaded = load_variants();
    if (!loaded) {
      return fail(loaded.error());
    }
    v = std::move(loaded).value();
    built = assets::generation();
  }
  return &v;
}

// nozzle → variant (same diameter: the later one overrides the earlier)
const MachinePreset* by_nozzle(const std::vector<MachinePreset>& table, const std::string& nozzle) {
  const MachinePreset* found = nullptr;
  for (const auto& v : table) {
    if (v.nozzle == nozzle) {
      found = &v;
    }
  }
  return found;
}

}  // namespace

std::string default_machine() { return std::string(FAMILY) + " (0.4 nozzle)"; }

std::string norm_nozzle(std::string_view s) {
  // str(s).strip()
  std::string str = text::py_strip(s);
  char* end = nullptr;
  double val = std::strtod(str.c_str(), &end);
  if (str.empty() || end != str.c_str() + str.size()) {
    return "";  // ValueError → ''
  }
  return fmt::g(val);
}

Result<const std::vector<MachinePreset>*> variants() { return variants_impl(); }

Result<const MachinePreset*> lookup(const std::string& machine_id) {
  auto loaded = variants_impl();
  if (!loaded) {
    return fail(loaded.error());
  }
  const auto& table = *loaded.value();
  for (const auto& v : table) {
    if (v.id == machine_id) {
      return &v;
    }
  }
  return static_cast<const MachinePreset*>(nullptr);
}

Result<std::vector<std::string>> variant_nozzles() {
  auto loaded = variants_impl();
  if (!loaded) {
    return fail(loaded.error());
  }
  const auto& table = *loaded.value();
  // dedupe keys, then sort ascending by float (stable sort)
  std::vector<std::string> nozzles;
  for (const auto& v : table) {
    bool seen = false;
    for (const auto& n : nozzles) {
      if (n == v.nozzle) {
        seen = true;
        break;
      }
    }
    if (!seen) {
      nozzles.push_back(v.nozzle);
    }
  }
  std::stable_sort(nozzles.begin(), nozzles.end(), [](const std::string& a, const std::string& b) {
    return presets::py_float(a).value_or(0.0) < presets::py_float(b).value_or(0.0);
  });
  return nozzles;
}

Result<Json> resolved_config(const std::string& machine_id) {
  static std::map<std::string, Json> cache;
  static std::mutex mtx;
  static std::uint64_t built = UINT64_MAX;  // force the load path even without init
  std::lock_guard<std::mutex> lock(mtx);
  if (built != assets::generation()) {  // generation invalidation: stale resolved configs are void after a root change
    cache.clear();
    built = assets::generation();
  }
  auto it = cache.find(machine_id);
  if (it == cache.end()) {
    Json cfg = Json::object();
    auto found = lookup(machine_id);
    if (!found) {
      return fail(found.error());
    }
    if (const MachinePreset* m = found.value()) {
      cfg = m->config;
    }
    it = cache.emplace(machine_id, std::move(cfg)).first;
  }
  return it->second;
}

Result<MachinePreset> variant_for_nozzle(const std::string& nozzle, std::vector<std::string>* warnings) {
  auto loaded = variants_impl();
  if (!loaded) {
    return fail(loaded.error());
  }
  const auto& table = *loaded.value();
  std::string n = norm_nozzle(nozzle);
  if (const MachinePreset* exact = by_nozzle(table, n)) {
    return *exact;
  }
  if (n.empty()) {
    const MachinePreset* target = by_nozzle(table, DEFAULT_NOZZLE);
    if (warnings) {
      warnings->push_back("source nozzle diameter not recognized, falling back to default " +
                          std::string(DEFAULT_NOZZLE) + " (" + target->id + ")");
    }
    return *target;
  }
  // Unknown diameter takes the nearest variant (equidistant takes the smaller — same policy as the process suggestion "finer on tie"); first minimum wins
  double fn = presets::py_float(n).value_or(0.0);
  const MachinePreset* best = nullptr;
  std::pair<double, double> best_key{0, 0};
  bool first = true;
  for (const auto& v : table) {
    double vn = presets::py_float(v.nozzle).value_or(0.0);
    std::pair<double, double> key{std::abs(vn - fn), vn};
    if (first || key < best_key) {
      best = &v;
      best_key = key;
      first = false;
    }
  }
  if (warnings) {
    warnings->push_back("nozzle diameter " + nozzle + " has no matching machine variant, using nearest " +
                        best->nozzle + " (" + best->id + ")");
  }
  return *best;
}

std::string detect_nozzle(const Json& source_cfg, std::vector<std::string>* warnings) {
  // Prefer the nozzle_diameter array (multiple values = multiple toolheads: identical after dedupe → take that value; mixed → take the max)
  std::set<std::string> vals;
  auto dia = source_cfg.find("nozzle_diameter");
  if (dia != source_cfg.end() && dia->is_array()) {
    for (const auto& x : *dia) {
      std::string n = norm_nozzle(fmt::py_str(x));
      if (!n.empty()) {
        vals.insert(n);
      }
    }
  }
  if (vals.size() == 1) {
    return *vals.begin();
  }
  if (vals.size() > 1) {
    if (warnings) {
      std::string joined;
      for (const auto& v : vals) {
        if (!joined.empty()) {
          joined += '/';
        }
        joined += v;
      }
      warnings->push_back("source has mixed nozzles (" + joined + "), taking max " + *vals.rbegin());
    }
    return *vals.rbegin();
  }
  // Next, the printer_settings_id name (e.g. 'Bambu Lab A1 0.4 nozzle')
  std::string name;
  auto it = source_cfg.find("printer_settings_id");
  if (it != source_cfg.end() && !it->is_null()) {
    name = fmt::py_str(*it);
  }
  if (auto m = scan::number_unit(name, "nozzle", /*ignore_case=*/true)) {
    return norm_nozzle(*m);
  }
  return "";
}

std::vector<std::string> apply_machine_overlay(Json& cfg, const MachinePreset& machine) {
  // 用解析后的机器配置覆盖目标配置
  std::vector<std::string> written = presets::overlay_chain(cfg, machine.config, MACHINE_OVERLAY_SKIP);

  // 显示设置机器 id 和兼容打印机
  cfg["printer_settings_id"] = machine.id;
  cfg["print_compatible_printers"] = Json::array({machine.id});
  return written;
}

}  // namespace u1c::mpres
