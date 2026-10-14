// 3mf 配置修改器（internal）—— 定向修改 3mf 配置中的 key 值。
// 自 pipeline 抽出：write_diff_to_system 本就纯参数；remap_model_settings
// 去 ctx 化（machine_id/template_cfg 显式传、warnings 出参）。与
// migrate（工艺白名单定向写入）、filament（耗材段写入/聚色）同组，
// 同被 STL 与 3mf 迁移两个转换器共用。
#pragma once

#include <string>
#include <vector>

#include "base/threemf.h"
#include "components/config_modifier/filament.h"
#include "components/config_modifier/migrate.h"
#include "u1c/json.hpp"

namespace u1c::cmod {

// 重建 different_settings_to_system（迁移 convert ②½ 与 converters/stl 共用）：
// 「最终配置 vs 所选系统预设」的真实差异写全，否则 Orca 打开时未列出的差异键
// 被系统值静默覆盖。process_preset_id/machine_id 即会话最终选档；
// eff_preset_ids 为逐输出槽耗材预设；base_cfg 为工艺/机型覆盖后的基线
// （CraftPlan 回退分支用）；user_override_keys 为用户透传覆盖键（settings
// 平铺工艺键 / Request 改选）——process_diff_keys 对这些键无条件比 out（覆盖
// 后）vs base（覆盖前，调用方快照于直写前），链外键与数组键同样落 diff；缺省
// 空 = 无覆盖（行为不变）。返回 {process, filaments, printer} 差异键明细，
// events 追加报告事件。
Json write_diff_to_system(Json& out_cfg, const std::string& process_preset_id,
                          const std::string& machine_id,
                          const std::vector<std::string>& eff_preset_ids,
                          const Json& base_cfg, const CraftPlan& plan, Json& events,
                          const std::vector<std::string>& user_override_keys = {});

// 对象挤出机重映射（源槽→合并后输出槽）+ paint_color 越界告警 +
// filament_maps 轮转重建。machine_id/toolhead 数与模板回退显式传入。
void remap_model_settings(ThreemfDoc& out_doc, const fil::FilamentPlan& plan,
                          const std::string& machine_id, const Json& template_cfg,
                          std::vector<std::string>& warnings);

}  // namespace u1c::cmod
