// Assembly core internal header (conv::detail): data model and entry points
// of the "part collection -> Orca project 3MF" assembly pipeline. Shared by
// the upstream front ends -- stl/stl.cpp (manifest file version + in-memory
// bytes version stl_to_3mf_buffer), mesh/mesh.cpp (in-memory indexed meshes),
// glb/glb.cpp and threemf/generic.cpp (build the scene tree directly); later
// format converters (obj etc.) likewise only do parsing on top of this layer
// (file face, or SceneNode in-memory face). The protocol's public face is in
// include/u1c/converters.hpp.
//
// Scene (assets asset table + nodes top-level forest) is the assembly request
// model -- assemble consumes the scene tree directly; the public SceneNode
// hierarchy is validated and converted in by scene_from_nodes in this header.
// assemble is decoupled from the geometry source: load_mesh(i) produces the
// mesh of the i-th asset, and file IO converges in each upstream entry point.
//
// The error message text of the shared validation leaves
// (bad/ends_with/is_hex6_color/known_unit/reject_unknown/parse_settings) is
// an API face (the manifest path and the in-memory mesh path are
// verbatim-identical, asserted verbatim by e2e) -- relocation/rewriting must
// keep the bytes unchanged.
#pragma once

#include <cmath>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "base/threemf.h"
#include "u1c/converters.hpp"
#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::conv::detail {

[[nodiscard]] inline Fail bad(const std::string& path, ErrorCode code, const std::string& msg) {
  return fail(code, "manifest " + path + ": " + msg);
}

inline bool ends_with(const std::string& s, const char* suffix) {
  size_t n = std::strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

inline bool is_hex6_color(const std::string& c) {
  if (c.size() != 7 || c[0] != '#') return false;
  for (size_t i = 1; i < 7; ++i) {
    char h = c[i];
    bool ok = (h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F');
    if (!ok) return false;
  }
  return true;
}

inline bool valid_object_name(const std::string& s) {
  if (s.empty()) return false;
  for (char ch : s) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' ||
        ch == '\\' || ch == '|' || ch == '?' || ch == '*')
      return false;
  }
  return true;
}

inline bool known_unit(const std::string& s) {
  return s == "micron" || s == "millimeter" || s == "centimeter" ||
         s == "inch" || s == "foot" || s == "meter";
}

[[nodiscard]] inline Result<void> reject_unknown(const Json& obj,
                                                 std::initializer_list<const char*> allowed,
                                                 const std::string& path) {
  for (auto it = obj.begin(); it != obj.end(); ++it) {
    bool known = false;
    for (const char* k : allowed)
      if (it.key() == k) known = true;
    if (!known) {
      return bad(path, u1c::ErrorCode::UnknownOption, "unknown field " + it.key());
    }
  }
  return {};
}

constexpr double kPi = 3.14159265358979323846;

struct Xf {
  double t[3] = {0, 0, 0};
  double r[3] = {0, 0, 0};
  double s[3] = {1, 1, 1};
  bool raw = false;
  double rm[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

  void mat12(double out[12]) const {
    if (raw) {
      std::memcpy(out, rm, sizeof rm);
      return;
    }
    double rx = rad(r[0]), ry = rad(r[1]), rz = rad(r[2]);
    double cx = std::cos(rx), sx = std::sin(rx);
    double cy = std::cos(ry), sy = std::sin(ry);
    double cz = std::cos(rz), sz = std::sin(rz);
    const double mrx[3][3] = {{1, 0, 0}, {0, cx, sx}, {0, -sx, cx}};
    const double mry[3][3] = {{cy, 0, -sy}, {0, 1, 0}, {sy, 0, cy}};
    const double mrz[3][3] = {{cz, sz, 0}, {-sz, cz, 0}, {0, 0, 1}};
    double rot[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (int step = 0; step < 3; ++step) {
      const double (&mm)[3][3] = step == 0 ? mrx : (step == 1 ? mry : mrz);
      double nxt[3][3];
      for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
          double v = 0;
          for (int k = 0; k < 3; ++k) v += rot[i][k] * mm[k][j];
          nxt[i][j] = v;
        }
      std::memcpy(rot, nxt, sizeof rot);
    }
    for (int i = 0; i < 3; ++i) {
      for (int j = 0; j < 3; ++j) out[i * 3 + j] = rot[i][j] * s[i];
      out[9 + i] = t[i];
    }
  }

 private:
  static double rad(double deg) { return deg * kPi / 180.0; }
};

inline void mul12(const double a[12], const double b[12], double out[12]) {
  double r[12];
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      double v = 0;
      for (int k = 0; k < 3; ++k) v += a[i * 3 + k] * b[k * 3 + j];
      r[i * 3 + j] = v;
    }
  for (int j = 0; j < 3; ++j) {
    double tv = b[9 + j];
    for (int k = 0; k < 3; ++k) tv += a[9 + k] * b[k * 3 + j];
    r[9 + j] = tv;
  }
  std::memcpy(out, r, sizeof r);
}

