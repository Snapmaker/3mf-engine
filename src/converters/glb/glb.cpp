// GLB (glTF 2.0 binary) → Orca project 3MF assembly conversion front end
// (fourth feature unit u1c_conv_glb). The parsing layer is vendored cgltf
// v1.14 (third_party/cgltf/cgltf.h, MIT); the assembly pipeline is untouched
// — after parsing it calls straight into converters/mesh/assemble.h (the
// same pipeline as stl/mesh). The public protocol surface and mapping
// boundaries are documented in the include/u1c/converters.hpp header
// comment.
//
// ── Five hard points (essential differences from the STL front end)──────────────────────────────────────
//  1. Unit ×1000 + Y-up→Z-up: the synthesized root assembly xf =
//     {r=(90,0,0), s=(1000³)}; vertices keep their glTF values (meters);
//     p·diag(1000)·Rx(90°) maps (x,y,z) to (1000x,−1000z,1000y) mm.
//     Scene.unit is always millimeter.
//  2. Transform decomposition: glTF column-vector convention → this repo's
//     row-vector (Xf::mat12) target = the transpose of the column-major
//     matrix; quaternions go through the matrix path to extract Euler angles
//     (the gimbal-lock branch still round-trips exactly); matrix nodes are
//     decomposed into TRS (shear reports an error, zero scale reports an
//     error, negative det leaves the mirroring in s — never takes |s|).
//  3. Negative scale (mirroring), two-pass method: Pass A DFS censuses each
//     mesh's positive/negative sign instances (doubling as cycle detection
//     and depth cap); Pass B registers variants — for a mesh mixing signs
//     the mirrored instance name gains "_mirrored"; geometry = a verbatim
//     vertex copy + index winding-order flip per triangle (a,c,b).
//  4. Color linear→sRGB: baseColorFactor is linear space, 3MF hex is sRGB;
//     0.5 → #BCBCBC (e2e assertion anchor). Translucency → warning, then an
//     opaque flat color.
//  5. Triangulation: TRIANGLE_STRIP odd/even flip / TRIANGLE_FAN fan; point
//     and line modes are skipped.
//  6. Parameter surface v2: options = the four-key settings (same table and
//     messages as manifest/mesh) + color_overrides overriding material color
//     per mesh (merged scenes repaint the named variant's triangle regions).
//     The part list = the final model names returned by the glb_scan
//     pre-parse (after name-pool dedup / multi-primitive _N / mixed-sign
//     _mirrored suffixes, verbatim identical to conversion-time
//     register_variant — parsing determinism over the same file guarantees
//     the two lists never drift); an unknown part name → InvalidArgument
//     (stale configs must not be silently dropped).
//  7. Texture face painting (Bambu Studio "Multi-Color" texture conversion
//     path): varying texture regions are subdivided to texel scale.
//     Each triangle samples its UV centroid × baseColorFactor ×
//     COLOR_0 in linear space → one scene-wide palette: distinct colors at
//     or below max_colors pass through unchanged; overflow maps to the
//     nearest retained color → AssetEntry.tri_paint → per-triangle
//     paint_color attributes. Fallbacks (undecodable/uri/basisu image, no or
//     mismatched TEXCOORD_0, non-finite values, paint_textures off) keep the
//     flat factor color and the legacy per-material warning verbatim;
//     color_overrides beat painting. Image decode: PNG/JPEG only via the
//     vendored stb_image (image.{h,cpp}); sampling/quantization in
//     paint.{h,cpp}.
//  8. Multi-mesh merging: scenes with more than one placement (meshes/
//     primitives/instances/mirrors) collapse into ONE 3MF model — every
//     occurrence's accumulated transform is baked into a concatenated mesh
//     (a mirror flips the winding), all mesh colors (texture/vertex/flat
//     factor) ride the face-paint palette, and the root assembly xf stays
//     the sole component transform. Single-placement scenes keep the legacy
//     layout (flat factor colors on filament slots, painting off).
//  9. Model sizing: the root assembly also grounds the model (lowest point at
//     Z=0) and applies a uniform factor: options.target_size_mm sets the
//     longest edge; without it, a model exceeding the printable volume is
//     fitted to kDefaultFitMm with a warning, others keep their meter size.
//
// cgltf call sequence (fixed order): magic → cgltf_parse (GLB auto-splits
// chunks, BIN zero-copy) → version/extensions/uri buffer pre-checks →
// cgltf_load_buffers(nullptr) (wires buffers[0].data = the embedded bin) →
// cgltf_validate (validate's sparse index bounds check only takes effect
// after buffer data is wired, so load_buffers must come first). Geometry
// reads: POSITION goes through cgltf_accessor_unpack_floats (built-in
// sparse data application; the values read advances by accessor->stride
// while validate only checks by element size, so the strided bound is
// re-checked by the main flow), indices go through
// cgltf_accessor_read_index (handles uint8/16/32 alike; an index accessor
// carrying sparse reports an explicit error rather than silently corrupting
// data).
#define CGLTF_IMPLEMENTATION
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <algorithm>
#include <cgltf/cgltf.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "components/config_modifier/filament.h"
#include "converters/glb/image.h"
#include "converters/glb/paint.h"
#include "converters/glb/refine.h"
#include "converters/mesh/assemble.h"

#include "u1c/converters.hpp"
#include "u1c/error.hpp"
#include "u1c/result.hpp"
#include "util/fsio.h"
#include "util/text.h"

namespace u1c::conv {
namespace {

using namespace u1c::conv::detail;

// ---- 1. Naming utilities ------------------------------------------------------

// Sanitize into an on-disk-safe object name: control characters and Windows
// reserved characters (\ / : * ? " < > |) are replaced with '_', leading and
// trailing spaces and dots are trimmed, then truncated to 120 bytes (backing
// off to a UTF-8 sequence boundary, never cutting half a character). When
// the sanitized result is empty the caller decides the placeholder name
// (mesh_N / assembly_N).
std::string sanitize_name(const std::string& raw) {
  std::string s = raw;
  for (char& ch : s) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || ch == '\\' || ch == '/' || ch == ':' || ch == '*' ||
        ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|')
      ch = '_';
  }
  size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '.')) ++b;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '.')) --e;
  s = s.substr(b, e - b);
  if (s.size() > 120) {
    size_t cut = 120;
    while (cut > 0 &&
           (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80)  // multibyte trailing byte
      --cut;
    s.resize(cut);
  }
  return s;
}

// Name pool: model names and assembly names share one domain, deduplicated
// case-insensitively (object files land on Windows case-insensitive
// filesystems while assemble's duplicate-name check is case-sensitive — this
// pool is the unified backstop); collisions take _2/_3 suffixes (generated
// names enter the pool too, so later assets with the same literal name never
// collide with a generated name; if a generated name is taken the numbering
// continues). Caller contract: names are already sanitized and non-empty
// before entering the pool.
class NamePool {
 public:
  std::string operator()(const std::string& base) {
    auto [it, inserted] = used_.emplace(lower_key(base), 1);
    if (inserted) return base;
    for (;;) {
      std::string dedup = base + "_" + std::to_string(++it->second);
      if (used_.emplace(lower_key(dedup), 1).second) return dedup;
    }
  }

  /** Free a taken name and its suffix counter (variant retirement at merge). */
  void release(const std::string& name) { used_.erase(lower_key(name)); }

  /** Whether a name is free (would operator() return it verbatim?). */
  bool free(const std::string& name) const { return used_.find(lower_key(name)) == used_.end(); }

 private:
  // Pool key: ASCII-lowercased (the Windows case-insensitive convention)
  static std::string lower_key(const std::string& base) {
    std::string key;
    key.reserve(base.size());
    for (char ch : base)
      key.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch);
    return key;
  }
  std::unordered_map<std::string, size_t> used_;
};

std::string node_desc(const cgltf_node* n) {
  return n->name && *n->name ? "node \"" + std::string(n->name) + "\""
                             : "unnamed node";
}

// cgltf v1.14 has no result→message helper (the assumed cgltf_error_string
// does not exist), so a local layer fills the gap — error messages are an
// API surface and are fixed here
const char* cgltf_reason(cgltf_result r) {
  switch (r) {
    case cgltf_result_success: return "success";
    case cgltf_result_data_too_short: return "data too short";
    case cgltf_result_unknown_format: return "unknown container format";
    case cgltf_result_invalid_json: return "invalid JSON chunk";
    case cgltf_result_invalid_gltf: return "invalid glTF structure";
    case cgltf_result_invalid_options: return "invalid parse options";
    case cgltf_result_file_not_found: return "file not found";
    case cgltf_result_io_error: return "IO error";
    case cgltf_result_out_of_memory: return "out of memory";
    case cgltf_result_legacy_gltf: return "legacy glTF (not 2.0)";
    default: return "unknown error";
  }
}

// ---- 2. Transforms (glTF → assembly core Xf) ---------------------------------
// glTF column vectors p' = M_col·p; this repo's row vectors p' = p·M ⇒ the
// target = M_colᵀ. Euler extraction follows Xf::mat12's element-wise
// expansion of rot = mrx·mry·mrz (the same convention as the assembly core,
// introducing no second algebra).

// Quaternion (xyzw) → row-vector rotation matrix T := R_col(q)ᵀ (q normalized internally)
void quat_to_rowmat(const float q[4], double t[3][3]) {
  double x = q[0], y = q[1], z = q[2], w = q[3];
  double n = std::sqrt(x * x + y * y + z * z + w * w);
  x /= n; y /= n; z /= n; w /= n;
  t[0][0] = 1 - 2 * (y * y + z * z); t[0][1] = 2 * (x * y + w * z); t[0][2] = 2 * (x * z - y * w);
  t[1][0] = 2 * (x * y - w * z);     t[1][1] = 1 - 2 * (x * x + z * z); t[1][2] = 2 * (y * z + x * w);
  t[2][0] = 2 * (x * z + y * w);     t[2][1] = 2 * (y * z - x * w);     t[2][2] = 1 - 2 * (x * x + y * y);
}

// Row-vector rotation matrix → Euler angles (degrees). Unique solution in
// the normal region; |sy|≥1−1e-9 enters the gimbal-lock branch (θz set to
// 0, still round-trips exactly inside the lock — the tests guard this).
void rowmat_to_euler(const double t[3][3], double deg[3]) {
  double sy = -t[0][2];
  if (sy > 1) sy = 1;
  if (sy < -1) sy = -1;
  double rx, rz;
  if (std::fabs(sy) < 1 - 1e-9) {
    rx = std::atan2(t[1][2], t[2][2]);
    rz = std::atan2(t[0][1], t[0][0]);
  } else {
    rx = std::atan2(t[1][0] * sy, t[1][1]);
    rz = 0;
  }
  deg[0] = rx * 180.0 / kPi;
  deg[1] = std::asin(sy) * 180.0 / kPi;
  deg[2] = rz * 180.0 / kPi;
}

