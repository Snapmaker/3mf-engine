// Orca 参数键 → 显示名（展示性数据，缺失容忍）。
#pragma once

#include <string>

namespace u1c {

// 配置键 → 中文显示名（无中文回退英文，未知键空串）
std::string display_label(const std::string& key);

}  // namespace u1c
