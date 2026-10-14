// 机型预设（打印机档案）。
// 源 nozzle_diameter / printer_settings_id → detect_nozzle → variant_for_nozzle →
// apply_machine_overlay 全量覆盖模板工程配置。
#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "u1c/json.hpp"

namespace u1c::mpres {

// 机型链覆盖时跳过的键（元键 + printer_settings_id 脏数据 + version/gcode 漂移键）
extern const std::set<std::string> MACHINE_OVERLAY_SKIP;

inline constexpr const char* FAMILY = "Snapmaker U1";
inline constexpr const char* DEFAULT_NOZZLE = "0.4";

std::string default_machine();  // "Snapmaker U1 (0.4 nozzle)"

struct MachinePreset {
  std::string id;      // = 快照内系统预设名（含家族），写入输出 printer_settings_id
  std::string nozzle;  // 规范化喷嘴直径（"0.4"）
  std::string label;   // 去家族的显示名（如 "0.4 nozzle"）
  std::string default_print_profile;
  Json config = Json::object();  // inherits 链合成后的完整参数集
};

// 喷嘴直径规范化：'0.40'/' 0.4 ' -> '0.4'；不可解析返回 ''
std::string norm_nozzle(std::string_view s);

// 家族喷嘴变体表（快照序 = sorted 名序）；首次调用时构建并校验
// （缺家族变体 / 缺默认变体 → Error(Init)）
const std::vector<MachinePreset>& variants();

const MachinePreset* lookup(const std::string& machine_id);

// 可用喷嘴直径（数值升序）
std::vector<std::string> variant_nozzles();

// 机型预设 inherits 链合成的完整参数集（未知机型返回空对象）
Json resolved_config(const std::string& machine_id);

// 喷嘴直径 → 机型变体：精确匹配；未知直径取最近变体（等距取更小）；
// 空/不可解析回默认 0.4（带告警）
MachinePreset variant_for_nozzle(const std::string& nozzle,
                                 std::vector<std::string>* warnings = nullptr);

// 源工程配置 → 喷嘴直径（规范化，识别失败返回 ''）
std::string detect_nozzle(const Json& source_cfg, std::vector<std::string>* warnings = nullptr);

// 机型链全量按键覆盖到工程配置（模板作用域），返回写入键清单；
// printer_settings_id / print_compatible_printers 显式写
std::vector<std::string> apply_machine_overlay(Json& cfg, const MachinePreset& machine);

}  // namespace u1c::mpres
