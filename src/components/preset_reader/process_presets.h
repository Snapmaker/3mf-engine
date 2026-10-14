// 工艺预设（打印配置档案）。
// 工艺预设 = 切片的「打印配置」档案（0.20mm Standard…），决定工艺迁移基线；
// 与 presets.h（耗材预设）是两个概念，勿混。
#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "u1c/json.hpp"

namespace u1c::ppres {

// 工艺链覆盖时跳过的键（档案元键 + id 键 + 机型链所有的两键；纯防御）
extern const std::set<std::string> PROCESS_OVERLAY_SKIP;

struct ProcessPreset {
  std::string id;                // = 快照内系统预设名，写入输出 print_settings_id
  std::string label;             // 去机型后缀的显示名（如 0.20mm Standard）
  std::string layer_height;
  std::string print_settings_id;
  Json config = Json::object();  // inherits 链合成后的完整参数集

  std::string summary() const;  // "层高 X · 顶 N 层 / 底 M 层"
};

std::string default_printer();    // "Snapmaker U1 (0.4 nozzle)"
std::string default_process_preset();

// 该机型的工艺预设梯队（按层高/名称排序；装载一次后缓存）。首次装载时校验
// 默认梯队含默认预设，否则抛 Error(Init)
const std::vector<ProcessPreset>& presets_for(const std::string& printer);

// id 查询（兼容旧 sm_* 内部 id）。指定 printer 时严格限定该机型梯队；
// 未指定时查默认梯队，再扫已缓存的其他机型梯队
const ProcessPreset* lookup(const std::string& preset_id,
                            const std::optional<std::string>& printer = std::nullopt);

// 工艺预设 inherits 链合成的完整参数集（含别名兼容；未知预设返回空对象）
Json resolved_config(const std::string& preset_id);

// 源 → 该机型工艺预设建议（print_settings_id 层高 → layer_height 字段 →
// 机型默认档案 → 默认工艺），永不失败
const ProcessPreset& suggest_for(const Json& source_cfg, const std::string& printer = "");

// 工艺链全量按键覆盖到工程配置（模板作用域），返回写入键清单；
// print_settings_id 用预设名显式写。流变体元数随本工艺链 process_flow_support
// 声明对齐（无声明 = 非变体工艺，速度白名单键压标量并清模板残留声明）
std::vector<std::string> apply_process_overlay(Json& cfg, const ProcessPreset& preset);

}  // namespace u1c::ppres
