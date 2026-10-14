#include "components/config_modifier/filament.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

#include "base/assets.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/scan.h"
#include "util/text.h"

namespace u1c::fil {

namespace {

constexpr const char* kDefaultColor = "#999999";
constexpr const char* kBrand = "Snapmaker";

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

// dict 风格取字符串值（None / 缺失 / 空串 → ""）
std::string map_get_str(const Json& m, const std::string& key) {
  auto it = m.find(key);
  if (it == m.end() || it->is_null() || !it->is_string()) return "";
  return it->get_ref<const std::string&>();
}

}  // namespace

std::string normalize_color(const std::string& value) {
  std::string v = text::py_strip(value);
  if (is_hex_color(v)) {
    std::string out = "#" + v.substr(1, 6);
    for (char& c : out)
      if (c >= 'a' && c <= 'f') c = c - 'a' + 'A';
    return out;
  }
  return kDefaultColor;  // 常见变体：不带 # 或命名色——demo 兜底
}

double delta_e(const std::string& a, const std::string& b) {
  Lab la = rgb_to_lab(normalize_color(a));
  Lab lb = rgb_to_lab(normalize_color(b));
  double dx = la.l - lb.l, dy = la.a - lb.a, dz = la.b - lb.b;
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

std::vector<SourceSlot> analyze_source(const Json& cfg, const Rules& rules) {
  auto types_it = cfg.find("filament_type");
  auto colors_it = cfg.find("filament_colour");
  auto names_it = cfg.find("filament_settings_id");
  const Json* types = types_it != cfg.end() ? &*types_it : nullptr;
  const Json* colors = colors_it != cfg.end() ? &*colors_it : nullptr;
  const Json* names = names_it != cfg.end() ? &*names_it : nullptr;
  // 标量（单喷头非数组写法）按单元素数组处理——否则静默退化为默认 PLA/灰色
  Json types1, colors1, names1;
  auto scalar_as1 = [](const Json* j, Json& one) -> const Json* {
    if (!j || j->is_array() || j->is_null()) return j;
    one = Json::array({*j});
    return &one;
  };
  types = scalar_as1(types, types1);
  colors = scalar_as1(colors, colors1);
  names = scalar_as1(names, names1);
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
    // 真实 Bambu 3MF 的 filament_type 常只写大类，细分在 filament_settings_id
    s.subtype = rules.refine_type(rules.map_type(s.type_raw),
                                  i < nn ? fmt::py_str((*names)[i]) : "");
    s.category = rules.category_of(s.subtype);
    s.color = normalize_color(i < nc ? fmt::py_str((*colors)[i]) : "");
    slots.push_back(std::move(s));
  }
  return slots;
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

  // 贪心聚色：按源顺序建簇，ΔE 小于阈值并入（代表色取组内首个）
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
  // target_m<=0（模板无耗材槽）：不强制合并保留原簇——单簇自合并会产出
  // 0 输出槽的空耗材方案
  if (target_m > 0)
  while (static_cast<int>(clusters.size()) > target_m) {
    // 找最近的两簇强制合并（代表色取大簇的）；严格小于保首个最小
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
    if (big.size() < small.size()) std::swap(big, small);
    // clusters[i] = big + small（连接后放回 i，弹出 j）
    std::vector<SourceSlot> merged = std::move(big);
    merged.insert(merged.end(), small.begin(), small.end());
    clusters[best_i] = std::move(merged);
    clusters.erase(clusters.begin() + static_cast<long>(best_j));
    forced = true;
  }

  for (const auto& cl : clusters) {
    plan.slots.push_back(cl[0]);
    std::vector<int> idx;
    for (const auto& s : cl) idx.push_back(s.index);
    plan.groups.push_back(std::move(idx));
  }
  // 聚色可能把簇数合到少于目标槽数（近色多时）——输出槽数以实际簇数为准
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

Result<const presets::FilamentPreset*> preset_for(const std::string& category,
                                                  const Rules& rules,
                                                  const std::string& subtype,
                                                  const std::string& printer,
                                                  std::vector<std::string>* warnings) {
  auto warn = [&](const std::string& msg) {
    if (warnings) warnings->push_back(msg);
  };
  auto compat = [&](const presets::FilamentPreset& p) {
    return std::find(p.compatible_printers.begin(), p.compatible_printers.end(), printer) !=
           p.compatible_printers.end();
  };

  std::string pid;
  // 细分精配：仅当大类仍是规则映射结果时生效（用户改选大类后按大类默认走）
  if (!subtype.empty() && rules.category_of(subtype) == category)
    pid = map_get_str(rules.subtype_presets, subtype);
  if (pid.empty()) pid = map_get_str(rules.category_presets, category);
  // 大类映射仅出自 Rules（YAML 单源）；未映射大类由下方 ③ 同类兼容档兜底
  const presets::FilamentPreset* target =
      pid.empty() ? nullptr : presets::find_fil_preset(pid);

  if (target && compat(*target)) return target;

  if (!pid.empty()) {
    // ② 同系喷嘴版（与 mesh 路径共享解析，家族语义见 resolve_compatible）
    if (std::optional<std::string> sib = presets::resolve_compatible(pid, printer)) {
      warn("规则预设 " + pid + " 不兼容 " + printer + "，改选同系喷嘴版 " + *sib);
      return presets::find_fil_preset(*sib);
    }
  }

  // ③ 同大类兼容预设（剔 Support/Breakaway/Benchy 专项，Snapmaker 品牌优先）
  std::vector<std::string> cands;
  for (const auto& p : presets::fil_presets())
    if (p.category == category && compat(p) &&
        !scan::contains_any(p.id, {"Support", "Breakaway", "Benchy"}))
      cands.push_back(p.id);
  std::sort(cands.begin(), cands.end());
  if (!cands.empty()) {
    std::vector<std::string> branded;
    for (const auto& c : cands)
      if (c.rfind(kBrand, 0) == 0) branded.push_back(c);
    const std::string& chosen = branded.empty() ? cands[0] : branded[0];
    warn("预设 " + (pid.empty() ? "(大类 " + category + ")" : pid) + " 不兼容 " + printer +
         "，改选同类兼容预设 " + chosen);
    return presets::find_fil_preset(chosen);
  }

  if (target) {
    // ④ 该大类在机型无任何兼容预设 → 沿用规则目标（0.4 档案）参数
    warn(category + " 在 " + printer + " 无兼容预设，沿用 " + target->id + "（0.4 档案）参数");
    return target;
  }

  // 规则表指向的预设不在快照（版本漂移）→ 按大类兜底第一个同 filament_type 预设
  for (const auto& p : presets::fil_presets())
    if (p.category == category) return &p;
  return fail(ErrKind::InvalidArgument,
              "预设快照中没有 " + category + " 类耗材预设——请检查 " + assets::presets_dir() + " 快照");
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
      Result<const presets::FilamentPreset*> p =
          preset_for(s.category, rules, s.subtype, machine_id, warnings);
      if (!p) return fail(p.error());
      ids.push_back(p.value()->id);
    }
  }

