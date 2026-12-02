// Geometry relocation implementation. Fidelity essentials:
//  - Matrix composition/vertex transforms accumulate term by term (starting
//    from 0.0, fixed summation order); bbox extrema are bit-level deterministic
//  - Clustering/centering/off-plate relayout use a fixed statement order
//    (incl. the order stable sort, first-seen order)
//  - Transform surgery follows the semantics of the 4 regexes (<item\b scan,
//    [^>]*>? boundary, first transform="..." match, replace first occurrence
//    of the value string); numbers go through fmt::g
//  - round semantics (round3 / nearest integer, ties to even), locked by the
//    corpus
#include "converters/threemf/geometry.h"

#include <algorithm>
#include <cctype>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <sstream>

#include "pugixml.hpp"
#include "components/preset_reader/presets.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/text.h"

namespace u1c::geo {

namespace {

using ModelReader = std::function<Result<std::string_view>(std::string_view)>;

constexpr double kPlateGapRatio = 0.2;  // Bambu/Orca virtual plate gap ratio (1/5)
constexpr double kOutsideTol = 10.0;    // Placement gap for off-plate objects (mm)

const double kInf = std::numeric_limits<double>::infinity();

using text::is_py_ws;  // Former local copy, converged into util (unified with the generic side, locale-free)

bool is_word_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

std::string lstrip_slash(const std::string& s) {
  size_t i = 0;
  while (i < s.size() && s[i] == '/') ++i;
  return s.substr(i);
}

std::string rstrip_ws(const std::string& s) {
  size_t e = s.size();
  while (e > 0 && is_py_ws(s[e - 1])) --e;
  return s.substr(0, e);
}

std::vector<std::string> ws_split(const std::string& s) { return text::py_split(s); }

// len(str) counted in code points (sort key for plate_ids; the strings themselves are ASCII plate ids)
size_t cp_len(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s)
    if ((c & 0xC0) != 0x80) ++n;
  return n;
}

bool all_ascii_digits(const std::string& s) {
  if (s.empty()) return false;
  for (char c : s)
    if (c < '0' || c > '9') return false;
  return true;
}

// round(x) (no ndigits): nearest integer, ties to even -> nearbyint under FE_TONEAREST
long long py_round_int(double x) {
  return static_cast<long long>(std::nearbyint(x));
}

// Digits-only string -> int (plate ids are for comparison/display only;
// values above LLONG_MAX clamp to LLONG_MAX — replaces std::stoll,
// eliminating out_of_range escapes on oversized digit strings)
long long digits_to_ll(const std::string& s) {
  constexpr long long kMax = std::numeric_limits<long long>::max();
  long long v = 0;
  for (char c : s) {
    int d = c - '0';
    if (v > (kMax - d) / 10) return kMax;
    v = v * 10 + d;
  }
  return v;
}

// ── 3mf transform: 12 floats, row-major 4x3, p' = p·R + t (3MF core spec row-vector convention) ──

struct Xform {
  double r[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  double t[3] = {0, 0, 0};
};

// Composition of p·a·b (row vector); fixed summation order (starting from 0, fixed iteration order)
Xform xform_mul(const Xform& a, const Xform& b) {
  Xform out;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      double s = 0.0;
      for (int k = 0; k < 3; ++k) s += a.r[i][k] * b.r[k][j];
      out.r[i][j] = s;
    }
  for (int j = 0; j < 3; ++j) {
    double s = 0.0;
    for (int i = 0; i < 3; ++i) s += a.t[i] * b.r[i][j];
    out.t[j] = s + b.t[j];
  }
  return out;
}

std::array<double, 3> xform_apply(const Xform& xf, const std::array<double, 3>& p) {
  // sum(p[i]*R[i][j] for i) + t[j]: products accumulate from 0, t added last (consistent association order)
  std::array<double, 3> out;
  for (int j = 0; j < 3; ++j) {
    double s = 0.0;
    for (int i = 0; i < 3; ++i) s += p[i] * xf.r[i][j];
    out[j] = s + xf.t[j];
  }
  return out;
}

std::optional<Xform> parse_xform(const std::optional<std::string>& attr) {
  if (!attr) return std::nullopt;
  auto f = ws_split(*attr);
  if (f.size() != 12) return std::nullopt;
  double v[12];
  for (size_t i = 0; i < 12; ++i) {
    auto x = presets::py_float(f[i]);
    if (!x) return std::nullopt;
    v[i] = *x;
  }
  Xform out;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) out.r[i][j] = v[i * 3 + j];
  out.t[0] = v[9];
  out.t[1] = v[10];
  out.t[2] = v[11];
  return out;
}

// ── pugixml traversal (aligned with ElementTree semantics) ────────────────────────────────────

// Pre-order (incl. self); local-name matching — ET uses "{uri}tag", pugixml uses "p:tag"/"tag"
void iter_local(const pugi::xml_node& node, const char* name,
                const std::function<void(const pugi::xml_node&)>& fn) {
  if (node.type() == pugi::node_element) {
    const char* n = node.name();
    const char* colon = n ? std::strrchr(n, ':') : nullptr;
    const char* local = colon ? colon + 1 : n;
    if (local && std::strcmp(local, name) == 0) fn(node);
  }
  for (pugi::xml_node c = node.first_child(); c; c = c.next_sibling()) iter_local(c, name, fn);
}

