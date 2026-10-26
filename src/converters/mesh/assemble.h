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

#include "u1c/converters.hpp"
#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::conv::detail {

// ---- Error convenience (structural/semantic violation -> InvalidArgument, message carries the JSON path) ----------
// bad() is a Fail factory: call sites write `if (violation) return bad(path, msg);`

[[nodiscard]] inline Fail bad(const std::string& path, const std::string& msg) {
  return fail(ErrKind::InvalidArgument, "manifest " + path + ": " + msg);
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

// Object name (not file path) validity: rejects control characters, path
// separators and Windows reserved characters (the object file
// 3D/Objects/<stem>.model must be writable to disk; UTF-8 multi-byte names
// are allowed through). Name gate shared by the in-memory input front ends
// (mesh / stl bytes version) -- the message text surfaces through each
// entry's own error sites.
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

// 3MF unit whitelist (same table for the manifest and in-memory mesh paths)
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
    if (!known) return bad(path, "unknown field " + it.key());
  }
  return {};
}

// ---- Assembly request model --------------------------------------------------------------

constexpr double kPi = 3.14159265358979323846;

// transform (manifest translation/rotation/scale -> 3MF 12 elements)
struct Xf {
  double t[3] = {0, 0, 0};  // translation (mm)
  double r[3] = {0, 0, 0};  // Euler angles (degrees, applied in fixed-axis X->Y->Z order)
  double s[3] = {1, 1, 1};  // scale
  // Pass-through of an arbitrary 3MF affine (row-major 4x3, row-vector
  // p'=p*M). When raw=true, t/r/s are ignored -- a source 3MF transform can
  // contain shear/composite rotate-scale that an Euler triple cannot express
  // losslessly. Set only by the generic 3MF front end (threemf/generic.cpp);
  // the manifest JSON protocol does not expose this form; the stl/mesh front
  // ends keep it false forever (zero behavior impact).
  bool raw = false;
  double rm[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

  // 3MF row-major 4x3 (row-vector convention p' = p*M; "A then B" = p*A*B).
  // Manifest semantics "scale first -> rotate around fixed axes X->Y->Z ->
  // translate" => M3x3 = S*Rx*Ry*Rz (each rotation matrix taken in row-vector
  // form = transpose of the textbook column-vector form); the last row is
  // the translation.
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
    for (int step = 0; step < 3; ++step) {  // rot = rot * (mrx|mry|mrz)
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
    for (int i = 0; i < 3; ++i) {  // row i further multiplied by diagonal S (row scaling)
      for (int j = 0; j < 3; ++j) out[i * 3 + j] = rot[i][j] * s[i];
      out[9 + i] = t[i];
    }
  }

 private:
  static double rad(double deg) { return deg * kPi / 180.0; }
};

// Row-vector 12-element composition: out = a*b (a then b; p'=p*M convention,
// p*(a*b)=(p*a)*b). out may alias a/b. Used for the accumulated transform of
// component tree expansion (generic front end); expand_scene in assemble.cpp
// uses the same implementation.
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
  std::string nozzle = "0.4";                  // nozzle diameter tier (machine variant)
  std::string filament_preset = "Generic PLA"; // filament preset (snapshot profile name)
  std::string process_preset;                  // empty -> 0.20mm Standard -> machine default profile
  // Whitelisted process keys captured flat (any key without a role in the
  // table under settings/options, layer_height included -- key domain and
  // validation are adjudicated by parse_settings_field against the table,
  // same level and same source as the slot keys). Values = the user's
  // verbatim form (validate only, no normalization: string or
  // array-of-string). Empty = none (zero impact on old requests).
  std::map<std::string, Json> overrides;
  // Platform provenance block (settings.space_info:
  // project_id/export_id/extendInfo, not a process key): parse_settings
  // special-cases it, capturing the whole block as a pass-through (it does
  // not go into overrides). Given (including the empty object) -> the
  // assembly packs Metadata/space_info.json; default nullopt writes nothing.
  std::optional<Json> space_info;
};

