// 耗材迁移（大类映射 + 预设驱动生成 + 数量对齐）。
// 调研文档 14.4/14.5/14.6：耗材参数按大类从 U1 系统预设动态生成，只有
// 颜色从源带；耗材槽按源 N 槽 1:1 输出（超出模板槽数走贪心聚色）。
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "components/preset_reader/presets.h"
#include "components/preset_reader/rules.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::fil {

// ── colour math (CIE76 ΔE) ───────────────────────────────────────────────

// 归一化为 #RRGGBB（接受 8 位 #RRGGBBAA，丢 alpha）；非法格式兜底灰色
std::string normalize_color(const std::string& value);

// CIE76 色差（双精度、固定运算顺序）
double delta_e(const std::string& a, const std::string& b);

// ── source analysis ──────────────────────────────────────────────────────

struct SourceSlot {
  int index = 0;      // 0-based source slot
  std::string type_raw;  // Bambu 细分类型
  std::string subtype;   // 映射后 Snapmaker Orca 细分
  std::string category;  // 细分所属大类
  std::string color;     // normalized #RRGGBB
};

struct FilamentPlan {
  int out_count = 0;
  std::vector<SourceSlot> slots;       // 每个输出槽的代表源槽
  std::vector<std::vector<int>> groups;  // 每个输出槽包含的源槽下标
  Json merges = Json::array();         // 合并明细（报告用）
  bool forced = false;                 // 是否发生阈值外强制合并
  std::string status = "direct";       // direct / trim / cluster / forced_merge
};

std::vector<SourceSlot> analyze_source(const Json& cfg, const Rules& rules);

// 数量对齐：N <= target 直接 1:1；N > target 贪心聚色（ΔE < 阈值并入同槽），
// 仍超则强制合并最近对直到 == target（标记 forced 供 UI 确认）
FilamentPlan align_count(const std::vector<SourceSlot>& slots, int target_m,
                         double max_delta_e);

// ── preset-driven generation (14.5) ──────────────────────────────────────

// 细分精配/大类默认 + 机型 → U1 系统预设（机型感知回退链 ①②③④）。
// subtype 为 analyze_source 的映射结果（含 settings_id 细分提升）。
// 失败 → err（InvalidArgument：快照中无该大类任何预设）
Result<const presets::FilamentPreset*> preset_for(const std::string& category,
                                                  const Rules& rules,
                                                  const std::string& subtype = "",
                                                  const std::string& printer = "",
                                                  std::vector<std::string>* warnings = nullptr);

// 模板 project_settings 某逐耗材字段的默认值（超模板槽数循环取；无可用值
// 返回 nullopt，调用方应省略整个字段）
std::optional<std::string> template_filament_default(const Json& template_cfg,
                                                     const std::string& key, int slot);

// 把耗材段写入输出配置（就地修改 out_cfg，events 收集报告明细）。
// preset_ids 为空指针 → 按大类自动匹配（机型感知回退）。
// 失败 → err（预设缺失；out_cfg 可能已部分写入，与原异常路径一致）
Result<void> apply_filaments(Json& out_cfg, const FilamentPlan& plan,
                             const std::vector<std::string>* preset_ids, const Rules& rules,
                             const Json& template_cfg, const std::string& machine_id,
                             const Json& source_cfg, std::vector<std::string>* warnings,
                             Json& events);

}  // namespace u1c::fil
