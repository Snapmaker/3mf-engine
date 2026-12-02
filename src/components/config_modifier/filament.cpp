#include "components/config_modifier/filament.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <set>

#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/text.h"

namespace u1c::fil {

namespace {

constexpr const char* kDefaultColor = "#999999";

bool is_hex_color(const std::string& v) {
  // ^#(?:[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$
  if (v.size() != 7 && v.size() != 9) return false;
  if (v[0] != '#') return false;
  for (size_t i = 1; i < v.size(); ++i) {
    char c = v[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
  }
  return true;
}

int hex_rgb_part(const std::string& c, size_t from) {
  int v = 0;
  for (size_t i = from; i < from + 2; ++i) {
    char ch = c[i];
    int d;
    if (ch >= '0' && ch <= '9') d = ch - '0';
    else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
    else d = ch - 'A' + 10;
    v = v * 16 + d;
  }
  return v;
}

double srgb_lin(double u) {
  return u <= 0.04045 ? u / 12.92 : std::pow((u + 0.055) / 1.055, 2.4);
}

struct Lab {
  double l, a, b;
};

Lab rgb_to_lab(const std::string& c) {
  double r = srgb_lin(hex_rgb_part(c, 1) / 255.0);
  double g = srgb_lin(hex_rgb_part(c, 3) / 255.0);
  double b = srgb_lin(hex_rgb_part(c, 5) / 255.0);
  double x = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047;
  double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
  double z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883;
  auto f = [](double t) { return t > 0.008856 ? std::pow(t, 1.0 / 3.0) : 7.787 * t + 16.0 / 116.0; };
  double fx = f(x), fy = f(y), fz = f(z);
  return Lab{116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
}

constexpr const char* kFlowSupportKey = "filament_flow_support";
constexpr const char* kFlowStepKey = "filament_flow_step_size";
constexpr const char* kFlowStandard = "standard";

/** @return Declared flow variant count of a preset; at least one. */
int flow_step_count(const presets::FilamentPreset& preset) {
  auto support = preset.config.find(kFlowSupportKey);
  if (support == preset.config.end() || !support->is_array() || support->empty()) return 1;
  return static_cast<int>(support->size());
}

/** @return Case-insensitive preset identity, preserving the brand and excluding machine qualifiers. */
std::string preset_identity(const std::string& value) {
  return text::py_lower_ascii(text::py_strip(value.substr(0, value.find('@'))));
}

/** @return Case-insensitive material identity without machine qualifiers */
std::string material_name(const std::string& value) {
  std::string name = text::py_lower_ascii(text::py_strip(value.substr(0, value.find('@'))));
  for (const char* brand : {"bambu lab ", "bambu ", "snapmaker ", "generic "}) {
    if (name.rfind(brand, 0) == 0) {
      name.erase(0, std::string(brand).size());
      break;
    }
  }
  name = text::py_strip(name);
  std::string normalized;
  for (char c : name) {
    if (c == ' ' || c == '_' || c == '-') {
      if (!normalized.empty() && normalized.back() != '-') {
        normalized.push_back('-');
      }
    } else {
      normalized.push_back(c);
    }
  }
  return normalized;
}

/** @return Recognized major category without applying the unknown-material PLA default */
std::string source_category(const std::string& name, const Rules& rules) {
  for (auto it = rules.type_map.begin(); it != rules.type_map.end(); ++it) {
    if (it.key() == "default") {
      continue;
    }
    const std::string prefix = material_name(it.key());
    // Material tokens may have grade suffixes, but must not match brand prefixes such as Panchroma.
    if (!prefix.empty() && name.rfind(prefix, 0) == 0 && (name.size() == prefix.size() || name[prefix.size()] == '-')) {
      return rules.category_of(rules.map_type(name));
    }
  }
  return "";
}

// dict-style string value fetch (None / missing / empty string → "")
std::string map_get_str(const Json& m, const std::string& key) {
  auto it = m.find(key);
  if (it == m.end() || it->is_null() || !it->is_string()) return "";
  return it->get_ref<const std::string&>();
}

}  // namespace

bool is_flow_segmented_key(const std::string& key) {
  static const std::set<std::string> kKeys = {
      "additional_cooling_fan_speed",
      "enable_pressure_advance",
      "fan_max_speed",
      "fan_min_speed",
      "filament_deretraction_speed",
      "filament_flow_ratio",
      kFlowSupportKey,
      "filament_max_volumetric_speed",
      "filament_minimal_purge_on_wipe_tower",
      "filament_multitool_ramming",
      "filament_multitool_ramming_flow",
      "filament_multitool_ramming_volume",
      "filament_retract_length_toolchange",
      "filament_retraction_length",
      "filament_retraction_speed",
      "filament_wipe_distance",
      "filament_z_hop_types",
      "nozzle_temperature",
      "nozzle_temperature_initial_layer",
      "pressure_advance",
  };
  return kKeys.count(key) != 0;
}

size_t flow_segment_start(const Json& out_cfg, int slot) {
  auto steps = out_cfg.find(kFlowStepKey);
  if (steps == out_cfg.end() || !steps->is_array() || static_cast<size_t>(slot) > steps->size())
    return static_cast<size_t>(slot);
  size_t start = 0;
  for (int i = 0; i < slot; ++i) {
    const std::string step = fmt::py_str((*steps)[static_cast<size_t>(i)]);
    int count = 1;
    const auto parsed = std::from_chars(step.data(), step.data() + step.size(), count);
    if (parsed.ec != std::errc() || parsed.ptr != step.data() + step.size()) {
      count = 1;
    }
    start += static_cast<size_t>(std::max(count, 1));
  }
  return start;
}

std::string normalize_color(const std::string& value) {
  std::string v = text::py_strip(value);
  if (is_hex_color(v)) {
    std::string out = "#" + v.substr(1, 6);
    for (char& c : out)
      if (c >= 'a' && c <= 'f') c = c - 'a' + 'A';
    return out;
  }
  return kDefaultColor;  // common variants: missing # or named colors — demo fall-back
}

double delta_e(const std::string& a, const std::string& b) {
  Lab la = rgb_to_lab(normalize_color(a));
  Lab lb = rgb_to_lab(normalize_color(b));
  double dx = la.l - lb.l, dy = la.a - lb.a, dz = la.b - lb.b;
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// 从源 3MF 的配置中提取耗材信息，整理成按源槽位排列的 SourceSlot 列表，供后续耗材预设匹配和槽位分配使用
std::vector<SourceSlot> analyze_source(const Json& cfg, const Rules& rules) {
  auto types_it = cfg.find("filament_type");
  auto colors_it = cfg.find("filament_colour");
  auto names_it = cfg.find("filament_settings_id");
  
  const Json* types = types_it != cfg.end() ? &*types_it : nullptr;
  const Json* colors = colors_it != cfg.end() ? &*colors_it : nullptr;
  const Json* names = names_it != cfg.end() ? &*names_it : nullptr;
  
  // Scalars (single-toolhead non-array notation) treated as single-element
  // arrays — otherwise silently degrade to default PLA/gray
  Json types1, colors1, names1;
  auto scalar_as1 = [](const Json* j, Json& one) -> const Json* {
    if (!j || j->is_array() || j->is_null()) return j;
    one = Json::array({*j});
    return &one;
  };
  types = scalar_as1(types, types1);
  colors = scalar_as1(colors, colors1);
  names = scalar_as1(names, names1);

  // 确定槽位数量
  size_t nt = (types && types->is_array()) ? types->size() : 0;
  size_t nc = (colors && colors->is_array()) ? colors->size() : 0;
  size_t nn = (names && names->is_array()) ? names->size() : 0;
  size_t n = std::max(nt, nc);
  if (n == 0) n = 1;
  
  std::vector<SourceSlot> slots;
  slots.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    SourceSlot s;
    
    s.index = static_cast<int>(i);
    s.type_raw = i < nt ? fmt::py_str((*types)[i]) : "";
    // Real Bambu 3MFs usually write only the broad category in filament_type;
    // the fine-grained subtype lives in filament_settings_id
    s.subtype = rules.refine_type(rules.map_type(s.type_raw),
                                  i < nn ? fmt::py_str((*names)[i]) : "");
    const std::string raw_name = material_name(s.type_raw);
    const std::string source_name = i < nn ? fmt::py_str((*names)[i]) : "";
    s.source_name = source_name;
    s.source_preset = preset_identity(source_name);
    std::string preset_name = material_name(source_name);
    if (!raw_name.empty() && source_category(preset_name, rules).empty() && preset_name.rfind(raw_name, 0) != 0) {
      const size_t material_pos = preset_name.find("-" + raw_name);
      if (material_pos != std::string::npos) {
        preset_name.erase(0, material_pos + 1);
      }
    }
    const std::string lower_name = text::py_lower_ascii(text::py_strip(source_name));
    const bool branded = lower_name.rfind("bambu ", 0) == 0 || lower_name.rfind("snapmaker ", 0) == 0 ||
                         lower_name.rfind("generic ", 0) == 0;
    s.match_name = !preset_name.empty() && (branded || !source_category(preset_name, rules).empty() || raw_name.empty())
                       ? preset_name
                       : raw_name;
    s.source_category = source_category(s.match_name, rules);
    if (s.source_category.empty()) {
      s.source_category = source_category(raw_name, rules);
    }
    s.category = s.source_category;
    s.color = normalize_color(i < nc ? fmt::py_str((*colors)[i]) : "");
    slots.push_back(std::move(s));
  }

  return slots;
}

FilamentPlan select_count(const std::vector<SourceSlot>& slots, int target_m) {
  FilamentPlan plan;
  const size_t count = std::min(slots.size(), static_cast<size_t>(std::max(1, target_m)));
  plan.out_count = static_cast<int>(count);
  plan.slots.assign(slots.begin(), slots.begin() + static_cast<std::ptrdiff_t>(count));
  std::vector<Json> types;
  for (const auto& slot : plan.slots) {
    plan.groups.push_back({slot.index});
    types.push_back(Json::array({slot.type_raw}));
  }
  for (size_t i = count; i < slots.size(); ++i) {
    size_t nearest = 0;
    double distance = delta_e(slots[i].color, plan.slots[0].color);
    for (size_t k = 1; k < count; ++k) {
      const double d = delta_e(slots[i].color, plan.slots[k].color);
      if (d < distance) { distance = d; nearest = k; }
    }
    plan.groups[nearest].push_back(slots[i].index);
    types[nearest].push_back(slots[i].type_raw);
  }
  plan.forced = slots.size() > count;
  plan.status = plan.forced ? "forced_merge" : plan.out_count == target_m ? "direct" : "trim";
  for (size_t k = 0; k < count; ++k)
    if (plan.groups[k].size() > 1) {
      plan.merges.push_back(Json{{"output_slot", k}, {"source_indices", plan.groups[k]},
                                 {"kept_color", plan.slots[k].color}, {"types", std::move(types[k])}});
    }
  return plan;
}

FilamentPlan align_count(const std::vector<SourceSlot>& slots, int target_m,
                         double max_delta_e) {
  int n = static_cast<int>(slots.size());
  FilamentPlan plan;
  plan.out_count = std::min(n, target_m);
  if (n <= target_m) {
    plan.slots = slots;
    for (const auto& s : slots) plan.groups.push_back({s.index});
    plan.status = n == target_m ? "direct" : "trim";
    return plan;
  }

  // Greedy color clustering: build clusters in source order, merge in when ΔE is
  // below the threshold (representative color is the first in the group)
  std::vector<std::vector<SourceSlot>> clusters;
  for (const auto& s : slots) {
    bool placed = false;
    for (auto& cl : clusters) {
      if (delta_e(cl[0].color, s.color) < max_delta_e) {
        cl.push_back(s);
        placed = true;
        break;
      }
    }
    if (!placed) clusters.push_back({s});
  }

  bool forced = false;
  // target_m<=0 (template has no filament slots): no forced merge, keep the
  // original clusters — self-merging a single cluster would produce an empty
  // filament plan with 0 output slots
  if (target_m > 0) {
    while (static_cast<int>(clusters.size()) > target_m) {
      // Find the two closest clusters and force-merge (representative color from
      // the larger cluster); strict less-than keeps the first minimum
      bool has = false;
      double best_d = 0;
      size_t best_i = 0, best_j = 0;
      for (size_t i = 0; i < clusters.size(); ++i) {
        for (size_t j = i + 1; j < clusters.size(); ++j) {
          double d = delta_e(clusters[i][0].color, clusters[j][0].color);
          if (!has || d < best_d) {
            has = true;
            best_d = d;
            best_i = i;
            best_j = j;
          }
        }
      }
      std::vector<SourceSlot>& big = clusters[best_i];
      std::vector<SourceSlot>& small = clusters[best_j];
      if (big.size() < small.size()) {
        std::swap(big, small);
      }
      // clusters[i] = big + small (concatenated back into i, j popped)
      std::vector<SourceSlot> merged = std::move(big);
      merged.insert(merged.end(), small.begin(), small.end());
      clusters[best_i] = std::move(merged);
      clusters.erase(clusters.begin() + static_cast<long>(best_j));
      forced = true;
    }
  }

  for (const auto& cl : clusters) {
    plan.slots.push_back(cl[0]);
    std::vector<int> idx;
    for (const auto& s : cl) idx.push_back(s.index);
    plan.groups.push_back(std::move(idx));
  }
  // Clustering may reduce the cluster count below the target slot count (when
  // many similar colors) — output slot count follows the actual cluster count
  plan.out_count = static_cast<int>(clusters.size());
  plan.forced = forced;
  plan.status = forced ? "forced_merge" : "cluster";
  for (size_t k = 0; k < clusters.size(); ++k) {
    if (plan.groups[k].size() > 1) {
      Json m = Json::object();
      m["output_slot"] = static_cast<int>(k);
      m["source_indices"] = plan.groups[k];
      m["kept_color"] = plan.slots[k].color;
      Json types = Json::array();
      for (const auto& s : clusters[k]) types.push_back(s.type_raw);
      m["types"] = std::move(types);
      plan.merges.push_back(std::move(m));
    }
  }
  return plan;
}

Result<const presets::FilamentPreset*> select_preset(const SourceSlot& slot, const Rules& rules,
                                                     const std::string& printer,
                                                     const std::vector<presets::FilamentPreset>& candidates,
                                                     std::vector<std::string>* warnings, int* tier) {
  auto find = [&](const std::string& brand, const std::string& name) {
    const presets::FilamentPreset* best = nullptr;
    if (name.empty()) {
      return best;
    }
    for (const auto& p : candidates) {
      if (p.id.rfind(brand + " ", 0) != 0 || material_name(p.id) != material_name(name) ||
          std::find(p.compatible_printers.begin(), p.compatible_printers.end(), printer) ==
              p.compatible_printers.end()) {
        continue;
      }
      if (!best || p.id < best->id) {
        best = &p;
      }
    }
    return best;
  };
  if (slot.category == slot.source_category) {
    const presets::FilamentPreset* same_name = nullptr;
    if (!slot.source_preset.empty()) {
      for (const auto& p : candidates) {
        if (preset_identity(p.id) == slot.source_preset &&
            std::find(p.compatible_printers.begin(), p.compatible_printers.end(), printer) !=
                p.compatible_printers.end() &&
            (!same_name || p.id < same_name->id)) {
          same_name = &p;
        }
      }
    }
    if (same_name) {
      if (tier) {
        *tier = 1;
      }
      return same_name;
    }
    const auto* grade = find("Snapmaker", slot.match_name);
    if (!grade) {
      const auto alias = map_get_str(rules.material_aliases, slot.match_name);
      grade = find("Snapmaker", alias);
      if (!grade) {
        grade = find("Generic", alias);
      }
    }
    if (grade) {
      if (tier) {
        *tier = 1;
      }
      return grade;
    }
  }
  const std::array<std::pair<std::string, std::string>, 3> fallback = {{
      {"Snapmaker", map_get_str(rules.category_presets, slot.category)},
      {"Generic", map_get_str(rules.generic_category_presets, slot.category)},
      {"Generic", map_get_str(rules.generic_category_presets, "PLA")},
  }};
  for (size_t i = 0; i < fallback.size(); ++i) {
    if (const auto* selected = find(fallback[i].first, fallback[i].second)) {
      if (tier) {
        *tier = static_cast<int>(i + 2);
      }
      if (warnings) {
        warnings->push_back("material " + slot.match_name + " (category " + slot.category + ") fallback tier " +
                            std::to_string(i + 2) + ": using " + selected->id +
                            "; earlier tiers have no compatible preset for " + printer);
      }
      return selected;
    }
  }
  return fail(u1c::ErrorCode::NoCompatibleFilamentPreset, "no compatible filament preset for " + printer +
                                                              " (material " + slot.match_name +
                                                              "); Generic PLA fallback unavailable");
}

Result<const presets::FilamentPreset*> preset_for(const SourceSlot& slot, const Rules& rules,
                                                  const std::string& printer, std::vector<std::string>* warnings,
                                                  int* tier) {
  auto candidates = presets::fil_presets();
  if (!candidates) {
    return fail(candidates.error());
  }
  return select_preset(slot, rules, printer, *candidates.value(), warnings, tier);
}

std::optional<std::string> template_filament_default(const Json& template_cfg,
                                                     const std::string& key, int slot) {
  auto it = template_cfg.find(key);
  if (it == template_cfg.end()) return std::nullopt;
  const Json& value = *it;
  if (value.is_array()) {
    if (!value.empty()) return fmt::py_str(value[static_cast<size_t>(slot) % value.size()]);
    return std::nullopt;
  }
  if (value.is_null() || value.is_object()) return std::nullopt;
  return fmt::py_str(value);
}

Result<void> apply_filaments(Json& out_cfg, const FilamentPlan& plan,
                             const std::vector<std::string>* preset_ids, const Rules& rules,
                             const Json& template_cfg, const std::string& machine_id,
                             const Json& source_cfg, std::vector<std::string>* warnings,
                             Json& events) {
  int k = plan.out_count;
  std::vector<std::string> ids;
  if (preset_ids && !preset_ids->empty()) {
    ids = *preset_ids;
  } else {
    for (const auto& s : plan.slots) {
      Result<const presets::FilamentPreset*> p = preset_for(s, rules, machine_id, warnings);
      if (!p) return fail(p.error());
      ids.push_back(p.value()->id);
    }
  }

  // The preset's own type wins: the category groups composites such as PETG-CF under PETG.
  Json filament_type = Json::array(), filament_colour = Json::array();
  for (size_t i = 0; i < plan.slots.size(); ++i) {
    const presets::FilamentPreset* selected = nullptr;
    if (i < ids.size()) {
      auto found = presets::find_fil_preset(ids[i]);
      if (!found) {
        return fail(found.error());
      }
      selected = found.value();
    }
    filament_type.push_back(selected && !selected->category.empty() ? selected->category : plan.slots[i].category);
    filament_colour.push_back(plan.slots[i].color);
  }
  out_cfg["filament_type"] = filament_type;
  out_cfg["filament_colour"] = filament_colour;
  // The template's default color array cannot be kept (its length may be the
  // template M); project colors follow the source colors
  out_cfg.erase("default_filament_colour");
  Json settings_id = Json::array(), filament_ids = Json::array();
  for (const auto& pid : ids) {
    auto p_result = presets::find_fil_preset(pid);
    if (!p_result) {
      return fail(p_result.error());
    }
    const presets::FilamentPreset* p = p_result.value();
    // Version-drift defense: re-selected id absent from the snapshot (was a bare
    // dereference crash; message reuses the "unknown filament preset: " prefix
    // from apply_overrides)
    if (!p) {
      return fail(u1c::ErrorCode::UnknownFilamentPreset, "unknown filament preset: " + pid);
    }
    settings_id.push_back(p->label);
    filament_ids.push_back(p->filament_id);
  }
  out_cfg["filament_settings_id"] = settings_id;
  out_cfg["filament_ids"] = filament_ids;
  events.push_back(Json{{"stage", "filament"}, {"key", "filament_type"}, {"to", filament_type}});
  events.push_back(Json{{"stage", "filament"}, {"key", "filament_colour"}, {"to", filament_colour}});
  events.push_back(
      Json{{"stage", "preset"}, {"key", "filament_settings_id"}, {"to", settings_id}});

  // Clear the template-carried filament preset arrays first, so keys absent from
  // the currently selected presets don't retain template values
  std::set<std::string> known_filament_keys;
  auto candidates_result_1 = presets::fil_presets();
  if (!candidates_result_1) {
    return fail(candidates_result_1.error());
  }
  for (const auto& preset : *candidates_result_1.value()) {
    for (auto it = preset.config.begin(); it != preset.config.end(); ++it)
      if (it.value().is_array() && !presets::PRESET_SKIP_FIELDS.count(it.key()))
        known_filament_keys.insert(it.key());
  }
  for (const auto& key : known_filament_keys) out_cfg.erase(key);

  std::set<std::string> selected_keys;
  for (const auto& pid : ids) {
    auto p_result = presets::find_fil_preset(pid);
    if (!p_result) {
      return fail(p_result.error());
    }
    const presets::FilamentPreset* p = p_result.value();
    for (auto it = p->config.begin(); it != p->config.end(); ++it)
      if (it.value().is_array() && !presets::PRESET_SKIP_FIELDS.count(it.key()))
        selected_keys.insert(it.key());
  }
  std::vector<std::string> omitted;
  // Flow-variant options are stored as concatenated per-filament segments.
  std::vector<int> flow_steps;
  Json flow_step_values = Json::array();
  size_t flow_total = 0;
  for (const auto& pid : ids) {
    auto selected = presets::find_fil_preset(pid);
    if (!selected) {
      return fail(selected.error());
    }
    const int steps = flow_step_count(*selected.value());
    flow_steps.push_back(steps);
    flow_step_values.push_back(std::to_string(steps));
    flow_total += static_cast<size_t>(steps);
  }
  out_cfg[kFlowStepKey] = std::move(flow_step_values);

  for (const auto& key : selected_keys) {  // std::set iteration = sorted
    const bool segmented = is_flow_segmented_key(key);
    Json values = Json::array();
    std::vector<int> fallback_slots;
    bool broke = false;
    for (size_t i = 0; i < ids.size(); ++i) {  // iterate all selected presets
      auto preset_result = presets::find_fil_preset(ids[i]);
      if (!preset_result) {
        return fail(preset_result.error());
      }
      const presets::FilamentPreset* preset = preset_result.value();
      auto in_cfg = preset->config.find(key);
      if (in_cfg != preset->config.end()) {
        if (!segmented) {
          values.push_back(preset->get(key));
          continue;
        }
        // Variants without their own value reuse the first one, as the slicer's composer does.
        for (int step = 0; step < flow_steps[i]; ++step) {
          const bool has_own = in_cfg->is_array() && static_cast<size_t>(step) < in_cfg->size();
          values.push_back(has_own ? fmt::py_str((*in_cfg)[static_cast<size_t>(step)]) : preset->get(key));
        }
        continue;
      }
      // A preset without a declaration has one standard variant; template slots may be high_flow.
      std::optional<std::string> fallback = key == kFlowSupportKey
                                                ? std::optional<std::string>(kFlowStandard)
                                                : template_filament_default(template_cfg, key, static_cast<int>(i));
      if (!fallback) {
        omitted.push_back(key);
        broke = true;
        break;
      }
      for (int step = 0; step < (segmented ? flow_steps[i] : 1); ++step) values.push_back(*fallback);
      fallback_slots.push_back(static_cast<int>(i));
    }
    if (broke || values.size() != (segmented ? flow_total : static_cast<size_t>(k))) continue;
    out_cfg[key] = values;
    Json event = Json{{"stage", "preset"}, {"key", key}, {"to", values}};
    if (!fallback_slots.empty()) event["template_default_slots"] = fallback_slots;
    events.push_back(std::move(event));
  }
  if (!omitted.empty()) {
    Json ev = Json{{"stage", "preset"}, {"key", "template_default_missing"}};
    ev["omitted"] = omitted;
    ev["count"] = omitted.size();
    events.push_back(std::move(ev));
  }

  // flush_volumes migrated from source (after preset writes; source values win).
  // Bambu 3mf multi-toolhead files exceed the index count — take the first K
  // slots; if absent from the source, clear the template leftovers
  for (const char* key : {"flush_volumes_matrix", "flush_volumes_vector"}) {
    auto it = source_cfg.find(key);
    if (it != source_cfg.end()) {
      const Json& value = *it;
      if (std::string(key) == "flush_volumes_matrix" && value.is_array()) {
        Json sliced = Json::array();
        size_t take = static_cast<size_t>(k) * static_cast<size_t>(k);
        for (size_t i = 0; i < value.size() && i < take; ++i) sliced.push_back(value[i]);
        out_cfg[key] = sliced;
      } else {
        out_cfg[key] = value;
      }
      Json ev = Json{{"stage", "filament"}, {"key", key}, {"from", "source"}};
      ev["to_len"] = out_cfg[key].is_array() ? Json(out_cfg[key].size()) : Json(nullptr);
      events.push_back(std::move(ev));
    } else {
      out_cfg.erase(key);
    }
  }
  return {};
}

}  // namespace u1c::fil
