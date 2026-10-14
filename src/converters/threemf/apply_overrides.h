// 会话/单发共用的 ctx 变异核心（internal）—— 自 engine/api.cpp 四个 setter
// 抽出「校验 + 变异」部分，供单发路径（single_shot.cpp）零复制共用。
// 锁不在此层：engine 公开入口负责加锁后调用（并发语义见 api.cpp）。
#pragma once

#include <string>

#include "converters/threemf/context.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::pipe {

// 四个改选入口：校验通过才变异——失败 → err（InvalidArgument），ctx 保持
// 调用前状态不变。

// 改选机型：校验存在 → machine_id/machine_manual，工艺建议随机型联动，
// 耗材预设改选作废（恢复自动）
Result<void> apply_machine_selection(ConversionContext& ctx, const std::string& machine_id);

// 改选工艺预设：校验该机型可选 → process_preset_id
Result<void> apply_process_selection(ConversionContext& ctx, const std::string& preset_id);

// 耗材大类改选：null = 清除已设覆盖（槽位回滚 + 预设恢复自动）；空对象 =
// 无操作；非对象形状 → InvalidArgument；键经 int() 规范化（非法键 →
// InvalidArgument）；立即就地重算 slots[].category；预设改选作废
Result<void> apply_filament_overrides(ConversionContext& ctx, const Json& type_overrides);

// 耗材预设改选：null = 恢复自动建议；非 null 逐项校验 + 长度须等于输出槽数
Result<void> apply_preset_selection(ConversionContext& ctx, const Json& preset_ids);

}  // namespace u1c::pipe
