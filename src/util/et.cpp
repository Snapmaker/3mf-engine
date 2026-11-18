#include "util/et.h"

#include <cstdint>

namespace u1c::et {

const std::string* Node::get(const std::string& name) const {
  for (const auto& [k, v] : attrs)
    if (k == name) return &v;
  return nullptr;
}

void Node::set(const std::string& name, std::string value) {
  for (auto& [k, v] : attrs) {
    if (k == name) {
      v = std::move(value);
      return;
    }
  }
  attrs.emplace_back(name, std::move(value));
}

namespace {

// ── Entity decoding (XML five named + numeric decimal/hex) ────────────────
// Returns false on failure (unknown/illegal entity) — aligned with expat's
// not well-formed.
bool append_entity(std::string_view body, std::string& out) {
  if (body == "amp") {
    out += '&';
    return true;
  }
  if (body == "lt") {
    out += '<';
    return true;
  }
  if (body == "gt") {
    out += '>';
    return true;
  }
  if (body == "quot") {
    out += '"';
    return true;
  }
  if (body == "apos") {
    out += '\'';
    return true;
  }
  if (body.size() >= 2 && body[0] == '#') {
    std::uint64_t cp = 0;
    bool ok = false;
    if (body.size() > 2 && (body[1] == 'x' || body[1] == 'X')) {
      ok = true;
      for (size_t i = 2; i < body.size(); ++i) {
        char c = body[i];
        int d = (c >= '0' && c <= '9') ? c - '0'
                : ((c >= 'a' && c <= 'f') ? c - 'a' + 10
                : ((c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1));
        if (d < 0) {
          ok = false;
          break;
        }
        cp = cp * 16 + static_cast<std::uint64_t>(d);
        if (cp > 0x10FFFF) break;  // only the range is checked later, stop early
      }
    } else if (body.size() > 1) {
      ok = true;
      for (size_t i = 1; i < body.size(); ++i) {
        char c = body[i];
        if (c < '0' || c > '9') {
          ok = false;
          break;
        }
        cp = cp * 10 + static_cast<std::uint64_t>(c - '0');
        if (cp > 0x10FFFF) break;
      }
    }
    if (!ok || cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
      return false;  // expat errors on out-of-range/surrogate character references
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
    return true;
  }
  return false;  // undeclared named entity (no DTD support, aligned with expat default)
}

// A run of character data: literal \r\n|\r → \n normalization (before entity
// decoding; entity-produced \r untouched)
bool decode_chardata(std::string_view raw, std::string& out) {
  size_t i = 0;
  while (i < raw.size()) {
    char c = raw[i];
    if (c == '&') {
      size_t semi = raw.find(';', i + 1);
      if (semi == std::string_view::npos || semi - i > 12) return false;
      if (!append_entity(raw.substr(i + 1, semi - i - 1), out)) return false;
      i = semi + 1;
    } else if (c == '\r') {
      out += '\n';
      i += (i + 1 < raw.size() && raw[i + 1] == '\n') ? 2 : 1;
    } else {
      out += c;
      ++i;
    }
  }
  return true;
}

void decode_newlines_only(std::string_view raw, std::string& out) {
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '\r') {
      out += '\n';
      if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
    } else {
      out += raw[i];
    }
  }
}

bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

struct Parser {
  std::string_view s;
  size_t p = 0;
  bool ok = true;

  bool fail() {
    ok = false;
    return false;
  }

  void skip_ws() {
    while (p < s.size() && is_ws(s[p])) ++p;
  }

  bool starts_with(const char* lit, size_t n) const {
    return p + n <= s.size() && s.compare(p, n, lit) == 0;
  }

  // Character data until '<' (CDATA sections may be interleaved), appended to out
  bool parse_chardata(std::string& out) {
    for (;;) {
      const size_t st = p;
      while (p < s.size() && s[p] != '<') ++p;
      if (p > st && !decode_chardata(s.substr(st, p - st), out)) return false;
      if (starts_with("<![CDATA[", 9)) {
        const size_t e = s.find("]]>", p + 9);
        if (e == std::string_view::npos) return false;
        decode_newlines_only(s.substr(p + 9, e - p - 9), out);  // entities not decoded
        p = e + 3;
        continue;  // more plain character data may follow the CDATA
      }
      return true;
    }
  }

  bool parse_name(std::string& name) {
    const size_t st = p;
    while (p < s.size() && !is_ws(s[p]) && s[p] != '/' && s[p] != '>'
           && s[p] != '=' && s[p] != '<') ++p;
    if (p == st) return fail();
    name.assign(s.substr(st, p - st));
    return true;
  }

