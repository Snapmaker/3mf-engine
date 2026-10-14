// 工艺键白名单表装载（rules/orca_override_fields.json，生成器
// tools/gen_orca_override_fields.py 产出——升级 Orca 后重跑再生）。
// 键域/类型口径 = Snapmaker Orca s_Preset_print_options @ PrintConfig.cpp
// + 内核槽位键（nozzle/filament_preset/process_preset，role 标去向）——
// 「所有键都由表控制」：内核代码零键名硬编码，改表即改面。
// 装载语义（与 labels.cpp 吞错展示表不同——这是用户输入校验面）：缺失/坏
// JSON/键数不符 → Io（先例 load_rules，文案含路径）；失败缓存为 fail 不重
// 读盘。settings/options 任意键即触表（键域全在表，空对象不装表）。
// 懒装载静态局部（C++11 线程安全，一次构建，同 presets.cpp 风格）。
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "u1c/result.hpp"

namespace u1c {

// 表内单键条目（PrintConfig 定义块的归类面 + 内核槽位标记）
struct OverrideField {
  std::string type;  // coFloat / coBool / coEnum / coFloats / coString / ...
  std::string unit;  // sidetext 展示单位（可空）
  std::vector<std::string> enum_values;  // 合法值（coEnum 必有；gui 下拉键可带）
  std::string role;  // 槽位名（nozzle/filament_preset/process_preset——内核
                     // 槽位键）；空 = 直写工艺键（layer_height 亦然）
  std::string flow_variant;  // 流量变体域（process/filament/machine——Orca
                             // *_flow_variant_options 白名单键）；空 = 非变体键
};

// 键存在 → 条目；不在表 → nullopt（InvalidArgument 由调用方判）；表未装载
// 或损坏 → err（Io）。线程安全（init 完成后可并发）。
Result<std::optional<OverrideField>> override_field(const std::string& key);

// 是否 process 域流量变体白名单键（速度/加速度族向量键，元数随
// process_flow_support 声明）；表未装载或损坏 → false（调用方退通用规则）。
bool is_process_flow_variant(const std::string& key);

}  // namespace u1c
