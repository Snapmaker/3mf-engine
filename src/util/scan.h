// 手写扫描器（internal）—— 替代 std::regex（MSVC 不支持负向后顾 (?<!/)，
// 且 ECMAScript 语法有分叉；这些模式足够简单，手写更可控、可语料测试）。
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace u1c::scan {

// (\d+(?:\.\d+)?)\s*<unit> 的首个匹配（IGNORECASE 可选），返回数字原文。
// 覆盖 suggest_for 的 "0.20mm" 与 detect_nozzle 的 "0.4 nozzle"。
std::optional<std::string> number_unit(std::string_view s, std::string_view unit,
                                       bool ignore_case = false);

// ^<family>\s*\((\d+(?:\.\d+)?)\s*nozzle\)$ 全匹配（machine_presets 变体名）
std::optional<std::string> family_nozzle(std::string_view name, std::string_view family);

// \s\d+(?:\.\d+)?\s*nozzle$ 尾部去除（presets.strip_nozzle_suffix）
std::string strip_nozzle_suffix(std::string_view name);

// 含任一子串（Support|Breakaway|Benchy 等专项档案剔除）
bool contains_any(std::string_view s, const std::initializer_list<std::string_view>& subs);

// ^\d（工艺梯队：名称以层高开头）
bool starts_with_digit(std::string_view s);

}  // namespace u1c::scan