// Pre-order (incl. self); exact full-name matching — ET root.iter("plate") does no namespace stripping
void iter_exact(const pugi::xml_node& node, const char* name,
                const std::function<void(const pugi::xml_node&)>& fn) {
  if (node.type() == pugi::node_element) {
    const char* n = node.name();
    if (n && std::strcmp(n, name) == 0) fn(node);
  }
  for (pugi::xml_node c = node.first_child(); c; c = c.next_sibling()) iter_exact(c, name, fn);
}

std::optional<std::string> attr_str(const pugi::xml_node& n, const char* name) {
  pugi::xml_attribute a = n.attribute(name);
  if (a.empty()) return std::nullopt;
  return std::string(a.value());
}

// component's p:path cross-file reference (Bambu splits geometry into 3D/Objects/*.model)
std::optional<std::string> path_attr(const pugi::xml_node& el) {
  for (pugi::xml_attribute a : el.attributes()) {
    std::string k = a.name();
    if (k == "path" || (k.size() > 5 && (k.compare(k.size() - 5, 5, ":path") == 0 ||
                                         k.compare(k.size() - 5, 5, "}path") == 0)))
      return std::string(a.value());
  }
  return std::nullopt;
}

// ── Object table and build item bounding boxes ──────────────────────────────────────────────

struct ObjDef {
  std::vector<std::array<double, 3>> verts;
  struct Comp {
    std::string objectid;
    Xform xform;
    std::optional<std::string> path;
  };
  std::vector<Comp> comps;
};
using ObjMap = std::map<std::string, ObjDef>;

// vertex coordinate: missing attribute -> 0; illegal value -> nullopt (this
// parsing primitive only gives a coarse signal; the bad-value detail of
// "invalid vertex coordinate: <value>" is filled in at parse_objects)
std::optional<double> vert_coord(const pugi::xml_node& v, const char* name) {
  pugi::xml_attribute a = v.attribute(name);
  if (a.empty()) return 0.0;
  return presets::py_float(a.value());
}

Result<ObjMap> parse_objects(const pugi::xml_node& root) {
  ObjMap objs;
  std::optional<Fail> err;  // Pre-order traversal without short-circuit: record the first error (first bad axis of the first bad vertex), fail once at the end
  static const char* const kCoord[3] = {"x", "y", "z"};
  iter_local(root, "object", [&](const pugi::xml_node& obj) {
    auto oid = attr_str(obj, "id");
    if (!oid) return;
    ObjDef def;
    iter_local(obj, "vertex", [&](const pugi::xml_node& v) {
      std::array<std::optional<double>, 3> c{
          vert_coord(v, kCoord[0]), vert_coord(v, kCoord[1]), vert_coord(v, kCoord[2])};
      for (int i = 0; i < 3; ++i)
        if (!c[i]) {
          if (!err) {
            err = fail(u1c::ErrorCode::InvalidGeometry,
                       std::string("invalid vertex coordinate: ") + v.attribute(kCoord[i]).value());
          }
          return;
        }
      def.verts.push_back({*c[0], *c[1], *c[2]});
    });
    if (err) return;
    iter_local(obj, "component", [&](const pugi::xml_node& c) {
      ObjDef::Comp comp;
      comp.objectid = attr_str(c, "objectid").value_or("");
      comp.xform = parse_xform(attr_str(c, "transform")).value_or(Xform{});
      comp.path = path_attr(c);
      def.comps.push_back(std::move(comp));
    });
    objs[*oid] = std::move(def);
  });
  if (err) return std::move(*err);
  return objs;
}

struct ItemInfo {
  std::string oid;
  std::optional<std::array<double, 5>> bbox;  // minx, miny, maxx, maxy, zmax
};

