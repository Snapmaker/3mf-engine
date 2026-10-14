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

// 早期 demo 的内部 id -> 真实预设名（CLI -p / 旧脚本兼容）
std::string legacy_alias(const std::string& pid) {
  const std::string dp = mpres::default_machine();
  if (pid == "sm_0.12_fine") return "0.12mm Standard @" + dp;
  if (pid == "sm_0.16_optimal") return "0.16mm Standard @" + dp;
  if (pid == "sm_0.20_standard") return "0.20mm Standard @" + dp;
  if (pid == "sm_0.28_draft") return "0.24mm Standard @" + dp;
  return pid;
}

std::vector<ProcessPreset> load_presets(const std::string& printer) {
  // 快照装载：该机型（喷嘴变体）实例化的标准层高档案，按层高排序
  Json raw = presets::load_raw(assets::presets_dir() + "/process");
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
        // c.strip() == printer（CRLF 弄脏的快照 JSON 带 \r，全空白集才剥得掉）
        if (text::py_strip(fmt::py_str(c)) == printer) { compat = true; break; }
      }
    if (!compat) continue;
    // 标准层高梯队：名称以层高开头；Support / Benchy 等专项档案不进梯队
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

// 按机型缓存的梯队表 + 全链合成缓存（线程共享只读）
struct Tables {
  std::map<std::string, std::vector<ProcessPreset>> presets_cache;  // printer → 梯队
  std::map<std::string, Json> resolved_cache;                       // preset_id → 合成配置
  std::uint64_t built = UINT64_MAX;  // 建表世代（失效判定；未 init 也强制装载）
  std::mutex mtx;
};

// 世代失效：init 重指 root/presets_dir 后清空两缓存重建（调用方自持 t.mtx）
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

const std::vector<ProcessPreset>& default_table() {
  return presets_for(mpres::default_machine());
}

// 流变体对齐（overlay_chain 后置 pass）：元数权威 = 本工艺链
// process_flow_support 声明（快照内仅 0.20mm Standard 0.4 声明双变体，
// 其余工艺链无声明 = 非变体工艺）。N>0：速度白名单键按位覆盖保 N 元
// 数组——链值标量广播各位、多位数组逐位盖余位保基线、链未定义沿用
// 模板值铺位，声明随链落盘；N=0：白名单键一律压标量（数组取首位），
// 并清掉模板残留的变体声明。实际改动键补记进 written。
void align_flow_variants(Json& cfg, const Json& resolved,
                         std::vector<std::string>& written) {
  const Json* pfs = nullptr;
  auto pit = resolved.find("process_flow_support");
  if (pit != resolved.end() && pit->is_array() && !pit->empty()) pfs = &*pit;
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
    Json before = it.value();
    auto rit = resolved.find(k);
    Json v = rit != resolved.end() ? *rit : before;  // 链未定义：模板值自身铺位
    if (v.is_array() && v.size() == 1) v = v[0];
    if (v.is_array() && v.empty()) continue;  // 空数组：末位兜底会越界，保持模板值
    Json out;
    if (n == 0) {
      out = v.is_array() ? v[0] : v;  // 非变体工艺：标量形态（首位 = standard 位）
    } else {
      out = Json::array();
      for (size_t i = 0; i < n; ++i) {
        if (!v.is_array()) out.push_back(v);                                    // 标量广播
        else if (i < v.size()) out.push_back(v[i]);                             // 逐位盖
        else if (before.is_array() && i < before.size()) out.push_back(before[i]);  // 余位保基线
        else out.push_back(v[v.size() - 1]);                                    // 尾值补
      }
    }
    if (fmt::py_str(out) != fmt::py_str(before)) {
      it.value() = std::move(out);
      push_written(k);
    }
  }
}

}  // namespace

const std::set<std::string> PROCESS_OVERLAY_SKIP = {
    "type",           "instantiation",             "setting_id", "from",
    "name",           "renamed_from",              "compatible_printers",
    "compatible_printers_condition",               "compatible_prints",
    "compatible_prints_condition",                 "print_settings_id",
    "printer_settings_id",                         "default_print_profile",
};