  Json filament_type = Json::array(), filament_colour = Json::array();
  for (const auto& s : plan.slots) {
    filament_type.push_back(s.category);
    filament_colour.push_back(s.color);
  }
  out_cfg["filament_type"] = filament_type;
  out_cfg["filament_colour"] = filament_colour;
  // 不能保留模板的默认颜色数组（长度可能是模板 M）；项目颜色以源色为准
  out_cfg.erase("default_filament_colour");
  Json settings_id = Json::array(), filament_ids = Json::array();
  for (const auto& pid : ids) {
    const presets::FilamentPreset* p = presets::find_fil_preset(pid);
    // 版本漂移防御：改选 id 不在快照（原为裸解引用崩溃；文案复用
    // apply_overrides 的「未知耗材预设: 」前缀）
    if (!p) return fail(ErrKind::InvalidArgument, "未知耗材预设: " + pid);
    settings_id.push_back(p->label);
    filament_ids.push_back(p->filament_id);
  }
  out_cfg["filament_settings_id"] = settings_id;
  out_cfg["filament_ids"] = filament_ids;
  events.push_back(Json{{"stage", "filament"}, {"key", "filament_type"}, {"to", filament_type}});
  events.push_back(Json{{"stage", "filament"}, {"key", "filament_colour"}, {"to", filament_colour}});
  events.push_back(
      Json{{"stage", "preset"}, {"key", "filament_settings_id"}, {"to", settings_id}});

  // 先清掉模板携带的耗材预设数组，避免某键不在本次所选预设中却残留模板值
  std::set<std::string> known_filament_keys;
  for (const auto& preset : presets::fil_presets())
    for (auto it = preset.config.begin(); it != preset.config.end(); ++it)
      if (it.value().is_array() && !presets::PRESET_SKIP_FIELDS.count(it.key()))
        known_filament_keys.insert(it.key());
  for (const auto& key : known_filament_keys) out_cfg.erase(key);

  std::set<std::string> selected_keys;
  for (const auto& pid : ids) {
    const presets::FilamentPreset* p = presets::find_fil_preset(pid);
    for (auto it = p->config.begin(); it != p->config.end(); ++it)
      if (it.value().is_array() && !presets::PRESET_SKIP_FIELDS.count(it.key()))
        selected_keys.insert(it.key());
  }
  std::vector<std::string> omitted;
  for (const auto& key : selected_keys) {  // std::set 迭代 = sorted
    Json values = Json::array();
    std::vector<int> fallback_slots;
    bool broke = false;
    for (size_t i = 0; i < ids.size(); ++i) {  // 遍历全部所选预设
      const presets::FilamentPreset* preset = presets::find_fil_preset(ids[i]);
      auto in_cfg = preset->config.find(key);
      if (in_cfg != preset->config.end()) {
        values.push_back(preset->get(key));
        continue;
      }
      auto fallback = template_filament_default(template_cfg, key, static_cast<int>(i));
      if (!fallback) {
        omitted.push_back(key);
        broke = true;
        break;
      }
      values.push_back(*fallback);
      fallback_slots.push_back(static_cast<int>(i));
    }
    if (broke || static_cast<int>(values.size()) != k) continue;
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

  // flush_volumes 从源迁移（预设写入之后，源值优先）。
  // Bambu 3mf 多头情况下索引数量超出，取前 K 槽；源没有则清掉模板残留
  for (const char* key : {"flush_volumes_matrix", "flush_volumes_vector"}) {
    auto it = source_cfg.find(key);
    if (it != source_cfg.end()) {
      const Json& value = *it;
      if (std::string(key) == "flush_volumes_matrix" && value.is_array()) {
        Json sliced = Json::array();
        size_t take = static_cast<size_t>(k) * static_cast<size_t>(k);
        for (size_t i = 0; i < value.size() && i < take; ++i) sliced.push_back(value[i]);
        out_cfg[key] = sliced;
      } else if (value.is_array()) {
        out_cfg[key] = value;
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
