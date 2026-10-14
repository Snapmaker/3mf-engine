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
  // 规范指数域到 f"{x:g}" 形态：前导零去净后再补足最少 2 位
  // （实测 MSVC UCRT 输出 "1e-5"，目标为 "1e-05"；C99 亦规定 ≥2 位）
  size_t e = s.find_first_of("eE");
  if (e != std::string::npos) {
    size_t p = e + 1;
    bool sign = p < s.size() && (s[p] == '+' || s[p] == '-');
    size_t d = e + 1 + (sign ? 1 : 0);
    size_t end = d;
    while (end < s.size() && s[end] == '0') ++end;  // 去前导零
    std::string digits = (end < s.size()) ? s.substr(end) : "0";
    if (digits.size() < 2) digits.insert(0, 2 - digits.size(), '0');
    s.resize(d);
    s += digits;
  }
  return s;
}

std::string json_dump_py(const u1c::Json& j) {
  // nlohmann dump(2) 与 json.dumps(indent=2) 的差异面由语料测试锁定；
  // 当前数据域（字符串/整数/常见小数/中文）一致。replace 处理器：串可含
  // 源文件的非 UTF-8 名称（cgltf/pugixml 均不校验），strict 会在成功路径
  // 抛 type_error.316 吞掉已产出的结果
  return j.dump(2, ' ', false, u1c::Json::error_handler_t::replace);
}

std::string py_repr(const u1c::Json& v);  // 容器分支互递归（str(list)==repr(list)）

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
      return v.dump();  // 最短往返 repr（str(float) 语义）
    case u1c::Json::value_t::null:
      return "None";
    default:
      return py_repr(v);  // str(list)/str(dict) == repr（"['a', 'b']"，非 JSON 形态）
  }
}

double round3(double x) {
  // round(x, 3) 是按 double 的精确十进制展开做的正确舍入；
  // x*1000 再取整会引入双舍入（0.0005 → 恰落 0.5 被 banker's 拉回 0，
  // 期望 0.001）。%.3f 是正确舍入转换，往返一次即等价。
  if (!std::isfinite(x)) return x;
  char buf[64];
  int n = std::snprintf(buf, sizeof buf, "%.3f", x);
  if (n <= 0 || n >= static_cast<int>(sizeof buf)) return x;
  return std::strtod(buf, nullptr);
}

namespace {

// repr(str) 的引号规则与逃逸（ASCII 打印字符原样，中文原样）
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
      return py_str(v);  // bool/int/float 的 repr 与 str 相同
  }
}

std::string py_repr_string(const std::string& s) { return repr_string_impl(s); }

}  // namespace u1c::fmt