// World XY bounding box of each item inside <build> with transforms applied
// (+ trailing zmax). The root-file object table is parsed by the caller
// beforehand and passed in (bad vertices -> a real error propagates at the
// caller); bad coordinates/structure in referenced files -> that file is
// treated as an empty object table; component cycles/over-deep chains are
// pruned (geometry undefined, degraded to unparseable); an element is
// nullopt when no geometry can be parsed for that item.
Result<std::vector<ItemInfo>> item_bboxes(const pugi::xml_node& root, const ModelReader& reader, ObjMap root_objs) {
  std::map<std::string, ObjMap> cache{{"", std::move(root_objs)}};
  std::optional<Error> read_error;

  auto objs_for = [&](const std::optional<std::string>& path) -> const ObjMap& {
    std::string key = lstrip_slash(path.value_or(""));
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    std::string_view text;
    if (!key.empty() && reader && !read_error) {
      auto read = reader(key);
      if (read) {
        text = read.value();
      } else {
        read_error = read.error();
      }
    }
    ObjMap objs;
    if (!text.empty()) {
      pugi::xml_document sub;
      if (sub.load_buffer(text.data(), text.size(), pugi::parse_default, pugi::encoding_utf8)) {
        Result<ObjMap> ro = parse_objects(sub.document_element());
        if (ro) objs = std::move(ro.value());
        // else bad coordinates/structure -> that file is treated as an empty object table
      }
    }
    return cache.emplace(key, std::move(objs)).first->second;
  };

  // Vertex accumulator: per-point min/max for lo/hi/zmax
  struct Acc {
    std::optional<std::array<double, 2>> lo, hi;
    std::optional<double> zmax;
    void operator()(const std::array<double, 3>& w) {
      if (!lo) {
        lo = {w[0], w[1]};
        hi = {w[0], w[1]};
        zmax = w[2];
      } else {
        (*lo)[0] = std::min((*lo)[0], w[0]);
        (*lo)[1] = std::min((*lo)[1], w[1]);
        (*hi)[0] = std::max((*hi)[0], w[0]);
        (*hi)[1] = std::max((*hi)[1], w[1]);
        *zmax = std::max(*zmax, w[2]);
      }
    }
  };

  // Cycle/over-deep guard: on-path (path, oid) set + depth capped at 64; a hit prunes that edge
  std::function<void(const std::string&, const Xform&, const std::optional<std::string>&,
                     std::set<std::pair<std::string, std::string>>&, int, Acc&)>
      walk = [&](const std::string& oid2, const Xform& xf,
                 const std::optional<std::string>& pth,
                 std::set<std::pair<std::string, std::string>>& on_path, int depth,
                 Acc& acc) {
        if (depth > 64) return;
        const ObjMap& objs = objs_for(pth);
        auto it = objs.find(oid2);
        if (it == objs.end()) return;
        for (const auto& p : it->second.verts) acc(xform_apply(xf, p));
        for (const auto& c : it->second.comps) {
          std::optional<std::string> next = c.path ? c.path : pth;
          std::string nid = c.objectid.empty() ? "" : c.objectid;
          std::pair<std::string, std::string> edge{lstrip_slash(next.value_or("")), nid};
          if (on_path.count(edge)) continue;
          on_path.insert(edge);
          walk(nid, xform_mul(c.xform, xf), next, on_path, depth + 1, acc);
          on_path.erase(edge);
        }
      };

  std::vector<ItemInfo> out;
  iter_local(root, "build", [&](const pugi::xml_node& build) {
    iter_local(build, "item", [&](const pugi::xml_node& item) {
      ItemInfo info;
      info.oid = attr_str(item, "objectid").value_or("");
      Xform xf = parse_xform(attr_str(item, "transform")).value_or(Xform{});
      Acc acc;
      // Older Orca layouts keep the object in a sub-model named by the item's p:path.
      const std::optional<std::string> item_path = path_attr(item);
      std::set<std::pair<std::string, std::string>> on_path{
          {lstrip_slash(item_path.value_or("")), info.oid}};
      walk(info.oid, xf, item_path, on_path, 0, acc);
      if (acc.lo)
        info.bbox = {{(*acc.lo)[0], (*acc.lo)[1], (*acc.hi)[0], (*acc.hi)[1], *acc.zmax}};
      out.push_back(std::move(info));
    });
  });
  if (read_error) {
    return fail(std::move(*read_error));
  }
  return out;
}

// ── Clustering (fallback path when there is no authoritative plate table) ──────────────────────────────────────────

std::pair<std::vector<std::optional<int>>, std::vector<std::array<double, 4>>> cluster_plates(
    const std::vector<std::optional<std::array<double, 5>>>& bboxes, const Bed& bed,
    double tol = 5.0) {
  double bed_w = bed[2] - bed[0], bed_h = bed[3] - bed[1];
  std::vector<std::array<double, 4>> groups;
  std::vector<std::optional<int>> tag_of(bboxes.size());
  // order = sorted(key: None first); loop skips None — i.e. traverse items with geometry in original order
  for (size_t i = 0; i < bboxes.size(); ++i) {
    const auto& bb = bboxes[i];
    if (!bb) continue;
    bool placed = false;
    for (size_t gi = 0; gi < groups.size(); ++gi) {
      auto& g = groups[gi];
      if (std::max(g[2], (*bb)[2]) - std::min(g[0], (*bb)[0]) <= bed_w + tol &&
          std::max(g[3], (*bb)[3]) - std::min(g[1], (*bb)[1]) <= bed_h + tol) {
        g[0] = std::min(g[0], (*bb)[0]);
        g[1] = std::min(g[1], (*bb)[1]);
        g[2] = std::max(g[2], (*bb)[2]);
        g[3] = std::max(g[3], (*bb)[3]);
        tag_of[i] = static_cast<int>(gi);
        placed = true;
        break;
      }
    }
    if (!placed) {
      groups.push_back({(*bb)[0], (*bb)[1], (*bb)[2], (*bb)[3]});
      tag_of[i] = static_cast<int>(groups.size() - 1);
    }
  }
  return {std::move(tag_of), std::move(groups)};
}

// Translation that centers [u_lo,u_hi] in [b_lo,b_hi]; reports overflow when it does not fit (interval wider)
std::pair<double, bool> axis_delta(double u_lo, double u_hi, double b_lo, double b_hi) {
  return {((b_lo + b_hi) - (u_lo + u_hi)) / 2, u_hi - u_lo > b_hi - b_lo};
}

// ── Transform string surgery (hand-written equivalent of the 4 regexes) ─────────────────────────────

// r"<build\b.*?</build>" (DOTALL, non-greedy): first <build word-boundary start + the first </build> after it
std::optional<std::pair<size_t, size_t>> find_build_region(const std::string& xml) {
  size_t pos = 0;
  while (true) {
    size_t p = xml.find("<build", pos);
    if (p == std::string::npos) return std::nullopt;
    size_t after = p + 6;
    bool word = after < xml.size() && is_word_char(xml[after]);
    if (!word) {
      // No </build> after the first start => no later start will have one either => no overall match
      size_t close = xml.find("</build>", after);
      if (close == std::string::npos) return std::nullopt;
      return std::make_pair(p, close + 8);
    }
    pos = p + 1;
  }
}

}  // namespace