struct Settings {
  std::string nozzle = "0.4";
  std::string filament_preset = "Generic PLA";
  std::string process_preset;
  Json process_config = Json::object();  // Host baseline; not a final override.
  std::map<std::string, Json> overrides;
  std::optional<Json> space_info;
};

struct TreeNode {
  std::string name;
  std::optional<size_t> resource;
  Xf xf;
  int plate = 0;
  Json property = Json::object();
  std::vector<TreeNode> children;
};

struct AssetEntry {
  std::string name;
  std::string color;
  std::vector<uint8_t> tri_paint;
  int paint_default = -1;
};

struct Scene {
  std::string unit = "millimeter";
  std::string output;
  std::vector<AssetEntry> assets;
  std::vector<TreeNode> nodes;
  Settings settings;
  int max_colors = 0;
  std::string plate_thumbnail_png;
  std::vector<std::string> paint_palette;
  bool emit_parent_warnings = false;
};

struct Mesh {
  std::vector<float> pos;
  std::vector<uint32_t> idx;
};

struct ParsedStl {
  Mesh mesh;
  bool binary = true;
  size_t bytes = 0;
  size_t dropped_degenerate = 0;
};

/** 1-based extruder slot -> paint_color attribute value; "" on out-of-range. */
std::string paint_color_of(int slot_1based);

/** Inverse of paint_color_of for the whole-triangle form; 0 = not decodable. */
int parse_paint_color(const std::string& hex);

Result<Settings> parse_settings(const Json& sj);

/**
 * Printable volume of the machine variant selected by a nozzle diameter.
 * @param size out: X/Y/Z extent in mm (untouched on failure)
 * @return false when printable_area/printable_height is missing or unparseable
 */
Result<bool> printable_volume_of(const std::string& nozzle, double size[3]);

struct SettingsField {
  std::string role;
  Json value;
};
Result<SettingsField> parse_settings_field(const std::string& key, const Json& v);

Result<void> parse_node_property(const std::string& key, const Json& v,
                               const std::string& path);

inline Xf to_xf(const MeshTransform& t) {
  Xf xf;
  for (int i = 0; i < 3; ++i) {
    xf.t[i] = t.translation[i];
    xf.r[i] = t.rotation[i];
    xf.s[i] = t.scale[i];
  }
  return xf;
}

inline MeshTransform to_mesh_transform(const Xf& xf) {
  MeshTransform t;
  for (int i = 0; i < 3; ++i) {
    t.translation[i] = xf.t[i];
    t.rotation[i] = xf.r[i];
    t.scale[i] = xf.s[i];
  }
  return t;
}

inline Result<void> check_finite_tf(const MeshTransform& t, const std::string& where) {
  const double* arrs[3] = {t.translation, t.rotation, t.scale};
  for (const double* arr : arrs)
    for (int i = 0; i < 3; ++i)
      if (!std::isfinite(arr[i])) {
        return fail(u1c::ErrorCode::InvalidTransform, where + ".transform: transform values must be finite (NaN/Inf)");
      }
  return {};
}

/**
 * SceneNode hierarchy -> Scene.nodes top-level forest (validation + copy-in).
 * @param sc        target scene (assets etc. already built; this function only appends nodes)
 * @param nodes     public scene nodes (top-level forest)
 * @param res_count asset table length (domain of resource indices)
 * @param res_label asset table name ("meshes"/"assets", goes into error messages)
 * @return empty = success; failure = InvalidArgument (paths anchored at nodes[...])
 */
