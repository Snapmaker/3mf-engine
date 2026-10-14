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
    "type",                     "instantiation", "setting_id", "from",
    "name",                     "renamed_from",  "is_custom_defined",
    "bed_model",                "bed_texture",   "compatible_printers",
    "compatible_printers_condition",             "printer_model",
    "printer_settings_id",      "version",       "machine_start_gcode",
    "machine_end_gcode",        "machine_pause_gcode", "change_filament_gcode",
    "before_layer_change_gcode",                 "layer_change_gcode",
};

namespace {

std::vector<MachinePreset> load_variants_or_throw() {
  // 家族喷嘴变体装载：名如 'Snapmaker U1 (0.6 nozzle)' 且 instantiation:true
  Json raw = presets::load_raw(assets::presets_dir() + "/machine");
  std::vector<MachinePreset> out;
  for (auto it = raw.begin(); it != raw.end(); ++it) {  // raw 本身即 sorted 名序
    const std::string& name = it.key();
    const Json& d = it.value();
    if (!d.is_object()) continue;
    auto m = scan::family_nozzle(name, FAMILY);
    if (!m) continue;
    std::string inst;
    auto f = d.find("instantiation");
    if (f != d.end()) inst = text::py_lower_ascii(fmt::py_str(*f));
    if (inst != "true") continue;
    std::string nozzle = norm_nozzle(*m);
    MachinePreset p;
    p.id = name;
    p.nozzle = nozzle;
    p.label = nozzle + " nozzle";
    p.config = presets::resolve_chain(raw, name);
    auto dpf = p.config.find("default_print_profile");
    p.default_print_profile =
        (dpf != p.config.end() && !dpf->is_null()) ? fmt::py_str(*dpf) : "";
    out.push_back(std::move(p));
  }
  if (out.empty()) {
    throw Error(ErrKind::Init, "机型预设快照没有 " + std::string(FAMILY) +
                                   " 家族喷嘴变体——请检查 " + assets::presets_dir() + " 快照");
  }
  const std::string def = default_machine();
  for (const auto& v : out)
    if (v.id == def) return out;
  throw Error(ErrKind::Init, "机型预设快照缺默认变体: " + def +
                                 "——请检查 " + assets::presets_dir() + " 快照");
}

const std::vector<MachinePreset>& variants_impl() {
  // 世代失效：init 重指 root/presets_dir 后按新快照重建（约定同 presets::fil_tables）
  static std::mutex mtx;
  static std::uint64_t built = UINT64_MAX;  // 未 init 也强制装载 → 抛 Init
  static std::vector<MachinePreset> v;
  std::lock_guard<std::mutex> lock(mtx);
  if (built != assets::generation()) {
    v = load_variants_or_throw();
    built = assets::generation();
  }
  return v;
}

// nozzle → 变体（同径后者覆盖前者）
const MachinePreset* by_nozzle(const std::string& nozzle) {
  const MachinePreset* found = nullptr;
  for (const auto& v : variants_impl())
    if (v.nozzle == nozzle) found = &v;
  return found;
}

}  // namespace

std::string default_machine() { return std::string(FAMILY) + " (0.4 nozzle)"; }

std::string norm_nozzle(std::string_view s) {
  // str(s).strip()
  std::string str = text::py_strip(s);
  char* end = nullptr;
  double val = std::strtod(str.c_str(), &end);
  if (str.empty() || end != str.c_str() + str.size()) return "";  // ValueError → ''
  return fmt::g(val);
}

const std::vector<MachinePreset>& variants() { return variants_impl(); }

const MachinePreset* lookup(const std::string& machine_id) {
  for (const auto& v : variants_impl())
    if (v.id == machine_id) return &v;
  return nullptr;
}

