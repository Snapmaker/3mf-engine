// html.unescape（internal）—— 项目信息字段清洗用。
// 算法逐行为照抄 CPython Lib/html/__init__.py（命名表为生成快照 html_entities.inc）。
// Python str 空白语义（py_strip 等）已迁 util/text.h。
#pragma once

#include <string>
#include <string_view>

namespace u1c::html {

// Python html.unescape(s)：命名 + 数字字符引用 → Unicode（UTF-8 出）。
// 命名最长回退、数字引用宽译码/删除表、代理区与 >10FFFF → U+FFFD。
std::string unescape(std::string_view s);

}  // namespace u1c::html
