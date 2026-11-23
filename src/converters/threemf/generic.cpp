// Parsing front end for generic (pure-model) 3MF → U1 project 3MF: parses
// the 3MF Core scene of an arbitrary-source 3MF (object mesh / components
// tree / build item transforms / multiple instances / p:path cross-file
// references / unit conversion) and directly builds the assembly core's Scene
// scene tree (assets + nodes), sent straight to conv::detail::assemble
// (shares steps 3-9 with the stl/mesh front ends; output structure/default
// parameters/plate-center relocation/p:UUID determinism are all identical).
// Dispatch is in single_shot.cpp (enabled when the source zip has no
// Metadata/project_settings.config); the public probing surface probe_3mf is
// also here. The source thumbnail (Core spec thumbnail part; rels declaration
// first, customary-name fallback) is carried over byte-for-byte as
// Metadata/plate_1.png — the template only provides the config baseline;
// thumbnails always come from the source.
//
// Parsing conventions (aligned with the read-only parsers in geometry.cpp of
// this directory):
//  - pugixml pre-order traversal + local-name matching (tolerates prefixed
//    forms like "p:object");
//  - transform is 12 floats, row-major 4×3, p'=p·M; component-chain
//    composition next = own·ancestors (same direction as
//    expand_scene/xform_mul); on the assembly side it passes through as an
//    affine via Xf::raw;
//  - Unit normalization: vertices × file factor, and the translation
//    components of all transforms in that file × the same factor (linear part
//    untouched) — physical points are correct edge by edge, and it holds even
//    when units are inconsistent within the package; output is always mm;
//  - v1/v2/v3 missing/non-integer/out-of-range → hard Parse error; degenerate
//    triples are filtered and counted at Layout build time (semantics aligned
//    with dropped_degenerate in mesh.cpp / parse_stl).
//
// Report = assemble in-memory-mode shape + the two appended keys
// "mode":"generic" and "source" (the host discriminates on the mode key; the
// migration-path report shape is untouched — golden replay gates it).
#include "converters/threemf/generic.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pugixml.hpp"
#include "converters/mesh/assemble.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/presets.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/text.h"  // is_py_ws/py_split: whitespace predicates unified with the geometry side (ASCII, locale-free)

namespace u1c::conv::detail {
namespace {

using u1c::conv::SourceForm;

// ---- XML traversal primitives (aligned with geometry.cpp) -----------------------------------------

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

std::optional<std::string> attr_str(const pugi::xml_node& n, const char* name) {
  pugi::xml_attribute a = n.attribute(name);
  if (a.empty()) return std::nullopt;
  return std::string(a.value());
}

// component's p:path cross-file reference (three forms: unprefixed / p:path / }path)
std::optional<std::string> path_attr(const pugi::xml_node& el) {
  for (pugi::xml_attribute a : el.attributes()) {
    std::string k = a.name();
    if (k == "path" || (k.size() > 5 && (k.compare(k.size() - 5, 5, ":path") == 0 ||
                                         k.compare(k.size() - 5, 5, "}path") == 0)))
      return std::string(a.value());
  }
  return std::nullopt;
}

std::vector<std::string> ws_split(const std::string& s) { return text::py_split(s); }

std::string lstrip_slash(const std::string& s) {
  size_t i = 0;
  while (i < s.size() && s[i] == '/') ++i;
  return s.substr(i);
}

std::string strip_ws(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && text::is_py_ws(s[b])) ++b;
  while (e > b && text::is_py_ws(s[e - 1])) --e;
  return s.substr(b, e - b);
}

// 12-float transform (default = identity; not 12 numbers/bad value/non-finite → nullopt)
std::optional<std::array<double, 12>> parse_tf12(const pugi::xml_node& el) {
  auto attr = attr_str(el, "transform");
  if (!attr) {
    static constexpr double kIdent[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    std::array<double, 12> out;
    std::copy(kIdent, kIdent + 12, out.begin());
    return out;
  }
  std::vector<std::string> f = ws_split(*attr);
  if (f.size() != 12) return std::nullopt;
  std::array<double, 12> out;
  for (size_t i = 0; i < 12; ++i) {
    auto x = presets::py_float(f[i]);
    if (!x || !std::isfinite(*x)) return std::nullopt;
    out[i] = *x;
  }
  return out;
}

// Triangle index: non-negative integer (strictly all digits; above uint32 → nullopt)
std::optional<uint32_t> parse_index(const std::string& s) {
  if (s.empty()) return std::nullopt;
  uint64_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return std::nullopt;
    v = v * 10 + static_cast<uint64_t>(c - '0');
    if (v > 0xFFFFFFFFULL) return std::nullopt;
  }
  return static_cast<uint32_t>(v);
}

// 3MF unit → millimeter factor (caller has already passed the known_unit whitelist)
double unit_scale(const std::string& u) {
  if (u == "micron") return 0.001;
  if (u == "centimeter") return 10.0;
  if (u == "inch") return 25.4;
  if (u == "foot") return 304.8;
  if (u == "meter") return 1000.0;
  return 1.0;  // millimeter
}

// Split path into segments ('/' and '\\' both count as separators; empty segments skipped)
std::vector<std::string> split_segs(const std::string& s) {
  std::vector<std::string> out;
  for (size_t b = 0, i = 0; i <= s.size(); ++i) {
    char ch = i < s.size() ? s[i] : '/';
    if (ch == '/' || ch == '\\') {
      if (i > b) out.push_back(s.substr(b, i - b));
      b = i + 1;
    }
  }
  return out;
}

bool has_dotdot_seg(const std::string& path) {
  for (const std::string& seg : split_segs(path))
    if (seg == "..") return true;
  return false;
}

// p:path → zip entry name: a leading '/' = relative to the package root;
// otherwise relative to the directory of the referencing file (3MF spec
// paths are relative to the referencing model part; '.' segments skipped,
// '..' rejected beforehand by the caller)
std::string resolve_model_path(const std::string& from_entry, const std::string& rel) {
  std::vector<std::string> parts;
  if (rel.empty() || rel[0] != '/') {
    size_t slash = from_entry.rfind('/');
    std::string dir = slash == std::string::npos ? "" : from_entry.substr(0, slash);
    parts = split_segs(dir);
  }
  for (const std::string& seg : split_segs(rel))
    if (seg != ".") parts.push_back(seg);
  std::string out;
  for (const std::string& s : parts) out += (out.empty() ? "" : "/") + s;
  return out;
}

// Percent-decoding of OPC part names (%XX; replaced only when both hex
// digits are valid, otherwise kept as-is) — conforming exporters URI-encode
// spaces/Chinese; without decoding they would never match zip entry names
std::string percent_decode(const std::string& s) {
  auto hexv = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int h = hexv(s[i + 1]), l = hexv(s[i + 2]);
      if (h >= 0 && l >= 0) {
        out += static_cast<char>(h * 16 + l);
        i += 2;
        continue;
      }
    }
    out += s[i];
  }
  return out;
}

