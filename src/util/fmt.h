// Python 格式化语义（internal）—— 字节级稳定是输出契约的一部分。
#pragma once

#include <string>

#include "u1c/json.hpp"

namespace u1c::fmt {

// f"{x:g}" 语义：与 printf %g 同规则，唯指数域前导零被去掉
// （MSVC "1e-005" → "1e-05"）。inf/nan 同 C（"inf"/"nan"）。
std::string g(double v);

// json.dumps(obj, indent=2, ensure_ascii=False) 语义（无尾随换行）
std::string json_dump_py(const u1c::Json& j);

// str(v)（标量）：bool→True/False，float→最短 repr，null→"None"
std::string py_str(const u1c::Json& v);

// repr(v)（f"{x!r}" / note 文案用）：字符串带引号（' 优先），
// 容器内元素同样走 repr。当前数据域（标量 + 浅容器）与 CPython 输出一致。
std::string py_repr(const u1c::Json& v);

// repr(已经 str() 化的字符串)——f"{raw!r}" 中 raw 是 str 变量，
// 无论原值是什么类型 repr 后一律带引号
std::string py_repr_string(const std::string& s);

// dict.get(key) 派生：命中返回值指针，缺失返回 nullptr
const u1c::Json* jget(const u1c::Json& obj, std::string_view key);

// JSON 文本解析（容 utf-8-sig BOM）；坏文本返回 false 不抛
bool parse_json_text(std::string_view text, u1c::Json& out);

// round(x, 3) 语义（FE_TONEAREST ≈ banker's，二进制浮点几乎不落半值）
double round3(double x);

}  // namespace u1c::fmt