// ---- Scene tree (face consumed directly by the assembly core) ----------------------------------------------

// Internal scene tree node: hierarchy decoupled from geometry assets (glTF
// node style). The public SceneNode is validated and converted in by
// scene_from_nodes below; the GLB/generic 3MF front ends build it directly
// (the generic 3MF xf.raw affine pass-through is carried here). name is the
// resolved group name (empty name -> the upstream synthesis layer assigns
// assembly_<preorder>).
struct TreeNode {
  std::string name;                // group name; must be empty for leaf nodes
  std::optional<size_t> resource;  // index into Scene.assets; may coexist with children
  Xf xf;                           // relative to the parent; top-level leaf = the standalone model's own transform
  int plate = 0;                   // 1-based; 0 = unset = plate 1; effective only at the top level
  Json property = Json::object();   // per-node properties (top-level leaf/group = object level, in-group leaf =
                                   // part level; nested groups are ignored with a warning; table-level validation
                                   // is in assemble step 3.5, always empty for GLB/generic 3MF)
  std::vector<TreeNode> children;  // nested by value -> structurally acyclic
};

// Scene asset entry: the core consumes only the name (UUID seed/display/
// report) and the color (color clustering); geometry is injected by index
// via the load_mesh(i) callback -- front-end extras such as file paths or
// variant provenance do not enter the core. tri_paint (GLB texture painting
// front end only) carries per kept-triangle palette indices into
// Scene.paint_palette; empty = unpainted (stl/mesh/generic stay byte-stable).
struct AssetEntry {
  std::string name;
  std::string color;
  std::vector<uint8_t> tri_paint;  // per kept triangle -> Scene.paint_palette index
  int paint_default = -1;          // dominant palette index; -1 = no painting
};

// Assembly request (tree form): assets asset table + nodes top-level forest.
// Empty nodes = flat layout (all assets are standalone models with the
// identity transform).
struct Scene {
  std::string unit = "millimeter";
  std::string output;               // empty -> default output.3mf (STL file version only)
  std::vector<AssetEntry> assets;   // >=1; the index is the i of load_mesh(i)
  std::vector<TreeNode> nodes;      // top-level forest
  Settings settings;
  int max_colors = 0;               // set only by the GLB front end (0 = template slot count)
  std::string plate_thumbnail_png;  // set only by the generic 3MF front end
  // Face-paint palette (GLB texture quantization front end only; first-seen
  // #RRGGBB order). AssetEntry.tri_paint indexes into it; entries join the
  // same distinct-color clustering as mesh colors. Empty = no painting
  // anywhere (all downstream paint paths stay gated off).
  std::vector<std::string> paint_palette;
  // When an asset is referenced by multiple groups, check_scene emits
  // supplementary v1 consistency warnings under "first-declared parent wins"
  // semantics (the "children take precedence" family). All current front ends
  // (nodes face / GLB / generic 3MF) set it to true -- output fidelity for
  // the v1 flat-face warning behavior; flat layout / single-group references
  // emit zero warnings and never trigger it.
  bool emit_parent_warnings = false;
};

// ---- Geometry carriers ------------------------------------------------------------------

struct Mesh {
  std::vector<float> pos;    // 3N, vertices in first-appearance order
  std::vector<uint32_t> idx;  // 3T, T = number of kept (non-degenerate) triangles
};

struct ParsedStl {
  Mesh mesh;
  bool binary = true;
  size_t bytes = 0;
  size_t dropped_degenerate = 0;
};