struct NodeXf {
  Xf xf;
  int sign = 1;  // sign of the transform determinant (±1; mirroring = negative)
};

// TRS node: t/r/s taken directly (quaternion → Euler); s allows negative
// components (mirroring goes through the two-pass method).
Result<NodeXf> xf_from_trs(const cgltf_node* n, const std::string& where) {
  const float* arrs[3] = {n->translation, n->rotation, n->scale};
  for (const float* arr : arrs) {
    int cnt = arr == n->rotation ? 4 : 3;
    for (int i = 0; i < cnt; ++i)
      if (!std::isfinite(arr[i])) {
        return fail(u1c::ErrorCode::InvalidTransform, where + ": transform values must be finite (NaN/Inf)");
      }
  }
  NodeXf out;
  for (int i = 0; i < 3; ++i) {
    out.xf.t[i] = n->translation[i];
    out.xf.s[i] = n->scale[i];
  }
  if (std::sqrt(std::pow(n->rotation[0], 2) + std::pow(n->rotation[1], 2) + std::pow(n->rotation[2], 2) +
                std::pow(n->rotation[3], 2)) < 1e-12) {
    return fail(u1c::ErrorCode::InvalidTransform, where + ": rotation quaternion has zero magnitude");
  }
  double t[3][3];
  quat_to_rowmat(n->rotation, t);
  rowmat_to_euler(t, out.xf.r);
  double vol = out.xf.s[0] * out.xf.s[1] * out.xf.s[2];
  if (std::fabs(vol) < 1e-12) {
    return fail(u1c::ErrorCode::InvalidTransform, where + ": zero scale (model collapses to nothing)");
  }
  out.sign = vol < 0 ? -1 : 1;
  return out;
}

// matrix node (column-major m[16]): t=(m12,m13,m14); M_row[i][j]=m[4i+j];
// s[i]=‖row i‖; after R is normalized, orthogonality deviation >1e-6 ⇒ shear
// (not expressible as TRS); σ=sign(det R)<0 ⇒ row 0 of R and s[0] are
// negated together (diag(s)·R strictly unchanged, R's det turns positive,
// the mirroring stays in s).
Result<NodeXf> xf_from_matrix(const float m[16], const std::string& where) {
  for (int i = 0; i < 16; ++i)
    if (!std::isfinite(m[i])) {
      return fail(u1c::ErrorCode::InvalidTransform, where + ": transform values must be finite (NaN/Inf)");
    }
  NodeXf out;
  for (int i = 0; i < 3; ++i) out.xf.t[i] = m[12 + i];
  double rows[3][3];
  double r[3][3];
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) rows[i][j] = m[4 * i + j];
    double norm = std::sqrt(rows[i][0] * rows[i][0] + rows[i][1] * rows[i][1] +
                            rows[i][2] * rows[i][2]);
    if (norm < 1e-12) {
      return fail(u1c::ErrorCode::InvalidTransform, where + ": zero scale (model collapses to nothing)");
    }
    out.xf.s[i] = norm;
    for (int j = 0; j < 3; ++j) r[i][j] = rows[i][j] / norm;
  }
  double dev = 0;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      double dot = 0;
      for (int k = 0; k < 3; ++k) dot += r[i][k] * r[j][k];
      double d = std::fabs(dot - (i == j ? 1.0 : 0.0));
      if (d > dev) dev = d;
    }
  if (dev > 1e-6) {
    return fail(u1c::ErrorCode::UnsupportedInputFeature,
                where + ": contains shear (not expressible as TRS), unsupported");
  }
  double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
               r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
               r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
  if (det < 0) {  // mirroring: row 0 of R and s[0] negated together
    for (int j = 0; j < 3; ++j) r[0][j] = -r[0][j];
    out.xf.s[0] = -out.xf.s[0];
  }
  rowmat_to_euler(r, out.xf.r);
  out.sign = det < 0 ? -1 : 1;
  return out;
}

Result<NodeXf> node_xf(const cgltf_node* n, const std::string& where) {
  if (n->has_matrix) return xf_from_matrix(n->matrix, where);  // when matrix and TRS coexist, matrix takes precedence
  return xf_from_trs(n, where);
}

// ---- 3. Materials (baseColorFactor linear → sRGB hex) -------------------------

// f(c) = c≤0.0031308 ? 12.92c : 1.055·c^(1/2.4)−0.055; c is clamped to
// [0,1] first; 0.5 → 188 → #BCBCBC (e2e assertion anchor)
unsigned char linear_to_srgb_byte(double c) {
  if (c < 0) c = 0;
  if (c > 1) c = 1;
  double f = c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
  double b = std::round(255 * f);
  if (b < 0) b = 0;
  if (b > 255) b = 255;
  return static_cast<unsigned char>(b);
}

// ---- 4. Geometry decoding -----------------------------------------------------

struct DecodedPrim {
  std::string color;  // #RRGGBB
  Mesh mesh;          // degenerate triangles already filtered out
  size_t dropped = 0;
  // Face-paint inputs (empty/absent = not paintable; a prim falls back to the
  // flat color with the legacy warning when its texture cannot be consumed)
  std::vector<float> uv;                    // 2N TEXCOORD_0, empty = none/invalid
  std::vector<float> vcolor;                // 3N COLOR_0 linear RGB, empty = none
  double factor[3] = {1, 1, 1};             // baseColorFactor linear (glTF default)
  const cgltf_texture_view* base_tex = nullptr;  // null = untextured
  const cgltf_material* mat = nullptr;      // paint-warning accounting (decode index ≠ raw index)
};

struct DecodedMesh {
  std::string base_name;  // sanitized mesh name (an empty name takes the mesh_N placeholder)
  std::vector<DecodedPrim> prims;  // valid primitives only (point/line or all-degenerate ones skipped with a warning)
};

const char* primitive_mode_name(cgltf_primitive_type t) {
  switch (t) {
    case cgltf_primitive_type_points: return "points";
    case cgltf_primitive_type_lines: return "lines";
    case cgltf_primitive_type_line_loop: return "line loop";
    case cgltf_primitive_type_line_strip: return "line strip";
    default: return "triangles";
  }
}

// Returning nullopt = the primitive is skipped (point/line mode / no valid
// triangles; the warning is already enqueued)
Result<std::optional<DecodedPrim>> decode_primitive(
    const cgltf_primitive* p, std::vector<std::string>& warns,
    const std::string& mesh_label) {
  if (p->type != cgltf_primitive_type_triangles &&
      p->type != cgltf_primitive_type_triangle_strip &&
      p->type != cgltf_primitive_type_triangle_fan) {
    warns.push_back(mesh_label + ": primitive mode is " + primitive_mode_name(p->type) +
                    ", unsupported (triangles only), skipped");
    return std::optional<DecodedPrim>{};
  }
  // POSITION: mandatory for glTF triangle primitives, and this repo supports VEC3/FLOAT only
  const cgltf_accessor* pos_acc = nullptr;
  for (size_t i = 0; i < p->attributes_count; ++i)
    if (p->attributes[i].type == cgltf_attribute_type_position) {
      pos_acc = p->attributes[i].data;
      break;
    }
  if (!pos_acc) {
    return fail(u1c::ErrorCode::InvalidGeometry, mesh_label + ": missing POSITION attribute");
  }
  if (pos_acc->type != cgltf_type_vec3 || pos_acc->component_type != cgltf_component_type_r_32f) {
    return fail(u1c::ErrorCode::UnsupportedInputFeature,
                mesh_label + ": POSITION must be VEC3/FLOAT (5126), other forms are unsupported");
  }
  const size_t nv = pos_acc->count;

  // Vertices: unpack_floats has built-in sparse application and float conversion
  DecodedPrim out;
  out.mesh.pos.resize(3 * nv);
  if (cgltf_accessor_unpack_floats(pos_acc, out.mesh.pos.data(), out.mesh.pos.size()) != out.mesh.pos.size()) {
    return fail(u1c::ErrorCode::InvalidGeometry,
                mesh_label + ": POSITION data loading failed (container data insufficient)");
  }
  for (float v : out.mesh.pos)
    if (!std::isfinite(v)) {
      return fail(u1c::ErrorCode::InvalidGeometry, mesh_label + ": vertex coordinates not finite (NaN/Inf)");
    }

  // Indices: no indices ⇒ synthesize 0..n-1; uint8/16/32 all handled via
  // read_index; an index accessor carrying sparse reports an explicit error
  // (no silently wrong data)
  std::vector<uint32_t> vi;
  if (p->indices) {
    if (p->indices->is_sparse) {
      return fail(u1c::ErrorCode::UnsupportedInputFeature, mesh_label + ": sparse is unsupported on an index accessor");
    }
    const size_t ic = p->indices->count;
    vi.resize(ic);
    for (size_t i = 0; i < ic; ++i) {
      size_t ix = cgltf_accessor_read_index(p->indices, i);
      if (ix >= nv) {
        return fail(u1c::ErrorCode::InvalidGeometry,
                    mesh_label + ": index out of bounds (vertex count " + std::to_string(nv) + ")");
      }
      vi[i] = static_cast<uint32_t>(ix);
    }
  } else {
    vi.resize(nv);
    for (size_t i = 0; i < nv; ++i) vi[i] = static_cast<uint32_t>(i);
  }

  // Triangulation + degenerate filtering (3MF MUST: the three vertices pairwise distinct)
  auto emit_tri = [&](uint32_t a, uint32_t b, uint32_t c) {
    if (a == b || b == c || a == c) {
      ++out.dropped;
      return;
    }
    out.mesh.idx.push_back(a);
    out.mesh.idx.push_back(b);
    out.mesh.idx.push_back(c);
  };
  const size_t ic = vi.size();
  if (p->type == cgltf_primitive_type_triangles) {
    if (ic % 3 != 0) {
      return fail(u1c::ErrorCode::InvalidGeometry, mesh_label + ": TRIANGLES index count is not a multiple of 3");
    }
    for (size_t t = 0; t + 2 < ic; t += 3) emit_tri(vi[t], vi[t + 1], vi[t + 2]);
  } else if (p->type == cgltf_primitive_type_triangle_strip) {
    for (size_t k = 0; k + 2 < ic; ++k)
      if (k % 2 == 0) emit_tri(vi[k], vi[k + 1], vi[k + 2]);
      else emit_tri(vi[k], vi[k + 2], vi[k + 1]);  // flip at odd positions to preserve the winding order
  } else {  // fan
    for (size_t k = 1; k + 1 < ic; ++k) emit_tri(vi[0], vi[k], vi[k + 1]);
  }
  if (out.mesh.idx.empty()) {
    warns.push_back(mesh_label + ": no valid triangles (all degenerate or too few indices), skipped");
    return std::optional<DecodedPrim>{};
  }

  // Material → color (texture/translucency warnings are enqueued by the
  // caller after per-material dedup)
  out.mat = p->material;
  if (!p->material || !p->material->has_pbr_metallic_roughness) {
    out.color = "#808080";
  } else {
    const cgltf_float* f = p->material->pbr_metallic_roughness.base_color_factor;
    char hex[8];
    std::snprintf(hex, sizeof hex, "#%02X%02X%02X", linear_to_srgb_byte(f[0]),
                  linear_to_srgb_byte(f[1]), linear_to_srgb_byte(f[2]));
    out.color = hex;
    for (int i = 0; i < 3; ++i) out.factor[i] = f[i];
    out.base_tex = p->material->pbr_metallic_roughness.base_color_texture.texture
                       ? &p->material->pbr_metallic_roughness.base_color_texture
                       : nullptr;
  }

  // Paint inputs. Any defect (wrong type, count mismatch, short data,
  // non-finite) drops just that input and the prim falls back to the flat
  // color (robustness first — the legacy warning already covers the case)
  const cgltf_accessor* uv_acc = nullptr;
  const cgltf_accessor* col_acc = nullptr;
  for (size_t i = 0; i < p->attributes_count; ++i) {
    if (p->attributes[i].type == cgltf_attribute_type_texcoord &&
        p->attributes[i].index == 0)
      uv_acc = p->attributes[i].data;
    else if (p->attributes[i].type == cgltf_attribute_type_color &&
             p->attributes[i].index == 0)
      col_acc = p->attributes[i].data;
  }
  if (uv_acc && uv_acc->type == cgltf_type_vec2 && uv_acc->count == nv) {
    out.uv.resize(2 * nv);
    if (cgltf_accessor_unpack_floats(uv_acc, out.uv.data(), out.uv.size()) !=
        out.uv.size())
      out.uv.clear();
    else
      for (float t : out.uv)
        if (!std::isfinite(t)) {
          out.uv.clear();
          break;
        }
  }
  if (col_acc &&
      (col_acc->type == cgltf_type_vec3 || col_acc->type == cgltf_type_vec4) &&
      col_acc->count == nv) {
    const size_t nc = col_acc->type == cgltf_type_vec3 ? 3 : 4;  // alpha ignored
    std::vector<float> raw(nc * nv);
    if (cgltf_accessor_unpack_floats(col_acc, raw.data(), raw.size()) != raw.size()) {
      raw.clear();  // short data: drop the input (unpack_floats zero-fills otherwise)
    }
    out.vcolor.resize(3 * nv);
    bool fin = !raw.empty();
    for (size_t i = 0; i < nv && fin; ++i)
      for (int c = 0; c < 3; ++c) {
        float v = raw.empty() ? 0.0f : raw[i * nc + c];
        if (!std::isfinite(v)) fin = false;
        out.vcolor[3 * i + c] = v;
      }
    if (!fin) out.vcolor.clear();
  }
  return std::optional<DecodedPrim>{std::move(out)};
}