std::optional<Bed> parse_printable_bbox(const Json& cfg) {
  auto it = cfg.find("printable_area");
  if (it == cfg.end() || !it->is_array() || it->empty()) return std::nullopt;
  std::vector<std::array<double, 2>> pts;
  // ^\s*(-?\d+(?:\.\d+)?)x(-?\d+(?:\.\d+)?)\s*$ (\s whitespace set + full-string match)
  auto num = [](const std::string& s, size_t& i, double& out) {
    size_t j = i;
    if (j < s.size() && s[j] == '-') ++j;
    size_t d0 = j;
    while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
    if (j == d0) return false;
    if (j < s.size() && s[j] == '.') {
      size_t f0 = ++j;
      while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
      if (j == f0) return false;
    }
    out = *presets::py_float(s.substr(i, j - i));
    i = j;
    return true;
  };
  for (const auto& tok : *it) {
    std::string s = fmt::py_str(tok);
    size_t i = 0;
    while (i < s.size() && is_py_ws(s[i])) ++i;
    double x = 0, y = 0;
    if (num(s, i, x) && i < s.size() && s[i] == 'x') {
      ++i;
      if (num(s, i, y)) {
        while (i < s.size() && is_py_ws(s[i])) ++i;
        if (i == s.size()) pts.push_back({x, y});
      }
    }
  }
  if (pts.empty()) return std::nullopt;
  Bed bed{kInf, kInf, -kInf, -kInf};
  for (const auto& p : pts) {
    bed[0] = std::min(bed[0], p[0]);
    bed[1] = std::min(bed[1], p[1]);
    bed[2] = std::max(bed[2], p[0]);
    bed[3] = std::max(bed[3], p[1]);
  }
  return bed;
}

std::optional<double> parse_printable_height(const Json& cfg) {
  auto it = cfg.find("printable_height");
  if (it == cfg.end()) return std::nullopt;
  const Json& v = *it;
  if (v.is_null() || v.is_array() || v.is_object()) return std::nullopt;
  if (v.is_number()) return v.get<double>();
  if (v.is_boolean()) return v.get<bool>() ? 1.0 : 0.0;
  if (v.is_string()) {
    // float(str) allows whitespace at both ends
    const std::string& s = v.get_ref<const std::string&>();
    size_t b = 0, e = s.size();
    while (b < e && is_py_ws(s[b])) ++b;
    while (e > b && is_py_ws(s[e - 1])) --e;
    return presets::py_float(std::string_view(s).substr(b, e - b));
  }
  return std::nullopt;
}

Result<std::optional<Memberships>> plate_memberships(const std::optional<std::string>& xml) {
  if (!xml) return std::optional<Memberships>{};
  pugi::xml_document doc;
  if (!doc.load_string(xml->c_str())) return std::optional<Memberships>{};
  pugi::xml_node root = doc.document_element();
  if (root.empty()) return std::optional<Memberships>{};

  Memberships out;
  std::optional<Fail> err;  // Pre-order traversal without short-circuit: record the first error, fail once at the end
  iter_exact(root, "plate", [&](const pugi::xml_node& plate) {
    std::optional<std::string> pid;
    // plate.iter("metadata") scans all descendants; the last plater_id wins
    iter_exact(plate, "metadata", [&](const pugi::xml_node& m) {
      if (attr_str(m, "key") == std::optional<std::string>("plater_id"))
        pid = attr_str(m, "value");
    });
    if (!pid) return;
    if (std::find(out.plate_ids.begin(), out.plate_ids.end(), *pid) == out.plate_ids.end())
      out.plate_ids.push_back(*pid);
    iter_exact(plate, "model_instance", [&](const pugi::xml_node& mi) {
      std::optional<std::string> oid, inst;
      iter_exact(mi, "metadata", [&](const pugi::xml_node& m) {
        auto k = attr_str(m, "key");
        if (k == std::optional<std::string>("object_id")) oid = attr_str(m, "value");
        else if (k == std::optional<std::string>("instance_id")) inst = attr_str(m, "value");
      });
      if (!oid || !inst) return;
      // int(str): tolerates whitespace and sign; bad value -> Parse failure
      std::string s = *inst;
      size_t b = 0, e = s.size();
      while (b < e && is_py_ws(s[b])) ++b;
      while (e > b && is_py_ws(s[e - 1])) --e;
      std::string core = s.substr(b, e - b);
      if (!core.empty() && core[0] == '+') core = core.substr(1);
      if (core.empty() || !all_ascii_digits(core)) {
        if (!err) {
          err = fail(u1c::ErrorCode::Invalid3mfReference, "instance_id not an integer: " + s);
        }
        return;
      }
      long long iv = 0;
      for (char c : core) {
        iv = iv * 10 + (c - '0');
        if (iv > std::numeric_limits<int>::max()) iv = std::numeric_limits<int>::max();  // clamp to prevent overflow
      }
      out.members[{*oid, static_cast<int>(iv)}] = *pid;
    });
  });
  if (err) return std::move(*err);
  if (out.plate_ids.empty()) return std::optional<Memberships>{};
  return std::optional<Memberships>{std::move(out)};
}

