#include "util/html.h"

#include <algorithm>
#include <cstdint>
#include <iterator>

#include "util/html_entities.inc"

namespace u1c::html {

using namespace u1c::htmlentities;

namespace {

void append_cp(std::string& out, uint32_t cp) {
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

// UTF-8 lead byte → byte count of this code point (an illegal lead byte
// falls back to 1 byte; the input has gone through utf8_sanitize)
int cp_len(unsigned char b) {
  if (b < 0x80) return 1;
  if ((b >> 5) == 0x6) return 2;
  if ((b >> 4) == 0xE) return 3;
  if ((b >> 3) == 0x1E) return 4;
  return 1;
}

// Named-character class [^\t\n\f <&#;] (judged per character; multi-byte
// characters are not in the exclusion set)
bool name_char_excluded(unsigned char b) {
  return b == '\t' || b == '\n' || b == '\f' || b == ' ' || b == '<' || b == '&'
      || b == '#' || b == ';';
}

using EntPair = std::pair<std::string_view, std::string_view>;

const std::string_view* find_entity(std::string_view key) {
  auto* first = HTML5_ENTITIES;
  auto* last = first + std::size(HTML5_ENTITIES);
  auto it = std::lower_bound(first, last, key,
                             [](const EntPair& p, std::string_view k) {
                               return p.first < k;
                             });
  if (it != last && it->first == key) return &it->second;
  return nullptr;
}

bool invalid_codepoint(uint32_t cp) {
  return std::binary_search(HTML5_INVALID_CODEPOINTS,
                            HTML5_INVALID_CODEPOINTS
                                + std::size(HTML5_INVALID_CODEPOINTS),
                            cp);
}

// HTML5 wide decoding of numeric character references; returns false = no mapping
bool invalid_charref(uint32_t num, std::string_view* out) {
  for (const auto& [k, v] : HTML5_INVALID_CHARREFS)
    if (k == num) {
      *out = v;
      return true;
    }
  return false;
}

bool is_digit(unsigned char b, bool hex) {
  if (b >= '0' && b <= '9') return true;
  return hex && ((b >= 'a' && b <= 'f') || (b >= 'A' && b <= 'F'));
}

// Numeric-reference replacement body (the numeric branch of _replace_charref;
// digits exclude the '#' prefix and the semicolon)
std::string numeric_replacement(std::string_view digits, bool hex) {
  uint64_t num = 0;
  bool overflow = false;
  for (char c : digits) {
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else d = c - 'A' + 10;  // A-F (guaranteed by the regex)
    num = num * (hex ? 16 : 10) + static_cast<uint64_t>(d);
    if (num > 0x10FFFF) {  // saturate: Python's big integer only feeds the range check
      overflow = true;
      break;
    }
  }
  std::string out;
  std::string_view mapped;
  if (!overflow && invalid_charref(static_cast<uint32_t>(num), &mapped)) {
    out.assign(mapped);
  } else if (overflow || num > 0x10FFFF || (num >= 0xD800 && num <= 0xDFFF)) {
    append_cp(out, 0xFFFD);
  } else if (invalid_codepoint(static_cast<uint32_t>(num))) {
    // Deleted (empty string)
  } else {
    append_cp(out, static_cast<uint32_t>(num));
  }
  return out;
}

}  // namespace

std::string unescape(std::string_view s) {
  if (s.find('&') == std::string_view::npos) return std::string(s);
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    if (s[i] != '&') {
      out += s[i++];
      continue;
    }
    const size_t j = i + 1;
    // ── Numeric reference: &#NNN;? / &#xHH;? (semicolon optional; the regex
    // tries decimal before hex) ──
    if (j < s.size() && s[j] == '#') {
      size_t k = j + 1;
      bool hex = false;
      if (k < s.size() && (s[k] == 'x' || s[k] == 'X')) {
        hex = true;
        ++k;
      }
      const size_t digits = k;
      while (k < s.size() && is_digit(static_cast<unsigned char>(s[k]), hex)) ++k;
      if (k > digits) {
        const bool semi = k < s.size() && s[k] == ';';
        const size_t end = semi ? k + 1 : k;
        out += numeric_replacement(s.substr(digits, k - digits), hex);
        i = end;
        continue;
      }
      out += s[i++];  // '#' with no digits: the named class also excludes '#', this '&' has no match
      continue;
    }
    // ── Named reference: [^\t\n\f <&#;]{1,32};? (length in characters;
    // starts[m] = start offset of the m-th character) ──
    size_t starts[34];
    size_t k = j;
    int name_cps = 0;
    while (k < s.size() && name_cps < 32) {
      unsigned char b = static_cast<unsigned char>(s[k]);
      if (b < 0x80 && name_char_excluded(b)) break;
      starts[name_cps] = k;
      k += cp_len(b);
      ++name_cps;
    }
    const size_t name_end = k;  // start of ';' if present
    if (name_cps == 0) {
      out += s[i++];  // '&' immediately followed by an excluded character: no match, passed through as-is
      continue;
    }
    const bool semi = k < s.size() && s[k] == ';';
    if (semi) ++k;
    starts[name_cps] = name_end;  // sentinel: the boundary after name_cps characters
    const std::string_view span = s.substr(j, k - j);  // group(1), including the optional ';'
    if (const std::string_view* hit = find_entity(span)) {
      out += *hit;
      i = k;
      continue;
    }
    // Longest-prefix fallback: x = len(span)-1 … 2 (counted in characters; ';'
    // also counts as 1 character)
    const int total = name_cps + (semi ? 1 : 0);
    bool replaced = false;
    for (int x = total - 1; x >= 2; --x) {
      if (x > name_cps) continue;  // a prefix never crosses past the name part (x ≤ total-1 already guarantees this)
      const size_t pe = starts[x];
      if (pe <= j) continue;
      if (const std::string_view* hit = find_entity(s.substr(j, pe - j))) {
        out += *hit;
        out += s.substr(pe, k - pe);
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      out += '&';
      out += span;
    }
    i = k;
  }
  return out;
}

}  // namespace u1c::html

namespace u1c::text {

}  // namespace u1c::text