// ---- Scene model ------------------------------------------------------------------

struct GMesh {
  std::vector<double> pos;    // 3N (already × file unit factor)
  std::vector<uint32_t> idx;  // 3T (out-of-range already rejected; degenerates kept until Layout-time filter/count)
};

struct GComp {
  std::string objectid;
  double m[12];      // already × this file's translation factor (linear part untouched)
  std::string path;  // cross-file reference (resolved to a zip entry name; empty = same file)
};

struct GObject {
  std::string name;  // object@name / @partname (whitespace stripped; may be empty)
  bool has_mesh = false;
  bool has_comps = false;
  GMesh mesh;
  std::vector<GComp> comps;
};

struct GItem {
  std::string objectid;
  double m[12];  // already × the root file's translation factor
  bool printable = true;
};

struct GFile {
  std::string unit;
  double scale = 1.0;
  std::map<std::string, GObject> objects;
  std::vector<GItem> items;  // this file's <build><item> (only the root file's are consumed)
};

// Source 3MF parsing scene (named SrcScene to avoid clashing with the assembly
// core's Scene scene tree)
struct SrcScene {
  std::string root;                    // root model zip entry name
  std::map<std::string, GFile> files;  // on-demand parse cache (incl. root)
};

// ---- Root model discovery (_rels/.rels → fallback conventional paths) -------------------------------

template <class HasEntry>
Result<std::string> find_root_model(const std::string* rels, HasEntry has_entry) {
  if (rels) {
    pugi::xml_document d;
    if (d.load_string(rels->c_str())) {
      std::optional<std::string> target;
      iter_local(d, "Relationship", [&](const pugi::xml_node& r) {
        if (target) return;
        std::string type = r.attribute("Type").value();
        if (type.size() >= 8 && type.compare(type.size() - 8, 8, "/3dmodel") == 0)
          target = std::string(r.attribute("Target").value());
      });

      if (target && !target->empty()) {
        std::string raw = lstrip_slash(*target);
        if (has_entry(raw)) {
          return raw;
        }
        std::string dec = percent_decode(raw);
        if (dec != raw && has_entry(dec)) {
          return dec;
        }
        return raw;  // Neither is in the package: keep the original name; the later "3MF entry missing" error is the same either way
      }
    }
  }
  if (has_entry(MODEL)) {
    return std::string(MODEL);
  }
  return fail(u1c::ErrorCode::Required3mfEntryMissing,
              "missing 3D model (no 3dmodel relationship and no 3D/3dmodel.model)");
}

// ---- Source thumbnail (3MF Core spec thumbnail part; carried over
// byte-for-byte, not re-encoded) ----------------
// The entry pointed to by the thumbnail relationship in _rels/.rels (Type
// suffix /thumbnail); on a missing entry, leniently fall back to the
// customary name Metadata/thumbnail.png. rels are relative to the package
// root (the source's is _rels/.rels); strip the leading '/' to get the zip
// entry name. None → nullopt (zero thumbnails in the output; Orca regenerates
// them on save/slice).
std::optional<std::string> find_thumbnail(const ThreemfDoc& doc) {
  if (const std::string* rels = doc.get_text("_rels/.rels")) {
    pugi::xml_document d;
    if (d.load_string(rels->c_str())) {
      std::optional<std::string> target;
      iter_local(d, "Relationship", [&](const pugi::xml_node& r) {
        if (target) return;
        std::string type = r.attribute("Type").value();
        if (type.size() >= 10 && type.compare(type.size() - 10, 10, "/thumbnail") == 0)
          target = std::string(r.attribute("Target").value());
      });
      if (target && !target->empty()) {
        std::string raw = lstrip_slash(*target);
        if (const std::string* data = doc.get_text(raw)) return *data;
        if (const std::string* data = doc.get_text(percent_decode(raw))) return *data;
      }
    }
  }
  if (const std::string* data = doc.get_text("Metadata/thumbnail.png")) return *data;
  return std::nullopt;
}