// ---- 5. Scene graph → Scene scene tree (two passes) ----------------------------

struct MeshSigns {
  bool has_pos = false;  // an instance with Σ=+1 exists
  bool has_neg = false;  // an instance with Σ=−1 exists (mirrored)
};

struct GlbScene {  // run_glb's decode product (shared by both passes)
  const cgltf_data* d = nullptr;
  std::vector<DecodedMesh> decoded;
  std::vector<MeshSigns> signs;  // per mesh
  Scene sc;  // scene tree built directly: assets resource table (variant registration) + nodes root assembly
  NamePool pool;
  size_t group_seq = 0;  // pre-order counter for unnamed groups (shared with the unnamed root assembly)
  // Node visit count shared by both passes: multi-parent DAGs expand by path
  // (depth/cycle guards cannot stop exponential fan-out), over the limit is
  // rejected
  size_t node_visits = 0;
  // Variant registry: (mesh, valid primitive index) → [positive-instance asset index, negative-instance asset index]
  std::map<std::pair<size_t, size_t>, std::pair<size_t, size_t>> registry;
  std::vector<std::pair<size_t, size_t>> geom_src;  // asset → (mesh, primitive)
  std::vector<bool> geom_flip;                       // asset → mirrored (index winding-order flip)
  // Parse-time baseColorTexture warnings (material → index into the shared
  // warns vector): conversion erases the entries of materials whose texture
  // was actually consumed by face painting; glb_scan keeps them all (the
  // pre-parse surface always reports the raw material approximation)
  std::vector<std::pair<const cgltf_material*, size_t>> tex_warns;
};

// Pass A: sign census (per-instance accumulation Σ=Σ_parent·σ_node) + cycle
// detection + depth/visit caps. A "valid mesh" = one that still has
// primitives after decoding (empty leaves / invalid mesh nodes are silently
// skipped, consistent with Pass B).
constexpr size_t kMaxNodeVisits = 1000000;  // cap shared by the census+emit passes

Result<void> census(const cgltf_node* n, int parent_sign, int depth,
                    GlbScene& s, std::unordered_set<const cgltf_node*>& on_path) {
  if (depth > 32) {
    return fail(u1c::ErrorCode::SceneLimitExceeded, node_desc(n) + ": hierarchy too deep (> 32)");
  }
  if (on_path.count(n)) {
    return fail(u1c::ErrorCode::InvalidSceneStructure, node_desc(n) + ": node circular reference");
  }
  if (++s.node_visits > kMaxNodeVisits) {
    return fail(u1c::ErrorCode::SceneLimitExceeded,
                node_desc(n) + ": node instance count over the limit (" + std::to_string(kMaxNodeVisits) + ")");
  }
  Result<NodeXf> nx = node_xf(n, node_desc(n));
  if (!nx) return fail(nx.error());
  const int sign = parent_sign * nx.value().sign;
  bool has_mesh = n->mesh && !s.decoded[n->mesh - s.d->meshes].prims.empty();
  bool has_children = n->children_count > 0;
  if (!has_mesh && !has_children) return {};  // empty leaf / invalid mesh node
  if (has_mesh) {
    MeshSigns& ms = s.signs[n->mesh - s.d->meshes];
    if (sign > 0) ms.has_pos = true;
    else ms.has_neg = true;
  }
  if (has_children) {
    on_path.insert(n);
    for (size_t i = 0; i < n->children_count; ++i) {
      if (Result<void> ok = census(n->children[i], sign, depth + 1, s, on_path); !ok)
        return fail(ok.error());
    }
    on_path.erase(n);
  }
  return {};
}

// Variant registration: (mesh, primitive, sign) → asset index. Σ=−1 with the
// mesh mixing signs ⇒ the mirrored variant name gains "_mirrored"; purely
// negative uses the base name directly. Mirrored geometry flips the winding
// order at load_mesh.
size_t register_variant(GlbScene& s, size_t mi, size_t pi, int sign) {
  auto key = std::make_pair(mi, pi);
  auto [it, inserted] = s.registry.emplace(key, std::make_pair(SIZE_MAX, SIZE_MAX));
  size_t& slot = sign > 0 ? it->second.first : it->second.second;
  if (slot != SIZE_MAX) return slot;
  const DecodedMesh& dm = s.decoded[mi];
  std::string base = dm.base_name;
  if (dm.prims.size() > 1) base += "_" + std::to_string(pi + 1);
  if (sign < 0 && s.signs[mi].has_pos && s.signs[mi].has_neg) base += "_mirrored";
  AssetEntry e;
  e.name = s.pool(base);
  e.color = dm.prims[pi].color;
  s.sc.assets.push_back(std::move(e));
  slot = s.sc.assets.size() - 1;
  s.geom_src.push_back(key);
  s.geom_flip.push_back(sign < 0);
  return slot;
}

// Pass B: pre-order expansion (multi-parent reuse expands once per
// occurrence, names deduplicated through the pool). A child node's transform
// is written into the child TreeNode.xf (effective on the parent-side edge,
// mirroring mesh.cpp walk — a group's own xf stays identity, the root
// assembly xf is the only place a self-transform takes effect); mesh+children
// coexisting ⇒ the node upgrades to a group (its own primitives become
// identity parts, placed first among children).
Result<std::vector<TreeNode>> emit(const cgltf_node* n, int sign, int depth, GlbScene& s) {
  if (++s.node_visits > kMaxNodeVisits) {
    return fail(u1c::ErrorCode::SceneLimitExceeded,
                node_desc(n) + ": node instance count over the limit (" + std::to_string(kMaxNodeVisits) + ")");
  }
  bool has_mesh = n->mesh && !s.decoded[n->mesh - s.d->meshes].prims.empty();
  bool has_children = n->children_count > 0;
  if (!has_mesh && !has_children) return std::vector<TreeNode>{};
  if (!has_children) {  // leaf: one asset reference per valid primitive (multiple primitives = multiple materials)
    std::vector<TreeNode> leaves;
    leaves.reserve(s.decoded[n->mesh - s.d->meshes].prims.size());
    for (size_t pi = 0; pi < s.decoded[n->mesh - s.d->meshes].prims.size(); ++pi) {
      size_t ix = register_variant(s, n->mesh - s.d->meshes, pi, sign);
      TreeNode leaf;  // xf is written by the parent-side edge (identity by default)
      leaf.resource = ix;
      leaves.push_back(std::move(leaf));
    }
    return leaves;
  }
  // Group node: pre-order slotting (register its own primitives first, then recurse into subtrees — asset registration order = pre-order emit order)
  TreeNode g;
  g.name = n->name && *n->name
               ? s.pool(sanitize_name(n->name))
               : s.pool("assembly_" + std::to_string(++s.group_seq));
  if (has_mesh) {  // a group carrying a mesh: its own primitives become identity-transform parts
    for (size_t pi = 0; pi < s.decoded[n->mesh - s.d->meshes].prims.size(); ++pi) {
      size_t ix = register_variant(s, n->mesh - s.d->meshes, pi, sign);
      TreeNode leaf;
      leaf.resource = ix;
      g.children.push_back(std::move(leaf));
    }
  }
  for (size_t i = 0; i < n->children_count; ++i) {
    const cgltf_node* c = n->children[i];
    Result<NodeXf> cnx = node_xf(c, node_desc(c));
    if (!cnx) return fail(cnx.error());
    Result<std::vector<TreeNode>> subs = emit(c, sign * cnx.value().sign, depth + 1, s);
    if (!subs) return fail(subs.error());
    for (TreeNode& sub : subs.value()) {
      sub.xf = cnx.value().xf;  // the edge transform is written by the parent side
      g.children.push_back(std::move(sub));
    }
  }
  return std::vector<TreeNode>{std::move(g)};
}