// ---- Orca paint_color encoding (per-triangle face painting) ----------------
// Wire form of the per-<triangle> paint_color attribute in 3D/Objects/*.model
// (Snapmaker Orca reads it via bbs_3mf; missing attribute = state 0 = follow
// the part's extruder). The bitstream (TriangleSelector::serialize) stores
// per unsplit triangle 2 bits yy = split sides (always 0 here) then the
// 1-based extruder state; get_triangle_as_string packs bits LSB-first per
// nibble and prepends each nibble to the string, which folds to a closed
// form: n=1 -> "4", n=2 -> "8", n>=3 -> hex((n-3)%15) + 'F'*((n-3)/15) + "C"
// (anchors: 3->"0C", 17->"EC", 18->"0FC", 32->"EFC"). Encoding bound: 255.

/** 1-based extruder slot -> paint_color attribute value; "" on out-of-range. */
std::string paint_color_of(int slot_1based);

/** Inverse of paint_color_of for the whole-triangle form; 0 = not decodable. */
int parse_paint_color(const std::string& hex);

// ---- Validation leaves (defined in assemble.cpp) ----------------------------------------------

// settings parsing (shared by manifest settings and in-memory mesh/glb
// options): **fully table-driven** -- key domain/slots/types/enums are all
// adjudicated by the asset table rules/orca_override_fields.json (role in
// the table marks the slot keys nozzle/filament_preset/process_preset; no
// role = direct-write process key, layer_height included), zero key names
// hardcoded in code, changing the table changes the surface; failure ->
// err (InvalidArgument; table missing/corrupt -> Io -- passing any settings
// key touches the table)
Result<Settings> parse_settings(const Json& sj);

// Table-driven single-key parsing (a leaf of parse_settings; the two 3mf
// paths reuse the same function, table, and message text): table lookup ->
// role dispatch, **validate only, no normalization** (the kernel requires
// the input to already be the on-disk form -- the Orca preset file JSON
// face is all strings; numbers/booleans are converted by the caller before
// being passed in). Returns {role, value} -- empty role = direct-write
// process key (value = the user's verbatim form: string; vector types may
// also be array-of-string, validated element-wise by the element type);
// non-empty role = slot key (value = non-empty string, the preset profile
// name). Rules: coBool must be "0"/"1", coEnum must hit enum_values, numeric
// types must be parseable (the percent form "80%" is legal as-is),
// coString/unknown type accept any string. Not in the table -> "unknown
// field" (same message text as reject_unknown).
struct SettingsField {
  std::string role;  // empty = direct-write process key
  Json value;        // the user's verbatim form (preset form that passed validation; slot keys are always string)
};
Result<SettingsField> parse_settings_field(const std::string& key, const Json& v);

// Per-node property single-key validation (table-level leaf of
// TreeNode.property, called in assemble step 3.5): key domain = the
// direct-write process keys without a role in the table above -- slot keys
// (project-global quantities) and the reserved key extruder (the extruder is
// derived from model colors) are explicitly rejected; values are scalar
// string only (array forms of vector keys are not supported); scalar rules
// are the same as validate_scalar (validate only, no normalization). path
// is the node path (e.g. "nodes[0].children[1].property.<key>").
Result<void> parse_node_property(const std::string& key, const Json& v,
                               const std::string& path);

// ---- SceneNode -> Scene tree synthesis (shared by in-memory front ends) ---------------------------------

// MeshTransform -> assembly core Xf (t/r/s triples copied verbatim, semantically isomorphic)
inline Xf to_xf(const MeshTransform& t) {
  Xf xf;
  for (int i = 0; i < 3; ++i) {
    xf.t[i] = t.translation[i];
    xf.r[i] = t.rotation[i];
    xf.s[i] = t.scale[i];
  }
  return xf;
}

// Xf -> MeshTransform (reverse companion, triples copied verbatim -- used by
// the stl file version's manifest -> nodes synthesis; round-trips losslessly
// with to_xf (the raw affine form is always false in the stl/mesh front
// ends))
inline MeshTransform to_mesh_transform(const Xf& xf) {
  MeshTransform t;
  for (int i = 0; i < 3; ++i) {
    t.translation[i] = xf.t[i];
    t.rotation[i] = xf.r[i];
    t.scale[i] = xf.s[i];
  }
  return t;
}