// ---- Single model-file parsing (vertices/triangles/components/build items, full unit normalization) ------------------

Result<GFile> parse_model_file(const ThreemfDoc& doc, const std::string& entry,
                               std::vector<std::string>& warnings) {
  const std::string* text = doc.get_text(entry);
  if (!text) {
    // OPC percent-encoded part names (comp cross-file p:path): on a miss, retry the decoded form
    std::string dec = percent_decode(entry);
    if (dec != entry) text = doc.get_text(dec);
  }
  if (!text) {
    return fail(u1c::ErrorCode::Required3mfEntryMissing, "3MF entry missing: " + entry);
  }
  pugi::xml_document d;
  if (!d.load_string(text->c_str())) {
    return fail(u1c::ErrorCode::MalformedInput, "failed to parse model XML: " + entry);
  }
  pugi::xml_node root = d.document_element();
  if (root.empty()) {
    return fail(u1c::ErrorCode::MalformedInput, "model XML has no root element: " + entry);
  }

  GFile f;
  f.unit = attr_str(root, "unit").value_or("millimeter");
  if (!known_unit(f.unit)) {
    return fail(u1c::ErrorCode::UnsupportedInputFeature, "unknown unit: " + f.unit + " (" + entry + ")");
  }
  f.scale = unit_scale(f.unit);
  if (f.scale != 1.0)
    warnings.push_back("model file " + entry + " unit=" + f.unit + ", normalized to "
                       "millimeters by factor " + fmt::g(f.scale));

  std::optional<Fail> err;  // Pre-order without short-circuit: record the first error, fail once at the end
  static const char* const kCoord[3] = {"x", "y", "z"};
  static const char* const kIdx[3] = {"v1", "v2", "v3"};
  iter_local(root, "object", [&](const pugi::xml_node& obj) {
    if (err) return;
    auto oid = attr_str(obj, "id");
    if (!oid) return;  // Without an id it cannot be referenced; tolerate and skip
    GObject def;
    def.name = strip_ws(attr_str(obj, "name").value_or(""));
    if (def.name.empty()) def.name = strip_ws(attr_str(obj, "partname").value_or(""));

    iter_local(obj, "vertex", [&](const pugi::xml_node& v) {
      if (err) return;
      double c[3] = {0, 0, 0};
      for (int i = 0; i < 3; ++i) {
        pugi::xml_attribute a = v.attribute(kCoord[i]);
        if (a.empty()) continue;  // Missing attribute → 0 (spec default)
        auto x = presets::py_float(a.value());
        // Finiteness is checked after scaling (× factor can amplify to Inf)
        if (!x || !std::isfinite(*x * f.scale)) {
          err = fail(u1c::ErrorCode::InvalidGeometry,
                     "invalid vertex coordinate: " + std::string(a.value()) + " (" + entry + " object " + *oid + ")");
          return;
        }
        c[i] = *x;
      }
      def.mesh.pos.push_back(c[0] * f.scale);
      def.mesh.pos.push_back(c[1] * f.scale);
      def.mesh.pos.push_back(c[2] * f.scale);
    });
    if (err) return;
    const size_t nv = def.mesh.pos.size() / 3;

    iter_local(obj, "triangle", [&](const pugi::xml_node& t) {
      if (err) return;
      uint32_t tri[3];
      for (int i = 0; i < 3; ++i) {
        pugi::xml_attribute a = t.attribute(kIdx[i]);
        if (a.empty()) {
          err = fail(u1c::ErrorCode::InvalidGeometry,
                     "triangle missing " + std::string(kIdx[i]) + " (" + entry + " object " + *oid + ")");
          return;
        }
        auto x = parse_index(a.value());
        if (!x) {
          err = fail(u1c::ErrorCode::InvalidGeometry, "triangle " + std::string(kIdx[i]) + " invalid: " + a.value() +
                                                          " (" + entry + " object " + *oid + ")");
          return;
        }
        if (static_cast<size_t>(*x) >= nv) {
          err = fail(u1c::ErrorCode::InvalidGeometry, "triangle index out of range: " + std::string(kIdx[i]) + "=" +
                                                          a.value() + " (vertex count " + std::to_string(nv) + ", " +
                                                          entry + " object " + *oid + ")");
          return;
        }
        tri[i] = *x;
      }
      def.mesh.idx.push_back(tri[0]);
      def.mesh.idx.push_back(tri[1]);
      def.mesh.idx.push_back(tri[2]);
    });
    if (err) return;

    iter_local(obj, "mesh", [&](const pugi::xml_node&) { def.has_mesh = true; });
    def.has_mesh = def.has_mesh || !def.mesh.pos.empty() || !def.mesh.idx.empty();

    iter_local(obj, "component", [&](const pugi::xml_node& c) {
      if (err) return;
      GComp comp;
      auto cid = attr_str(c, "objectid");
      if (!cid || cid->empty()) {
        err =
            fail(u1c::ErrorCode::Invalid3mfReference, "component missing objectid (" + entry + " object " + *oid + ")");
        return;
      }
      comp.objectid = *cid;
      auto tf = parse_tf12(c);
      if (!tf) {
        err = fail(u1c::ErrorCode::InvalidTransform,
                   "invalid transform (must be 12 finite numbers) (" + entry + " object " + *oid + ")");
        return;
      }
      std::copy(tf->begin(), tf->end(), comp.m);
      for (int i = 9; i < 12; ++i) comp.m[i] *= f.scale;  // unit normalization touches only translation
      if (auto p = path_attr(c)) {
        if (has_dotdot_seg(*p)) {
          err = fail(u1c::ErrorCode::Invalid3mfReference, "illegal component reference path: " + *p);
          return;
        }
        comp.path = resolve_model_path(entry, *p);
      }
      def.comps.push_back(std::move(comp));
    });
    def.has_comps = !def.comps.empty();
    if (def.has_mesh && def.has_comps)
      warnings.push_back("object " + *oid + " (" + entry +
                         ") has both mesh and components (spec violation); mesh wins");
    f.objects[*oid] = std::move(def);
  });
  if (err) return std::move(*err);

  // build items (only the root file's are consumed; referenced files' builds
  // are ignored per spec)
  iter_local(root, "build", [&](const pugi::xml_node& build) {
    if (err) return;
    for (pugi::xml_node it = build.first_child(); it; it = it.next_sibling()) {
      const char* n = it.name();
      const char* colon = n ? std::strrchr(n, ':') : nullptr;
      const char* local = colon ? colon + 1 : n;
      if (!local || std::strcmp(local, "item") != 0) continue;
      auto oid = attr_str(it, "objectid");
      if (!oid || oid->empty()) {
        err = fail(u1c::ErrorCode::Invalid3mfReference, "build item missing objectid (" + entry + ")");
        return;
      }
      GItem gi;
      gi.objectid = *oid;
      auto tf = parse_tf12(it);
      if (!tf) {
        err = fail(u1c::ErrorCode::InvalidTransform,
                   "build item transform invalid (must be 12 finite numbers) (" + entry + " object " + *oid + ")");
        return;
      }
      std::copy(tf->begin(), tf->end(), gi.m);
      for (int i = 9; i < 12; ++i) gi.m[i] *= f.scale;
      gi.printable = attr_str(it, "printable").value_or("1") != "0";
      f.items.push_back(std::move(gi));
    }
  });
  if (err) return std::move(*err);
  return f;
}

