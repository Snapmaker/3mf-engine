#include "components/preset_reader/presets.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <mutex>

#include "base/assets.h"
#include "util/fmt.h"
#include "util/fsio.h"
#include "util/scan.h"
#include "util/text.h"

namespace u1c::presets {

namespace {

bool junk_suffix(const std::string& stem) {
  return stem.size() > 5 && stem.compare(stem.size() - 5, 5, " copy") == 0 ||
         stem.size() > 4 && stem.compare(stem.size() - 4, 4, "_old") == 0;
}

Json resolve_chain_impl(const Json& raw, const std::string& name, std::set<std::string>& seen) {
  if (seen.count(name) || !raw.contains(name) || !raw[name].is_object()) return Json::object();
  seen.insert(name);
  const Json& d = raw[name];
  Json cfg = Json::object();
  auto inh = d.find("inherits");
  if (inh != d.end() && !inh->is_null())
    cfg = resolve_chain_impl(raw, fmt::py_str(*inh), seen);
  for (auto it = d.begin(); it != d.end(); ++it)
    if (it.key() != "inherits") cfg[it.key()] = it.value();
  return cfg;
}

// ——— Filament tables (lazy build) ———

struct FilTables {
  Json raw;
  std::vector<FilamentPreset> table;
};

Result<FilTables> build_fil_tables() {
  auto directory = assets::presets_dir();
  if (!directory) {
    return fail(directory.error());
  }
  FilTables t;
  t.raw = load_raw(directory.value() + "/filament");
  for (auto it = t.raw.begin(); it != t.raw.end(); ++it) {
    const std::string& name = it.key();
    const Json& d = it.value();
    if (!d.is_object()) continue;
    std::string inst;
    auto f = d.find("instantiation");
    if (f != d.end()) inst = text::py_lower_ascii(fmt::py_str(*f));
    if (inst != "true") continue;
    FilamentPreset p;
    p.id = name;
    p.label = name;
    p.config = resolve_chain(t.raw, name);
    p.category = scalar(p.config, "filament_type");
    if (p.category.empty()) p.category = "?";
    p.filament_id = scalar(p.config, "filament_id");
    auto cp = d.find("compatible_printers");
    if (cp != d.end() && cp->is_array())
      for (const auto& c : *cp) p.compatible_printers.push_back(text::py_strip(fmt::py_str(c)));
    t.table.push_back(std::move(p));
  }
  return t;
}

Result<const FilTables*> fil_tables() {
  // Generation invalidation: rebuild from the new snapshot after init re-points
  // root/presets_dir (rebuild under lock; references are still held read-only by
  // callers outside the init window — same concurrency contract as the original static local).
  // built starts at UINT64_MAX: force the load path even without init (generation stays 0) → returns Init
  static std::mutex mtx;
  static std::uint64_t built = UINT64_MAX;
  static FilTables t;
  std::lock_guard<std::mutex> lock(mtx);
  if (built != assets::generation()) {
    auto loaded = build_fil_tables();
    if (!loaded) {
      return fail(loaded.error());
    }
    t = std::move(loaded).value();
    built = assets::generation();
  }
  return &t;
}

}  // namespace

const std::set<std::string> PRESET_SKIP_FIELDS = {
    "filament_colour", "default_filament_colour", "filament_ids",
    "filament_settings_id", "filament_type",
};

Json load_raw(const std::string& preset_dir) {
  Json cache = Json::object();
  if (!fsio::is_dir(preset_dir)) return cache;
  for (const auto& stem : fsio::list_json_stems(preset_dir)) {
    if (junk_suffix(stem)) continue;
    std::string text;
    Json obj;
    if (!fsio::read_file(preset_dir + "/" + stem + ".json", text)) continue;
    if (!fmt::parse_json_text(text, obj)) continue;  // skip bad files; the load surface just ends up with one fewer preset
    cache[stem] = std::move(obj);
  }
  return cache;
}

Json resolve_chain(const Json& raw, const std::string& name) {
  std::set<std::string> seen;
  return resolve_chain_impl(raw, name, seen);
}

std::vector<std::string> overlay_chain(Json& cfg, const Json& resolved,
                                       const std::set<std::string>& skip) {
  std::vector<std::string> written;
  for (auto it = resolved.begin(); it != resolved.end(); ++it) {
    const std::string& k = it.key();
    // 在 skip 中或者目标 cfg 中没有该字段
    if (skip.count(k) || !cfg.contains(k)) continue;
    
    Json v = it.value();
    const Json& cur = cfg[k];

    // 预设值是单元素数组，目标是非数组，取第一个元素
    if (v.is_array() && v.size() == 1 && !cur.is_array()) v = v[0];

    // 一方是数组，另一方不是
    if (v.is_array() != cur.is_array()) continue;

    // 都是数组，但是长度不一样
    if (v.is_array() && v.size() != cur.size()) continue;

    cfg[k] = std::move(v);
    written.push_back(k);
  }
  
  return written;
}

std::string scalar(const Json& cfg, const std::string& key) {
  auto it = cfg.find(key);
  if (it == cfg.end()) return "";
  const Json& v = *it;
  if (v.is_array()) return v.empty() ? "" : fmt::py_str(v[0]);
  if (v.is_null()) return "";
  return fmt::py_str(v);
}

std::optional<double> py_float(std::string_view s) {
  std::string str(s);
  if (str.empty()) return std::nullopt;
  char* end = nullptr;
  double v = std::strtod(str.c_str(), &end);
  if (end == str.c_str()) return std::nullopt;
  while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) ++end;
  if (end && *end != '\0') return std::nullopt;
  return v;
}

