// 3mf 配置修改器实现 —— 函数体自 converters/threemf/pipeline.cpp 逐字迁入
//（remap_model_settings 去 ctx 化仅改参数传递，warnings push 位置逐处对照）。
// 匿名 ns 小助手（jget/py_int/diff 键集/kJsonNull）按「谁用谁带走」随迁，
// 不与 pipeline 侧合并（pipeline 保留自己的 kJsonNull 副本）。
#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/threemf.h"
#include "components/config_modifier/config_modifier.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/presets.h"
#include "components/preset_reader/process_presets.h"
#include "util/et.h"
#include "util/fmt.h"
#include "util/html.h"  // html::unescape（event 摘要清洗）
#include "util/text.h"

namespace u1c::cmod {

namespace {

using fmt::jget;  // 原本地副本收敛至 util

// int(s) 语义（宽松域：两侧空白 + 可选符号 + 数字；数字间允许单下划线；
// 溢出向上饱和——后续只做 min() 钳制与 != 比较，与任意精度结论一致）
std::optional<long long> py_int(std::string_view s) {
  auto isws = [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
  };
  size_t b = 0, e = s.size();
  while (b < e && isws(s[b])) ++b;
  while (e > b && isws(s[e - 1])) --e;
  if (b == e) return std::nullopt;
  bool neg = false;
  if (s[b] == '+' || s[b] == '-') {
    neg = s[b] == '-';
    ++b;
  }
  if (b == e) return std::nullopt;
  unsigned long long v = 0;
  bool saturated = false, last_us = true;  // 首字符前视同「前一是下划线」
  for (size_t i = b; i < e; ++i) {
    char c = s[i];
    if (c == '_') {
      if (last_us) return std::nullopt;  // 开头/连续下划线
      last_us = true;
      continue;
    }
    if (c < '0' || c > '9') return std::nullopt;
    last_us = false;
    if (!saturated) {
      v = v * 10 + static_cast<unsigned long long>(c - '0');
      if (v > static_cast<unsigned long long>(std::numeric_limits<long long>::max() / 2))
        saturated = true;  // 只会更大，停止累积（后续均被 min 钳制）
    }
  }
  if (last_us) return std::nullopt;  // 结尾下划线
  long long out = saturated ? std::numeric_limits<long long>::max() / 2
                            : static_cast<long long>(v);
  return neg ? -out : out;
}

// ── different_settings_to_system 重建 ────────────────────────────────────

const std::set<std::string>& diff_ignore_keys() {
  static const std::set<std::string> s = {
      "inherits", "print_settings_id", "filament_settings_id", "printer_settings_id",
      "from", "name", "setting_id", "instantiation", "renamed_from",
      "compatible_printers", "compatible_prints", "compatible_printers_condition",
      "compatible_prints_condition", "filament_id",
  };
  return s;
}

// 标量比较：字符串不等时再试数值（'0.2'/0.2、'20%'/20 视为相等）
bool values_differ(const Json& a, const Json& b) {
  std::string sa = text::py_strip(fmt::py_str(a));
  std::string sb = text::py_strip(fmt::py_str(b));
  if (sa == sb) return false;
  auto rstrip_percent = [](std::string& s) {
    while (!s.empty() && s.back() == '%') s.pop_back();
  };
  rstrip_percent(sa);
  rstrip_percent(sb);
  auto fa = presets::py_float(sa), fb = presets::py_float(sb);
  if (!fa || !fb) return true;  // ValueError → True
  return *fa != *fb;
}

// 快照参数值（多为单元素数组）取标量；多元素（流变体等）返回 nullopt 不比对
std::optional<std::string> scalarize(const Json& v) {
  if (v.is_array()) {
    if (v.size() == 1) return fmt::py_str(v[0]);
    return std::nullopt;
  }
  return v.is_null() ? std::string("") : fmt::py_str(v);
}

const Json kJsonNull = Json(nullptr);  // dict.get 缺失 → JSON null → 显示为 "None"

std::vector<std::string> process_diff_keys(const Json& out_cfg, const Json& base_cfg,
                                           const std::string& preset_id,
                                           const CraftPlan& plan,
                                           const std::vector<std::string>& user_override_keys) {
  Json resolved = ppres::resolved_config(preset_id);
  std::set<std::string> keys;
  for (auto it = resolved.begin(); it != resolved.end(); ++it) {
    const std::string& key = it.key();
    const Json& val = it.value();
    const Json* out = jget(out_cfg, key);
    if (diff_ignore_keys().count(key) || !out || out->is_array()) continue;
    std::optional<std::string> pv = scalarize(val);
    if (pv && values_differ(*out, *pv)) keys.insert(key);
  }
  // 迁移键集合里改过值、但预设链未定义的键（系统值未知）也列入：宁多列勿丢值
  for (const auto& ck : plan.keys) {
    if (!resolved.contains(ck.target_key)) {
      const Json* out = jget(out_cfg, ck.target_key);
      const Json* base = jget(base_cfg, ck.target_key);
      if (values_differ(out ? *out : kJsonNull, base ? *base : kJsonNull))
        keys.insert(ck.target_key);
    }
  }
  // 用户透传覆盖键：无条件比 out（覆盖后）vs base（覆盖前，调用方快照于直写
  // 前）——不依赖预设链定义（白名单含链外键）也不跳数组形态（向量覆盖键），
  // 真差异才列；与上方循环的键经 set 去重
  for (const std::string& k : user_override_keys) {
    const Json* out = jget(out_cfg, k);
    const Json* base = jget(base_cfg, k);
    if (values_differ(out ? *out : kJsonNull, base ? *base : kJsonNull)) keys.insert(k);
  }
  return std::vector<std::string>(keys.begin(), keys.end());  // sorted
}

std::vector<std::string> filament_diff_keys(const Json& out_cfg, const std::string& preset_id,
                                            int slot) {
  const presets::FilamentPreset* preset = presets::find_fil_preset(preset_id);
  Json cfg = preset ? preset->config : Json::object();
  std::set<std::string> keys;
  for (auto it = cfg.begin(); it != cfg.end(); ++it) {
    const std::string& key = it.key();
    const Json& val = it.value();
    const Json* out = jget(out_cfg, key);
    if (diff_ignore_keys().count(key) || !out) continue;
    std::optional<std::string> pv = scalarize(val);
    if (!pv) continue;
    if (out->is_array()) {
      if (static_cast<size_t>(slot) < out->size() && values_differ((*out)[slot], *pv))
        keys.insert(key);
    } else if (values_differ(*out, *pv)) {
      keys.insert(key);
    }
  }
  return std::vector<std::string>(keys.begin(), keys.end());
}

std::vector<std::string> printer_diff_keys(const Json& out_cfg, const std::string& machine_id) {
  Json resolved = mpres::resolved_config(machine_id);
  std::set<std::string> skip = diff_ignore_keys();
  skip.insert(mpres::MACHINE_OVERLAY_SKIP.begin(), mpres::MACHINE_OVERLAY_SKIP.end());
  std::set<std::string> keys;
  for (auto it = resolved.begin(); it != resolved.end(); ++it) {
    const std::string& key = it.key();
    const Json& val = it.value();
    const Json* out = jget(out_cfg, key);
    if (skip.count(key) || !out) continue;
    if (out->is_array()) {
      // 工具头数组按键逐元素比较（长度一致才比）
      if (val.is_array() && val.size() == out->size()) {
        for (size_t i = 0; i < out->size(); ++i) {
          if (values_differ((*out)[i], val[i])) {
            keys.insert(key);
            break;
          }
        }
      }
      continue;
    }
    std::optional<std::string> pv = scalarize(val);
    if (pv && values_differ(*out, *pv)) keys.insert(key);
  }
  return std::vector<std::string>(keys.begin(), keys.end());
}

}  // namespace

Json write_diff_to_system(Json& out_cfg, const std::string& process_preset_id,
                          const std::string& machine_id,
                          const std::vector<std::string>& eff_preset_ids,
                          const Json& base_cfg, const CraftPlan& plan, Json& events,
                          const std::vector<std::string>& user_override_keys) {
  std::vector<std::string> proc =
      process_diff_keys(out_cfg, base_cfg, process_preset_id, plan, user_override_keys);
  std::vector<std::vector<std::string>> fils;
  for (size_t i = 0; i < eff_preset_ids.size(); ++i)
    fils.push_back(filament_diff_keys(out_cfg, eff_preset_ids[i], static_cast<int>(i)));
  std::vector<std::string> printer = printer_diff_keys(out_cfg, machine_id);

  auto semijoin = [](const std::vector<std::string>& parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
      if (i) out += ';';
      out += parts[i];
    }
    return out;
  };
  Json entries = Json::array();
  entries.push_back(semijoin(proc));
  for (const auto& k : fils) entries.push_back(semijoin(k));
  entries.push_back(semijoin(printer));
  bool any = false;
  for (const auto& e : entries)
    if (!e.get_ref<const std::string&>().empty()) any = true;
  if (any)
    out_cfg["different_settings_to_system"] = entries;  // 全空则省略（对齐 Orca save 侧）
  else
    out_cfg.erase("different_settings_to_system");
  out_cfg.erase("inherits_group");  // 置空=省略，Orca 读侧 resize 默认空串
  Json event = Json::object();
  event["stage"] = "diff_to_system";
  event["key"] = "different_settings_to_system";
  event["process_diffs"] = proc.size();
  Json fd = Json::array();
  for (const auto& k : fils) fd.push_back(k.size());
  event["filament_diffs"] = std::move(fd);
  event["printer_diffs"] = printer.size();
  events.push_back(std::move(event));