// ---- build items → leaf part list (DFS, world transform accumulated along the component chain) --------------------------

struct PartRef {
  std::string file;  // zip entry name
  std::string oid;
  double world[12];  // leaf object local → world (row vector; includes all unit normalization)
};

struct FlatItem {
  std::string root_name;  // item root object display name (for assembly naming; empty = object_<oid>)
  std::vector<PartRef> parts;
};

Result<std::vector<FlatItem>> flatten_items(const ThreemfDoc& doc, SrcScene& scene,
                                            std::vector<std::string>& warnings,
                                            std::set<std::pair<std::string, std::string>>& visited) {
  auto load_file = [&](const std::string& entry) -> Result<GFile*> {
    auto it = scene.files.find(entry);
    if (it != scene.files.end()) return &it->second;
    Result<GFile> f = parse_model_file(doc, entry, warnings);
    if (!f) return fail(f.error());
    return &scene.files.emplace(entry, std::move(f.value())).first->second;
  };
  Result<GFile*> root_f = load_file(scene.root);
  if (!root_f) return fail(root_f.error());
  const GFile& rf = *root_f.value();

  std::vector<FlatItem> flat;
  // DAG-shared subparts are expanded repeatedly per reference — the instance
  // count can grow exponentially (kills both memory and CPU); total visits
  // are capped at 100k, and exceeding the cap is rejected as structural
  // corruption
  constexpr size_t kMaxVisits = 100000;
  size_t visits = 0;
  std::function<Result<void>(const std::string&, const std::string&, const double*, int,
                             std::set<std::pair<std::string, std::string>>&, FlatItem&)>
      walk = [&](const std::string& file, const std::string& oid, const double world[12], int depth,
                 std::set<std::pair<std::string, std::string>>& stack, FlatItem& fi) -> Result<void> {
    if (depth > 64) {
      return fail(u1c::ErrorCode::SceneLimitExceeded, "component nesting too deep (> 64)");
    }
    if (++visits > kMaxVisits) {
      return fail(u1c::ErrorCode::SceneLimitExceeded,
                  "component expansion instance count exceeds cap (100000): reference graph too large");
    }
    Result<GFile*> fr = load_file(file);
    if (!fr) {
      return fail(fr.error());
    }
    auto oit = fr.value()->objects.find(oid);
    visited.insert(
        {file,
         oid});  // Any node passed through counts as referenced (containers count as reachable — criterion for the unreferenced tally)
    if (oit == fr.value()->objects.end()) {
      return fail(u1c::ErrorCode::Invalid3mfReference, "references undefined object id=" + oid + " (" + file + ")");
    }
    const GObject& obj = oit->second;
    if (obj.has_mesh) {  // mesh first (also the verdict for mesh+components violations)
      if (obj.mesh.idx.empty()) {
        return fail(u1c::ErrorCode::EmptyModel, "object id=" + oid + " (" + file + ") has no triangles");
      }
      PartRef p;
      p.file = file;
      p.oid = oid;
      std::memcpy(p.world, world, sizeof p.world);
      fi.parts.push_back(std::move(p));
      return {};
    }
    if (obj.comps.empty()) {
      return fail(u1c::ErrorCode::EmptyModel, "object id=" + oid + " (" + file + ") has neither mesh nor components");
    }
    for (const GComp& c : obj.comps) {
      std::string nf = c.path.empty() ? file : c.path;  // c.path is already resolved to a zip entry name
      if (stack.count({nf, c.objectid})) {
        return fail(u1c::ErrorCode::Cyclic3mfReference, "component cycle: object id=" + c.objectid + " (" + nf + ")");
      }
      double next[12];
      mul12(c.m, world, next);  // this level's own · ancestors (row vector)
      stack.insert({nf, c.objectid});
      Result<void> ok = walk(nf, c.objectid, next, depth + 1, stack, fi);
      stack.erase({nf, c.objectid});
      if (!ok) {
        return fail(ok.error());
      }
    }
    return {};
  };

  for (const GItem& it : rf.items) {
    if (!it.printable) {
      warnings.push_back("build item object " + it.objectid + " marked printable=0, skipped");
      continue;
    }
    FlatItem fi;
    auto rit = rf.objects.find(it.objectid);
    fi.root_name = rit != rf.objects.end() ? rit->second.name : std::string();
    std::set<std::pair<std::string, std::string>> stack{{scene.root, it.objectid}};
    Result<void> ok = walk(scene.root, it.objectid, it.m, 0, stack, fi);
    if (!ok) return fail(ok.error());
    if (!fi.parts.empty()) flat.push_back(std::move(fi));
  }
  if (flat.empty()) {
    return fail(u1c::ErrorCode::EmptyModel, "3MF build has no items (nothing to convert)");
  }
  return flat;
}