// Finiteness of the 9 transform values (checked for both leaves and groups; NaN/Inf would silently produce malformed matrices)
inline Result<void> check_finite_tf(const MeshTransform& t, const std::string& where) {
  const double* arrs[3] = {t.translation, t.rotation, t.scale};
  for (const double* arr : arrs)
    for (int i = 0; i < 3; ++i)
      if (!std::isfinite(arr[i]))
        return fail(ErrKind::InvalidArgument,
                    where + ".transform: transform values must be finite (NaN/Inf)");
  return {};
}

/**
 * SceneNode hierarchy tree -> Scene.nodes top-level forest (validation + copy-in).
 * @param sc        target scene (assets etc. already built by the front end; this function only appends nodes)
 * @param nodes     public scene nodes (top-level forest)
 * @param res_count asset table length (domain of resource indices)
 * @param res_label asset table name ("meshes"/"assets", goes into error messages)
 * @return empty = success; failure = InvalidArgument (message paths anchored at nodes[...])
 *
 * Validation surface: depth <=32, resource out of range, leaf carrying a
 * name, resource/children pick exactly one, transform finiteness, group name
 * validity plus no collision with asset names/previously seen group names,
 * top-level duplicate references and group+top-level mixing (a standalone
 * asset has only one xf slot). Empty nodes = flat layout (zero intervention).
 */
inline Result<void> scene_from_nodes(Scene& sc, const std::vector<SceneNode>& nodes,
                                     size_t res_count, const std::string& res_label) {
  sc.emit_parent_warnings = true;  // nodes face: multiple group references -> the core emits supplementary v1 consistency warnings
  std::vector<size_t> top_leaf;          // assets referenced by top-level leaves (duplicate/mixing detection)
  std::vector<size_t> group_refs;        // assets referenced inside groups (including group-owned)
  std::vector<std::string> group_names;  // preorder group names (cross-group dedup domain)
  size_t group_seq = 0;
  std::function<Result<void>(const SceneNode&, const std::string&, int, TreeNode&)> walk =
      [&](const SceneNode& n, const std::string& where, int depth,
          TreeNode& out) -> Result<void> {
    if (depth > 32)
      return fail(ErrKind::InvalidArgument, where + ": hierarchy too deep (> 32)");
    int plate = n.plate ? static_cast<int>(*n.plate) : 0;
    if (plate < 0)
      return fail(ErrKind::InvalidArgument,
                  where + ".plate: must be an integer >=1 (0 = unset = plate 1)");
    bool has_res = n.resource.has_value();
    bool has_children = !n.children.empty();
    if (!has_res && !has_children)
      return fail(ErrKind::InvalidArgument,
                  where + ": node must reference resource or contain children");
    if (has_res && *n.resource >= res_count)
      return fail(ErrKind::InvalidArgument,
                  where + ".resource: index out of range (" + res_label +
                      " count " + std::to_string(res_count) + ")");
    if (has_res && !has_children && !n.name.empty())
      return fail(ErrKind::InvalidArgument,
                  where + ".name: leaf nodes do not carry a name (object name is taken from " +
                      res_label + "[resource].name)");
    if (Result<void> ok = check_finite_tf(n.transform, where); !ok)
      return fail(ok.error());
    out.xf = to_xf(n.transform);
    out.plate = plate;  // top-level position = effective position; member/nested positions passed through as-is -> core warning surface
    out.property = n.property;
    if (!has_children) {  // leaf: top-level position = the standalone model's own transform
      out.resource = n.resource;
      if (depth == 0) top_leaf.push_back(*n.resource);
      else group_refs.push_back(*n.resource);  // in-group reference (multi-group instances included, mixing-detection domain)
      return {};
    }
    // group node: name resolution (empty name -> assembly_<preorder 1-based,
    // continuous across the forest) + shared uniqueness domain
    out.name = n.name.empty() ? "assembly_" + std::to_string(++group_seq) : n.name;
    if (!valid_object_name(out.name))
      return fail(ErrKind::InvalidArgument,
                  where + ".name: name is empty or contains illegal characters "
                          "(control chars and \\ / : * ? \" < > |): " + out.name);
    for (const AssetEntry& e : sc.assets)
      if (e.name == out.name)
        return fail(ErrKind::InvalidArgument, res_label + ": duplicate model name: " + out.name);
    for (const std::string& g : group_names)
      if (g == out.name)
        return fail(ErrKind::InvalidArgument, res_label + ": duplicate model name: " + out.name);
    group_names.push_back(out.name);
    if (has_res) {  // group with its own asset: the own asset becomes the identity-transform first part (core expansion phase)
      out.resource = n.resource;
      group_refs.push_back(*n.resource);
    }
    out.children.resize(n.children.size());
    for (size_t j = 0; j < n.children.size(); ++j) {
      Result<void> ok = walk(n.children[j],
                             where + ".children[" + std::to_string(j) + "]", depth + 1,
                             out.children[j]);
      if (!ok) return fail(ok.error());
    }
    return {};
  };
  sc.nodes.resize(nodes.size());
  for (size_t i = 0; i < nodes.size(); ++i) {
    Result<void> ok = walk(nodes[i], "nodes[" + std::to_string(i) + "]", 0, sc.nodes[i]);
    if (!ok) return fail(ok.error());
  }

  // Reference combination check: a standalone asset has only one xf slot --
  // top-level duplicates / group+top-level mixing cannot be expressed, so
  // they error explicitly (multiple in-group references = legal instances,
  // not covered here)
  for (size_t i = 0; i < top_leaf.size(); ++i)
    for (size_t j = i + 1; j < top_leaf.size(); ++j)
      if (top_leaf[i] == top_leaf[j])
        return fail(ErrKind::InvalidArgument,
                    res_label + "[" + std::to_string(top_leaf[i]) +
                        "]: referenced by multiple top-level nodes");
  for (size_t tl : top_leaf)
    for (size_t gr : group_refs)
      if (gr == tl)
        return fail(ErrKind::InvalidArgument,
                    res_label + "[" + std::to_string(tl) +
                        "]: referenced by both a group node and a top-level node");
  return {};
}

