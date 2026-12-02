#include "util/scan.h"

#include <limits>
#include <locale>
#include <sstream>

namespace u1c::scan {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

bool ieq(char a, char b) { return lower(a) == lower(b); }

// Matches \d+(?:\.\d+)? starting at s[i], returns the length of the number
// substring (0 = no match)
size_t match_number(std::string_view s, size_t i) {
  size_t start = i;
  while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
  if (i == start) return 0;
  if (i + 1 < s.size() && s[i] == '.' && s[i + 1] >= '0' && s[i + 1] <= '9') {
    ++i;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
  }
  return i - start;
}

}  // namespace

std::optional<double> decimal_number(std::string_view s) {
  if (s.empty() || s.front() == '+') {
    return std::nullopt;
  }
  std::string token(s);
  for (char& c : token) {
    c = lower(c);
  }
  if (token == "nan" || token == "-nan") {
    return std::numeric_limits<double>::quiet_NaN();
  }
  if (token == "inf" || token == "infinity") {
    return std::numeric_limits<double>::infinity();
  }
  if (token == "-inf" || token == "-infinity") {
    return -std::numeric_limits<double>::infinity();
  }
  std::istringstream input{std::string(s)};
  input.imbue(std::locale::classic());
  double value = 0;
  if (!(input >> std::noskipws >> value) || !input.eof()) {
    return std::nullopt;
  }
  if (value == 0) {
    const auto significand = s.substr(0, s.find_first_of("eE"));
    if (significand.find_first_of("123456789") != std::string_view::npos) {
      return std::nullopt;
    }
  }
  return value;
}

std::optional<std::string> number_unit(std::string_view s, std::string_view unit,
                                       bool ignore_case) {
  for (size_t i = 0; i < s.size(); ++i) {
    size_t n = match_number(s, i);
    if (n == 0) continue;
    size_t j = i + n;
    while (j < s.size() && (s[j] == ' ' || s[j] == '\t')) ++j;  // \s*
    if (j + unit.size() > s.size()) continue;
    bool ok = true;
    for (size_t k = 0; k < unit.size(); ++k) {
      char a = s[j + k], b = unit[k];
      if (!(ignore_case ? ieq(a, b) : a == b)) { ok = false; break; }
    }
    if (ok) return std::string(s.substr(i, n));
  }
  return std::nullopt;
}

std::optional<std::string> family_nozzle(std::string_view name, std::string_view family) {
  if (name.size() <= family.size() || name.substr(0, family.size()) != family) return std::nullopt;
  size_t i = family.size();
  while (i < name.size() && (name[i] == ' ' || name[i] == '\t')) ++i;  // \s*
  if (i >= name.size() || name[i] != '(') return std::nullopt;
  ++i;
  size_t n = match_number(name, i);
  if (n == 0) return std::nullopt;
  size_t j = i + n;
  while (j < name.size() && (name[j] == ' ' || name[j] == '\t')) ++j;
  static constexpr std::string_view kNozzle = "nozzle)";
  if (name.size() - j != kNozzle.size()) return std::nullopt;
  for (size_t k = 0; k < kNozzle.size(); ++k)
    if (name[j + k] != kNozzle[k]) return std::nullopt;
  return std::string(name.substr(i, n));
}

std::string strip_nozzle_suffix(std::string_view name) {
  // Pattern: \s\d+(\.\d+)?\s*nozzle$ (anchored at the tail, at most one occurrence)
  if (name.size() < 6) return std::string(name);
  static constexpr std::string_view kTail = "nozzle";
  if (name.size() < kTail.size() || name.substr(name.size() - kTail.size()) != kTail)
    return std::string(name);
  size_t end = name.size() - kTail.size();
  size_t j = end;
  while (j > 0 && (name[j - 1] == ' ' || name[j - 1] == '\t')) --j;  // greedy \s*
  if (j == 0) return std::string(name);
  // Consume \d+(\.\d+)? leftward (a backward scan from the trailing digits
  // suffices here: digits, optional '.' digits)
  size_t i = j;
  while (i > 0 && name[i - 1] >= '0' && name[i - 1] <= '9') --i;
  if (i == j) return std::string(name);  // empty digits → no match
  if (i > 0 && name[i - 1] == '.') {
    size_t d = i - 1;
    size_t d2 = d;
    while (d2 > 0 && name[d2 - 1] >= '0' && name[d2 - 1] <= '9') --d2;
    if (d2 < d) i = d2;  // digits precede ".123" → merged in
  }
  if (i == 0) return std::string(name);
  size_t w = i;
  if (name[w - 1] != ' ' && name[w - 1] != '\t') return std::string(name);  // leading \s required
  while (w > 0 && (name[w - 1] == ' ' || name[w - 1] == '\t')) --w;  // \s+ consumed entirely (equivalent to greedy backtracking: eat the longest whitespace run)
  return std::string(name.substr(0, w));
}

bool contains_any(std::string_view s, const std::initializer_list<std::string_view>& subs) {
  for (auto sub : subs)
    if (s.find(sub) != std::string_view::npos) return true;
  return false;
}

bool starts_with_digit(std::string_view s) { return !s.empty() && s[0] >= '0' && s[0] <= '9'; }

}  // namespace u1c::scan