// ---- Naming (object name → unique model/assembly name) --------------------------------------------

// Illegal chars → '_', truncate to 180 (backing off to a UTF-8 code point
// boundary), strip leading/trailing whitespace; empty → fallback
std::string sanitize_name(const std::string& raw, const std::string& fallback) {
  std::string s;
  s.reserve(raw.size());
  for (char ch : raw) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' ||
        ch == '\\' || ch == '|' || ch == '?' || ch == '*')
      s += '_';
    else
      s += ch;
  }
  if (s.size() > 180) {
    size_t n = 180;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    s.resize(n);
  }
  s = strip_ws(s);
  if (s.empty()) s = fallback;
  return s;
}

std::string unique_name(const std::string& base, std::set<std::string>& used) {
  if (used.insert(base).second) return base;
  for (int k = 2;; ++k) {
    std::string c = base + "_" + std::to_string(k);
    if (used.insert(c).second) return c;
  }
}

// ---- Conversion options → assembly settings ------------------------------------------

Result<Settings> map_settings(const ThreemfOptions& req) {
  Settings st;  // Defaults: nozzle 0.4 / Generic PLA / 0.20mm Standard follows the machine
  if (req.machine_id) {
    auto p_result = mpres::lookup(*req.machine_id);
    if (!p_result) {
      return fail(p_result.error());
    }
    const mpres::MachinePreset* p = p_result.value();
    if (!p) {
      std::string nozzles;
      auto options_result_1 = mpres::variant_nozzles();
      if (!options_result_1) {
        return fail(options_result_1.error());
      }
      for (const std::string& n : options_result_1.value()) {
        nozzles += (nozzles.empty() ? "" : " / ") + n;
      }
      return fail(u1c::ErrorCode::UnknownMachine,
                  "unknown machine: " + *req.machine_id + " (options: " + nozzles + ")");
    }
    st.nozzle = p->nozzle;
  }
  if (req.process_preset) st.process_preset = *req.process_preset;
  if (req.process_config) {
    st.process_config = *req.process_config;
  }
  if (req.filament_overrides) {
    return fail(u1c::ErrorCode::InvalidFilamentAssignment,
                "generic 3MF has no source-project filament slots; filament_overrides is unavailable");
  }
  if (req.filament_presets) {
    const Json& a = *req.filament_presets;
    if (!a.is_array() || a.size() != 1 || !a[0].is_string() || a[0].get_ref<const std::string&>().empty()) {
      return fail(u1c::ErrorCode::InvalidFilamentAssignment,
                  "generic 3MF path: filament_presets accepts only a single filament preset "
                  "(output slots take the preset uniformly from geometry)");
    }
    st.filament_preset = a[0].get_ref<const std::string&>();
  }
  // Fully table-driven pass-through overrides: same table, same function,
  // same messages as flat settings keys (key domain/slots/validation all
  // decided by the table). Direct-write process keys (layer_height included)
  // go into overrides and are written directly along the assembly chain; slot
  // keys fold into the corresponding Settings slot — the same slot as the
  // same-named request field; specifying both is an err (two faces of one
  // slot, only one may be given). Empty/default = no overrides (table not
  // touched)
  if (req.overrides && !req.overrides->empty()) {
    for (auto it = req.overrides->begin(); it != req.overrides->end(); ++it) {
      Result<SettingsField> f = parse_settings_field(it.key(), *it);
      if (!f) return fail(f.error());
      if (f.value().role.empty()) {  // direct-write process key
        st.overrides[it.key()] = std::move(f.value().value);
        continue;
      }
      const std::string& val = f.value().value.get_ref<const std::string&>();
      const std::string& r = f.value().role;
      if (r == "nozzle") {
        if (req.machine_id) {
          return fail(u1c::ErrorCode::ConflictingOptions,
                      "manifest settings.nozzle: duplicated with request field machine_id");
        }
        st.nozzle = val;
      } else if (r == "process_preset") {
        if (req.process_preset) {
          return fail(u1c::ErrorCode::ConflictingOptions,
                      "manifest settings.process_preset: duplicated with request field process_preset");
        }
        st.process_preset = val;
      } else if (r == "filament_preset") {
        if (req.filament_presets) {
          return fail(u1c::ErrorCode::ConflictingOptions,
                      "manifest settings.filament_preset: duplicated with request field filament_presets");
        }
        st.filament_preset = val;
      } else {  // table/code version mismatch (same message as parse_settings)
        return fail(u1c::ErrorCode::UnknownOption, "manifest settings." + it.key() + ": unknown slot " + r);
      }
    }
  }
  return st;
}

