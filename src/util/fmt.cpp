#include "util/fmt.h"

#include <cmath>
#include <cstdio>

namespace u1c::fmt {

const Json* jget(const Json& obj, std::string_view key) {
  auto it = obj.find(std::string(key));
  return it == obj.end() ? nullptr : &*it;
}

bool parse_json_text(std::string_view text, Json& out) {
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
    text.remove_prefix(3);  // utf-8-sig
  try {
    out = Json::parse(text);
    return true;
  } catch (const Json::exception&) {
    return false;
  }
}

std::string g(double v) {
  char buf[64];
  int n = std::snprintf(buf, sizeof buf, "%g", v);
  if (n <= 0) return {};
  std::string s(buf, static_cast<size_t>(n));
  // Normalize the exponent field to the f"{x:g}" shape: strip leading zeros
  // completely, then pad back to at least 2 digits (in practice MSVC UCRT
  // outputs "1e-5" while the target is "1e-05"; C99 also mandates >= 2 digits)
  size_t e = s.find_first_of("eE");
  if (e != std::string::npos) {
    size_t p = e + 1;
    bool sign = p < s.size() && (s[p] == '+' || s[p] == '-');
    size_t d = e + 1 + (sign ? 1 : 0);
    size_t end = d;
    while (end < s.size() && s[end] == '0') ++end;  // strip leading zeros
    std::string digits = (end < s.size()) ? s.substr(end) : "0";
    if (digits.size() < 2) digits.insert(0, 2 - digits.size(), '0');
    s.resize(d);
    s += digits;
  }
  return s;
}

std::string json_dump_py(const u1c::Json& j) {
  // The difference surface between nlohmann dump(2) and json.dumps(indent=2)
  // is locked by corpus tests; the current data domain (strings/integers/
  // common decimals/Chinese) matches. The replace error handler: strings can
  // contain non-UTF-8 names from source files (neither cgltf nor pugixml
  // validates), and strict would throw type_error.316 on the success path,
  // swallowing the already-produced result
  return j.dump(2, ' ', false, u1c::Json::error_handler_t::replace);
}

std::string py_repr(const u1c::Json& v);  // mutual recursion for container branches (str(list)==repr(list))

std::string py_str(const u1c::Json& v) {
  switch (v.type()) {
    case u1c::Json::value_t::string:
      return v.get_ref<const std::string&>();
    case u1c::Json::value_t::boolean:
      return v.get<bool>() ? "True" : "False";
    case u1c::Json::value_t::number_integer:
      return std::to_string(v.get<std::int64_t>());
    case u1c::Json::value_t::number_unsigned:
      return std::to_string(v.get<std::uint64_t>());
    case u1c::Json::value_t::number_float:
      return v.dump();  // shortest round-trip repr (str(float) semantics)
    case u1c::Json::value_t::null:
      return "None";
    default:
      return py_repr(v);  // str(list)/str(dict) == repr ("['a', 'b']", not JSON form)
  }
}

double round3(double x) {
  // round(x, 3) correctly rounds based on the double's exact decimal
  // expansion; x*1000 followed by rounding introduces double rounding
  // (0.0005 → lands exactly on 0.5 and banker's pulls it back to 0, while
  // the expected result is 0.001). %.3f is a correctly-rounded conversion;
  // one round trip is equivalent.
  if (!std::isfinite(x)) return x;
  char buf[64];
  int n = std::snprintf(buf, sizeof buf, "%.3f", x);
  if (n <= 0 || n >= static_cast<int>(sizeof buf)) return x;
  return std::strtod(buf, nullptr);
}

namespace {

// repr(str) quoting rules and escaping (ASCII printable characters as-is,
// Chinese as-is)
std::string repr_string_impl(const std::string& s) {
  bool has_sq = s.find('\'') != std::string::npos;
  bool has_dq = s.find('"') != std::string::npos;
  char quote = (!has_sq || has_dq) ? '\'' : '"';
  std::string out(1, quote);
  for (unsigned char c : s) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20 || c == 0x7F) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\x%02x", c);
          out += buf;
        } else if (c == quote) {
          out += '\\';
          out += static_cast<char>(c);
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += quote;
  return out;
}

}  // namespace

std::string py_repr(const u1c::Json& v) {
  switch (v.type()) {
    case u1c::Json::value_t::string:
      return repr_string_impl(v.get_ref<const std::string&>());
    case u1c::Json::value_t::null:
      return "None";
    case u1c::Json::value_t::array: {
      std::string out = "[";
      bool first = true;
      for (const auto& e : v) {
        if (!first) out += ", ";
        out += py_repr(e);
        first = false;
      }
      return out + "]";
    }
    case u1c::Json::value_t::object: {
      std::string out = "{";
      bool first = true;
      for (auto it = v.begin(); it != v.end(); ++it) {
        if (!first) out += ", ";
        out += repr_string_impl(it.key()) + ": " + py_repr(it.value());
        first = false;
      }
      return out + "}";
    }
    default:
      return py_str(v);  // bool/int/float repr is identical to str
  }
}

std::string py_repr_string(const std::string& s) { return repr_string_impl(s); }

}  // namespace u1c::fmt