std::vector<std::string> variant_nozzles() {
  // 键去重后按 float 升序（稳定排序）
  std::vector<std::string> nozzles;
  for (const auto& v : variants_impl()) {
    bool seen = false;
    for (const auto& n : nozzles)
      if (n == v.nozzle) { seen = true; break; }
    if (!seen) nozzles.push_back(v.nozzle);
  }
  std::stable_sort(nozzles.begin(), nozzles.end(), [](const std::string& a, const std::string& b) {
    return presets::py_float(a).value_or(0.0) < presets::py_float(b).value_or(0.0);
  });
  return nozzles;
}

Json resolved_config(const std::string& machine_id) {
  static std::map<std::string, Json> cache;
  static std::mutex mtx;
  static std::uint64_t built = UINT64_MAX;  // 未 init 也强制走装载路径
  std::lock_guard<std::mutex> lock(mtx);
  if (built != assets::generation()) {  // 世代失效：换根后旧合成配置作废
    cache.clear();
    built = assets::generation();
  }
  auto it = cache.find(machine_id);
  if (it == cache.end()) {
    Json cfg = Json::object();
    if (const MachinePreset* m = lookup(machine_id)) cfg = m->config;
    it = cache.emplace(machine_id, std::move(cfg)).first;
  }
  return it->second;
}

MachinePreset variant_for_nozzle(const std::string& nozzle, std::vector<std::string>* warnings) {
  std::string n = norm_nozzle(nozzle);
  if (const MachinePreset* exact = by_nozzle(n)) return *exact;
  if (n.empty()) {
    const MachinePreset* target = by_nozzle(DEFAULT_NOZZLE);
    if (warnings)
      warnings->push_back("源无法识别喷嘴直径，回退默认 " + std::string(DEFAULT_NOZZLE) +
                          "（" + target->id + "）");
    return *target;
  }
  // 未知直径取最近变体（等距取更小——与工艺建议「等距取更细」口径一致），首最小胜出
  double fn = presets::py_float(n).value_or(0.0);
  const MachinePreset* best = nullptr;
  std::pair<double, double> best_key{0, 0};
  bool first = true;
  for (const auto& v : variants_impl()) {
    double vn = presets::py_float(v.nozzle).value_or(0.0);
    std::pair<double, double> key{std::abs(vn - fn), vn};
    if (first || key < best_key) { best = &v; best_key = key; first = false; }
  }
  if (warnings)
    warnings->push_back("喷嘴直径 " + nozzle + " 无对应机型变体，改用最近 " + best->nozzle +
                        "（" + best->id + "）");
  return *best;
}

std::string detect_nozzle(const Json& source_cfg, std::vector<std::string>* warnings) {
  // 优先 nozzle_diameter 数组（多值=多工具头：去重后一致取该值，混合取最大）
  std::set<std::string> vals;
  auto dia = source_cfg.find("nozzle_diameter");
  if (dia != source_cfg.end() && dia->is_array())
    for (const auto& x : *dia) {
      std::string n = norm_nozzle(fmt::py_str(x));
      if (!n.empty()) vals.insert(n);
    }
  if (vals.size() == 1) return *vals.begin();
  if (vals.size() > 1) {
    if (warnings) {
      std::string joined;
      for (const auto& v : vals) {
        if (!joined.empty()) joined += "/";
        joined += v;
      }
      warnings->push_back("源多喷嘴混合（" + joined + "），取最大 " + *vals.rbegin());
    }
    return *vals.rbegin();
  }
  // 其次 printer_settings_id 名称（如 'Bambu Lab A1 0.4 nozzle'）
  std::string name;
  auto it = source_cfg.find("printer_settings_id");
  if (it != source_cfg.end() && !it->is_null()) name = fmt::py_str(*it);
  if (auto m = scan::number_unit(name, "nozzle", /*ignore_case=*/true)) return norm_nozzle(*m);
  return "";
}

std::vector<std::string> apply_machine_overlay(Json& cfg, const MachinePreset& machine) {
  std::vector<std::string> written =
      presets::overlay_chain(cfg, machine.config, MACHINE_OVERLAY_SKIP);
  cfg["printer_settings_id"] = machine.id;
  cfg["print_compatible_printers"] = Json::array({machine.id});
  return written;
}

}  // namespace u1c::mpres
