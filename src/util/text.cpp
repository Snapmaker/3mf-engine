#include "util/text.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace u1c::text {

// The wide/narrow conversion pair is only needed on Windows (the wide-path
// side of file IO, see fsio); on non-Windows (Emscripten/POSIX) narrow bytes
// are the native UTF-8 encoding and kernel paths never go through wide
// characters — the stubs keep text.h's declarations compilable (no callers
// in wasm builds, trimmed at link time; misuse would surface immediately in
// path parsing, not corrupt silently).
#ifdef _WIN32

std::wstring utf8_to_wide(std::string_view s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::string wide_to_utf8(std::wstring_view w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
  return out;
}

#else

std::wstring utf8_to_wide(std::string_view) { return {}; }
std::string wide_to_utf8(std::wstring_view) { return {}; }

#endif  // _WIN32

std::string py_path_str(std::string_view p) {
  std::string out;
  size_t i = 0;
  while (i < p.size()) {
    size_t j = p.find_first_of("/\\", i);
    std::string_view seg = p.substr(i, (j == std::string_view::npos ? p.size() : j) - i);
    if (!seg.empty() && seg != ".") {
      if (!out.empty()) out += '\\';
      out.append(seg.data(), seg.size());
    }
    if (j == std::string_view::npos) break;
    i = j + 1;
  }
  return out;
}

static void append_utf8(std::string& out, unsigned cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

std::string utf8_sanitize(std::string_view s) {
  // UTF-8 decode(errors="replace"): each maximal illegal/truncated
  // subsequence produces U+FFFD per its "intended length" (overlong
  // encodings, surrogates, >U+10FFFF are all illegal)
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    unsigned char b = s[i];
    if (b < 0x80) { out += static_cast<char>(b); ++i; continue; }
    size_t len = 0; unsigned cp = 0;
    if ((b & 0xE0) == 0xC0) { len = 2; cp = b & 0x1F; }
    else if ((b & 0xF0) == 0xE0) { len = 3; cp = b & 0x0F; }
    else if ((b & 0xF8) == 0xF0) { len = 4; cp = b & 0x07; }
    bool ok = len > 0;
    if (ok && i + len > s.size()) {
      ok = false; len = s.size() - i;  // truncated: each remaining byte counts as one illegal byte
    }
    for (size_t k = 1; ok && k < len; ++k) {
      if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) { ok = false; break; }
      cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    }
    if (ok) {
      if (len == 2 && cp < 0x80) ok = false;                       // overlong
      else if (len == 3 && cp < 0x800) ok = false;
      else if (len == 4 && cp < 0x10000) ok = false;
      else if (cp >= 0xD800 && cp <= 0xDFFF) ok = false;           // surrogate range
      else if (cp > 0x10FFFF) ok = false;
    }
    if (ok) { append_utf8(out, cp); i += len; continue; }
    append_utf8(out, 0xFFFD);
    ++i;  // advance byte-for-byte: a broken sequence emits U+FFFD per byte
  }
  return out;
}

bool is_py_ws(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

bool py_isspace_cp(uint32_t cp) {
  return (cp >= 0x09 && cp <= 0x0D) || (cp >= 0x1C && cp <= 0x1F) || cp == 0x20
      || cp == 0x85 || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A)
      || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F
      || cp == 0x3000;
}

namespace {

// Takes the UTF-8 code point starting at s[i] (moved from util/html; a
// broken sequence falls back to a single byte)
bool next_cp(std::string_view s, size_t& i, uint32_t& cp) {
  if (i >= s.size()) return false;
  unsigned char b = static_cast<unsigned char>(s[i]);
  int n = (b < 0x80) ? 1
          : ((b >> 5) == 0x6 ? 2 : ((b >> 4) == 0xE ? 3
          : ((b >> 3) == 0x1E ? 4 : 1)));
  cp = b & (n == 1 ? 0x7F : (n == 2 ? 0x1F : (n == 3 ? 0x0F : 0x07)));
  for (int k = 1; k < n && i + k < s.size(); ++k) {
    unsigned char c = static_cast<unsigned char>(s[i + k]);
    if ((c & 0xC0) != 0x80) {  // broken chain: fall back to a single byte
      cp = b;
      n = k;
      break;
    }
    cp = (cp << 6) | (c & 0x3F);
  }
  i += n;
  return true;
}

}  // namespace

std::string py_strip(std::string_view utf8) {
  size_t b = 0, e = utf8.size();
  uint32_t cp = 0;
  while (b < e) {
    size_t i = b;
    next_cp(utf8, i, cp);
    if (!py_isspace_cp(cp)) break;
    b = i;
  }
  while (e > b) {
    size_t i = e - 1;  // backtrack from the end to this character's lead byte
    while (i > b && (static_cast<unsigned char>(utf8[i]) & 0xC0) == 0x80) --i;
    size_t p = i;
    next_cp(utf8, p, cp);
    if (!py_isspace_cp(cp)) break;
    e = i;
  }
  return std::string(utf8.substr(b, e - b));
}

std::string py_lower_ascii(std::string_view utf8) {
  std::string out(utf8);
  for (char& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return out;
}

std::vector<std::string> py_split(std::string_view s) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && is_py_ws(s[i])) ++i;
    if (i >= s.size()) break;
    size_t j = i;
    while (j < s.size() && !is_py_ws(s[j])) ++j;
    out.emplace_back(s.substr(i, j - i));
    i = j;
  }
  return out;
}

std::string dirname_of(std::string_view path) {
  size_t slash = path.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string(".") : std::string(path.substr(0, slash));
}

std::string join(const char* sep, const std::vector<std::string>& parts) {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i) out += sep;
    out += parts[i];
  }
  return out;
}

}  // namespace u1c::text