  Json jf = Json::array();
  for (const auto& k : fils) {
    Json arr = Json::array();
    for (const auto& x : k) arr.push_back(x);
    jf.push_back(std::move(arr));
  }
  Json out = Json::object();
  Json jp = Json::array();
  for (const auto& x : proc) jp.push_back(x);
  Json jpr = Json::array();
  for (const auto& x : printer) jpr.push_back(x);
  out["process"] = std::move(jp);
  out["filaments"] = std::move(jf);
  out["printer"] = std::move(jpr);
  return out;
}

void remap_model_settings(ThreemfDoc& out_doc, const fil::FilamentPlan& plan,
                          const std::string& machine_id, const Json& template_cfg,
                          std::vector<std::string>& warnings) {
  if (!out_doc.has(MODEL_SETTINGS)) return;
  std::map<int, int> src_to_out;
  for (size_t out_idx = 0; out_idx < plan.groups.size(); ++out_idx)
    for (int src_idx : plan.groups[out_idx]) src_to_out[src_idx] = static_cast<int>(out_idx);
  // 工具头数取所选机型链（与模板一致为 4；取机型而非模板，改机型即随动）
  const mpres::MachinePreset* machine = mpres::lookup(machine_id);
  int toolheads = 4;
  {
    const Json* nd = machine ? jget(machine->config, "nozzle_diameter") : nullptr;
    if (!(nd && nd->is_array() && !nd->empty()))
      nd = jget(template_cfg, "nozzle_diameter");
    if (nd && nd->is_array() && !nd->empty()) toolheads = static_cast<int>(nd->size());
  }

  et::Node root;
  if (!et::parse(*out_doc.get_text(MODEL_SETTINGS), root)) {
    warnings.push_back("model_settings.config 解析失败，对象映射原样保留");
    return;
  }

  int remapped = 0;
  et::iter(root, "object", [&](et::Node& obj) {
    et::iter(obj, "metadata", [&](et::Node& meta) {
      const std::string* key = meta.get("key");
      if (!key || *key != "extruder") return;
      const std::string* val_attr = meta.get("value");
      auto e = py_int(val_attr ? *val_attr : std::string("0"));
      if (!e) return;  // ValueError → continue
      if (*e < 1) return;  // 0/负值 = 默认挤出机（未指定），语义保持不动
      int out0 = [&] {
        auto it = src_to_out.find(static_cast<int>(*e) - 1);
        return it != src_to_out.end()
                   ? it->second
                   : static_cast<int>(std::min<long long>(*e - 1, plan.out_count - 1));
      }();
      int newv = out0 + 1;
      if (newv != *e) ++remapped;
      meta.set("value", std::to_string(newv));
    });
  });

  // 面级喷涂的槽号随色号后缀编码，重映射不做（demo 边界）——超范围则告警
  std::string raw = et::tostring(root);
  {
    size_t pos = 0;
    for (;;) {
      size_t pc = raw.find("paint_color=\"", pos);
      if (pc == std::string::npos) break;
      size_t vs = pc + 13, qe = raw.find('"', vs);
      if (qe == std::string::npos) break;  // tostring 产物必有闭引号
      long long max_id = -1;
      size_t i = vs;
      while (i < qe) {
        if (raw[i] == '#' && i + 1 < qe && raw[i + 1] >= '0' && raw[i + 1] <= '9') {
          // 饱和到 LLONG_MAX：值只用于超界判定，裸乘累加遇超长数字串会回绕
          constexpr long long kMax = std::numeric_limits<long long>::max();
          long long v = 0;
          size_t j = i + 1;
          while (j < qe && raw[j] >= '0' && raw[j] <= '9') {
            int d = raw[j] - '0';
            if (v > (kMax - d) / 10) v = kMax;
            else v = v * 10 + d;
            ++j;
          }
          max_id = std::max(max_id, v);
          i = j;
        } else {
          ++i;
        }
      }
      if (max_id >= plan.out_count) {
        warnings.push_back("检测到面级喷涂引用槽号超界（>" + std::to_string(plan.out_count - 1) +
                           "），喷涂颜色可能错位——demo 边界，见调研文档 14.6 拒绝策略");
        break;
      }
      pos = qe + 1;
    }
  }

  // filament_maps 重建：输出槽 -> 工具头（1 基），轮转分配
  et::iter(root, "plate", [&](et::Node& plate) {
    et::iter(plate, "metadata", [&](et::Node& meta) {
      const std::string* key = meta.get("key");
      if (!key || *key != "filament_maps") return;
      std::string v;
      for (int i = 0; i < plan.out_count; ++i) {
        if (i) v += ' ';
        v += std::to_string((i % toolheads) + 1);
      }
      meta.set("value", std::move(v));
    });
  });

  out_doc.set_text(MODEL_SETTINGS,
                   "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" + et::tostring(root));
  if (remapped)
    warnings.push_back("对象挤出机重映射 " + std::to_string(remapped) +
                       " 处（源槽→合并后输出槽）");
}

}  // namespace u1c::cmod