// ---- 6. Main flow --------------------------------------------------------------

// RAII: single choke point for the cgltf_data lifetime (no leaks across the
// many early-fail exits)
struct GltfFile {
  cgltf_data* data = nullptr;
  GltfFile() = default;
  GltfFile(const GltfFile&) = delete;
  GltfFile& operator=(const GltfFile&) = delete;
  ~GltfFile() {
    if (data) cgltf_free(data);
  }
};

// Unsupported extensions (geometry compression / texture compression —
// decompression is out of scope for this repo; required ⇒ fail, used ⇒
// warning, then a flat color from the factor / skip)
bool is_unsupported_extension(const char* name) {
  return std::strcmp(name, "KHR_draco_mesh_compression") == 0 ||
         std::strcmp(name, "EXT_meshopt_compression") == 0 ||
         std::strcmp(name, "KHR_texture_basisu") == 0;
}

uint32_t load_le32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;  // GLB byte order is LE; x86/ARM/wasm hosts are all LE
}

// Parsing body (steps 1-11): container → scene graph → the Scene scene tree
// built directly (asset registration complete — naming shares its source
// with conversion / glb_scan, per-part coloring matches the final list). gf
// owns the cgltf_data lifetime (s.d points into it); the warns out-parameter
// collects parse-time warnings (ignored surfaces / material approximations /
// unreferenced meshes). glb_scan stops here; run_glb continues into assembly.
Result<void> parse_glb_scene(const uint8_t* bytes, size_t size, GltfFile& gf,
                             GlbScene& s, std::vector<std::string>& warns) {
  // 1. Container magic ("glTF" LE u32 = 0x46546C67)
  if (size < 12 || load_le32(bytes) != 0x46546C67u) {
    return fail(u1c::ErrorCode::MalformedInput, "glb: not a GLB file (magic mismatch)");
  }

  // 2. Parse (GLB auto-splits chunks, BIN zero-copy pointing into the input)
  cgltf_options opts{};  // type = invalid ⇒ auto-detection
  cgltf_result r = cgltf_parse(&opts, bytes, size, &gf.data);
  if (r != cgltf_result_success) {
    return fail(u1c::ErrorCode::MalformedInput, std::string("GLB parse failed: ") + cgltf_reason(r));
  }
  cgltf_data* d = gf.data;

  // 3. Version (glTF 2.x only)
  if (!d->asset.version || !*d->asset.version) {
    return fail(u1c::ErrorCode::MalformedInput, "missing asset.version (glTF asset declaration)");
  }
  char* end = nullptr;
  long major = std::strtol(d->asset.version, &end, 10);
  if (major != 2) {
    return fail(u1c::ErrorCode::UnsupportedInputVersion,
                std::string("only glTF 2.0 is supported (asset version ") + d->asset.version + ")");
  }

  // 4. Extensions: an unsupported entry in required ⇒ fail; in used ⇒ warning
  for (size_t i = 0; i < d->extensions_required_count; ++i)
    if (is_unsupported_extension(d->extensions_required[i])) {
      return fail(u1c::ErrorCode::UnsupportedInputFeature,
                  std::string("unsupported required extension: ") + d->extensions_required[i] +
                      " (geometry/texture compression is beyond the conversion scope)");
    }
  for (size_t i = 0; i < d->extensions_used_count; ++i)
    if (is_unsupported_extension(d->extensions_used[i]))
      warns.push_back(std::string("unsupported extension ") + d->extensions_used[i] +
                      ", related data ignored");

  // 5. uri buffers (only the GLB embedded BIN chunk is supported; base64/external files are not on the in-memory surface)
  for (size_t i = 0; i < d->buffers_count; ++i)
    if (d->buffers[i].uri) {
      return fail(u1c::ErrorCode::UnsupportedInputFeature,
                  "uri buffers are unsupported (only the GLB embedded BIN chunk is supported): " +
                      std::string(d->buffers[i].uri));
    }

  // 6-7. Embedded data wiring + structural validation (validate's sparse
  // index bounds check only takes effect after buffer data is wired, so
  // load_buffers must come first)
  if ((r = cgltf_load_buffers(&opts, d, nullptr)) != cgltf_result_success) {
    return fail(u1c::ErrorCode::MalformedInput, std::string("GLB data loading failed: ") + cgltf_reason(r));
  }
  if ((r = cgltf_validate(d)) != cgltf_result_success) {
    // After wiring, validate only gives a vague data_too_short for index
    // out-of-bounds — self-check first to emit the precise message with the
    // vertex count (same convention as decode_primitive; read only after the
    // view/buffer bounds prove out)
    if (r == cgltf_result_data_too_short) {
      for (size_t mi = 0; mi < d->meshes_count; ++mi) {
        const cgltf_mesh& m = d->meshes[mi];
        const std::string label =
            "mesh " + (m.name && *m.name ? std::string(m.name)
                                         : "mesh_" + std::to_string(mi));
        for (size_t pi = 0; pi < m.primitives_count; ++pi) {
          const cgltf_primitive& pr = m.primitives[pi];
          const cgltf_accessor* idx = pr.indices;
          if (!idx || idx->is_sparse || !idx->buffer_view) continue;
          const cgltf_buffer_view* v = idx->buffer_view;
          if (!v->buffer || !v->buffer->data) continue;
          cgltf_size need =
              idx->offset + cgltf_component_size(idx->component_type) * idx->count;
          if (v->size < need || v->buffer->size < v->offset + v->size)
            continue;  // some other structural defect — leave it to validate's vague message
          const cgltf_accessor* pos = nullptr;
          for (size_t ai = 0; ai < pr.attributes_count; ++ai)
            if (pr.attributes[ai].type == cgltf_attribute_type_position)
              pos = pr.attributes[ai].data;
          if (!pos) continue;
          cgltf_size bound = cgltf_calc_index_bound(
              const_cast<cgltf_buffer_view*>(v), idx->offset, idx->component_type,
              idx->count);
          if (bound >= pos->count) {
            return fail(u1c::ErrorCode::InvalidGeometry, label + " primitive " + std::to_string(pi) +
                                                             ": index out of bounds (vertex count " +
                                                             std::to_string(pos->count) + ")");
          }
        }
      }
    }
    return fail(u1c::ErrorCode::MalformedInput, std::string("GLB structure validation failed: ") + cgltf_reason(r));
  }

  // 7.5 Sparse values stride pre-check: unpack_floats advances the read
  // pointer by accessor->stride (stride comes from the base view's byteStride
  // and may exceed the element size), while validate only checks the values
  // view by element_size*count — close the strided gap for interleaved
  // layouts, reject on out-of-bounds
  for (size_t i = 0; i < d->accessors_count; ++i) {
    const cgltf_accessor* a = &d->accessors[i];
    if (!a->is_sparse) continue;
    cgltf_size elem = cgltf_calc_size(a->type, a->component_type);
    cgltf_size step = a->stride > elem ? a->stride : elem;
    if (!a->sparse.values_buffer_view ||
        a->sparse.values_buffer_view->size < a->sparse.values_byte_offset + step * a->sparse.count) {
      return fail(u1c::ErrorCode::MalformedInput,
                  "accessors[" + std::to_string(i) +
                      "]: sparse values data insufficient (the view cannot hold a strided read)");
    }
  }

  // 8. Ignored surfaces (one warning per category) + scene checks
  if (d->animations_count)
    warns.push_back("contains " + std::to_string(d->animations_count) + " animations, ignored");
  if (d->skins_count)
    warns.push_back("contains " + std::to_string(d->skins_count) +
                    " skins, converted at bind pose");
  bool has_morph = false;
  for (size_t i = 0; i < d->meshes_count && !has_morph; ++i)
    for (size_t k = 0; k < d->meshes[i].primitives_count && !has_morph; ++k)
      if (d->meshes[i].primitives[k].targets_count) has_morph = true;
  if (has_morph) warns.push_back("contains morph targets, ignored");
  if (d->scenes_count > 1)
    warns.push_back("a total of " + std::to_string(d->scenes_count) + " scenes, only the default scene is converted");
  if (!d->scene || d->scene->nodes_count == 0) {
    return fail(u1c::ErrorCode::EmptyModel, "scene is empty (no default scene or no root nodes)");
  }

  // 9. Per-mesh per-primitive pre-decoding + materials (texture/translucency warnings deduplicated per material)
  s.d = d;
  s.decoded.resize(d->meshes_count);
  s.signs.assign(d->meshes_count, MeshSigns{});
  std::unordered_map<const cgltf_material*, std::string> mat_names;
  for (size_t i = 0; i < d->materials_count; ++i)
    mat_names[&d->materials[i]] = d->materials[i].name && *d->materials[i].name
                                      ? std::string(d->materials[i].name)
                                      : "materials[" + std::to_string(i) + "]";
  std::unordered_set<const cgltf_material*> mat_warned;
  for (size_t mi = 0; mi < d->meshes_count; ++mi) {
    const cgltf_mesh* mesh = &d->meshes[mi];
    s.decoded[mi].base_name = mesh->name && *mesh->name
                                  ? sanitize_name(mesh->name)
                                  : "mesh_" + std::to_string(mi + 1);
    if (s.decoded[mi].base_name.empty())
      s.decoded[mi].base_name = "mesh_" + std::to_string(mi + 1);
    const std::string label = "mesh " + s.decoded[mi].base_name;
    for (size_t pi = 0; pi < mesh->primitives_count; ++pi) {
      const cgltf_primitive* p = &mesh->primitives[pi];
      Result<std::optional<DecodedPrim>> pr =
          decode_primitive(p, warns, label + " primitive " + std::to_string(pi));
      if (!pr) return fail(pr.error());
      if (!pr.value().has_value()) continue;
      // Material approximation warning (at most one per material: texture first, then non-opaque/translucent).
      // Texture warnings are recorded in s.tex_warns so conversion can erase
      // them for materials that got face-painted (glb_scan keeps all)
      if (p->material && mat_names.count(p->material) &&
          !mat_warned.count(p->material) &&
          p->material->has_pbr_metallic_roughness) {
        const auto& pbr = p->material->pbr_metallic_roughness;
        const std::string& mn = mat_names.at(p->material);
        if (pbr.base_color_texture.texture) {
          s.tex_warns.push_back({p->material, warns.size()});
          warns.push_back("material " + mn + " uses a baseColorTexture, approximated by the flat baseColorFactor color");
          mat_warned.insert(p->material);
        } else if (p->material->alpha_mode != cgltf_alpha_mode_opaque ||
                   pbr.base_color_factor[3] < 1.0) {
          warns.push_back("material " + mn + " has transparency, treated as opaque");
          mat_warned.insert(p->material);
        }
      }
      s.decoded[mi].prims.push_back(std::move(pr.value()).value());
    }
    if (s.decoded[mi].prims.empty())
      warns.push_back(label + ": no valid primitives, the whole mesh is skipped");
  }

  // 10. Pass A: sign census + cycle/depth detection
  {
    std::unordered_set<const cgltf_node*> on_path;
    for (size_t i = 0; i < d->scene->nodes_count; ++i)
      if (Result<void> ok = census(d->scene->nodes[i], 1, 0, s, on_path); !ok)
        return fail(ok.error());
  }
  for (size_t mi = 0; mi < d->meshes_count; ++mi)
    if (!s.decoded[mi].prims.empty() && !s.signs[mi].has_pos && !s.signs[mi].has_neg)
      warns.push_back("mesh " + s.decoded[mi].base_name + " is not referenced by the scene, not placed on a plate");

  // 11. Pass B: synthesize the root assembly (unit ×1000 + Y-up→Z-up) + pre-order expansion
  s.sc.unit = "millimeter";  // vertices keep their glTF values (meters), the root assembly performs the mm conversion
  // An asset referenced by multiple groups → the core emits the v1 consistency warnings under "first-declared parent wins" semantics
  s.sc.emit_parent_warnings = true;
  std::string root_name = d->scene->name && *d->scene->name
                              ? s.pool(sanitize_name(d->scene->name))
                              : s.pool("assembly_" + std::to_string(++s.group_seq));
  Xf root_xf;  // (x,y,z)·diag(1000)·Rx(90°) = (1000x,−1000z,1000y) mm
  root_xf.r[0] = 90;
  root_xf.s[0] = root_xf.s[1] = root_xf.s[2] = 1000;
  TreeNode root;
  root.name = root_name;
  root.xf = root_xf;
  for (size_t i = 0; i < d->scene->nodes_count; ++i) {
    const cgltf_node* c = d->scene->nodes[i];
    Result<NodeXf> cnx = node_xf(c, node_desc(c));
    if (!cnx) return fail(cnx.error());
    Result<std::vector<TreeNode>> subs = emit(c, cnx.value().sign, 0, s);
    if (!subs) return fail(subs.error());
    for (TreeNode& sub : subs.value()) {
      sub.xf = cnx.value().xf;  // the edge transform is written by the parent side
      root.children.push_back(std::move(sub));
    }
  }
  s.sc.nodes.push_back(std::move(root));
  if (s.sc.assets.empty()) {
    return fail(u1c::ErrorCode::EmptyModel,
                "scene is empty (no valid geometry: all primitives skipped or unreferenced)");
  }
  return {};
}