// ---- Assembly core (steps 3-9; defined in assemble.cpp) ----------------------------------
// Non-empty source_path = manifest mode (the report carries the source key,
// models rows carry binary/bytes -- STL file exclusive facts); empty =
// in-memory mesh mode. The assemblies key is emitted whenever groups exist
// (same condition in both modes; flat requests do not emit it).
// Non-empty out_buf = in-memory output version: out must be empty, the
// artifact is packed into *out_buf without touching disk (the public
// delivery form conv::ThreemfBuffer's data), and the report's output key is
// set to "<memory>"; empty = on-disk version (doc.save(out)). The two
// dimensions can combine (the stl file version is manifest mode + in-memory
// output -- bytes come from the same source as stl_to_3mf_buffer; the
// caller saves to disk itself and rewrites the output key).
// template_path/rules_path: empty = built-in default assets (the
// template_gen default path for the template / the asset root
// rules/u1_craft_migration.yaml for the rules -- exactly the stl/mesh front
// ends' form); non-empty values pass through to tgen::load_template /
// load_rules (the generic 3MF path carries the Request's selection).
// Failure -> err (validation/asset loading/geometry source callback);
// load_mesh carries its error via the Result channel.
Result<Json> assemble(const Scene& sc, const std::string& out,
                      const std::function<Result<ParsedStl>(size_t i)>& load_mesh,
                      const std::string& source_path,
                      std::vector<uint8_t>* out_buf = nullptr,
                      const std::string& template_path = "",
                      const std::string& rules_path = "");

}  // namespace u1c::conv::detail