namespace {

Result<Placement> analyze_item_placement(const std::vector<ItemInfo>& items, const std::optional<Bed>& src_bed,
                                         const Bed& dst_bed, const std::optional<Memberships>& memberships) {
  Placement placement;
  Json info = Json::object();
  info["bed"] = Json::array({fmt::round3(dst_bed[0]), fmt::round3(dst_bed[1]),
                             fmt::round3(dst_bed[2]), fmt::round3(dst_bed[3])});
  info["plates"] = Json::array();
  info["overflow"] = false;
  info["outside"] = 0;

  if (items.empty()) {
    info["note"] = "no build item, coordinates kept as-is";
    placement.info = std::move(info);
    return placement;
  }
  std::vector<std::optional<std::array<double, 5>>> bboxes;
  bboxes.reserve(items.size());
  for (const auto& it : items) bboxes.push_back(it.bbox);
  {
    bool has_z = false;
    double mz = 0.0;
    for (const auto& bb : bboxes) {
      if (bb) {
        mz = has_z ? std::max(mz, (*bb)[4]) : (*bb)[4];
        has_z = true;
      }
    }
    if (has_z) info["max_z"] = fmt::round3(mz);
  }

  std::optional<Memberships> mem = memberships;
  if (mem && !mem->plate_ids.empty()) {
    // Consistency check: appearance order of items with the same objectid in
    // build = instance_id; on failure the whole thing degrades to geometry
    // clustering — prefer coarse over silently mismatched plate membership
    std::map<std::string, int> counts;
    for (const auto& it : items) counts[it.oid] += 1;
    bool valid = true;
    for (const auto& [key, pid] : mem->members) {
      auto c = counts.find(key.first);
      if (c == counts.end() || key.second < 0 || key.second >= c->second) {
        valid = false;
        break;
      }
    }
    info["membership_valid"] = valid;
    if (!valid) mem.reset();
  } else {
    info["membership_valid"] = nullptr;
  }

  std::vector<std::optional<int>> item_group;
  std::vector<std::array<double, 4>> groups;
  std::vector<int> order;
  std::optional<std::vector<std::string>> plate_ids;
  std::vector<int> col, row;  // Source grid order on the clustering path (for deriving src_plate)

  if (mem && !mem->plate_ids.empty()) {
    std::set<std::string> uniq(mem->plate_ids.begin(), mem->plate_ids.end());
    for (const auto& [key, pid] : mem->members) uniq.insert(pid);
    std::vector<std::string> ids(uniq.begin(), uniq.end());
    std::sort(ids.begin(), ids.end(), [](const std::string& a, const std::string& b) {
      size_t la = cp_len(a), lb = cp_len(b);
      if (la != lb) return la < lb;
      return a < b;
    });
    plate_ids = ids;
    std::map<std::string, int> idx_of;
    for (size_t i = 0; i < ids.size(); ++i) idx_of[ids[i]] = static_cast<int>(i);
    std::map<std::string, int> occ;
    for (const auto& it : items) {
      int k = occ[it.oid]++;
      auto m = mem->members.find({it.oid, k});
      item_group.push_back(m != mem->members.end() && idx_of.count(m->second)
                               ? std::optional<int>(idx_of[m->second])
                               : std::nullopt);
    }
    // Only objects fully inside their source-plate region migrate with the
    // plate; those crossing plate boundaries and unassigned off-plate ones all
    // go into the off-plate summary
    info["boundary"] = 0;
    if (src_bed) {
      size_t n = ids.size();
      long long scols =
          std::max(1LL, static_cast<long long>(std::ceil(std::sqrt(static_cast<double>(n)))));
      double sw = (*src_bed)[2] - (*src_bed)[0], sh = (*src_bed)[3] - (*src_bed)[1];
      std::array<double, 2> sp{sw * (1 + kPlateGapRatio), sh * (1 + kPlateGapRatio)};
      std::vector<std::array<double, 4>> regions;
      for (size_t s = 0; s < n; ++s) {
        double ox = (*src_bed)[0] + (s % scols) * sp[0];
        double oy = (*src_bed)[1] - (s / scols) * sp[1];
        regions.push_back({ox, oy, ox + sw, oy + sh});
      }
      for (size_t i = 0; i < item_group.size(); ++i) {
        if (!item_group[i] || !bboxes[i]) continue;
        const auto& bb = *bboxes[i];
        const auto& r = regions[*item_group[i]];
        if (!(bb[0] >= r[0] && bb[1] >= r[1] && bb[2] <= r[2] && bb[3] <= r[3])) {
          item_group[i] = std::nullopt;
          info["boundary"] = info["boundary"].get<int>() + 1;
        }
      }
    }
    groups.assign(ids.size(), {kInf, kInf, -kInf, -kInf});
    for (size_t i = 0; i < item_group.size(); ++i) {
      if (!item_group[i] || !bboxes[i]) continue;
      auto& u = groups[*item_group[i]];
      const auto& bb = *bboxes[i];
      u[0] = std::min(u[0], bb[0]);
      u[1] = std::min(u[1], bb[1]);
      u[2] = std::max(u[2], bb[2]);
      u[3] = std::max(u[3], bb[3]);
    }
    int outside = 0;
    for (const auto& t : item_group)
      if (!t) ++outside;
    info["outside"] = outside;
    order.resize(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) order[i] = static_cast<int>(i);
  } else {
    Bed bed_for_cluster = src_bed ? *src_bed : dst_bed;
    auto [tag_of, cgroups] = cluster_plates(bboxes, bed_for_cluster);
    item_group = std::move(tag_of);
    groups = std::move(cgroups);

    // Source relative positions -> grid order: row-major (ascending y is row 0; within a row, ascending x)
    std::vector<std::array<double, 2>> anchors;
    anchors.reserve(groups.size());
    for (const auto& g : groups) anchors.push_back({(g[0] + g[2]) / 2, (g[1] + g[3]) / 2});
    if (src_bed) {
      std::array<double, 2> pitch{((*src_bed)[2] - (*src_bed)[0]) * (1 + kPlateGapRatio),
                                  ((*src_bed)[3] - (*src_bed)[1]) * (1 + kPlateGapRatio)};
      double min_x = kInf, max_y = -kInf;
      for (const auto& a : anchors) {
        min_x = std::min(min_x, a[0]);
        max_y = std::max(max_y, a[1]);
      }
      for (const auto& a : anchors) {
        col.push_back(static_cast<int>(py_round_int((a[0] - min_x) / pitch[0])));
        row.push_back(static_cast<int>(py_round_int((max_y - a[1]) / pitch[1])));  // source plate rows go down along -Y
      }
    } else {
      col.assign(groups.size(), 0);
      row.resize(groups.size());
      for (size_t i = 0; i < groups.size(); ++i) row[i] = static_cast<int>(i);
    }
    order.resize(groups.size());
    for (size_t i = 0; i < groups.size(); ++i) order[i] = static_cast<int>(i);
    std::stable_sort(order.begin(), order.end(),
                     [&](int a, int b) { return std::make_pair(row[a], col[a]) < std::make_pair(row[b], col[b]); });
  }

  double dst_w = dst_bed[2] - dst_bed[0], dst_h = dst_bed[3] - dst_bed[1];
  std::array<double, 2> pitch_d{dst_w * (1 + kPlateGapRatio), dst_h * (1 + kPlateGapRatio)};
  size_t k = groups.size();
  long long cols = std::max(1LL, static_cast<long long>(std::ceil(std::sqrt(static_cast<double>(k)))));

  std::vector<std::pair<double, double>> deltas(k);
  for (size_t seq = 0; seq < order.size(); ++seq) {
    int gi = order[seq];
    const auto& u = groups[gi];
    long long tc = static_cast<long long>(seq) % cols, tr = static_cast<long long>(seq) / cols;
    // Orca virtual plate grid: rows run along -Y (origin.y = -row * d * 1.2, PartPlate.cpp:3319)
    std::array<double, 4> plate{dst_bed[0] + tc * pitch_d[0], dst_bed[1] - tr * pitch_d[1],
                                dst_bed[0] + tc * pitch_d[0] + dst_w,
                                dst_bed[1] - tr * pitch_d[1] + dst_h};
    double dx = 0.0, dy = 0.0;
    bool ox = false, oy = false;
    Json bbox = Json::array({0.0, 0.0, 0.0, 0.0});
    if (u[0] != kInf) {
      auto x = axis_delta(u[0], u[2], plate[0], plate[2]);
      auto y = axis_delta(u[1], u[3], plate[1], plate[3]);
      dx = x.first;
      dy = y.first;
      ox = x.second;
      oy = y.second;
      bbox = Json::array({fmt::round3(u[0]), fmt::round3(u[1]), fmt::round3(u[2]), fmt::round3(u[3])});
    }
    deltas[gi] = {dx, dy};
    {
      // Source grid origin minus target grid origin; zero when unknown or the plate is empty.
      std::array<double, 2> shift{0.0, 0.0};
      if (src_bed && u[0] != kInf) {
        const double src_pitch_x = ((*src_bed)[2] - (*src_bed)[0]) * (1 + kPlateGapRatio);
        const double src_pitch_y = ((*src_bed)[3] - (*src_bed)[1]) * (1 + kPlateGapRatio);
        const long long src_col = plate_ids ? gi % cols : col[gi];
        const long long src_row = plate_ids ? gi / cols : row[gi];
        shift[0] = src_col * src_pitch_x - tc * pitch_d[0];
        shift[1] = tr * pitch_d[1] - src_row * src_pitch_y;
      }
      placement.plate_grid_shifts.push_back(shift);
    }
    // Source plate ordinal (for wipe-tower-style per-plate array migration):
    // the authoritative path takes the plate id directly; the clustering path
    // derives it from the source grid
    long long src_plate;
    if (plate_ids) {
      const std::string& pid = (*plate_ids)[gi];
      src_plate = all_ascii_digits(pid) ? digits_to_ll(pid) : static_cast<long long>(seq) + 1;
    } else if (src_bed) {
      src_plate = static_cast<long long>(row[gi]) * cols + col[gi] + 1;
    } else {
      src_plate = static_cast<long long>(seq) + 1;
    }
    int n_items = 0;
    for (const auto& t : item_group)
      if (t && *t == gi) ++n_items;
    Json p = Json::object();
    p["plate"] = static_cast<long long>(seq) + 1;
    p["items"] = n_items;
    p["src_plate"] = src_plate;
    p["bbox"] = bbox;
    p["delta"] = Json::array({fmt::round3(dx), fmt::round3(dy)});
    p["overflow"] = ox || oy;
    info["plates"].push_back(std::move(p));
    if (ox || oy) info["overflow"] = true;
  }

  // Off-plate objects relayout in summary: all placed in the area directly
  // below the last plate, flow layout by order of appearance
  std::map<int, std::pair<double, double>> outside_deltas;
  if (info["outside"].get<int>() > 0) {
    long long rows = (static_cast<long long>(k) - 1) / cols;
    double lx = dst_bed[0] + (static_cast<long long>(k) - 1) % cols * pitch_d[0];
    double top = dst_bed[1] - rows * pitch_d[1] - kOutsideTol;
    double right = lx + dst_w;
    double cursor = lx;
    std::array<double, 4> area{lx, top, lx, top};
    for (size_t i = 0; i < item_group.size(); ++i) {
      if (item_group[i] || !bboxes[i]) continue;
      const auto& bb = *bboxes[i];
      double w = bb[2] - bb[0];
      if (cursor > lx && cursor + w > right) {
        top = area[1] - kOutsideTol;  // new row top = previous row's AABB bottom - 10
        cursor = lx;
      }
      outside_deltas[static_cast<int>(i)] = {cursor - bb[0], top - bb[3]};
      cursor += w + kOutsideTol;
      area = {std::min(area[0], lx), std::min(area[1], top - (bb[3] - bb[1])),
              std::max(area[2], cursor - kOutsideTol), std::max(area[3], top)};
    }
    info["outside_area"] = Json::array({fmt::round3(area[0]), fmt::round3(area[1]),
                                        fmt::round3(area[2]), fmt::round3(area[3])});
  }

  placement.item_deltas.resize(item_group.size());
  for (size_t i = 0; i < item_group.size(); ++i) {
    if (item_group[i]) {
      placement.item_deltas[i] = deltas[*item_group[i]];
    } else if (auto it = outside_deltas.find(static_cast<int>(i)); it != outside_deltas.end()) {
      placement.item_deltas[i] = it->second;
    }
  }
  int moved = 0;
  for (const auto& p : info["plates"]) {
    const auto& d = p["delta"];
    if (!(d[0].get<double>() == 0.0 && d[1].get<double>() == 0.0)) {
      ++moved;
    }
  }
  std::string note = std::to_string(info["plates"].size()) + " plate groups, " + std::to_string(bboxes.size()) +
                     " instances, " + std::to_string(moved) + " plates translated/clamped into the U1 bed";
  if (!outside_deltas.empty()) {
    note += "; " + std::to_string(outside_deltas.size()) + " off-plate instances consolidated below the last plate";
  }
  if (info["overflow"].get<bool>()) {
    note += "; some models still exceed the bed range, please adjust or scale manually";
  }
  info["note"] = note;
  placement.info = std::move(info);
  return placement;
}

std::string apply_placement_root(const std::string& model_xml, const Placement& placement, const pugi::xml_node& root) {
  if (placement.item_deltas.empty()) {
    return model_xml;
  }
  const auto delta_of = [&](size_t idx) -> std::optional<std::pair<double, double>> {
    return idx < placement.item_deltas.size() ? placement.item_deltas[idx] : std::nullopt;
  };
  auto shift_tag = [&](const std::string& tag, size_t idx) -> std::string {
    auto d = delta_of(idx);
    if (!d) return tag;
    double dx = d->first, dy = d->second;
    // First match of r'transform="([^"]*)"'
    size_t t = tag.find("transform=\"");
    size_t v1 = std::string::npos;
    if (t != std::string::npos) v1 = tag.find('"', t + 11);
    if (t != std::string::npos && v1 != std::string::npos) {
      std::string val = tag.substr(t + 11, v1 - (t + 11));
      auto f = ws_split(val);
      if (f.size() != 12) return tag;
      auto f9 = presets::py_float(f[9]);
      auto f10 = presets::py_float(f[10]);
      if (!f9 || !f10) return tag;
      f[9] = fmt::g(*f9 + dx);
      f[10] = fmt::g(*f10 + dy);
      std::string joined;
      for (size_t i = 0; i < f.size(); ++i) {
        if (i) joined += ' ';
        joined += f[i];
      }
      size_t r = tag.find(val);  // First occurrence of the value string (str.replace count=1 semantics)
      return tag.substr(0, r) + joined + tag.substr(r + val.size());
    }
    // Items without a transform attribute (implicit identity) must also be
    // translated: write the transform in
    std::string attr =
        "transform=\"1 0 0 0 1 0 0 0 1 " + fmt::g(dx) + " " + fmt::g(dy) + " 0\"";
    if (tag.size() >= 2 && tag.compare(tag.size() - 2, 2, "/>") == 0)
      return rstrip_ws(tag.substr(0, tag.size() - 2)) + " " + attr + "/>";
    return rstrip_ws(tag.substr(0, tag.size() - 1)) + " " + attr + ">";
  };

  std::string new_xml = model_xml;
  auto region = find_build_region(model_xml);
  if (region) {
    auto [rs, re] = *region;
    // Alignment sentinel: the text "<item\b" hit count must equal the pugixml
    // element count before taking the text-surgery path (byte fidelity) —
    // "<item" literals inside comments/CDATA would misalign indices and
    // silently corrupt coordinates; on mismatch, fall back to DOM
    // re-serialization of the build subtree (loses layout whitespace inside
    // build, indices share the same source)
    pugi::xml_node first_build;
    iter_local(root, "build",
               [&](const pugi::xml_node& b) { if (!first_build) first_build = b; });
    size_t dom_items = 0;
    if (first_build)
      iter_local(first_build, "item", [&](const pugi::xml_node&) { ++dom_items; });
    size_t text_items = 0;
    for (size_t p = model_xml.find('<', rs); p != std::string::npos && p < re;
         p = model_xml.find('<', p + 1)) {
      if (p + 5 <= re && model_xml.compare(p, 5, "<item") == 0) {
        char after = (p + 5 < re) ? model_xml[p + 5] : '\0';
        if (after == '\0' || !is_word_char(after)) ++text_items;
      }
    }
    if (!first_build) {
      // No build element in the DOM (the text region hit a comment phantom): coordinates kept as-is
    } else if (text_items != dom_items) {
      // DOM fallback: deltas written directly into attributes (transform
      // added if absent), serialized subtree spliced back into the region
      size_t idx = 0;
      iter_local(first_build, "item", [&](const pugi::xml_node& item) {
        size_t i = idx++;
        auto d = delta_of(i);
        if (!d) return;
        double dx = d->first, dy = d->second;
        pugi::xml_attribute ta = item.attribute("transform");
        if (ta) {
          auto f = ws_split(ta.value());
          if (f.size() != 12) return;
          auto f9 = presets::py_float(f[9]);
          auto f10 = presets::py_float(f[10]);
          if (!f9 || !f10) return;
          f[9] = fmt::g(*f9 + dx);
          f[10] = fmt::g(*f10 + dy);
          std::string joined;
          for (size_t k2 = 0; k2 < f.size(); ++k2) {
            if (k2) joined += ' ';
            joined += f[k2];
          }
          ta.set_value(joined.c_str());
        } else {
          std::string val = "1 0 0 0 1 0 0 0 1 " + fmt::g(dx) + " " + fmt::g(dy) + " 0";
          pugi::xml_node n = item;
          n.append_attribute("transform").set_value(val.c_str());
        }
      });
      std::ostringstream ss;
      first_build.print(ss, "", pugi::format_raw);
      new_xml = model_xml.substr(0, rs) + ss.str() + model_xml.substr(re);
    } else {
    std::string shifted;
    size_t pos = rs;
    size_t idx = 0;
    while (pos < re) {
      size_t p = model_xml.find('<', pos);
      if (p == std::string::npos || p >= re) {
        shifted += model_xml.substr(pos, re - pos);
        break;
      }
      bool matched = false;
      if (p + 5 <= re && model_xml.compare(p, 5, "<item") == 0) {
        // <item\b: \b requires a non-word character (or end of string) after it
        char after = (p + 5 < re) ? model_xml[p + 5] : '\0';
        if (after == '\0' || !is_word_char(after)) {
          size_t e = p + 5;
          while (e < re && model_xml[e] != '>') ++e;  // [^>]*
          if (e < re) ++e;                             // >?
          shifted += model_xml.substr(pos, p - pos);
          shifted += shift_tag(model_xml.substr(p, e - p), idx++);
          pos = e;
          matched = true;
        }
      }
      if (!matched) {
        shifted += model_xml.substr(pos, p - pos + 1);
        pos = p + 1;
      }
    }
    new_xml = model_xml.substr(0, rs) + shifted + model_xml.substr(re);
    }
  }

  return new_xml;
}

Result<Placement> analyze_placement_root(const pugi::xml_node& root, const std::optional<Bed>& src_bed,
                                         const Bed& dst_bed, const ModelReader& reader,
                                         const std::optional<Memberships>& memberships) {
  if (root.empty()) {
    auto result = analyze_item_placement({}, src_bed, dst_bed, memberships);
    if (result) {
      result.value().info["note"] = "failed to parse 3dmodel.model, coordinates kept as-is";
    }
    return result;
  }
  auto objects = parse_objects(root);
  if (!objects) {
    return fail(objects.error());
  }
  auto items = item_bboxes(root, reader, std::move(objects.value()));
  if (!items) {
    return fail(items.error());
  }
  return analyze_item_placement(items.value(), src_bed, dst_bed, memberships);
}

}  // namespace