// ---- Layout: scene → Scene scene tree + ready meshes ---------------------------------------

struct Layout {
  Scene sc;                      // assets resource table + nodes top-level
                                 // forest (top-level leaves and root groups
                                 // interleave in item order — at expansion
                                 // time leaves sit after all root groups in
                                 // resource order, order unchanged)
  std::vector<Mesh> meshes;      // parallel to sc.assets (degenerates filtered, float-ready)
  std::vector<size_t> dropped;   // degenerate triangle counts (into the report and mesh_stat)
};

Result<Layout> build_layout(const SrcScene& scene, const std::vector<FlatItem>& items,
                            const ThreemfOptions& req) {
  using Key = std::pair<std::string, std::string>;  // (file, oid)

  // Per-item leaf key order (determines model registration order = naming/UUID derivation order)
  std::vector<std::vector<Key>> item_keys;
  item_keys.reserve(items.size());
  std::map<Key, size_t> model_ix;
  std::vector<Key> keys;
  for (const FlatItem& fi : items) {
    std::vector<Key> ks;
    ks.reserve(fi.parts.size());
    for (const PartRef& p : fi.parts) {
      Key k{p.file, p.oid};
      if (!model_ix.count(k)) {
        model_ix[k] = keys.size();
        keys.push_back(k);
      }
      ks.push_back(k);
    }
    item_keys.push_back(std::move(ks));
  }
  // Per-key global instance count (the criterion for standalone model vs assembly)
  std::vector<size_t> inst(keys.size(), 0);
  for (const auto& ks : item_keys)
    for (const Key& k : ks) ++inst[model_ix.at(k)];

  Layout lay;
  lay.sc.unit = "millimeter";  // already normalized during parsing
  lay.meshes.resize(keys.size());
  lay.dropped.assign(keys.size(), 0);
  std::set<std::string> used_names;
  auto model_base_name = [&](const Key& k) {
    const GObject& obj = scene.files.at(k.first).objects.at(k.second);
    return sanitize_name(obj.name, "object_" + k.second);
  };
  for (size_t i = 0; i < keys.size(); ++i) {
    AssetEntry e;
    e.name = unique_name(model_base_name(keys[i]), used_names);
    e.color = "#808080";  // v1 fixed gray (material-to-color mapping is a later item)
    lay.sc.assets.push_back(std::move(e));

    // Geometry readiness: double→float + degenerate-triple filtering (semantics aligned with mesh.cpp)
    const GMesh& gm = scene.files.at(keys[i].first).objects.at(keys[i].second).mesh;
    Mesh& mm = lay.meshes[i];
    mm.pos.reserve(gm.pos.size());
    for (double v : gm.pos) {
      float f = static_cast<float>(v);
      if (!std::isfinite(f)) {
        return fail(u1c::ErrorCode::InvalidGeometry, "vertex coordinate out of float range: " + fmt::g(v) + " (" +
                                                         keys[i].first + " object " + keys[i].second + ")");
      }
      mm.pos.push_back(f);
    }
    mm.idx.reserve(gm.idx.size());
    size_t kept = 0;
    for (size_t t = 0; t + 2 < gm.idx.size(); t += 3) {
      uint32_t a = gm.idx[t], b = gm.idx[t + 1], c = gm.idx[t + 2];
      if (a != b && b != c && a != c) {  // 3MF MUST: v1/v2/v3 mutually distinct
        mm.idx.push_back(a);
        mm.idx.push_back(b);
        mm.idx.push_back(c);
        ++kept;
      } else {
        ++lay.dropped[i];  // into the report (models[].dropped_degenerate); vertex count not needed
      }
    }
    if (kept == 0) {
      return fail(u1c::ErrorCode::EmptyModel,
                  "object id=" + keys[i].second + " (" + keys[i].first + ") has no valid triangles (all degenerate)");
    }
  }

  // Per-item placement: a single part with a single global instance → a
  // top-level leaf (standalone model, world transform taken directly via
  // xf.raw); otherwise an identity container group (all members carry xf.raw
  // world transforms — the hierarchy collapses into per-member accumulated
  // transforms, the container itself stays identity). Resources shared across
  // items → the core emits v1 consistency warnings per the "first-declared
  // parent wins" semantics
  lay.sc.emit_parent_warnings = true;
  for (size_t i = 0; i < items.size(); ++i) {
    const std::vector<Key>& ks = item_keys[i];
    if (ks.empty()) continue;
    bool single = ks.size() == 1 && inst[model_ix.at(ks[0])] == 1;
    if (single) {
      TreeNode leaf;
      leaf.resource = model_ix.at(ks[0]);
      leaf.xf.raw = true;
      std::copy(items[i].parts[0].world, items[i].parts[0].world + 12, leaf.xf.rm);
      lay.sc.nodes.push_back(std::move(leaf));
      continue;
    }
    TreeNode grp;
    grp.name = unique_name(
        sanitize_name(items[i].root_name, "object_" + items[i].parts[0].oid), used_names);
    grp.children.resize(ks.size());
    for (size_t j = 0; j < ks.size(); ++j) {
      grp.children[j].resource = model_ix.at(ks[j]);
      grp.children[j].xf.raw = true;
      std::copy(items[i].parts[j].world, items[i].parts[j].world + 12,
                grp.children[j].xf.rm);
    }
    lay.sc.nodes.push_back(std::move(grp));
  }

  Result<Settings> st = map_settings(req);
  if (!st) return fail(st.error());
  lay.sc.settings = std::move(st.value());
  return lay;
}

}  // namespace