// One variant occurrence: asset + accumulated edge matrix (row-vector
// p'=p*M, glTF meter space; the root assembly xf stays out — it remains the
// sole component transform of the merged part).
struct PartPlacement {
  size_t asset = 0;
  double m[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
};

// ---- 5.5 Texture face painting ------------------------------------------------
//
// After conforming texture subdivision, sample the UV centroid, multiplied
// by baseColorFactor and interpolated COLOR_0 in linear space. Untextured
// vertex colors retain their four-point mean. One scene-wide palette collects all
// triangles: retain up to max_colors distinct entries, in first-seen traversal order;
// map overflow to the nearest retained color. AssetEntry
// tri_paint then carries the palette index per kept triangle (mirrored
// variants share it — the winding-order flip keeps the triangle order).
// Returns the (mesh, decoded-prim) pairs whose baseColorTexture was actually
// consumed (their parse-time warnings get erased by the caller).

/** Dominant palette index (most frequent; smallest index wins ties); -1 = empty. */
int dominant_index(const std::vector<uint8_t>& tp, size_t palette_size) {
  if (tp.empty()) return -1;
  std::vector<int> cnt(palette_size, 0);
  for (uint8_t v : tp)
    if (v < palette_size) ++cnt[v];
  size_t best = 0;
  for (size_t i = 1; i < cnt.size(); ++i)
    if (cnt[i] > cnt[best]) best = i;
  return static_cast<int>(best);
}

// textures_enabled=false skips texture sampling only (vertex-color and flat
// sampling stay on — merging needs every triangle painted); paint_flat=true
// paints flat-factor primitives too (the merged single part has no per-part
// slot colors to fall back on).
Result<std::set<std::pair<size_t, size_t>>> compute_texture_paint(GlbScene& s, size_t cap,
                                                          bool textures_enabled,
                                                          bool paint_flat,
                                                          std::vector<std::string>& warns) {
  std::set<std::pair<size_t, size_t>> consumed;
  std::map<const cgltf_image*, std::optional<DecodedImage>> images;  // decode cache (failures cached)
  std::map<const cgltf_texture*, TexSampler> samplers;               // w=0 marks unusable
  const double* lut = paint_srgb_lut();
  auto sampler_for = [&](const cgltf_texture* tex) -> const TexSampler* {
    auto it = samplers.find(tex);
    if (it != samplers.end()) return it->second.w > 0 ? &it->second : nullptr;
    TexSampler ts;
    ts.wrap_s = tex->sampler ? tex->sampler->wrap_s : 10497;  // glTF default REPEAT
    ts.wrap_t = tex->sampler ? tex->sampler->wrap_t : 10497;
    ts.srgb_lut = lut;
    const cgltf_image* img = tex->image;
    if (img && img->buffer_view && img->buffer_view->buffer &&
        img->buffer_view->buffer->data) {  // embedded BIN only; uri images unusable
      const auto* data = static_cast<const uint8_t*>(img->buffer_view->buffer->data) +
                         img->buffer_view->offset;
      auto [iit, inserted] = images.emplace(img, std::nullopt);
      if (inserted) iit->second = decode_image_rgb(data, img->buffer_view->size, nullptr);
      if (iit->second) {
        ts.w = iit->second->w;
        ts.h = iit->second->h;
        ts.rgb = iit->second->rgb.data();  // map nodes + the decoded vector are stable
      }
    }
    it = samplers.emplace(tex, ts).first;
    return it->second.w > 0 ? &it->second : nullptr;
  };

  size_t refinement_budget = 500000;
  for (size_t mi = 0; mi < s.decoded.size(); ++mi) {
    if (!s.signs[mi].has_pos && !s.signs[mi].has_neg) continue;
    std::vector<TextureMesh> inputs;
    for (auto& pr : s.decoded[mi].prims) {
      const TexSampler* ts = nullptr;
      if (textures_enabled && pr.base_tex && pr.base_tex->texcoord == 0 && !pr.uv.empty())
        ts = sampler_for(pr.base_tex->texture);
      inputs.push_back({&pr.mesh, &pr.uv, &pr.vcolor, ts});
    }
    auto result = refine_texture_meshes(inputs, refinement_budget);
    refinement_budget -= result.added;
    if (result.limited)
      warns.push_back(s.decoded[mi].base_name +
                      ": texture subdivision limit reached; some texture detail may be lost");
  }

  std::set<std::string> input_colors;
  auto record_color = [&](const std::string& color) {
    input_colors.insert(color);
    return input_colors.size() <= 64;
  };
  std::vector<std::string> tri_colors;  // concatenated per-prim (mesh, prim) in fixed order
  std::vector<std::pair<size_t, std::pair<size_t, size_t>>> prim_order;
  for (size_t mi = 0; mi < s.decoded.size(); ++mi)
    for (size_t pi = 0; pi < s.decoded[mi].prims.size(); ++pi) {
      if (!s.signs[mi].has_pos && !s.signs[mi].has_neg) continue;
      const DecodedPrim& pr = s.decoded[mi].prims[pi];
      const TexSampler* ts = nullptr;
      if (textures_enabled && pr.base_tex && pr.base_tex->texcoord == 0 &&
          !pr.uv.empty()) {
        ts = sampler_for(pr.base_tex->texture);
        if (ts) consumed.insert({mi, pi});
      }
      if (!ts && pr.vcolor.empty() && !paint_flat) continue;  // nothing paintable
      prim_order.push_back({tri_colors.size(), {mi, pi}});
      const size_t nt = pr.mesh.idx.size() / 3;
      const float* uv = pr.uv.empty() ? nullptr : pr.uv.data();  // null = vcolor-only
      const float* vc = pr.vcolor.empty() ? nullptr : pr.vcolor.data();
      for (size_t k = 0; k < nt; ++k) {
        const uint32_t* ix = &pr.mesh.idx[3 * k];
        if (!ts && !vc) {  // flat prim: the factor color verbatim (#808080 without a material)
          if (!record_color(pr.color)) {
            return fail(u1c::ErrorCode::GlbColorLimitExceeded, "GLB input exceeds 64 distinct sampled colors");
          }
          tri_colors.push_back(pr.color);
          continue;
        }
        double acc[3] = {0, 0, 0};
        // 4 sample points: 3 corners + the centroid (UV and vertex color alike)
        double uvs[4][2] = {{0, 0}, {0, 0}, {0, 0}, {0, 0}};
        double vcs[4][3] = {{1, 1, 1}, {1, 1, 1}, {1, 1, 1}, {1, 1, 1}};
        if (uv) {
          for (int corner = 0; corner < 3; ++corner) {
            const size_t uv_offset = 2 * static_cast<size_t>(ix[corner]);
            uvs[corner][0] = uv[uv_offset];
            uvs[corner][1] = uv[uv_offset + 1];
          }
          uvs[3][0] = (uvs[0][0] + uvs[1][0] + uvs[2][0]) / 3;
          uvs[3][1] = (uvs[0][1] + uvs[1][1] + uvs[2][1]) / 3;
        }
        for (int corner = 0; corner < 3 && vc; ++corner) {
          const size_t color_offset = 3 * static_cast<size_t>(ix[corner]);
          for (size_t c = 0; c < 3; ++c) {
            vcs[corner][c] = vc[color_offset + c];
          }
        }
        if (vc)
          for (int c = 0; c < 3; ++c)
            vcs[3][c] = (vcs[0][c] + vcs[1][c] + vcs[2][c]) / 3;
        for (int q = ts ? 3 : 0; q < 4; ++q) {
          double tex[3] = {1, 1, 1};
          if (ts) sample_uv(*ts, uvs[q][0], uvs[q][1], tex);
          for (int c = 0; c < 3; ++c) acc[c] += tex[c] * pr.factor[c] * vcs[q][c];
        }
        const double divisor = ts ? 1.0 : 4.0;
        char hex[8];
        std::snprintf(hex, sizeof hex, "#%02X%02X%02X", linear_to_srgb_byte(acc[0] / divisor),
                      linear_to_srgb_byte(acc[1] / divisor), linear_to_srgb_byte(acc[2] / divisor));
        if (!record_color(hex)) {
          return fail(u1c::ErrorCode::GlbColorLimitExceeded, "GLB input exceeds 64 distinct sampled colors");
        }
        tri_colors.push_back(hex);
      }
    }
  if (tri_colors.empty()) return consumed;

  std::vector<std::string> palette;
  std::vector<uint8_t> mapping;
  select_palette(tri_colors, cap, palette, mapping);
  s.sc.paint_palette = std::move(palette);
  // Slice the global mapping per prim and wire it into every asset
  // referencing that prim (positive and mirrored variants share it)
  std::map<std::pair<size_t, size_t>, std::vector<uint8_t>> prim_paint;
  for (size_t r = 0; r < prim_order.size(); ++r) {
    size_t begin = prim_order[r].first;
    size_t end = r + 1 < prim_order.size() ? prim_order[r + 1].first : mapping.size();
    prim_paint[prim_order[r].second].assign(
        mapping.begin() + static_cast<std::ptrdiff_t>(begin),
        mapping.begin() + static_cast<std::ptrdiff_t>(end));
  }
  for (size_t a = 0; a < s.geom_src.size(); ++a) {
    auto it = prim_paint.find(s.geom_src[a]);
    if (it == prim_paint.end()) continue;
    s.sc.assets[a].tri_paint = it->second;
    s.sc.assets[a].paint_default = dominant_index(it->second, s.sc.paint_palette.size());
  }
  return consumed;
}

// ---- 5.6 Multi-mesh merging ----------------------------------------------------
//
// Multi-variant scenes (several meshes/primitives/instances/mirrors) collapse
// into ONE 3MF model: every placement's accumulated edge transform is baked
// into a concatenated mesh (a mirror flips the winding order), and each source
// mesh's color rides the face-paint palette — the whole scene prints as a
// single part painted per face. Single-placement scenes keep the legacy
// multi-part layout untouched.

constexpr size_t kPaintPaletteMax = 256;  // tri_paint index carrier is uint8_t

// Merge product + per-occurrence provenance (color_overrides region keying).
struct MergeOut {
  ParsedStl mesh;                              // baked concatenation
  std::vector<std::string> names;              // per-occurrence variant name (scan key domain)
  std::vector<std::pair<size_t, size_t>> tri;  // per-occurrence [begin, end) triangle range
};

/**
 * Leaf occurrences in expand_scene order (a group's own resource first, then
 * children pre-order; each child edge xf multiplies onto the ancestor chain).
 * @param out appended placements (root assembly xf excluded)
 * @return occurrence count
 */
size_t collect_placements(const GlbScene& s, std::vector<PartPlacement>& out) {
  std::function<void(const TreeNode&, const double*)> walk_group;
  std::function<void(const TreeNode&, const double*)> walk_child =
      [&](const TreeNode& n, const double* suffix) {
        double own[12], next[12];
        n.xf.mat12(own);
        mul12(own, suffix, next);  // this level: own * ancestors
        if (n.children.empty()) {
          if (!n.resource) return;
          PartPlacement p;
          p.asset = *n.resource;
          std::memcpy(p.m, next, sizeof p.m);
          out.push_back(p);
          return;
        }
        walk_group(n, next);
      };
  walk_group = [&](const TreeNode& n, const double* suffix) {
    if (n.resource) {  // group with its own asset: identity-transform occurrence
      PartPlacement p;
      p.asset = *n.resource;
      std::memcpy(p.m, suffix, sizeof p.m);
      out.push_back(p);
    }
    for (const TreeNode& c : n.children) walk_child(c, suffix);
  };
  double ident[12];
  Xf{}.mat12(ident);
  for (const TreeNode& n : s.sc.nodes) {
    if (n.children.empty()) {  // GLB always nests under the root assembly (defensive)
      if (!n.resource) continue;
      PartPlacement p;
      p.asset = *n.resource;
      n.xf.mat12(p.m);
      out.push_back(p);
      continue;
    }
    walk_group(n, ident);
  }
  return out.size();
}

/** Determinant of the 3x3 linear part of a row-major 4x3 matrix. */
double mat12_det(const double m[12]) {
  return m[0] * (m[4] * m[8] - m[5] * m[7]) -
         m[1] * (m[3] * m[8] - m[5] * m[6]) +
         m[2] * (m[3] * m[7] - m[4] * m[6]);
}

/**
 * Collapse the variant table into one asset: bakes every occurrence's
 * accumulated transform into a concatenated mesh (double math, mirrored
 * occurrences flip the winding), concatenates tri_paint in the same order and
 * rewrites the scene to a single asset under the root assembly.
 * @param pl placements from collect_placements (>1, caller-checked)
 * @param out merged mesh + provenance
 * @return true = Scene rewritten; false = layout unexpected, caller keeps legacy
 */
bool merge_variants(GlbScene& s, const std::vector<PartPlacement>& pl, MergeOut& out) {
  if (pl.size() <= 1 || s.sc.nodes.size() != 1) return false;
  // Merged part name, content-derived (the buffer API has no file name): the
  // scene name (taken over from the synthetic root assembly, which falls back
  // to its generated name), else the first occurrence's mesh base name.
  std::string base;
  if (s.d->scene->name && *s.d->scene->name) {
    base = sanitize_name(s.d->scene->name);
    s.pool.release(base);
    s.sc.nodes[0].name = s.pool("assembly_" + std::to_string(++s.group_seq));
  }
  if (base.empty()) base = s.decoded[s.geom_src[pl[0].asset].first].base_name;
  if (base.empty()) base = "model";

  size_t total_v = 0, total_t = 0;
  for (const PartPlacement& p : pl) {
    const auto& [mi, pi] = s.geom_src[p.asset];
    const DecodedPrim& pr = s.decoded[mi].prims[pi];
    total_v += pr.mesh.pos.size() / 3;
    total_t += pr.mesh.idx.size() / 3;
    out.mesh.dropped_degenerate += pr.dropped;
  }
  out.mesh.mesh.pos.reserve(3 * total_v);
  out.mesh.mesh.idx.reserve(3 * total_t);
  out.mesh.binary = true;
  out.mesh.bytes = 0;

  std::vector<uint8_t> tri_paint;
  tri_paint.reserve(total_t);
  for (const PartPlacement& p : pl) {
    const auto& [mi, pi] = s.geom_src[p.asset];
    const DecodedPrim& pr = s.decoded[mi].prims[pi];
    const AssetEntry& var = s.sc.assets[p.asset];
    const size_t base_off = out.mesh.mesh.pos.size() / 3;
    const size_t nv = pr.mesh.pos.size() / 3;
    for (size_t v = 0; v < nv; ++v) {  // row-vector p*M, double math, back to float
      const double x = pr.mesh.pos[3 * v], y = pr.mesh.pos[3 * v + 1],
                   z = pr.mesh.pos[3 * v + 2];
      for (int c = 0; c < 3; ++c)
        out.mesh.mesh.pos.push_back(static_cast<float>(
            x * p.m[c] + y * p.m[3 + c] + z * p.m[6 + c] + p.m[9 + c]));
    }
    const bool flip = mat12_det(p.m) < 0;  // mirrored occurrence: flip winding
    const size_t nt = pr.mesh.idx.size() / 3;
    out.tri.push_back({tri_paint.size(), tri_paint.size() + nt});
    for (size_t t = 0; t < 3 * nt; t += 3) {
      uint32_t a = pr.mesh.idx[t] + static_cast<uint32_t>(base_off);
      uint32_t b = pr.mesh.idx[t + 1] + static_cast<uint32_t>(base_off);
      uint32_t c = pr.mesh.idx[t + 2] + static_cast<uint32_t>(base_off);
      if (flip) std::swap(b, c);
      out.mesh.mesh.idx.push_back(a);
      out.mesh.mesh.idx.push_back(b);
      out.mesh.mesh.idx.push_back(c);
    }
    tri_paint.insert(tri_paint.end(), var.tri_paint.begin(), var.tri_paint.end());
    out.names.push_back(var.name);
  }

  for (const AssetEntry& e : s.sc.assets) s.pool.release(e.name);
  AssetEntry merged;
  merged.name = s.pool(base);
  merged.tri_paint = std::move(tri_paint);
  merged.paint_default = dominant_index(merged.tri_paint, s.sc.paint_palette.size());
  merged.color = merged.paint_default >= 0
                     ? s.sc.paint_palette[static_cast<size_t>(merged.paint_default)]
                     : s.sc.assets[pl[0].asset].color;
  TreeNode leaf;  // sole part under the root assembly; the root xf stays the component transform
  leaf.resource = 0;
  s.sc.nodes[0].children = {std::move(leaf)};
  s.sc.assets = {std::move(merged)};
  s.geom_src.clear();
  s.geom_flip.clear();
  return true;
}

// ---- 5.65 Model sizing ----------------------------------------------------------

constexpr double kDefaultFitMm = 100.0;  // longest edge of an auto-fitted model

struct SceneBounds {
  double mn[3] = {0, 0, 0};
  double mx[3] = {0, 0, 0};
  bool empty = true;
};

/**
 * World bounds in mm (Z-up) under the current root assembly xf; only vertices
 * referenced by triangles count, so a shared accessor cannot inflate the box.
 */
SceneBounds scene_bounds(const GlbScene& s, const std::vector<PartPlacement>& pl) {
  SceneBounds b;
  double root[12];
  s.sc.nodes[0].xf.mat12(root);
  for (const PartPlacement& p : pl) {
    double m[12];
    mul12(p.m, root, m);
    const auto& [mi, pi] = s.geom_src[p.asset];
    const Mesh& mesh = s.decoded[mi].prims[pi].mesh;
    for (uint32_t ix : mesh.idx) {
      const size_t offset = 3 * static_cast<size_t>(ix);
      const double x = mesh.pos[offset], y = mesh.pos[offset + 1], z = mesh.pos[offset + 2];
      for (int c = 0; c < 3; ++c) {
        const double w = x * m[c] + y * m[3 + c] + z * m[6 + c] + m[9 + c];
        if (b.empty || w < b.mn[c]) b.mn[c] = w;
        if (b.empty || w > b.mx[c]) b.mx[c] = w;
      }
      b.empty = false;
    }
  }
  return b;
}

/** Report form of a size: [x, y, z] in mm, rounded to 3 decimals. */
Json size_json(const double size[3]) {
  Json out = Json::array();
  for (int c = 0; c < 3; ++c) out.push_back(std::round(size[c] * 1000) / 1000);
  return out;
}

std::string size_text(const double size[3]) {
  char buf[96];
  std::snprintf(buf, sizeof buf, "%.1f x %.1f x %.1f", size[0], size[1], size[2]);
  return buf;
}

bool exceeds_volume(const double size[3], const double volume[3]) {
  return size[0] > volume[0] || size[1] > volume[1] || size[2] > volume[2];
}

struct ModelSizing {
  double source[3] = {0, 0, 0};  // size at the glTF meter scale
  double final_size[3] = {0, 0, 0};
};

/**
 * Writes the fit factor and ground offset into the root assembly xf; call
 * before merge_variants, which clears geom_src.
 * @param target explicit longest edge in mm; empty = fit only when over the bed
 * @param warns  receives fit/over-bed/unknown-bed warnings
 */
Result<ModelSizing> apply_model_sizing(GlbScene& s, const std::vector<PartPlacement>& pl,
                               const std::optional<double>& target,
                               std::vector<std::string>& warns) {
  ModelSizing out;
  const SceneBounds b = scene_bounds(s, pl);
  if (b.empty) return out;
  double longest = 0;
  for (int c = 0; c < 3; ++c) {
    out.source[c] = b.mx[c] - b.mn[c];
    longest = std::max(longest, out.source[c]);
  }
  double volume[3];
  auto volume_result = printable_volume_of(s.sc.settings.nozzle, volume);
  if (!volume_result) {
    return fail(volume_result.error());
  }
  const bool has_volume = volume_result.value();
  std::optional<double> goal = target;
  if (!has_volume) {
    warns.push_back("printable volume is missing or unparseable, skipping the bed-fit check");
  } else if (!goal && exceeds_volume(out.source, volume)) {
    goal = kDefaultFitMm;
    char mm[32];
    std::snprintf(mm, sizeof mm, "%g", kDefaultFitMm);
    warns.push_back("model size " + size_text(out.source) + " mm exceeds the printable volume " +
                    size_text(volume) + " mm, scaled to a " + mm + " mm longest edge");
  }
  const double k = goal && longest > 0 ? *goal / longest : 1.0;
  if (!std::isfinite(k) || !(k > 0)) {
    return fail(u1c::ErrorCode::InvalidGeometry, "options.target_size_mm: scaling exceeds the numeric range");
  }
  for (int c = 0; c < 3; ++c) out.final_size[c] = out.source[c] * k;
  Xf scaled = s.sc.nodes[0].xf;
  for (int c = 0; c < 3; ++c) {
    scaled.s[c] *= k;
    if (!std::isfinite(scaled.s[c]) || !std::isfinite(out.final_size[c] * 1000)) {
      return fail(u1c::ErrorCode::InvalidGeometry, "options.target_size_mm: scaling exceeds the numeric range");
    }
  }
  scaled.t[2] = -b.mn[2] * k;
  double root_matrix[12];
  scaled.mat12(root_matrix);
  for (const auto& p : pl) {
    double world[12];
    mul12(p.m, root_matrix, world);
    for (double v : world)
      if (!std::isfinite(v)) {
        return fail(u1c::ErrorCode::InvalidGeometry, "options.target_size_mm: scaling exceeds the numeric range");
      }
  }
  if (target && has_volume && exceeds_volume(out.final_size, volume))
    warns.push_back("options.target_size_mm: model size " + size_text(out.final_size) +
                    " mm exceeds the printable volume " + size_text(volume) + " mm");
  s.sc.nodes[0].xf = scaled;
  return out;
}

// ---- 5.7 Override region repaint ------------------------------------------------

/** Uppercase #RRGGBB (palette entries are uppercase; overrides may arrive lowercase). */
std::string upper_hex6(std::string c) {
  for (char& ch : c)
    if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
  return c;
}

/**
 * Palette index of an override color: equal entry reused, otherwise appended
 * verbatim (explicit colors never join the ΔE merge).
 * @param over_limit set true when the uint8_t carrier is full and the
 *        nearest-ΔE entry was substituted
 * @return palette index
 */
size_t palette_index_for(Scene& sc, const std::string& color, bool& over_limit) {
  const std::string up = upper_hex6(color);
  for (size_t i = 0; i < sc.paint_palette.size(); ++i)
    if (sc.paint_palette[i] == up) return i;
  if (sc.paint_palette.size() < kPaintPaletteMax) {
    sc.paint_palette.push_back(up);
    return sc.paint_palette.size() - 1;
  }
  over_limit = true;
  size_t best = 0;
  double best_d = fil::delta_e(up, sc.paint_palette[0]);
  for (size_t i = 1; i < sc.paint_palette.size(); ++i) {
    double d = fil::delta_e(up, sc.paint_palette[i]);
    if (d < best_d) {
      best_d = d;
      best = i;
    }
  }
  return best;
}

/** Drop unreferenced palette entries and remap tri_paint (override residue). */
void compact_palette(Scene& sc) {
  std::vector<bool> used(sc.paint_palette.size(), false);
  for (const AssetEntry& e : sc.assets)
    for (uint8_t v : e.tri_paint)
      if (v < used.size()) used[v] = true;
  std::vector<uint8_t> remap(sc.paint_palette.size(), 0);
  std::vector<std::string> kept;
  for (size_t i = 0; i < sc.paint_palette.size(); ++i)
    if (used[i]) {
      remap[i] = static_cast<uint8_t>(kept.size());
      kept.push_back(sc.paint_palette[i]);
    }
  if (kept.size() == sc.paint_palette.size()) return;
  sc.paint_palette = std::move(kept);
  for (AssetEntry& e : sc.assets) {
    for (uint8_t& v : e.tri_paint) v = remap[v];
    e.paint_default = dominant_index(e.tri_paint, sc.paint_palette.size());
    if (e.paint_default >= 0) e.color = sc.paint_palette[static_cast<size_t>(e.paint_default)];
  }
}

// options: the settings surface (same table and messages as manifest/mesh —
// fully table-driven, slot keys + direct-write process keys in any flat
// layout) + GLB-specific color_overrides (part name → #RRGGBB, key domain =
// the glb_scan list — final model names), max_colors (cap on the
// retained color count, 1-64, default 64), paint_textures
// (face-paint from textures/vertex colors, default on) and target_size_mm
// (longest edge after uniform scaling, > 0).
struct GlbOptions {
  Settings settings;
  std::map<std::string, std::string> color_overrides;
  std::optional<int> max_colors;
  bool paint_textures = true;
  std::optional<double> target_size_mm;
};

Result<GlbOptions> parse_glb_options(const Json& options) {
  if (!options.is_object()) {
    return fail(u1c::ErrorCode::InvalidOptionType, "options: must be an object");
  }
  GlbOptions o;
  if (options.empty()) return o;
  // The settings surface = options minus the GLB-specific keys (the process-key whitelist is ruled on by parse_settings)
  Json skeys = Json::object();
  for (auto it = options.begin(); it != options.end(); ++it)
    if (it.key() != "color_overrides" && it.key() != "max_colors" &&
        it.key() != "paint_textures" && it.key() != "target_size_mm")
      skeys[it.key()] = it.value();
  if (!skeys.empty()) {
    Result<Settings> st = parse_settings(skeys);
    if (!st) return fail(st.error());
    o.settings = std::move(st.value());
  }
  if (options.contains("color_overrides")) {
    const Json& co = options.at("color_overrides");
    if (!co.is_object()) {
      return fail(u1c::ErrorCode::InvalidOptionType, "options.color_overrides: must be a {part name: #RRGGBB} object");
    }
    for (auto it = co.begin(); it != co.end(); ++it) {
      if (!it.value().is_string() || !is_hex6_color(it.value().get<std::string>())) {
        return fail(u1c::ErrorCode::InvalidOptionValue,
                    "options.color_overrides: the color of part " + it.key() + " must look like #RRGGBB");
      }
      o.color_overrides[it.key()] = it.value().get<std::string>();
    }
  }
  if (options.contains("max_colors")) {
    const Json& v = options.at("max_colors");
    if (!v.is_number_integer() || v.is_boolean() || v.get<long long>() < 1 || v.get<long long>() > 64) {
      return fail(u1c::ErrorCode::InvalidOptionValue, "options.max_colors: must be an integer in 1-64");
    }
    o.max_colors = static_cast<int>(v.get<long long>());
  }
  if (options.contains("paint_textures")) {
    const Json& v = options.at("paint_textures");
    if (!v.is_boolean()) {
      return fail(u1c::ErrorCode::InvalidOptionType, "options.paint_textures: must be a boolean");
    }
    o.paint_textures = v.get<bool>();
  }
  if (options.contains("target_size_mm")) {
    const Json& v = options.at("target_size_mm");
    if (!v.is_number() || !std::isfinite(v.get<double>()) || !(v.get<double>() > 0)) {
      return fail(u1c::ErrorCode::InvalidOptionValue, "options.target_size_mm: must be a number greater than 0");
    }
    o.target_size_mm = v.get<double>();
  }
  return o;
}

// Shared body: parse → decode → two passes building the Scene scene tree
// directly → assemble (in-memory mesh mode, source_path empty). Non-empty
// source_key = the file variant (the report gains a source key). options are
// documented in parse_glb_options (an empty object = all defaults, matching
// the v1 no-argument surface behavior).
Result<Json> run_glb(const uint8_t* bytes, size_t size, const std::string& out,
                     std::vector<uint8_t>* out_buf, const std::string& source_key,
                     const Json& options) {
  std::vector<std::string> warns;
  GltfFile gf;
  GlbScene s;
  if (Result<void> ok = parse_glb_scene(bytes, size, gf, s, warns); !ok)
    return fail(ok.error());
  Result<GlbOptions> optr = parse_glb_options(options);
  if (!optr) return fail(optr.error());
  GlbOptions opt = std::move(optr.value());

  // 11.5 Options landing: settings enter Scene; color_overrides override
  // material colors by final part name (an unknown name = config drift,
  // InvalidArgument prevents silent dropping); max_colors is the
  // retained color limit (default 64; overflow maps to the nearest retained color)
  s.sc.settings = opt.settings;
  s.sc.max_colors = opt.max_colors.value_or(64);

  // 11.6 Merge decision: more than one placement (several meshes/primitives/
  // instances/mirrors) collapses into a single painted model; one placement
  // keeps the legacy layout
  std::vector<PartPlacement> placements;
  collect_placements(s, placements);
  const bool merge_mode = placements.size() > 1 && s.sc.nodes.size() == 1;
  const auto sizing_result = apply_model_sizing(s, placements, opt.target_size_mm, warns);
  if (!sizing_result) return fail(sizing_result.error());
  const ModelSizing& sizing = sizing_result.value();

  // 11.7 Texture face painting (paint_textures off disables texture sampling
  // only — merged scenes still paint vertex/flat colors, else the single part
  // would lose its per-mesh colors). The parse-time baseColorTexture warnings
  // of materials whose every textured primitive got painted are erased
  // afterwards (a material counts as consumed only when painted prims ==
  // textured prims; the surviving warnings keep their text and relative order)
  std::set<std::pair<size_t, size_t>> painted_prims;
  if (opt.paint_textures || merge_mode) {
    auto paint = compute_texture_paint(s, static_cast<size_t>(s.sc.max_colors),
                                      opt.paint_textures, merge_mode, warns);
    if (!paint) return fail(paint.error());
    painted_prims = std::move(paint.value());
  }
  if (!s.tex_warns.empty()) {
    std::map<const cgltf_material*, std::pair<int, int>> tex_stat;  // (textured, painted)
    for (size_t mi = 0; mi < s.decoded.size(); ++mi)
      for (size_t pi = 0; pi < s.decoded[mi].prims.size(); ++pi) {
        const DecodedPrim& pr = s.decoded[mi].prims[pi];
        if (!pr.base_tex || !pr.mat) continue;
        auto& st = tex_stat[pr.mat];
        ++st.first;
        if (painted_prims.count({mi, pi})) ++st.second;
      }
    std::vector<bool> drop(warns.size(), false);
    for (const auto& [mat, ix] : s.tex_warns) {
      auto st = tex_stat.find(mat);
      if (st != tex_stat.end() && st->second.first > 0 &&
          st->second.first == st->second.second)
        drop[ix] = true;
    }
    std::vector<std::string> kept;
    kept.reserve(warns.size());
    for (size_t i = 0; i < warns.size(); ++i)
      if (!drop[i]) kept.push_back(std::move(warns[i]));
    warns = std::move(kept);
  }

  // 11.8 Multi-mesh merge into the single painted model
  MergeOut mo;
  const bool is_merged = merge_mode && merge_variants(s, placements, mo);

  // 11.9 color_overrides: merged scenes repaint the named variant's triangle
  // regions (a single part has no per-part slot colors to take over);
  // single-part scenes keep the legacy whole-asset takeover
  if (!opt.color_overrides.empty()) {
    if (is_merged) {
      for (const auto& [name, color] : opt.color_overrides) {
        if (std::find(mo.names.begin(), mo.names.end(), name) == mo.names.end()) {
          return fail(u1c::ErrorCode::UnknownOption, "options.color_overrides: unknown part: " + name);
        }
      }
      AssetEntry& e = s.sc.assets[0];
      const size_t nt = e.tri_paint.size();
      for (const auto& [name, color] : opt.color_overrides) {
        bool over_limit = false;
        size_t ix = palette_index_for(s.sc, color, over_limit);
        if (over_limit)
          warns.push_back("options.color_overrides: part " + name +
                          ": palette full, the nearest color applies");
        for (size_t p = 0; p < mo.names.size(); ++p)
          if (mo.names[p] == name) {
            const size_t begin = std::min(mo.tri[p].first, nt);
            const size_t end = std::min(mo.tri[p].second, nt);
            std::fill(e.tri_paint.begin() + static_cast<std::ptrdiff_t>(begin),
                      e.tri_paint.begin() + static_cast<std::ptrdiff_t>(end),
                      static_cast<uint8_t>(ix));
          }
      }
      compact_palette(s.sc);
    } else {
      for (const auto& [name, color] : opt.color_overrides) {
        bool hit = false;
        for (const AssetEntry& e : s.sc.assets)
          if (e.name == name) {
            hit = true;
            break;
          }
        if (!hit) {
          return fail(u1c::ErrorCode::UnknownOption, "options.color_overrides: unknown part: " + name);
        }
      }
      for (AssetEntry& e : s.sc.assets) {
        auto it = opt.color_overrides.find(e.name);
        if (it == opt.color_overrides.end()) continue;
        e.color = it->second;
        if (!e.tri_paint.empty()) {  // the explicit color wins over painting
          e.tri_paint.clear();
          e.paint_default = -1;
          warns.push_back("options.color_overrides: part " + e.name +
                          ": texture painting dropped in favor of the explicit color");
        }
      }
    }
  }

  // 12. Geometry source: merged scenes inject the baked concatenation;
  // otherwise variant geometry = a verbatim copy of the decoded primitive
  // (mirrored variants flip the winding order (a,c,b); degenerates were
  // already filtered at decode time, and the winding-order flip does not
  // change degeneracy)
  std::vector<std::pair<size_t, size_t>> geom_src = std::move(s.geom_src);
  std::vector<bool> geom_flip = std::move(s.geom_flip);
  const std::vector<DecodedMesh>* decoded = &s.decoded;
  auto load_mesh = [&](size_t i) -> Result<ParsedStl> {
    if (is_merged) return mo.mesh;  // single asset, transforms already baked
    const auto& [mi, pi] = geom_src[i];
    const DecodedPrim& p = (*decoded)[mi].prims[pi];
    ParsedStl out;
    out.mesh.pos = p.mesh.pos;
    out.mesh.idx.reserve(p.mesh.idx.size());
    if (!geom_flip[i])
      out.mesh.idx = p.mesh.idx;
    else
      for (size_t t = 0; t + 2 < p.mesh.idx.size(); t += 3) {
        out.mesh.idx.push_back(p.mesh.idx[t]);
        out.mesh.idx.push_back(p.mesh.idx[t + 2]);
        out.mesh.idx.push_back(p.mesh.idx[t + 1]);
      }
    out.dropped_degenerate = p.dropped;
    out.binary = true;
    out.bytes = 0;
    return out;
  };
  Result<Json> rep = assemble(s.sc, out, load_mesh, std::string(), out_buf);
  if (!rep) return fail(rep.error());

  // 13. Report augmentation: GLB parse-time warnings are prepended (keeping
  // chronological order; the parent-consistency family is emitted by
  // check_scene at the head of rep and, after merging, still sits after the
  // parse warnings — the v1 order) + the file-variant source key
  Json merged = warns;
  if (rep.value().contains("warnings") && rep.value()["warnings"].is_array())
    merged.insert(merged.end(), rep.value()["warnings"].begin(),
                  rep.value()["warnings"].end());
  rep.value()["warnings"] = std::move(merged);
  rep.value()["source_size_mm"] = size_json(sizing.source);
  rep.value()["size_mm"] = size_json(sizing.final_size);
  if (!source_key.empty()) rep.value()["source"] = source_key;
  return rep;
}

// ---- 7. Entries ----------------------------------------------------------------

using text::dirname_of;  // Former local copy converged into util (same as the stl side)

bool ends_with_ci(const std::string& s, const char* suffix) {
  size_t n = std::strlen(suffix);
  if (s.size() < n) return false;
  for (size_t i = 0; i < n; ++i) {
    char a = s[s.size() - n + i];
    if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
    char b = suffix[i];
    if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
    if (a != b) return false;
  }
  return true;
}

// Shared file-surface read: existence / directory misuse / disk read
// (messages verbatim identical to v1)
Result<std::string> read_glb_file(const std::string& glb_path) {
  if (!fsio::exists(glb_path)) {
    return fail(u1c::ErrorCode::InputFileNotFound, "file not found: " + text::py_path_str(glb_path));
  }
  if (fsio::is_dir(glb_path)) {
    return fail(u1c::ErrorCode::InvalidInputPath,
                "GLB path is a directory, not a file: " + text::py_path_str(glb_path));
  }
  std::string bytes;
  if (!fsio::read_file(glb_path, bytes)) {
    return fail(u1c::ErrorCode::InputReadFailed, "unable to read file: " + text::py_path_str(glb_path));
  }
  return bytes;
}

Result<Json> glb_to_3mf_impl(const std::string& glb_path, const std::string& out_path,
                             const Json& options) {
  Result<std::string> bytes = read_glb_file(glb_path);
  if (!bytes) return fail(bytes.error());
  // Output: explicit argument → <stem>.3mf next to the input (dropping the
  // .glb suffix). With no separator dirname_of returns "." (a placeholder,
  // not a prefix), and the name takes the whole path rather than substr(1)
  // eating the first character
  std::string out = out_path;
  if (out.empty()) {
    const std::string dir = dirname_of(glb_path);
    std::string name = dir == "." ? glb_path : glb_path.substr(dir.size());
    if (!name.empty() && (name[0] == '\\' || name[0] == '/')) name.erase(0, 1);
    if (ends_with_ci(name, ".glb")) name.resize(name.size() - 4);
    out = dir + "/" + name + ".3mf";
  }
  const auto* data = reinterpret_cast<const uint8_t*>(bytes.value().data());
  return run_glb(data, bytes.value().size(), out, nullptr, text::py_path_str(glb_path),
                 options);
}

Result<ThreemfBuffer> glb_to_3mf_buffer_impl(const GlbRequest& req) {
  std::vector<uint8_t> data;
  Result<Json> rep = run_glb(req.glb_bytes.data(), req.glb_bytes.size(), std::string(),
                             &data, std::string(), req.options);
  if (!rep) return fail(rep.error());
  return ThreemfBuffer{std::move(rep.value()), std::move(data)};
}

// Pre-parse: fetch the part list + default material colors before conversion
// (the key domain for per-part coloring). The list shares its source with
// conversion-time register_variant — including name-pool _N / multi-primitive
// _N / mixed-sign _mirrored suffixes; warnings are parse-time warnings
// (ignored surfaces / material approximations / unreferenced), which the
// conversion report will contain once more.
Result<Json> glb_scan_impl(const std::string& glb_path) {
  Result<std::string> bytes = read_glb_file(glb_path);
  if (!bytes) return fail(bytes.error());
  GltfFile gf;
  GlbScene s;
  std::vector<std::string> warns;
  const auto* data = reinterpret_cast<const uint8_t*>(bytes.value().data());
  if (Result<void> ok = parse_glb_scene(data, bytes.value().size(), gf, s, warns); !ok)
    return fail(ok.error());
  Json models = Json::array();
  for (const AssetEntry& e : s.sc.assets)
    models.push_back(Json{{"name", e.name}, {"color", e.color}});
  std::vector<PartPlacement> placements;
  collect_placements(s, placements);
  const SceneBounds b = scene_bounds(s, placements);
  const double source[3] = {b.mx[0] - b.mn[0], b.mx[1] - b.mn[1], b.mx[2] - b.mn[2]};
  return Json{{"models", std::move(models)},
              {"warnings", warns},
              {"source_size_mm", size_json(source)}};
}

}  // namespace

Result<Json> glb_to_3mf(const std::string& glb_path, const std::string& out_path,
                        const Json& options) {
  return guarded(
      [&]() -> Result<Json> { return glb_to_3mf_impl(glb_path, out_path, options); });
}

Result<ThreemfBuffer> glb_to_3mf_buffer(const GlbRequest& req) {
  return guarded([&]() -> Result<ThreemfBuffer> { return glb_to_3mf_buffer_impl(req); });
}

Result<Json> glb_scan(const std::string& glb_path) {
  return guarded([&]() -> Result<Json> { return glb_scan_impl(glb_path); });
}

}  // namespace u1c::conv