inline Result<void> scene_from_nodes(Scene& sc, const std::vector<SceneNode>& nodes,
                                     size_t res_count, const std::string& res_label) {
  sc.emit_parent_warnings = true;
  std::vector<size_t> top_leaf;
  std::vector<size_t> group_refs;
  std::vector<std::string> group_names;
  size_t group_seq = 0;
  std::function<Result<void>(const SceneNode&, const std::string&, int, TreeNode&)> walk =
      [&](const SceneNode& n, const std::string& where, int depth, TreeNode& out) -> Result<void> {
    if (depth > 32) {
      return fail(u1c::ErrorCode::SceneLimitExceeded, where + ": hierarchy too deep (> 32)");
    }
    int plate = n.plate ? static_cast<int>(*n.plate) : 0;
    if (plate < 0) {
      return fail(u1c::ErrorCode::InvalidSceneStructure,
                  where + ".plate: must be an integer >=1 (0 = unset = plate 1)");
    }
    bool has_res = n.resource.has_value();
    bool has_children = !n.children.empty();
    if (!has_res && !has_children) {
      return fail(u1c::ErrorCode::InvalidSceneStructure, where + ": node must reference resource or contain children");
    }
    if (has_res && *n.resource >= res_count) {
      return fail(u1c::ErrorCode::InvalidSceneStructure,
                  where + ".resource: index out of range (" + res_label + " count " + std::to_string(res_count) + ")");
    }
    if (has_res && !has_children && !n.name.empty()) {
      return fail(
          u1c::ErrorCode::InvalidSceneStructure,
          where + ".name: leaf nodes do not carry a name (object name is taken from " + res_label + "[resource].name)");
    }
    if (Result<void> ok = check_finite_tf(n.transform, where); !ok)
      return fail(ok.error());
    out.xf = to_xf(n.transform);
    out.plate = plate;
    out.property = n.property;
    if (!has_children) {
      out.resource = n.resource;
      if (depth == 0) {
        top_leaf.push_back(*n.resource);
      } else {
        group_refs.push_back(*n.resource);
      }
      return {};
    }
    out.name = n.name.empty() ? "assembly_" + std::to_string(++group_seq) : n.name;
    if (!valid_object_name(out.name)) {
      return fail(u1c::ErrorCode::InvalidSceneStructure, where +
                                                             ".name: name is empty or contains illegal characters "
                                                             "(control chars and \\ / : * ? \" < > |): " +
                                                             out.name);
    }
    for (const AssetEntry& e : sc.assets)
      if (e.name == out.name) {
        return fail(u1c::ErrorCode::InvalidSceneStructure, res_label + ": duplicate model name: " + out.name);
      }
    for (const std::string& g : group_names)
      if (g == out.name) {
        return fail(u1c::ErrorCode::InvalidSceneStructure, res_label + ": duplicate model name: " + out.name);
      }
    group_names.push_back(out.name);
    if (has_res) {
      out.resource = n.resource;
      group_refs.push_back(*n.resource);
    }
    out.children.resize(n.children.size());
    for (size_t j = 0; j < n.children.size(); ++j) {
      Result<void> ok = walk(n.children[j],
                             where + ".children[" + std::to_string(j) + "]", depth + 1,
                             out.children[j]);
      if (!ok) {
        return fail(ok.error());
      }
    }
    return {};
  };
  sc.nodes.resize(nodes.size());
  for (size_t i = 0; i < nodes.size(); ++i) {
    Result<void> ok = walk(nodes[i], "nodes[" + std::to_string(i) + "]", 0, sc.nodes[i]);
    if (!ok) return fail(ok.error());
  }

  for (size_t i = 0; i < top_leaf.size(); ++i)
    for (size_t j = i + 1; j < top_leaf.size(); ++j)
      if (top_leaf[i] == top_leaf[j]) {
        return fail(u1c::ErrorCode::InvalidSceneStructure,
                    res_label + "[" + std::to_string(top_leaf[i]) + "]: referenced by multiple top-level nodes");
      }
  for (size_t tl : top_leaf)
    for (size_t gr : group_refs)
      if (gr == tl) {
        return fail(u1c::ErrorCode::InvalidSceneStructure,
                    res_label + "[" + std::to_string(tl) + "]: referenced by both a group node and a top-level node");
      }
  return {};
}

/** @return Assembly report after delivery to the selected output destination. */
Result<Json> assemble(const Scene& sc, const ThreemfOutput& output,
                      const std::function<Result<ParsedStl>(size_t i)>& load_mesh, const std::string& source_path,
                      const std::string& template_path = "", const std::string& rules_path = "");

Result<Json> assemble(const Scene& sc, const std::string& out,
                      const std::function<Result<ParsedStl>(size_t i)>& load_mesh,
                      const std::string& source_path,
                      std::vector<uint8_t>* out_buf = nullptr,
                      const std::string& template_path = "",
                      const std::string& rules_path = "");

}
