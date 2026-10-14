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

// UTF-8 前导字节 → 本码点字节数（非法前导按 1 字节兜底；入参经 utf8_sanitize）
int cp_len(unsigned char b) {
  if (b < 0x80) return 1;
  if ((b >> 5) == 0x6) return 2;
  if ((b >> 4) == 0xE) return 3;
  if ((b >> 3) == 0x1E) return 4;
  return 1;
}

// 命名字符类 [^\t\n\f <&#;]（按字符判；多字节字符不属排除集）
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

// 数字字符引用的 HTML5 宽译码；返回 false = 无映射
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

// 数字引用替换体（_replace_charref 的数字分支；digits 不含 '#' 前缀与分号）
std::string numeric_replacement(std::string_view digits, bool hex) {
  uint64_t num = 0;
  bool overflow = false;
  for (char c : digits) {
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else d = c - 'A' + 10;  // A-F（正则已保证）
    num = num * (hex ? 16 : 10) + static_cast<uint64_t>(d);
    if (num > 0x10FFFF) {  // 饱和：Python 大整数只参与范围判定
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
    // 删除（空串）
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
    // ── 数字引用：&#NNN;? / &#xHH;?（分号可缺；正则先试十进制再十六进制）──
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
      out += s[i++];  // '#' 打头无数字：命名类也排除 '#'，此 '&' 无匹配
      continue;
    }
    // ── 命名引用：[^\t\n\f <&#;]{1,32};?（字符计长；starts[m] = 第 m 字符起点）──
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
    const size_t name_end = k;  // ';' 起始（若有）
    if (name_cps == 0) {
      out += s[i++];  // '&' 后紧跟排除字符：无匹配，原样放行
      continue;
    }
    const bool semi = k < s.size() && s[k] == ';';
    if (semi) ++k;
    starts[name_cps] = name_end;  // 哨兵：name_cps 个字符后的边界
    const std::string_view span = s.substr(j, k - j);  // group(1)，含可选 ';'
    if (const std::string_view* hit = find_entity(span)) {
      out += *hit;
      i = k;
      continue;
    }
    // 最长前缀回退：x = len(span)-1 … 2（字符计，';' 也计 1 字符）
    const int total = name_cps + (semi ? 1 : 0);
    bool replaced = false;
    for (int x = total - 1; x >= 2; --x) {
      if (x > name_cps) continue;  // 前缀不会越过名字部（x ≤ total-1 已保证）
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