  bool parse_attr_value(std::string& value) {
    if (p >= s.size() || (s[p] != '"' && s[p] != '\'')) return fail();
    const char q = s[p++];
    const size_t st = p;
    while (p < s.size() && s[p] != q && s[p] != '<') ++p;
    if (p >= s.size() || s[p] != q) return fail();
    ++p;
    return decode_chardata(s.substr(st, p - 1 - st), value);
  }
};

}  // namespace

bool parse(std::string_view xml, Node& root) {
  Parser ps{xml};
  // Stack-pointer safety: a children vector only grows while its element is
  // not on the stack (the element must have been popped before a new sibling
  // is pushed), and ancestor vectors do not grow while descendants are open —
  // no dangling.
  std::vector<Node*> stack;
  bool root_closed = false;

  while (ps.ok && ps.p < xml.size()) {
    if (xml[ps.p] != '<') {
      // Character data outside the root element (prolog/epilog): ET only
      // allows whitespace, anything else is junk → failure
      const size_t st = ps.p;
      while (ps.p < xml.size() && xml[ps.p] != '<') ++ps.p;
      for (size_t i = st; i < ps.p; ++i)
        if (!is_ws(xml[i])) return false;
      continue;
    }
    if (ps.starts_with("<!--", 4)) {  // comment: dropped
      const size_t e = xml.find("-->", ps.p + 4);
      if (e == std::string_view::npos) return false;
      ps.p = e + 3;
      continue;
    }
    if (ps.starts_with("<?", 2)) {  // declaration / PI: dropped
      const size_t e = xml.find("?>", ps.p + 2);
      if (e == std::string_view::npos) return false;
      ps.p = e + 2;
      continue;
    }
    if (ps.starts_with("<!DOCTYPE", 9) || ps.starts_with("<!doctype", 9)) {
      int depth = 0;
      size_t q = ps.p + 9;
      while (q < xml.size()) {
        const char c = xml[q];
        if (c == '[') ++depth;
        else if (c == ']') --depth;
        else if (c == '>' && depth <= 0) {
          ps.p = q + 1;
          break;
        }
        ++q;
      }
      if (q >= xml.size()) return false;
      continue;
    }
    if (ps.starts_with("</", 2)) {  // end tag
      ps.p += 2;
      std::string name;
      if (!ps.parse_name(name)) break;
      ps.skip_ws();
      if (ps.p >= xml.size() || xml[ps.p] != '>') {
        ps.fail();
        break;
      }
      ++ps.p;
      if (stack.empty() || stack.back()->tag != name) return false;  // mismatch
      Node* closed = stack.back();
      stack.pop_back();
      if (stack.empty()) root_closed = true;
      if (!ps.parse_chardata(closed->tail)) {
        ps.fail();
        break;
      }
      continue;
    }
    if (ps.starts_with("<![CDATA[", 9)) return false;  // CDATA allowed only inside elements
    if (xml[ps.p + 1] == '!') return false;            // other <! forms unsupported

    // Start tag / self-closing
    ++ps.p;
    std::string name;
    if (!ps.parse_name(name)) break;
    Node n;
    n.tag = name;
    bool self_closed = false;
    for (;;) {
      ps.skip_ws();
      if (ps.p >= xml.size()) {
        ps.fail();
        break;
      }
      if (xml[ps.p] == '>') {
        ++ps.p;
        break;
      }
      if (xml[ps.p] == '/') {
        if (ps.p + 1 >= xml.size() || xml[ps.p + 1] != '>') {
          ps.fail();
          break;
        }
        ps.p += 2;
        self_closed = true;
        break;
      }
      std::string aname;
      if (!ps.parse_name(aname)) break;
      ps.skip_ws();
      if (ps.p < xml.size() && xml[ps.p] == '=') {
        ++ps.p;
        ps.skip_ws();
      } else {
        ps.fail();
        break;
      }
      std::string aval;
      if (!ps.parse_attr_value(aval)) break;
      for (const auto& [k, v] : n.attrs) {
        (void)v;
        if (k == aname) return false;  // duplicate attribute
      }
      n.attrs.emplace_back(std::move(aname), std::move(aval));
    }
    if (!ps.ok) break;

    Node* np = nullptr;
    if (stack.empty()) {
      if (root_closed) return false;  // second root element
      root = std::move(n);
      np = &root;
    } else {
      stack.back()->children.push_back(std::move(n));
      np = &stack.back()->children.back();
    }
    if (self_closed) {
      if (!ps.parse_chardata(np->tail)) {
        ps.fail();
        break;
      }
      if (stack.empty()) root_closed = true;
    } else {
      stack.push_back(np);
      if (!ps.parse_chardata(np->text)) {
        ps.fail();
        break;
      }
    }
  }
  return ps.ok && root_closed && stack.empty();
}

void iter(Node& node, const std::string& tag,
          const std::function<void(Node&)>& fn) {
  if (node.tag == tag) fn(node);
  for (Node& c : node.children) iter(c, tag, fn);
}

namespace {

std::string esc_attr(const std::string& v) {
  std::string out;
  out.reserve(v.size());
  for (char c : v) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\r': out += "&#13;"; break;
      case '\n': out += "&#10;"; break;
      case '\t': out += "&#09;"; break;
      default: out += c;
    }
  }
  return out;
}

std::string esc_cdata(const std::string& v) {
  std::string out;
  out.reserve(v.size());
  for (char c : v) {
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else out += c;
  }
  return out;
}

void serialize(const Node& n, std::string& out) {
  out += '<';
  out += n.tag;
  for (const auto& [k, v] : n.attrs) {
    out += ' ';
    out += k;
    out += "=\"";
    out += esc_attr(v);
    out += '"';
  }
  if (!n.text.empty() || !n.children.empty()) {
    out += '>';
    out += esc_cdata(n.text);
    for (const Node& c : n.children) {
      serialize(c, out);
      out += esc_cdata(c.tail);  // empty tail (None/"") not written
    }
    out += "</";
    out += n.tag;
    out += '>';
  } else {
    out += " />";
  }
}

}  // namespace

std::string tostring(const Node& root) {
  std::string out;
  serialize(root, out);  // root.tail not emitted (aligned with tostring)
  return out;
}

}  // namespace u1c::et