Result<Json> convert_generic(const ThreemfOptions& req, const ThreemfDoc& doc, const ThreemfOutput& output) {
  std::vector<std::string> warnings;
  if (req.conversion_mode != CraftMode::System)
    warnings.push_back("conversion_mode has no effect on a generic 3MF (source has no process settings)");
  SrcScene scene;
  Result<std::string> root_r =
      find_root_model(doc.get_text("_rels/.rels"), [&](const std::string& name) { return doc.has(name); });
  if (!root_r) return fail(root_r.error());
  scene.root = std::move(root_r.value());

  std::set<std::pair<std::string, std::string>> visited;
  Result<std::vector<FlatItem>> flat_r = flatten_items(doc, scene, warnings, visited);
  if (!flat_r) return fail(flat_r.error());
  std::vector<FlatItem> items = std::move(flat_r.value());

  // Summary warning for objects not reachable from build (incl. dead objects
  // in referenced files) (containers passed through count as reachable)
  size_t unreachable = 0;
  for (const auto& [entry, f] : scene.files) {
    (void)entry;
    for (const auto& [oid, obj] : f.objects) {
      (void)obj;
      if (!visited.count({entry, oid})) ++unreachable;
    }
  }
  if (unreachable)
    warnings.push_back(std::to_string(unreachable) +
                       " objects are not referenced by build and were ignored");

  Result<Layout> lay_r = build_layout(scene, items, req);
  if (!lay_r) return fail(lay_r.error());
  Layout lay = std::move(lay_r.value());
  // Source Core thumbnail carried over byte-for-byte (Metadata/plate_1.png;
  // none → zero-thumbnail output)
  if (std::optional<std::string> thumb = find_thumbnail(doc))
    lay.sc.plate_thumbnail_png = std::move(*thumb);

  auto load_mesh = [&](size_t i) -> Result<ParsedStl> {
    ParsedStl p;
    p.binary = false;
    p.bytes = 0;  // The in-memory-mode report lacks these two keys; carrier completeness only
    p.mesh = std::move(lay.meshes[i]);
    p.dropped_degenerate = lay.dropped[i];
    return p;
  };
  Result<Json> rep = assemble(lay.sc, output, load_mesh, std::string(), req.template_path, req.rules_path);
  if (!rep) return fail(rep.error());
  // Appended at the tail: parse warnings merged in + mode marker (the host
  // discriminates on the mode key; the migration report lacks this key; the
  // parent-consistency family is emitted by check_scene at the head of rep,
  // before the parse warnings — v1 ordering)
  for (const std::string& w : warnings) rep.value()["warnings"].push_back(w);
  rep.value()["mode"] = "generic";
  return rep;
}

}  // namespace u1c::conv::detail