std::string ProcessPreset::summary() const {
  const auto nz = [](const std::string& v) { return v.empty() ? "?" : v; };
  return "层高 " + layer_height + " · 顶 " + nz(presets::scalar(config, "top_shell_layers")) +
         " 层 / 底 " + nz(presets::scalar(config, "bottom_shell_layers")) + " 层";
}

std::string default_printer() { return mpres::default_machine(); }

std::string default_process_preset() { return "0.20mm Standard @" + mpres::default_machine(); }

const std::vector<ProcessPreset>& presets_for(const std::string& printer) {
  Tables& t = tables();
  std::lock_guard<std::mutex> lock(t.mtx);
  invalidate_if_stale(t);
  auto it = t.presets_cache.find(printer);
  if (it == t.presets_cache.end()) {
    auto [ins, _] = t.presets_cache.emplace(printer, load_presets(printer));
    it = ins;
    // 默认梯队的装载即校验
    if (printer == mpres::default_machine()) {
      const std::string def = default_process_preset();
      bool found = false;
      for (const auto& p : it->second)
        if (p.id == def) { found = true; break; }
      if (!found) {
        throw Error(ErrKind::Init, "工艺预设快照缺默认预设: " + def +
                                       "——请检查 " + assets::presets_dir() + " 快照");
      }
    }
  }
  return it->second;
}

const ProcessPreset* lookup(const std::string& preset_id,
                            const std::optional<std::string>& printer) {
  std::string pid = legacy_alias(preset_id);
  const auto find_in = [&](const std::vector<ProcessPreset>& table) -> const ProcessPreset* {
    for (const auto& p : table)
      if (p.id == pid) return &p;
    return nullptr;
  };
  if (printer) {
    const std::vector<ProcessPreset>& table = presets_for(*printer);  // 内部自持锁
    return find_in(table);
  }
  if (const ProcessPreset* p = find_in(default_table())) return p;
  Tables& t = tables();
  std::lock_guard<std::mutex> lock(t.mtx);
  for (const auto& [printer_name, table] : t.presets_cache)
    if (const ProcessPreset* p = find_in(table)) return p;
  return nullptr;
}

Json resolved_config(const std::string& preset_id) {
  std::string pid = legacy_alias(preset_id);
  // lookup/default_table 会经 presets_for 锁 t.mtx —— 必须在自持锁之外先做
  const ProcessPreset* p = lookup(pid);
  Tables& t = tables();
  {
    std::lock_guard<std::mutex> lock(t.mtx);
    invalidate_if_stale(t);
    auto it = t.resolved_cache.find(pid);
    if (it != t.resolved_cache.end()) return it->second;
  }
  Json cfg = p ? p->config
               : presets::resolve_chain(presets::load_raw(assets::presets_dir() + "/process"), pid);
  std::lock_guard<std::mutex> lock(t.mtx);
  return t.resolved_cache.emplace(pid, std::move(cfg)).first->second;
}

const ProcessPreset& suggest_for(const Json& source_cfg, const std::string& printer) {
  const std::vector<ProcessPreset>& table = [&]() -> const std::vector<ProcessPreset>& {
    if (printer.empty()) return default_table();
    const auto& t = presets_for(printer);
    return t.empty() ? default_table() : t;
  }();
  // table 至少含默认工艺（装载期校验），以下分支皆安全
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
    const mpres::MachinePreset* machine = mpres::lookup(printer.empty() ? mpres::default_machine() : printer);
    const std::string& default_id = machine ? machine->default_print_profile : std::string();
    for (const auto& p : table)
      if (p.id == default_id) return p;
    const std::string def = default_process_preset();
    for (const auto& p : table)
      if (p.id == def) return p;
    return table.front();
  }
  // 层高最近者优先；等距取更细的（质量更稳）——首最小胜出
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
  return *best;
}

std::vector<std::string> apply_process_overlay(Json& cfg, const ProcessPreset& preset) {
  std::vector<std::string> written = presets::overlay_chain(cfg, preset.config, PROCESS_OVERLAY_SKIP);
  align_flow_variants(cfg, preset.config, written);  // 流变体元数以本工艺链声明为准
  cfg["print_settings_id"] = preset.print_settings_id;
  return written;
}

}  // namespace u1c::ppres
