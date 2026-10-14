// 预设装载/合成共享机制 + 耗材预设表。
// process/machine 两张表共用 load_raw/resolve_chain/overlay_chain。
// 全部懒装载（std::call_once）。
#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "u1c/json.hpp"

namespace u1c::presets {

// —— 共用机制（filament/process/machine 目录通用）——

// 预设目录 JSON 原文装载：profile 名 -> dict（有序；剔除 " copy"/"_old" 垃圾档案，
// sorted 保证装载顺序确定；坏文件跳过）
Json load_raw(const std::string& preset_dir);

// 沿 inherits 链合成最终配置（父层先铺底、子层覆盖；环/缺名 → 空对象）
Json resolve_chain(const Json& raw, const std::string& name);

// 全链按键覆盖：把 resolved 写入 cfg（只写 cfg 已有的键），返回写入键清单。
// 形状防御：len-1 数组遇 cfg 标量取标量；list/scalar 不一致或长度不一致跳过。
std::vector<std::string> overlay_chain(Json& cfg, const Json& resolved,
                                       const std::set<std::string>& skip);

// 单值参数（["220"] -> "220"；缺失/None → ""；其余 str()）
std::string scalar(const Json& cfg, const std::string& key);

// float(str) 严格语义：全串消费才算数，失败 nullopt
std::optional<double> py_float(std::string_view s);

// float(str(v).strip().rstrip("%"))，失败 nullopt
std::optional<double> py_num_percent(const Json& v);

// 耗材预设回填时保留既有值的字段（颜色来自源 / 类型来自大类映射 / 名字与 id 单独写）
extern const std::set<std::string> PRESET_SKIP_FIELDS;

// —— 耗材预设（<presets_dir>/filament；presets_dir 由 u1c::init 指定）——

struct FilamentPreset {
  std::string id;       // = profile 名，写入输出 filament_settings_id
  std::string label;
  std::string category;  // filament_type（PLA/PETG/…）
  std::string filament_id;
  std::vector<std::string> compatible_printers;  // 机型域过滤依据
  Json config = Json::object();                  // inherits 合成后的完整参数集

  std::string get(const std::string& key) const { return scalar(config, key); }
  std::string summary() const;
};

// PRESETS（装载序 = sorted stem 序）；首次调用时构建（线程安全）
const std::vector<FilamentPreset>& fil_presets();
const FilamentPreset* find_fil_preset(const std::string& id);

// 耗材预设 inherits 链合成
Json resolve_config(const std::string& name);

// 大类下的可选预设：Snapmaker 品牌靠前，两组内各按 id 排序。
// printer 指定时按 compatible_printers 限域、剔除专项耗材（Support/Breakaway/Benchy）
std::vector<const FilamentPreset*> presets_for_category(
    const std::string& category, const std::optional<std::string>& printer = std::nullopt);

// 同系喷嘴变体解析（回退链步骤②，mesh 与 3mf 路径共享）：去喷嘴后缀规范名
// 与 preset_id 相同、或以其规范名 + " @" 开头（基础名 → 机型限定家族，如
// "Generic PLA" → "Generic PLA @U1 0.6 nozzle"）且兼容 printer 的变体
// @return 排序后首个变体 id；无 → nullopt
std::optional<std::string> resolve_compatible(const std::string& preset_id,
                                              const std::string& printer);

}  // namespace u1c::presets
