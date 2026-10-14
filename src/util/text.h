// Text and Windows path-encoding utilities (internal).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace u1c::text {

// UTF-8 → UTF-16 (for Windows file IO / Win32 APIs; on non-Windows the
// declaration is kept at compile time with an empty stub — narrow bytes are
// the native UTF-8, no callers)
std::wstring utf8_to_wide(std::string_view s);

// UTF-16 → UTF-8
std::string wide_to_utf8(std::wstring_view w);

// Display form of str(Path(p)) on Windows: '/'→'\', empty and '.' segments
// dropped (message formatting only, does not affect actual file access)
std::string py_path_str(std::string_view p);

// bytes.decode("utf-8", errors="replace") semantics: illegal sequences → U+FFFD
std::string utf8_sanitize(std::string_view s);

// Python str.isspace whitespace set (ASCII, locale-independent)
bool is_py_ws(char c);

// Code-point set of Python str.isspace() (moved from util/html; includes
// Unicode whitespace)
bool py_isspace_cp(uint32_t cp);

// str.strip() semantics (code-point level: strips py_isspace_cp at both
// ends, NBSP included)
std::string py_strip(std::string_view s);

// ASCII domain of str.lower() (preset/type names are all ASCII; high bytes
// untouched)
std::string py_lower_ascii(std::string_view s);

// str.split() (no args: split on any whitespace, drop empty segments)
std::vector<std::string> py_split(std::string_view s);

// Directory part of a path: both '/' and '\' recognized; no separator → "."
std::string dirname_of(std::string_view path);

// Join with a separator
std::string join(const char* sep, const std::vector<std::string>& parts);

}  // namespace u1c::text