namespace u1c::conv::detail {
namespace {

/** @return Whether project settings identify a legacy Snapmaker producer. */
bool legacy_snapmaker(const Json& config) {
  const auto printer = config.find("printer_model");
  const auto mixed = config.find("mixed_filament_definitions");
  const auto colour = config.find("filament_colour_mode");
  return printer != config.end() && printer->is_string() && printer->get<std::string>().rfind("Snapmaker ", 0) == 0 &&
         mixed != config.end() && mixed->is_string() && colour != config.end() && colour->is_array();
}

/** @return Legacy Snapmaker identification from a project settings entry. */
Result<bool> infer_legacy_snapmaker(std::string_view settings) {
  const auto config = Json::parse(settings, nullptr, false);
  if (config.is_discarded()) {
    return fail(ErrorCode::MalformedInput, std::string("entry ") + PROJECT_SETTINGS + " is not valid JSON");
  }
  return legacy_snapmaker(config);
}

/** @return Source producer identified from root model metadata and optional legacy settings. */
template <class InferLegacy>
Result<ThreemfProbe> probe_model_bytes(std::string_view model, SourceForm form, InferLegacy infer_legacy) {
  ThreemfProbe probe;
  probe.form = form;
  pugi::xml_document xml;
  if (!xml.load_buffer(model.data(), model.size())) {
    return fail(u1c::ErrorCode::MalformedInput, "invalid 3MF root model XML");
  }

  bool orca = false;
  for (auto node : xml.document_element().children()) {
    const char* name = node.name();
    const char* colon = std::strrchr(name, ':');
    if (std::strcmp(colon ? colon + 1 : name, "metadata") != 0) {
      continue;
    }
    const std::string key = node.attribute("name").value();
    if (key == "Application") {
      probe.application = text::py_strip(node.child_value());
    } else if (key == "OrcaSlicer") {
      orca = true;
    }
  }

  const auto starts = [&](const char* prefix) { return probe.application.rfind(prefix, 0) == 0; };
  if (starts("Snapmaker_Orca-")) {
    probe.slicer = SourceSlicer::SnapmakerOrca;
  } else if (starts("Creality_Print")) {
    probe.slicer = SourceSlicer::Creality;
  } else if (starts("OrcaSlicer-") || orca) {
    probe.slicer = SourceSlicer::OrcaSlicer;
  } else if (starts("BambuStudio-")) {
    probe.slicer = SourceSlicer::BambuStudio;

    if (probe.form == SourceForm::Project) {
      auto inferred = infer_legacy();
      if (!inferred) {
        return fail(inferred.error());
      }
      if (inferred.value()) {
        probe.slicer = SourceSlicer::SnapmakerOrca;
        probe.slicer_inferred = true;
      }
    }
  }
  return probe;
}

/** @brief Classify a 3MF using entry names and the metadata read from them. */
template <class HasEntry, class ReadEntry>
Result<ThreemfProbe> probe_entries(HasEntry has_entry, ReadEntry read_entry) {
  return guarded([&]() -> Result<ThreemfProbe> {
    const auto form = has_entry(PROJECT_SETTINGS) ? SourceForm::Project : SourceForm::GenericModel;

    auto rels = read_entry("_rels/.rels");
    if (!rels) {
      return fail(rels.error());
    }
    auto root = find_root_model(rels.value(), has_entry);
    if (!root) {
      return fail(root.error());
    }

    auto model_entry = read_entry(root.value());
    if (!model_entry) {
      return fail(model_entry.error());
    }
    const auto* model = model_entry.value();
    if (!model) {
      return fail(u1c::ErrorCode::Required3mfEntryMissing, "3MF root model entry missing: " + root.value());
    }

    return probe_model_bytes(*model, form, [&]() -> Result<bool> {
      auto settings = read_entry(PROJECT_SETTINGS);
      if (!settings) {
        return fail(settings.error());
      }
      return infer_legacy_snapmaker(*settings.value());
    });
  });
}

}  // namespace

Result<ThreemfProbe> probe_project_model(std::string_view model, const Json& project_settings) {
  return probe_model_bytes(model, SourceForm::Project,
                           [&]() -> Result<bool> { return legacy_snapmaker(project_settings); });
}

Result<ThreemfProbe> probe_document(const ThreemfDoc& doc) {
  return probe_entries([&](const std::string& name) { return doc.has(name); },
                       [&](const std::string& name) -> Result<const std::string*> { return doc.get_text(name); });
}

}  // namespace u1c::conv::detail

namespace u1c::conv {

Result<ThreemfProbe> probe_project(std::string_view root_model, std::string_view project_settings) {
  return guarded([&] {
    return detail::probe_model_bytes(root_model, SourceForm::Project,
                                     [&] { return detail::infer_legacy_snapmaker(project_settings); });
  });
}

Result<ThreemfProbe> probe_3mf(const std::string& path) {
  return guarded([&]() -> Result<ThreemfProbe> {
    auto zip = ThreemfZipReader::open(path);
    if (!zip) {
      return fail(zip.error());
    }
    const auto& reader = zip.value();
    const auto has_entry = [&](const std::string& name) { return reader.has(name); };
    // A read's payload is valid until the next entry is requested.
    std::string payload;
    return detail::probe_entries(has_entry, [&](const std::string& name) -> Result<const std::string*> {
      if (!has_entry(name)) {
        return static_cast<const std::string*>(nullptr);
      }
      auto entry = reader.read(name);
      if (!entry) {
        return fail(entry.error());
      }
      payload = std::move(entry.value());
      return &payload;
    });
  });
}

}  // namespace u1c::conv
