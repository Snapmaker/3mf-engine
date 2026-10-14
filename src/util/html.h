// html.unescape (internal) — used to clean project info fields.
// The algorithm copies CPython Lib/html/__init__.py behavior line by line
// (the named-entity table is the generated snapshot html_entities.inc).
// Python str whitespace semantics (py_strip etc.) have moved to util/text.h.
#pragma once

#include <string>
#include <string_view>

namespace u1c::html {

// Python html.unescape(s): named + numeric character references → Unicode
// (UTF-8 output). Longest-match fallback for named references, the wide
// decode/delete table for numeric references, surrogates and >10FFFF →
// U+FFFD.
std::string unescape(std::string_view s);

}  // namespace u1c::html