std::optional<double> py_num_percent(const Json& v) {
  if (v.is_null()) return std::nullopt;
  std::string s = fmt::py_str(v);
  // strip() + rstrip("%")
  s = text::py_strip(s);
  while (!s.empty() && s.back() == '%') s.pop_back();
  return py_float(s);
}

std::string FilamentPreset::summary() const {
  const auto nz = [](const std::string& v) { return v.empty() ? "?" : v; };
  std::string ret = get("filament_retraction_length");
  std::string ret_s = (ret == "nil" || ret.empty()) ? "follows machine" : ret + "mm";
  std::string s = "nozzle " + nz(get("nozzle_temperature")) + "°C · hot bed " +
                  nz(get("hot_plate_temp")) + "°C · fan " + nz(get("fan_min_speed")) + "~" +
                  nz(get("fan_max_speed")) + "% · flow ratio " + nz(get("filament_flow_ratio")) +
                  " · retraction " + ret_s;
  std::string mvs = get("filament_max_volumetric_speed");
  if (!mvs.empty() && mvs != "nil") s += " · max volumetric flow " + mvs + "mm³/s";
  return s;
}

Result<const std::vector<FilamentPreset>*> fil_presets() {
  auto tables = fil_tables();
  if (!tables) {
    return fail(tables.error());
  }
  return &tables.value()->table;
}

Result<const FilamentPreset*> find_fil_preset(const std::string& id) {
  auto tables = fil_tables();
  if (!tables) {
    return fail(tables.error());
  }
  for (const auto& p : tables.value()->table) {
    if (p.id == id) {
      return &p;
    }
  }
  return static_cast<const FilamentPreset*>(nullptr);
}

Result<Json> resolve_config(const std::string& name) {
  auto tables = fil_tables();
  if (!tables) {
    return fail(tables.error());
  }
  return resolve_chain(tables.value()->raw, name);
}

Result<std::vector<const FilamentPreset*>> presets_for_category(const std::string& category,
                                                                const std::optional<std::string>& printer) {
  std::vector<const FilamentPreset*> cands;
  auto candidates = fil_presets();
  if (!candidates) {
    return fail(candidates.error());
  }
  for (const auto& p : *candidates.value()) {
    if (p.category == category) {
      cands.push_back(&p);
    }
  }
  if (printer) {
    std::vector<const FilamentPreset*> filtered;
    for (const auto* p : cands) {
      bool compat = std::find(p->compatible_printers.begin(), p->compatible_printers.end(),
                              *printer) != p->compatible_printers.end();
      bool special = scan::contains_any(p->id, {"Support", "Breakaway", "Benchy"});
      if (compat && !special) filtered.push_back(p);
    }
    cands = std::move(filtered);
  }
  std::vector<const FilamentPreset*> branded, others;
  for (const auto* p : cands) (p->id.rfind("Snapmaker", 0) == 0 ? branded : others).push_back(p);
  auto by_id = [](const FilamentPreset* a, const FilamentPreset* b) { return a->id < b->id; };
  std::sort(branded.begin(), branded.end(), by_id);
  std::sort(others.begin(), others.end(), by_id);
  branded.insert(branded.end(), others.begin(), others.end());
  return branded;
}

Result<std::optional<std::string>> resolve_compatible(const std::string& preset_id, const std::string& printer) {
  std::string canon = scan::strip_nozzle_suffix(preset_id);
  std::vector<std::string> cands;
  auto candidates = fil_presets();
  if (!candidates) {
    return fail(candidates.error());
  }
  for (const auto& p : *candidates.value()) {
    bool compat = std::find(p.compatible_printers.begin(), p.compatible_printers.end(),
                            printer) != p.compatible_printers.end();
    if (!compat) continue;
    std::string s2 = scan::strip_nozzle_suffix(p.id);
    if (s2 == canon || s2.rfind(canon + " @", 0) == 0) cands.push_back(p.id);
  }
  std::sort(cands.begin(), cands.end());
  if (cands.empty()) {
    return std::optional<std::string>{};
  }
  return std::optional<std::string>{cands[0]};
}

}  // namespace u1c::presets