Result<Placement> analyze_bounds(const std::vector<InstanceBounds>& instances, const std::optional<Bed>& src_bed,
                                 const Bed& dst_bed, const std::optional<Memberships>& memberships) {
  std::vector<ItemInfo> items;
  items.reserve(instances.size());
  for (const auto& instance : instances) {
    if (instance.bounds) {
      const auto& b = *instance.bounds;
      for (double value : b) {
        if (!std::isfinite(value)) {
          return fail(ErrorCode::InvalidGeometry, "non-finite instance bounds");
        }
      }
      if (b[0] > b[2] || b[1] > b[3]) {
        return fail(ErrorCode::InvalidGeometry, "inverted instance bounds");
      }
    }
    items.push_back({instance.object_id, instance.bounds});
  }
  return analyze_item_placement(items, src_bed, dst_bed, memberships);
}

Result<std::pair<std::string, Json>> relocate_plates(const std::string& model_xml, const std::optional<Bed>& src_bed,
                                                     const Bed& dst_bed, const Loader& loader,
                                                     const std::optional<Memberships>& memberships,
                                                     std::vector<std::array<double, 2>>* plate_grid_shifts) {
  std::optional<std::string> buffer;
  const ModelReader reader = [&](std::string_view path) -> Result<std::string_view> {
    buffer = loader ? loader(std::string(path)) : std::nullopt;
    return buffer ? std::string_view(buffer->c_str()) : std::string_view{};
  };
  pugi::xml_document doc;
  const auto root = doc.load_string(model_xml.c_str()) ? doc.document_element() : pugi::xml_node{};
  auto analyzed = analyze_placement_root(root, src_bed, dst_bed, reader, memberships);
  if (!analyzed) {
    return fail(analyzed.error());
  }
  auto& placement = analyzed.value();
  if (plate_grid_shifts) {
    plate_grid_shifts->insert(plate_grid_shifts->end(), placement.plate_grid_shifts.begin(),
                              placement.plate_grid_shifts.end());
  }
  return std::make_pair(apply_placement_root(model_xml, placement, root), std::move(placement.info));
}

}  // namespace u1c::geo
