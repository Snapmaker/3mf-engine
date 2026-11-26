// glb_to_3mf_buffer in-memory output parity + transform/geometry/material
// correctness (framework-free assert style, same as mesh_buffer_test). GLB
// bytes are synthesized inline by the built-in builder (12B header + JSON
// chunk + BIN chunk, pure stdlib packing ~90 lines — same idea as e2e's
// make_demo_glbs.py):
//   0. minimal sparse accessor case (M2 first thing: verify cgltf_unpack_floats
//      applies sparse — the planned R2 risk point);
//   1. unit x1000 + Y-up→Z-up anchor: identity-node component transform
//      verbatim "1000 0 0 0 0 1000 0 -1000 0 0 0 0" (fmt12 %g output, same
//      anchor as e2e);
//   2. Euler round-trip: 7 quaternions (incl. gimbal lock Y±90 / near-lock
//      89.999) — the parsed transform's 12 numbers vs the expected
//      M_edge·M_root (the test implements the matrix algebra independently,
//      reusing no kernel code);
//   3. matrix ≡ TRS byte-identical per entry + shear/zero-scale errors;
//   4. mirroring: mixed-sign instances merge into one model (baked mirror +
//      winding flip); pure negative adds no suffix but still flips winding;
//   5. strip/fan triangulation, degenerate counting, material colors (0.5
//      linear → #BCBCBC / no material → #808080);
//   6. buffer ≡ file version (entry-level byte equality + report equality
//      key by key except output/source) + determinism;
//   7. error surface, 12 cases (classification + message text);
//   8. options parameter surface (settings four keys + color_overrides) +
//      glb_scan;
//   9. max_colors selection (1-64, default 64): retain distinct colors up to
//      the cap, including similar shades; map only overflow to nearest.
//  10. texture face painting (paint_color): encode/decode gold table,
//      checkerboard painted GLB (slots/extruder/report/warning erasure),
//      16-hue quantize convergence under max_colors, single-color default
//      slot omission, paint off = byte-identical legacy output, fallback
//      family (old warning texts verbatim), COLOR_0 × factor, wrap modes,
//      color_overrides, mirrored variant sharing the same painting;
//  11. multi-mesh merge: placements > 1 collapse into a single painted model
//      (structure, transform bake, instances, flat→paint, override region
//      repaint, _mirrored suffix keys, mirror+instance winding, paint off,
//      single-mesh regression, buffer ≡ file, cap 1, naming edges);
//  12. model sizing: meter size kept under the bed, auto-fit over it,
//      target_size_mm, grounding, merged scenes, scan/report sizes, errors.
//  13. texture refinement: interior detail, seam conformity, interpolation,
//      budgets, palette preservation, exported color coverage and determinism.
// Usage: u1c_glb_tests; the asset root defaults to exe/../.. (= repo root).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "pugixml.hpp"

#include "base/threemf.h"
#include "components/config_modifier/filament.h"
#include "converters/mesh/assemble.h"  // detail::paint_color_of/parse_paint_color
#include "converters/glb/refine.h"
#include "u1c/converters.hpp"  // u1c::conv::glb_to_3mf(_buffer)
#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/u1c.hpp"  // u1c::init
#include "util/fsio.h"

namespace {

int g_failed = 0;

void check(bool ok, const char* what, const std::string& detail = "") {
  std::printf("%s %s%s%s\n", ok ? "OK  " : "FAIL", what,
              detail.empty() ? "" : " — ", detail.c_str());
  if (!ok) ++g_failed;
}

// glb_to_3mf_buffer wrapper: bytes or bytes+options → GlbRequest
u1c::Result<u1c::conv::ThreemfBuffer> run_glb(std::vector<uint8_t> bytes,
                                              u1c::Json options = u1c::Json::object()) {
  u1c::conv::GlbRequest req;
  req.glb_bytes = std::move(bytes);
  req.options = std::move(options);
  return u1c::conv::glb_to_3mf_buffer(req);
}

std::string exe_dir() {
  char buf[1024];
  DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
  std::string exe(buf, n);
  size_t pos = exe.find_last_of("\\/");
  return pos == std::string::npos ? std::string(".") : exe.substr(0, pos);
}

bool has_dir(const std::string& p) {
  DWORD a = GetFileAttributesA(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::string exe_asset_root() {
  // Two-hop probe: bin/.. with rules/ = standalone repo root; otherwise
  // bin/../u1c-kernel (mounting-side layout); if neither hits, return the
  // first hop — init's lazy-loading error message covers it
  std::string up = exe_dir() + "/..";
  if (has_dir(up + "/rules")) return up;
  if (has_dir(up + "/u1c-kernel/rules")) return up + "/u1c-kernel";
  return up;
}

std::string exe_presets_dir() {
  // Preset snapshots are the consumer's responsibility: the mounting-side
  // layout keeps them at bin/../presets/snapmaker; a standalone borrowed copy
  // falls back to the default <asset root>/presets/snapmaker — return empty
  // to use the default
  std::string p = exe_dir() + "/../presets/snapmaker";
  return has_dir(p) ? p : "";
}

// ---- GLB container packing -------------------------------------------------

std::vector<uint8_t> pack_glb(const std::string& json, const std::vector<uint8_t>& bin) {
  std::string j = json;
  while (j.size() % 4) j += ' ';  // JSON chunk padded with spaces
  std::vector<uint8_t> b = bin;
  while (b.size() % 4) b.push_back(0);  // BIN chunk zero-padded
  std::vector<uint8_t> out;
  auto u32 = [&out](uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  out.reserve(12 + 8 + j.size() + (b.empty() ? 0 : 8 + b.size()));
  u32(0x46546C67u);  // "glTF" LE
  u32(2);
  u32(static_cast<uint32_t>(12 + 8 + j.size() + (b.empty() ? 0 : 8 + b.size())));
  u32(static_cast<uint32_t>(j.size()));
  u32(0x4E4F534Au);  // "JSON"
  out.insert(out.end(), j.begin(), j.end());
  if (!b.empty()) {
    u32(static_cast<uint32_t>(b.size()));
    u32(0x004E4942u);  // "BIN\0"
    out.insert(out.end(), b.begin(), b.end());
  }
  return out;
}

std::string jnum(double v) {
  char b[64];
  std::snprintf(b, sizeof b, "%.10g", v);
  return b;
}

std::string jvec3(const double v[3]) {
  return "[" + jnum(v[0]) + "," + jnum(v[1]) + "," + jnum(v[2]) + "]";
}
std::string jvec3f(const float v[3]) {
  double d[3] = {v[0], v[1], v[2]};
  return jvec3(d);
}
std::string jquatf(const float v[4]) {
  return "[" + jnum(v[0]) + "," + jnum(v[1]) + "," + jnum(v[2]) + "," + jnum(v[3]) + "]";
}

// glTF scene assembler: bufferView/accessor/material/mesh accumulate segment
// by segment; build composes the full document. Accessors always embed in
// buffer 0 (the GLB BIN chunk), 4-byte aligned.
struct GlbBuilder {
  std::vector<uint8_t> bin;
  std::string views, accessors, materials, meshes, images, textures, samplers;
  int nviews = 0, naccs = 0, nmats = 0, nmeshes = 0, nimages = 0, ntextures = 0,
      nsamplers = 0;

  int add_view(const void* p, size_t n) {
    while (bin.size() % 4) bin.push_back(0);
    int off = static_cast<int>(bin.size());
    const auto* b = static_cast<const uint8_t*>(p);
    bin.insert(bin.end(), b, b + n);
    if (nviews++) views += ",";
    views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(off) +
             ",\"byteLength\":" + std::to_string(n) + "}";
    return nviews - 1;
  }

  // VEC3/FLOAT; a non-empty sparse is appended verbatim as a "sparse":{...} fragment
  int pos_acc(const std::vector<float>& v, const std::string& sparse = "") {
    int bv = add_view(v.data(), v.size() * sizeof(float));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5126,\"count\":" + std::to_string(v.size() / 3) +
                 ",\"type\":\"VEC3\"" + (sparse.empty() ? "" : ",\"sparse\":" + sparse) + "}";
    return naccs - 1;
  }

  // VEC2/FLOAT (TEXCOORD_0)
  int uv_acc(const std::vector<float>& v) {
    int bv = add_view(v.data(), v.size() * sizeof(float));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5126,\"count\":" + std::to_string(v.size() / 2) +
                 ",\"type\":\"VEC2\"}";
    return naccs - 1;
  }

  // VEC3/VEC4 FLOAT (COLOR_0; comps = 3 or 4, alpha ignored by the kernel)
  int color_acc(const std::vector<float>& v, int comps) {
    int bv = add_view(v.data(), v.size() * sizeof(float));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5126,\"count\":" + std::to_string(v.size() / comps) +
                 ",\"type\":\"" + std::string(comps == 3 ? "VEC3" : "VEC4") + "\"}";
    return naccs - 1;
  }

  // VEC3/SHORT (5122) — a well-formed shape POSITION does not support
  int pos_acc_short(const std::vector<int16_t>& v) {
    int bv = add_view(v.data(), v.size() * sizeof(int16_t));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5122,\"count\":" + std::to_string(v.size() / 3) +
                 ",\"type\":\"VEC3\"}";
    return naccs - 1;
  }

  int idx_acc(const std::vector<uint32_t>& v) {
    int bv = add_view(v.data(), v.size() * sizeof(uint32_t));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5125,\"count\":" + std::to_string(v.size()) +
                 ",\"type\":\"SCALAR\"}";
    return naccs - 1;
  }

  int idx_acc16(const std::vector<uint16_t>& v) {
    int bv = add_view(v.data(), v.size() * sizeof(uint16_t));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5123,\"count\":" + std::to_string(v.size()) +
                 ",\"type\":\"SCALAR\"}";
    return naccs - 1;
  }

  int mat_factor(double r, double g, double b, double a) {
    if (nmats++) materials += ",";
    materials += "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[" + jnum(r) + "," +
                 jnum(g) + "," + jnum(b) + "," + jnum(a) + "]}}";
    return nmats - 1;
  }

  // Material with a baseColorTexture (face-paint input)
  int mat_texture(double r, double g, double b, double a, int tex_ix) {
    if (nmats++) materials += ",";
    materials += "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[" + jnum(r) + "," +
                 jnum(g) + "," + jnum(b) + "," + jnum(a) +
                 "],\"baseColorTexture\":{\"index\":" + std::to_string(tex_ix) + "}}}";
    return nmats - 1;
  }

  // Embedded image (bufferView slice) + texture/sampler wiring
  int image(const std::vector<uint8_t>& bytes) {
    int bv = add_view(bytes.data(), bytes.size());
    if (nimages++) images += ",";
    images += "{\"bufferView\":" + std::to_string(bv) + ",\"mimeType\":\"image/png\"}";
    return nimages - 1;
  }
  int sampler(int wrap_s, int wrap_t) {
    if (nsamplers++) samplers += ",";
    samplers += "{\"wrapS\":" + std::to_string(wrap_s) +
                ",\"wrapT\":" + std::to_string(wrap_t) + "}";
    return nsamplers - 1;
  }
  int texture(int image_ix, int sampler_ix = -1) {
    if (ntextures++) textures += ",";
    textures += "{\"source\":" + std::to_string(image_ix) +
                (sampler_ix >= 0 ? ",\"sampler\":" + std::to_string(sampler_ix) : "") + "}";
    return ntextures - 1;
  }

  int add_mesh(const std::string& prims, const char* name = nullptr) {  // prims = "[{...}]"
    if (nmeshes++) meshes += ",";
    meshes += "{" + (name ? "\"name\":\"" + std::string(name) + "\"," : "") +
              "\"primitives\":" + prims + "}";
    return nmeshes - 1;
  }

  // nodes: a full array JSON, or a single node object (a leading '{' is
  // auto-wrapped in [] — nodes is a glTF array field; forgetting the wrap
  // degrades to an "object in array position" → cgltf reports a legacy glTF
  // error)
  std::vector<uint8_t> build(const std::string& nodes_in, const std::string& roots,
                             const std::string& extra = "", bool buffer_uri = false) {
    std::string nodes = nodes_in;
    if (!nodes.empty() && nodes[0] == '{') nodes = "[" + nodes + "]";
    std::string json =
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":" + roots +
        "}],\"nodes\":" + nodes + ",\"meshes\":[" + meshes + "],\"materials\":[" + materials +
        "],\"accessors\":[" + accessors + "],\"bufferViews\":[" + views + "]" +
        (nimages ? ",\"images\":[" + images + "]" : "") +
        (ntextures ? ",\"textures\":[" + textures + "]" : "") +
        (nsamplers ? ",\"samplers\":[" + samplers + "]" : "") +
        ",\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) +
        (buffer_uri ? ",\"uri\":\"x.bin\"" : "") + "}]" + extra + "}";
    return pack_glb(json, bin);
  }
};

// Common node shapes
std::string node_leaf(int mesh) {  // unnamed leaf
  return "{\"mesh\":" + std::to_string(mesh) + "}";
}
std::string node_trs(const char* name, int mesh, const float t[3], const float q[4],
                     const float s[3]) {
  std::string n = name ? "\"name\":\"" + std::string(name) + "\"," : "";
  return "{" + n + "\"mesh\":" + std::to_string(mesh) + ",\"translation\":" + jvec3f(t) +
         ",\"rotation\":" + jquatf(q) + ",\"scale\":" + jvec3f(s) + "}";
}
std::string node_matrix(const char* name, int mesh, const float m[16]) {
  std::string n = name ? "\"" + std::string(name) + "\"," : "";
  std::string vals;
  for (int i = 0; i < 16; ++i) vals += (i ? "," : "") + jnum(m[i]);
  return "{" + n + "\"mesh\":" + std::to_string(mesh) + ",\"matrix\":[" + vals + "]}";
}

// ---- Matrix algebra implemented independently by the test (glTF column vectors → this repo's row vectors; no kernel code reused) -------

struct M3 {
  double a[3][3];
};
M3 diag3(double x, double y, double z) {
  return M3{{{x, 0, 0}, {0, y, 0}, {0, 0, z}}};
}
M3 transpose(const M3& x) {
  M3 o{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) o.a[i][j] = x.a[j][i];
  return o;
}
M3 mul3(const M3& A, const M3& B) {  // matrix product A·B (A first then B under row-vector semantics)
  M3 o{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      for (int k = 0; k < 3; ++k) o.a[i][j] += A.a[i][k] * B.a[k][j];
  return o;
}
// Column-vector rotation matrix of quaternion (x,y,z,w) (standard right-handed active)
M3 quat_col(const double q[4]) {
  double x = q[0], y = q[1], z = q[2], w = q[3];
  double n = std::sqrt(x * x + y * y + z * z + w * w);
  x /= n; y /= n; z /= n; w /= n;
  return M3{{{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
             {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
             {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}}};
}
M3 rx_col(double rad) {
  double c = std::cos(rad), s = std::sin(rad);
  return M3{{{1, 0, 0}, {0, c, -s}, {0, s, c}}};
}

// Synthetic root assembly linear row-vector matrix = diag(1000)·Rx_col(90°)ᵀ (vertices m → mm + Y-up→Z-up)
M3 root_linear() { return mul3(diag3(1000, 1000, 1000), transpose(rx_col(1.5707963267948966))); }

// Expected component transform of a leaf node (12 numbers row-major: 3x3
// linear + translation). Linear = (diag(s)·R_col(q)ᵀ)·root; translation =
// t·root (the root assembly translation is 0)
std::array<double, 12> expected_leaf(const double q[4], const double s[3], const double t[3]) {
  M3 edge = mul3(diag3(s[0], s[1], s[2]), transpose(quat_col(q)));
  M3 root = root_linear();
  M3 w = mul3(edge, root);
  std::array<double, 12> out{};
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) out[i * 3 + j] = w.a[i][j];
    for (int j = 0; j < 3; ++j) out[9 + i] += t[j] * root.a[j][i];
  }
  return out;
}

// ---- Output parsing (pugixml) ------------------------------------------------

std::vector<double> parse12(const char* s) {
  std::vector<double> out;
  const char* p = s;
  for (int i = 0; i < 12; ++i) {
    char* end = nullptr;
    out.push_back(std::strtod(p, &end));
    p = end;
  }
  return out;
}

// All component transforms of 3D/3dmodel.model (container order x part order)
std::vector<std::vector<double>> component_transforms(const u1c::ThreemfDoc& doc) {
  std::vector<std::vector<double>> out;
  const std::string* xml = doc.get_text("3D/3dmodel.model");
  if (!xml) return out;
  pugi::xml_document xd;
  if (!xd.load_string(xml->c_str())) return out;
  for (pugi::xml_node obj : xd.child("model").child("resources").children("object"))
    for (pugi::xml_node c : obj.child("components").children("component"))
      out.push_back(parse12(c.attribute("transform").as_string()));
  return out;
}

struct Tri {
  uint32_t v[3];
  bool operator==(const Tri& o) const {
    return v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2];
  }
};

// Triangles / vertices of an object geometry file (3D/Objects/<stem>.model)
std::vector<Tri> object_triangles(const u1c::ThreemfDoc& doc, const char* entry) {
  std::vector<Tri> out;
  const std::string* xml = doc.get_text(entry);
  if (!xml) return out;
  pugi::xml_document xd;
  if (!xd.load_string(xml->c_str())) return out;
  for (pugi::xml_node t : xd.child("model").child("resources").child("object")
                             .child("mesh").child("triangles").children("triangle"))
    out.push_back(Tri{{t.attribute("v1").as_uint(), t.attribute("v2").as_uint(),
                       t.attribute("v3").as_uint()}});
  return out;
}

std::vector<std::array<double, 3>> object_vertices(const u1c::ThreemfDoc& doc,
                                                   const char* entry) {
  std::vector<std::array<double, 3>> out;
  const std::string* xml = doc.get_text(entry);
  if (!xml) return out;
  pugi::xml_document xd;
  if (!xd.load_string(xml->c_str())) return out;
  for (pugi::xml_node v : xd.child("model").child("resources").child("object")
                             .child("mesh").child("vertices").children("vertex"))
    out.push_back({v.attribute("x").as_double(), v.attribute("y").as_double(),
                   v.attribute("z").as_double()});
  return out;
}

// Entry-level archive equality (name order + per-entry bytes; a whole-file
// comparison would be disturbed by zip's second-resolution timestamps)
bool same_entries(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first || a.entries[i].second != b.entries[i].second)
      return false;
  return true;
}

// Buffer output written to disk then loaded
u1c::Result<u1c::ThreemfDoc> load_buffer(const std::string& path,
                                         const std::vector<uint8_t>& bytes) {
  if (!u1c::fsio::write_file(
          path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
    return u1c::fail(u1c::ErrKind::Io, "failed to write buffer: " + path);
  return u1c::ThreemfDoc::load(path);
}

// ---- PNG synthesis (§10 painting tests) --------------------------------------
// Minimal RGB8 PNG: zlib stream uses stored (uncompressed) DEFLATE blocks —
// self-contained, no compression dependency; stb decodes stored blocks fine.
uint32_t png_crc(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return c ^ 0xFFFFFFFFu;
}

void png_u32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 3; i >= 0; --i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

void png_chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
  png_u32(out, static_cast<uint32_t>(data.size()));
  size_t at = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data.begin(), data.end());
  png_u32(out, png_crc(out.data() + at, data.size() + 4));
}

std::vector<uint8_t> make_png(int w, int h, const std::vector<uint8_t>& rgb) {
  // Scanlines: filter byte 0 + w*3 bytes each; raw stream ≤ 65535 per stored block
  std::vector<uint8_t> raw;
  for (int y = 0; y < h; ++y) {
    raw.push_back(0);
    raw.insert(raw.end(), rgb.begin() + y * w * 3, rgb.begin() + (y + 1) * w * 3);
  }
  std::vector<uint8_t> z{0x78, 0x01};  // zlib header, no dict, fastest
  size_t at = 0;
  do {
    size_t n = std::min(raw.size() - at, static_cast<size_t>(65535));
    bool final_block = at + n == raw.size();
    z.push_back(final_block ? 1 : 0);  // stored block header (BFINAL + BTYPE=00)
    z.push_back(static_cast<uint8_t>(n & 0xFF));
    z.push_back(static_cast<uint8_t>(n >> 8));
    z.push_back(static_cast<uint8_t>(~n & 0xFF));
    z.push_back(static_cast<uint8_t>((~n >> 8) & 0xFF));
    z.insert(z.end(), raw.begin() + at, raw.begin() + at + n);
    at += n;
  } while (at < raw.size());
  uint32_t a = 1, b = 0;  // adler32
  for (uint8_t v : raw) {
    a = (a + v) % 65521;
    b = (b + a) % 65521;
  }
  png_u32(z, (b << 16) | a);

  std::vector<uint8_t> ihdr;
  png_u32(ihdr, static_cast<uint32_t>(w));
  png_u32(ihdr, static_cast<uint32_t>(h));
  ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});  // 8-bit, RGB, deflate, adaptive, no filter
  std::vector<uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  png_chunk(png, "IHDR", ihdr);
  png_chunk(png, "IDAT", z);
  png_chunk(png, "IEND", {});
  return png;
}

// paint_color attribute per triangle of an object file ("" = none)
std::vector<std::string> object_paint_colors(const u1c::ThreemfDoc& doc, const char* entry) {
  std::vector<std::string> out;
  const std::string* xml = doc.get_text(entry);
  if (!xml) return out;
  pugi::xml_document xd;
  if (!xd.load_string(xml->c_str())) return out;
  for (pugi::xml_node t : xd.child("model").child("resources").child("object")
                             .child("mesh").child("triangles").children("triangle"))
    out.push_back(t.attribute("paint_color").as_string());
  return out;
}

// Object-level extruder of Metadata/model_settings.config ("" = absent)
std::string object_extruder(const u1c::ThreemfDoc& doc) {
  const std::string* xml = doc.get_text("Metadata/model_settings.config");
  if (!xml) return "";
  pugi::xml_document xd;
  if (!xd.load_string(xml->c_str())) return "";
  for (pugi::xml_node m : xd.child("config").child("object").children("metadata"))
    if (std::strcmp(m.attribute("key").as_string(), "extruder") == 0)
      return m.attribute("value").as_string();
  return "";
}

// Error assertion: kind + message substring
template <typename T>
bool err_is(const u1c::Result<T>& r, u1c::ErrKind k, const char* needle) {
  return !r && r.error().kind == k && r.error().message.find(needle) != std::string::npos;
}

// GLB of a single-triangle mesh (non-indexed); q/s/t assemble the leaf node (nullptr q = identity node)
std::vector<uint8_t> tri_glb(const float q[4], const float s[3], const float t[3]) {
  GlbBuilder g;
  int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
  g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]");
  std::string nodes = q ? node_trs(nullptr, 0, t, q, s) : node_leaf(0);
  return g.build(nodes, "[0]");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // crash reports keep their output
  u1c::init(exe_asset_root(), exe_presets_dir());

  namespace fs = std::filesystem;
  std::string tmp = (fs::temp_directory_path() / "u1c_glb_buffer_test").string();
  u1c::fsio::make_dirs(tmp);

  const float kS45 = 0.7071067811865476f;

  // ---- 0. sparse accessor (M2 first thing: unpack_floats applies sparse) ------
  {
    GlbBuilder g;
    // Base values: vertex 1 = (9,9,9) placeholder, sparse replaces it with
    // (0.2,0,0); vertices 0/2 stay as-is
    int siv = g.add_view(std::vector<uint32_t>{1}.data(), 4);         // sparse index 1
    int svv = g.add_view(std::vector<float>{0.2f, 0, 0}.data(), 12);  // replacement values
    std::string sparse = "{\"count\":1,\"indices\":{\"bufferView\":" + std::to_string(siv) +
                         ",\"componentType\":5125},\"values\":{\"bufferView\":" +
                         std::to_string(svv) + "}}";
    int spa = g.pos_acc({0, 0, 0, 9, 9, 9, 0, 0.1f, 0}, sparse);
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(spa) + "}}]");
    std::vector<uint8_t> glb = g.build(node_leaf(0), "[0]");
    u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(glb);
    check(r.has_value(), "0.1 sparse POSITION converts",
          r.has_value() ? "" : r.error().message);
    if (r) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/sparse.3mf", r.value().data);
      check(doc.has_value(), "0.1 sparse output opens", doc.has_value() ? "" : doc.error().message);
      if (doc) {
        std::vector<std::array<double, 3>> v = object_vertices(doc.value(), "3D/Objects/mesh_1.model");
        check(v.size() == 3 &&
                  std::fabs(v[0][0] - 0) < 1e-6 && std::fabs(v[0][1] - 0) < 1e-6 &&
                  std::fabs(v[1][0] - 0.2) < 1e-6 &&  // vertex replaced by sparse
                  std::fabs(v[2][1] - 0.1) < 1e-6,
              "0.1 sparse replacement takes effect (vertex 1's placeholder 9 is overwritten)");
      }
    }
  }

  // ---- 1. unit x1000 + Y-up→Z-up anchor (identity node) ----------------------
  {
    std::vector<uint8_t> glb = tri_glb(nullptr, nullptr, nullptr);
    u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(glb);
    check(r.has_value(), "1.1 identity node converts",
          r.has_value() ? "" : r.error().message);
    if (r) {
      const u1c::Json& rep = r.value().report;
      check(rep.value("output", std::string()) == "<memory>", "1.1 report output = <memory>");
      check(rep.value("unit", std::string()) == "millimeter", "1.1 unit millimeter");
      check(!rep.contains("source") && !rep.contains("manifest"),
            "1.1 in-memory version has no source/manifest keys");
      check(rep.contains("assemblies") && rep["assemblies"].size() == 1,
            "1.1 report always contains the synthetic root assembly");
      check(rep["models"][0].value("triangles", -1) == 1 &&
                rep["models"][0].value("vertices", -1) == 3 &&
                rep["models"][0].value("dropped_degenerate", -1) == 0,
            "1.1 single-triangle model row");
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/ident.3mf", r.value().data);
      std::vector<std::vector<double>> tf = component_transforms(doc.value());
      // fmt12 %g verbatim anchor: (x,y,z)·diag(1000)·Rx(90°) = (1000x,−1000z,1000y)
      const char* anchor = "1000 0 0 0 0 1000 0 -1000 0 0 0 0";
      check(tf.size() == 1 && doc.value().get_text("3D/3dmodel.model")->find(anchor) !=
                                  std::string::npos,
            "1.2 root transform anchor hits verbatim (unit x1000 + Y-up→Z-up)");
      std::vector<std::array<double, 3>> v = object_vertices(doc.value(), "3D/Objects/mesh_1.model");
      check(v.size() == 3 && std::fabs(v[1][0] - 0.1) < 1e-6 && std::fabs(v[2][1] - 0.1) < 1e-6,
            "1.3 vertices keep glTF raw values (meters, no x1000 pre-scale)");
    }
  }

  // ---- 2. Euler round-trip (quaternion → Euler → mat12 vs expected matrix) ----
  {
    struct Case {
      const char* name;
      double q[4];   // may be unnormalized (the implementation normalizes; the expectation side normalizes too)
      double s[3];
      double t[3];
    };
    const double kPi = 3.141592653589793;
    std::vector<Case> cases = {
        {"identity", {0, 0, 0, 1}, {1, 1, 1}, {0, 0, 0}},
        {"Z+90", {0, 0, kS45, kS45}, {1, 1, 1}, {0, 0, 0}},
        {"Z+90 + scale + translation", {0, 0, kS45, kS45}, {2, 2, 2}, {0.5, -0.25, 0.75}},
        {"Y+90 gimbal lock", {0, kS45, 0, kS45}, {1, 1, 1}, {0, 0, 0}},
        {"Y+89.999 near-lock", {0, std::sin(89.999 * kPi / 360), 0, std::cos(89.999 * kPi / 360)},
         {1, 1, 1}, {0, 0, 0}},
        {"X-90", {-kS45, 0, 0, kS45}, {1, 1, 1}, {0, 0, 0}},
        {"arbitrary quaternion", {0.3, -0.2, 0.5, 0.7}, {1, 1, 1}, {0.3, 0.2, 0.1}},
    };
    for (size_t ci = 0; ci < cases.size(); ++ci) {
      const Case& c = cases[ci];
      float qf[4] = {static_cast<float>(c.q[0]), static_cast<float>(c.q[1]),
                     static_cast<float>(c.q[2]), static_cast<float>(c.q[3])};
      float sf[3] = {static_cast<float>(c.s[0]), static_cast<float>(c.s[1]),
                     static_cast<float>(c.s[2])};
      float tf3[3] = {static_cast<float>(c.t[0]), static_cast<float>(c.t[1]),
                      static_cast<float>(c.t[2])};
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(tri_glb(qf, sf, tf3));
      check(r.has_value(), std::string("2.").append(std::to_string(ci + 1)).append(" ")
                    .append(c.name).append(" converts").c_str(),
            r.has_value() ? "" : r.error().message);
      if (!r.has_value()) continue;
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/euler.3mf", r.value().data);
      std::vector<std::vector<double>> tfs = component_transforms(doc.value());
      std::array<double, 12> want = expected_leaf(c.q, c.s, c.t);
      // Grounding: the root assembly lifts the lowest of the 3 vertices to Z=0
      {
        const double tv[3][3] = {{0, 0, 0}, {0.1f, 0, 0}, {0, 0.1f, 0}};
        double min_z = 0;
        for (int v = 0; v < 3; ++v) {
          double z = tv[v][0] * want[2] + tv[v][1] * want[5] + tv[v][2] * want[8] + want[11];
          if (v == 0 || z < min_z) min_z = z;
        }
        want[11] -= min_z;
      }
      bool ok = tfs.size() == 1 && tfs[0].size() == 12;
      double worst = 0;
      if (ok)
        for (int i = 0; i < 12; ++i)
          worst = std::max(worst, std::fabs(tfs[0][i] - want[i]));
      // %g 6 significant digits rounding at magnitude ~2000 ≈ 0.005; algebraic error ≪ 1e-9
      check(ok && worst < 1e-2,
            std::string("2.").append(std::to_string(ci + 1)).append(" ").append(c.name)
                .append(" transform = M_edge·M_root").c_str(),
            ok ? ("max deviation " + jnum(worst)).c_str() : "malformed output structure");
    }
  }

  // ---- 3. matrix ≡ TRS + shear/zero scale ------------------------------------
  {
    const float q[4] = {0, 0, kS45, kS45};       // Z+90°
    const float s[3] = {2, 2, 2};
    const float t[3] = {0.5f, -0.25f, 0.75f};
    // Expected edge matrix (column-major m[16]: m[4i+j] = L[i][j], m[12..14] = t)
    const double qd[4] = {0, 0, kS45, kS45};
    M3 edge = mul3(diag3(2, 2, 2), transpose(quat_col(qd)));
    float m[16] = {};
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 3; ++j) m[4 * i + j] = static_cast<float>(edge.a[i][j]);
    m[12] = t[0]; m[13] = t[1]; m[14] = t[2]; m[15] = 1;

    GlbBuilder gb;
    int pa = gb.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    gb.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]");
    u1c::Result<u1c::conv::ThreemfBuffer> r_trs =
        run_glb(gb.build(node_trs(nullptr, 0, t, q, s), "[0]"));
    u1c::Result<u1c::conv::ThreemfBuffer> r_mat =
        run_glb(gb.build(node_matrix(nullptr, 0, m), "[0]"));
    check(r_trs.has_value() && r_mat.has_value(), "3.1 matrix/TRS dual path converts",
          r_trs.has_value() || r_mat.has_value() ? ""
                                                 : r_trs.error().message);
    if (r_trs && r_mat) {
      u1c::Result<u1c::ThreemfDoc> d1 =
          load_buffer(tmp + "/trs.3mf", r_trs.value().data);
      u1c::Result<u1c::ThreemfDoc> d2 =
          load_buffer(tmp + "/mat.3mf", r_mat.value().data);
      check(d1.has_value() && d2.has_value() && same_entries(d1.value(), d2.value()),
            "3.1 matrix node and equivalent TRS outputs are byte-identical per entry");
    }
    // Shear (row-vector L = [[1,1,0],[0,1,0],[0,0,1]]: orthogonality broken)
    {
      GlbBuilder g;
      int pa2 = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa2) + "}}]");
      float sh[16] = {};
      sh[0] = 1; sh[1] = 1; sh[5] = 1; sh[10] = 1; sh[15] = 1;
      u1c::Result<u1c::conv::ThreemfBuffer> e =
          run_glb(g.build(node_matrix(nullptr, 0, sh), "[0]"));
      check(err_is(e, u1c::ErrKind::InvalidArgument, "contains shear"),
            "3.2 shear matrix → InvalidArgument", e.has_value() ? "" : e.error().message);
    }
    // Zero scale: all-zero matrix / TRS scale(0,1,1)
    {
      GlbBuilder g;
      int pa3 = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa3) + "}}]");
      float zero[16] = {};
      u1c::Result<u1c::conv::ThreemfBuffer> e1 =
          run_glb(g.build(node_matrix(nullptr, 0, zero), "[0]"));
      check(err_is(e1, u1c::ErrKind::InvalidArgument, "zero scale"),
            "3.3 all-zero matrix → InvalidArgument", e1.has_value() ? "" : e1.error().message);
      float zs[3] = {0, 1, 1};
      u1c::Result<u1c::conv::ThreemfBuffer> e2 = run_glb(
          g.build(node_trs(nullptr, 0, t, q, zs), "[0]"));
      check(err_is(e2, u1c::ErrKind::InvalidArgument, "zero scale"),
            "3.4 TRS zero scale → InvalidArgument", e2.has_value() ? "" : e2.error().message);
    }
  }

  // ---- 4. Mirroring (negative scale, two-pass method) -------------------------
  {
    // Mixed: two instances of the same mesh, scale (1,1,1) and (-1,1,1)
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int ia = g.idx_acc({0, 1, 2});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + "}]",
               "box");
    float sp[3] = {1, 1, 1}, sn[3] = {-1, 1, 1}, tz[3] = {0, 0, 0}, qi[4] = {0, 0, 0, 1};
    std::string nodes = "[" + node_trs("a", 0, tz, qi, sp) + "," +
                        node_trs("b", 0, tz, qi, sn) + "]";
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        run_glb(g.build(nodes, "[0,1]"));
    check(r.has_value(), "4.1 mixed mirroring converts", r.has_value() ? "" : r.error().message);
    if (r) {
      const u1c::Json& rep = r.value().report;
      check(rep["models"].size() == 1 &&
                rep["models"][0].value("name", std::string()) == "box",
            "4.1 mixed signs merge into a single model named after the mesh");
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/mirror.3mf", r.value().data);
      std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/box.model");
      std::vector<std::array<double, 3>> v = object_vertices(doc.value(), "3D/Objects/box.model");
      check(t.size() == 2 && t[0] == Tri{{0, 1, 2}} && t[1] == Tri{{3, 5, 4}},
            "4.2 mirrored occurrence baked with flipped winding (offset copy, v1,v3,v2)");
      bool bake = v.size() == 6 &&
                  std::fabs(v[1][0] - 0.1) < 1e-6 && std::fabs(v[4][0] + 0.1) < 1e-6 &&
                  std::fabs(v[2][1] - 0.1) < 1e-6 && std::fabs(v[5][1] - 0.1) < 1e-6;
      check(bake, "4.3 mirrored occurrence vertices x-negated in place (baked into one part)");
      const u1c::Json& objs = rep["objects"];
      check(objs.size() == 1 && objs[0].value("kind", std::string()) == "assembly" &&
                objs[0]["parts"].size() == 1,
            "4.4 single container (root assembly) with one merged part");
    }
    // Pure negative: single instance scale(-1,1,1) → base name without suffix, winding still flips
    GlbBuilder g2;
    int pa2 = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int ia2 = g2.idx_acc({0, 1, 2});
    g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa2) +
                "},\"indices\":" + std::to_string(ia2) + "}]",
                "box");
    u1c::Result<u1c::conv::ThreemfBuffer> r2 = run_glb(
        g2.build(node_trs(nullptr, 0, tz, qi, sn), "[0]"));
    check(r2.has_value() && r2.value().report["models"].size() == 1 &&
              r2.value().report["models"][0].value("name", std::string()) == "box",
          "4.5 pure negative single model adds no _mirrored suffix",
          r2.has_value() ? "" : r2.error().message);
    if (r2) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/pureneg.3mf", r2.value().data);
      std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/box.model");
      check(t.size() == 1 && t[0] == Tri{{0, 2, 1}}, "4.6 pure negative winding flipped");
    }
  }

  // ---- 5. strip/fan/degenerate/material colors ---------------------------------
  {
    // Strip: 4 vertices u16 indices [0,1,2,3] → (0,1,2),(1,3,2)
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0.1f, 0.1f, 0, 0, 0.1f, 0});
    int ia = g.idx_acc16({0, 1, 2, 3});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + ",\"mode\":5}]");
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        run_glb(g.build(node_leaf(0), "[0]"));
    check(r.has_value(), "5.1 strip converts", r.has_value() ? "" : r.error().message);
    if (r) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/strip.3mf", r.value().data);
      std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/mesh_1.model");
      check(t.size() == 2 && t[0] == Tri{{0, 1, 2}} && t[1] == Tri{{1, 3, 2}},
            "5.1 strip triangulation (odd positions flip to keep winding)");
    }
  }
  {
    // Fan: [0,1,2,3] → (0,1,2),(0,2,3)
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0.1f, 0.1f, 0, 0, 0.1f, 0});
    int ia = g.idx_acc({0, 1, 2, 3});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + ",\"mode\":6}]");
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        run_glb(g.build(node_leaf(0), "[0]"));
    check(r.has_value(), "5.2 fan converts", r.has_value() ? "" : r.error().message);
    if (r) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/fan.3mf", r.value().data);
      std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/mesh_1.model");
      check(t.size() == 2 && t[0] == Tri{{0, 1, 2}} && t[1] == Tri{{0, 2, 3}},
            "5.2 fan triangulation");
    }
  }
  {
    // Degenerate: idx [0,1,2, 0,1,1] → 1 triangle + dropped_degenerate=1
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int ia = g.idx_acc({0, 1, 2, 0, 1, 1});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + "}]");
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        run_glb(g.build(node_leaf(0), "[0]"));
    check(r.has_value() && r.value().report["models"][0].value("dropped_degenerate", -1) == 1 &&
              r.value().report["models"][0].value("triangles", -1) == 1,
          "5.3 degenerate triangle filtering + counting", r.has_value() ? "" : r.error().message);
  }
  {
    // Material colors: 0.5 linear gray → #BCBCBC; no material → #808080 (filament slot color)
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int pb = g.pos_acc({0.5f, 0, 0, 0.6f, 0, 0, 0.5f, 0.1f, 0});
    int mt = g.mat_factor(0.5, 0.5, 0.5, 1.0);
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"material\":" + std::to_string(mt) + "}]");
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) + "}}]");
    std::string nodes = "[{\"name\":\"gray\",\"mesh\":0},{\"name\":\"plain\",\"mesh\":1}]";
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        run_glb(g.build(nodes, "[0,1]"));
    check(r.has_value(), "5.4 materials convert", r.has_value() ? "" : r.error().message);
    if (r) {
      auto has_color = [&](const char* hex) {
        for (const auto& s : r.value().report["filament_slots"])
          if (s.value("color", std::string()) == hex) return true;
        return false;
      };
      check(has_color("#BCBCBC"), "5.4 linear 0.5 → sRGB #BCBCBC (anchor)");
      check(has_color("#808080"), "5.4 no-material default #808080");
    }
  }

  // ---- 6. buffer ≡ file version + determinism ---------------------------------
  {
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int ia = g.idx_acc({0, 1, 2});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + "}]");
    std::vector<uint8_t> glb = g.build(node_leaf(0), "[0]");
    std::string glb_path = tmp + "/case.glb";
    u1c::fsio::write_file(
        glb_path,
        std::string_view(reinterpret_cast<const char*>(glb.data()), glb.size()));
    std::string out_path = tmp + "/case_file.3mf";
    u1c::Result<u1c::Json> fr = u1c::conv::glb_to_3mf(glb_path, out_path);
    u1c::Result<u1c::conv::ThreemfBuffer> br = run_glb(glb);
    check(fr.has_value() && br.has_value(), "6.1 file/buffer dual path converts",
          fr.has_value() || br.has_value() ? "" : fr.error().message);
    if (fr && br) {
      u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(out_path);
      u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/case_buf.3mf", br.value().data);
      check(fd.has_value() && bd.has_value() && same_entries(fd.value(), bd.value()),
            "6.1 file version and in-memory version outputs are byte-identical per entry");
      u1c::Json frn = fr.value();
      frn["output"] = "<memory>";
      frn.erase("source");
      check(frn == br.value().report, "6.2 report keys match except output/source");
      // Determinism: the same request across calls yields identical entry bytes
      u1c::Result<u1c::conv::ThreemfBuffer> again = run_glb(glb);
      bool det = again.has_value();
      if (det) {
        u1c::Result<u1c::ThreemfDoc> d2 =
            load_buffer(tmp + "/case_buf2.3mf", again.value().data);
        det = d2.has_value() && bd.has_value() && same_entries(bd.value(), d2.value());
      }
      check(det, "6.3 same request across calls yields identical entry bytes (p:UUID seed determinism)");
    }
  }

  // ---- 7. Error surface ---------------------------------------------------------
  {
    std::vector<uint8_t> bad_magic(16, 'x');
    check(err_is(run_glb(bad_magic), u1c::ErrKind::Parse, "magic mismatch"),
          "7.1 bad magic → Parse", "");

    check(err_is(run_glb(pack_glb("{not json", {})),
                  u1c::ErrKind::Parse, "GLB parse failed"),
          "7.2 bad JSON → Parse", "");

    {
      GlbBuilder g2;  // structurally sound carrier (empty meshes would fail earlier during cgltf pointer fixup)
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      u1c::Result<u1c::conv::ThreemfBuffer> e = run_glb(
          g2.build(node_leaf(0), "[0]",
                   ",\"extensionsRequired\":[\"KHR_draco_mesh_compression\"]"));
      check(err_is(e, u1c::ErrKind::InvalidArgument, "unsupported required extension"),
            "7.3 required draco → InvalidArgument", e.has_value() ? "" : e.error().message);
    }

    {
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      check(err_is(run_glb(g2.build(node_leaf(0), "[0]", "", true)),
                    u1c::ErrKind::InvalidArgument, "uri buffer"),
            "7.4 uri buffer → InvalidArgument", "");
    }
    {
      GlbBuilder g2;
      int p = g2.pos_acc_short({0, 0, 0, 100, 0, 0, 0, 100, 0});
      int i = g2.idx_acc({0, 1, 2});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) +
                  "},\"indices\":" + std::to_string(i) + "}]");
      check(err_is(run_glb(g2.build(node_leaf(0), "[0]")),
                    u1c::ErrKind::InvalidArgument, "POSITION must be"),
            "7.5 POSITION 5122 → InvalidArgument", "");
    }
    {
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, std::nanf("1"), 0, 0, 0, 0.1f, 0});
      int i = g2.idx_acc({0, 1, 2});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) +
                  "},\"indices\":" + std::to_string(i) + "}]");
      check(err_is(run_glb(g2.build(node_leaf(0), "[0]")),
                    u1c::ErrKind::Parse, "not finite"),
            "7.6 NaN vertex → Parse", "");
    }
    {
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int i = g2.idx_acc({0, 1, 5});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) +
                  "},\"indices\":" + std::to_string(i) + "}]");
      check(err_is(run_glb(g2.build(node_leaf(0), "[0]")),
                    u1c::ErrKind::Parse, "index out of bounds"),
            "7.7 index out of bounds → Parse", "");
    }
    {  // Cycle: nodes[0] → nodes[1] → nodes[0]. cgltf rejects at parse time
       // (multi-parent/cyclic structure is illegal) — earlier than this repo's
       // census on_path check (the latter is post-parse defense in depth)
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      std::string nodes = "[{\"mesh\":0,\"children\":[1]},{\"children\":[0]}]";
      u1c::Result<u1c::conv::ThreemfBuffer> e =
          run_glb(g2.build(nodes, "[0]"));
      check(err_is(e, u1c::ErrKind::Parse, "GLB parse failed"),
            "7.8 node cycle → rejected at parse time (no hang, no crash)", e.has_value() ? "" : e.error().message);
    }
    {  // Depth-34 chain (root = depth 0, leaf at depth 33)
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      std::string nodes = "[";
      for (int i = 0; i < 33; ++i)
        nodes += (i ? "," : "") + std::string("{\"children\":[") + std::to_string(i + 1) + "]}";
      nodes += ",{\"mesh\":0}]";
      check(err_is(run_glb(g2.build(nodes, "[0]")),
                    u1c::ErrKind::InvalidArgument, "hierarchy too deep"),
            "7.9 depth 34 → InvalidArgument", "");
    }
    {
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      check(err_is(run_glb(g2.build("[]", "[]")),
                    u1c::ErrKind::InvalidArgument, "scene is empty"),
            "7.10 empty scene → InvalidArgument", "");
    }
    {
      GlbBuilder g2;  // point primitives only → all skipped → scene is empty (no valid geometry)
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "},\"mode\":0}]");
      check(err_is(run_glb(g2.build(node_leaf(0), "[0]")),
                    u1c::ErrKind::InvalidArgument, "no valid geometry"),
            "7.11 point primitives only → no valid geometry", "");
    }
    {
      check(err_is(run_glb(std::vector<uint8_t>()),
                    u1c::ErrKind::Parse, "magic mismatch"),
            "7.12 empty bytes → Parse", "");
    }
  }

  // ---- 8. options parameter surface (settings four keys + color_overrides) + glb_scan ----------
  {
    // Carrier: two meshes (gray material 0.5 linear gray / plain no material), two top-level nodes
    auto build_two = []() {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int pb = g.pos_acc({0.5f, 0, 0, 0.6f, 0, 0, 0.5f, 0.1f, 0});
      int mt = g.mat_factor(0.5, 0.5, 0.5, 1.0);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"material\":" + std::to_string(mt) + "}]", "gray");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) + "}}]", "plain");
      std::string nodes =
          "[{\"name\":\"gray\",\"mesh\":0},{\"name\":\"plain\",\"mesh\":1}]";
      return g.build(nodes, "[0,1]");
    };
    auto slot_of = [](const u1c::Json& rep, const char* hex) -> const u1c::Json* {
      for (const auto& s : rep["filament_slots"])
        if (s.value("color", std::string()) == hex) return &s;
      return nullptr;
    };

    // 8.1 settings four keys (nozzle 0.6 → resolved echo + machine variant switch)
    {
      u1c::Json opt = u1c::Json{{"nozzle", "0.6"}};
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(build_two(), opt);
      check(r.has_value(), "8.1 options settings convert",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& st = r.value().report["settings"];
        check(st.value("nozzle", std::string()) == "0.6" &&
                  st.value("machine_id", std::string()) == "Snapmaker U1 (0.6 nozzle)",
              "8.1 nozzle 0.6 → machine variant Snapmaker U1 (0.6 nozzle)");
      }
    }

    // 8.2 color_overrides (merged): full override → palette compacted to the
    // explicit color; partial override → region repaint keeps the other colors
    {
      u1c::Json both = u1c::Json{{"color_overrides",
                                  u1c::Json{{"gray", "#112233"}, {"plain", "#112233"}}}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(build_two(), both);
      check(r.has_value(), "8.2 full override converts", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        check(rep["filament_slots"].size() == 1 && slot_of(rep, "#112233") != nullptr &&
                  rep["paint"].value("palette", -1) == 1,
              "8.2 full override with one color → single slot, palette compacted to #112233");
        check(slot_of(rep, "#BCBCBC") == nullptr && slot_of(rep, "#808080") == nullptr,
              "8.2 original mesh colors repainted away (no dead palette entries)");
      }
      u1c::Json part = u1c::Json{{"color_overrides", u1c::Json{{"plain", "#445566"}}}};
      u1c::Result<u1c::conv::ThreemfBuffer> r2 = run_glb(build_two(), part);
      check(r2.has_value(), "8.2 partial override converts", r2.has_value() ? "" : r2.error().message);
      if (r2) {
        const u1c::Json& rep = r2.value().report;
        const u1c::Json& slots = rep["filament_slots"];
        check(slots.size() == 2 &&
                  slots[0].value("color", std::string()) == "#BCBCBC" &&
                  slots[1].value("color", std::string()) == "#445566",
              "8.2 partial override: gray keeps #BCBCBC, plain region repainted #445566");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/ovr_p.3mf", r2.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/gray.model");
          ok = pc.size() == 2 && pc[0].empty() && pc[1] == "8";
        }
        check(ok, "8.2 partial override paints the plain region, gray stays the default slot",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 8.3 options parameter surface: full-table process keys (positive landing/echo)
    //     + error surface (non-object / unknown key / bad value / bad color /
    //     unknown part)
    {
      std::vector<uint8_t> glb = build_two();
      // Layer height follows the selected process unless explicitly overridden.
      for (const char* height : {"0.16", "0.24"}) {
        u1c::Json options = {{"process_preset", std::string(height) +
                                 "mm Standard @Snapmaker U1 (0.4 nozzle)"}};
        for (bool override_height : {false, true}) {
          if (override_height) options["layer_height"] = "0.12";
          const std::string expected = override_height ? "0.12" : height;
          auto result = run_glb(glb, options);
          check(result.has_value(), "8.3 selected process layer height converts",
                result ? "" : result.error().message);
          if (!result) continue;
          check(result.value().report["settings"]["layer_height"] == expected,
                "8.3 layer height report follows preset or explicit override");
          auto doc = load_buffer(tmp + "/preset_height.3mf", result.value().data);
          bool matches = false;
          if (doc) {
            auto cfg = doc.value().get_json("Metadata/project_settings.config");
            matches = cfg && cfg.value()["layer_height"] == expected;
          }
          check(matches, "8.3 artifact layer height follows preset or explicit override");
        }
      }
      u1c::Json craft = u1c::Json{{"nozzle", "0.6"},
                                   {"layer_height", "0.12"},
                                   {"wall_loops", "3"},
                                   {"ironing_type", "top"},
                                   {"initial_layer_speed", "35"}};
      u1c::Result<u1c::conv::ThreemfBuffer> ok_r = run_glb(glb, craft);
      check(ok_r.has_value(), "8.3 full-table process keys convert",
            ok_r.has_value() ? "" : ok_r.error().message);
      if (ok_r) {
        const u1c::Json& st = ok_r.value().report["settings"];
        check(st["nozzle"] == "0.6" && st["layer_height"] == "0.12" &&
                  st["wall_loops"] == "3" && st["ironing_type"] == "top" &&
                  st["initial_layer_speed"] == "35",
              "8.3 settings echoed verbatim after validation (slot keys + direct-write process keys)", st.dump());
        u1c::Result<u1c::ThreemfDoc> doc =
            load_buffer(tmp + "/craft.3mf", ok_r.value().data);
        bool land = false;
        if (doc) {
          u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
          if (ps) {
            const u1c::Json& cfg = ps.value();
            land = cfg["layer_height"] == "0.12" && cfg["wall_loops"] == "3" &&
                   cfg["ironing_type"] == "top" && cfg["initial_layer_speed"] == "35" &&
                   cfg["printer_settings_id"] == "Snapmaker U1 (0.6 nozzle)";
          }
        }
        check(land, "8.3 process keys written directly into project_settings (slot keys carried in via the machine chain)",
              doc.has_value() ? "" : doc.error().message);
      }
      u1c::Json arr = u1c::Json::array();
      arr.push_back("nozzle");
      check(err_is(run_glb(glb, arr), u1c::ErrKind::InvalidArgument,
                   "options: must be an object"),
            "8.3 options non-object → InvalidArgument", "");
      u1c::Json unk = u1c::Json{{"threads", "8"}};
      check(err_is(run_glb(glb, unk), u1c::ErrKind::InvalidArgument,
                   "settings: unknown field threads"),
            "8.3 unknown settings key → InvalidArgument (same message as manifest/mesh)", "");
      u1c::Json badnum = u1c::Json{{"wall_loops", 3}};
      check(err_is(run_glb(glb, badnum), u1c::ErrKind::InvalidArgument,
                   "settings.wall_loops: must be a string"),
            "8.3 numeric value → InvalidArgument (validate only, no normalization)", "");
      u1c::Json badenum = u1c::Json{{"ironing_type", "zzz"}};
      check(err_is(run_glb(glb, badenum), u1c::ErrKind::InvalidArgument,
                   "settings.ironing_type: must be one of the following values"),
            "8.3 bad enum → InvalidArgument (ruled by the table's enum_values)", "");
      u1c::Json badc = u1c::Json{{"color_overrides", u1c::Json{{"gray", "blue"}}}};
      check(err_is(run_glb(glb, badc), u1c::ErrKind::InvalidArgument,
                   "#RRGGBB"),
            "8.3 bad color → InvalidArgument", "");
      u1c::Json ghost = u1c::Json{{"color_overrides", u1c::Json{{"no_such_part", "#112233"}}}};
      check(err_is(run_glb(glb, ghost), u1c::ErrKind::InvalidArgument,
                   "unknown part"),
            "8.3 unknown part name → InvalidArgument (guards against scan/convert config drift)", "");
    }

    // 8.4 empty object ≡ no argument (default output unchanged — v1 behavior regression)
    {
      std::vector<uint8_t> glb = build_two();
      u1c::Result<u1c::conv::ThreemfBuffer> a = run_glb(glb);
      u1c::Result<u1c::conv::ThreemfBuffer> b =
          run_glb(glb, u1c::Json::object());
      u1c::Result<u1c::ThreemfDoc> da = a ? load_buffer(tmp + "/opt_a.3mf", a.value().data)
                                          : u1c::Result<u1c::ThreemfDoc>(u1c::fail(u1c::ErrKind::Internal, "conversion failed"));
      u1c::Result<u1c::ThreemfDoc> db = b ? load_buffer(tmp + "/opt_b.3mf", b.value().data)
                                          : u1c::Result<u1c::ThreemfDoc>(u1c::fail(u1c::ErrKind::Internal, "conversion failed"));
      check(a.has_value() && b.has_value() && da.has_value() && db.has_value() &&
                same_entries(da.value(), db.value()),
            "8.4 empty object and omitted argument produce identical outputs per entry");
    }

    // 8.5 glb_scan: name list (incl. _mirrored) + default colors + unreferenced warning + consistency with conversion
    {
      // Mixed signs + one unreferenced mesh (mesh 2 not in the scene)
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int ia = g.idx_acc({0, 1, 2});
      int pc = g.pos_acc({0.9f, 0, 0, 0.9f, 0.1f, 0, 0.9f, 0, 0.1f});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"indices\":" + std::to_string(ia) + "}]", "box");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pc) + "}}]", "unused");
      float sp[3] = {1, 1, 1}, sn[3] = {-1, 1, 1}, tz[3] = {0, 0, 0}, qi[4] = {0, 0, 0, 1};
      std::string nodes = "[" + node_trs("a", 0, tz, qi, sp) + "," +
                          node_trs("b", 0, tz, qi, sn) + "]";
      std::vector<uint8_t> glb = g.build(nodes, "[0,1]");
      std::string glb_path = tmp + "/scan_case.glb";
      u1c::fsio::write_file(
          glb_path,
          std::string_view(reinterpret_cast<const char*>(glb.data()), glb.size()));

      u1c::Result<u1c::Json> sc = u1c::conv::glb_scan(glb_path);
      check(sc.has_value(), "8.5 glb_scan succeeds", sc.has_value() ? "" : sc.error().message);
      bool names_ok = false, colors_ok = false, warn_ok = false;
      if (sc) {
        const u1c::Json& ms = sc.value()["models"];
        names_ok = ms.size() == 2 &&
                   ms[0].value("name", std::string()) == "box" &&
                   ms[1].value("name", std::string()) == "box_mirrored";
        colors_ok = names_ok &&
                    ms[0].value("color", std::string()) == "#808080" &&
                    ms[1].value("color", std::string()) == "#808080";
        warn_ok = false;
        for (const auto& w : sc.value()["warnings"])
          if (w.get<std::string>().find("is not referenced by the scene") != std::string::npos) warn_ok = true;
      }
      check(names_ok, "8.5 scan name list contains the mirrored variant suffix (box / box_mirrored)");
      check(colors_ok, "8.5 scan default color = material-derived (no material #808080)");
      check(warn_ok, "8.5 scan warnings contain the unreferenced mesh warning");

      // Merged conversion collapses the scan variants into one model named
      // after the first variant's mesh base name; the scan list remains the
      // color_overrides key domain
      u1c::Result<u1c::conv::ThreemfBuffer> cv = run_glb(glb);
      bool one = sc && cv && cv.value().report["models"].size() == 1 &&
                 cv.value().report["models"][0].value("name", std::string()) == "box";
      check(one, "8.5 convert collapses the scan variant list into a single model");

      // scan error surface: missing file → NotFound; bad magic → Parse
      check(err_is(u1c::conv::glb_scan(tmp + "/no_such.glb"), u1c::ErrKind::NotFound,
                   "file not found"),
            "8.5 scan missing file → NotFound", "");
      std::string bad = tmp + "/scan_bad.glb";
      u1c::fsio::write_file(bad, "not a glb container");
      check(err_is(u1c::conv::glb_scan(bad), u1c::ErrKind::Parse, "magic mismatch"),
            "8.5 scan bad magic → Parse", "");
    }
  }

  // ---- 9. max_colors color cap through the merged paint pipeline (quantize cap = max_colors) ------
  {
    // Color table (generated and verified offline by work/gen_maxcolors_table.py):
    // 21 separated colors plus 19 nearby shades exercise exact selection.
    // factor = srgb_lin(byte/255); the 9 decimal digits pass through
    // float32 (cgltf_float) → linear_to_srgb_byte restores them byte-exact.
    struct McColor { double f[3]; const char* hex; };
    const McColor far21[] = {
        {{0.00212468888, 0.0122864884, 0.0578054302}, "#071D44"},
        {{0.0051815167, 0.0437350293, 0.00856812562}, "#103B17"},
        {{0.00856812562, 0, 1}, "#1700FF"},
        {{0.0262412219, 0.37123768, 0.20863687}, "#2DA47E"},
        {{0.0273208916, 0.0975873471, 0.637596874}, "#2E58D1"},
        {{0.0437350293, 0.19806932, 0.00121410793}, "#3B7B04"},
        {{0.0886555863, 0.879622397, 0.000303526984}, "#54F101"},
        {{0.187820772, 0.102241733, 0.111932428}, "#785A5E"},
        {{0.205078736, 0.00334653576, 0.0129830323}, "#7D0B1E"},
        {{0.2195262, 0.12743768, 0.0116122452}, "#81641C"},
        {{0.242281122, 0.00212468888, 0.138431615}, "#870768"},
        {{0.270497791, 0.527115126, 0.79129794}, "#8EC0E6"},
        {{0.376262123, 0.955973353, 0.2195262}, "#A5FA81"},
        {{0.48514994, 0.00212468888, 0.783537792}, "#B907E5"},
        {{0.651405637, 0.768151147, 0.48514994}, "#D3E3B9"},
        {{0.737910409, 0.533276404, 0.0481718242}, "#DFC13E"},
        {{0.879622397, 0.109461711, 0.0382043716}, "#F15D37"},
        {{0.921581856, 0.00856812562, 0.138431615}, "#F61768"},
        {{0.938685728, 0.36130678, 0.814846572}, "#F8A2E9"},
        {{0.991102097, 0.0091340587, 0.48514994}, "#FE18B9"},
        {{1, 0.417885071, 0.332451536}, "#FFAD9C"},
    };
    const McColor dup19[] = {
        {{0, 0.00560539162, 0.0481718242}, "#00113E"},
        {{0, 0.0221738848, 0.00151763492}, "#002905"},
        {{0, 0.450785783, 0.254152094}, "#00B38A"},
        {{0.00972121732, 0.144128471, 0.814846572}, "#196AE9"},
        {{0.019382361, 0.2195262, 0}, "#268100"},
        {{0.049706566, 0.98225055, 0}, "#3FFD00"},
        {{0.230740049, 0.124771818, 0.171441101}, "#846373"},
        {{0.155926464, 0, 0.00273174285}, "#6E0009"},
        {{0.19806932, 0.0908417112, 0}, "#7B5500"},
        {{0.177888416, 0.000303526984, 0.138431615}, "#750168"},
        {{0.181164244, 0.527115126, 0.887923118}, "#76C0F2"},
        {{0.304987314, 1, 0.29177065}, "#96FF93"},
        {{0.637596874, 0.00402471702, 0.930110858}, "#D10DF7"},
        {{0.783537792, 0.964686248, 0.637596874}, "#E5FBD1"},
        {{0.930110858, 0.651405637, 0.0630100177}, "#F7D347"},
        {{0.879622397, 0.109461711, 0.0185002201}, "#F15D25"},
        {{1, 0.052860647, 0.19461783}, "#FF417A"},
        {{0.938685728, 0.391572478, 0.991102097}, "#F8A8FE"},
        {{1, 0.341914425, 0.318546778}, "#FF9E99"},
    };
    const int NFAR = 21, NDUP = 19;

    // Independent ΔE self-check (mirrors the filament.cpp formula, reusing no
    // kernel code): far colors pairwise ≥ 41; each near-duplicate's nearest
    // distance to all far colors ∈ [8,15] (its head) — guards against
    // transcription drift in the color table.
    {
      auto lin = [](double u) {
        return u <= 0.04045 ? u / 12.92 : std::pow((u + 0.055) / 1.055, 2.4);
      };
      auto hd = [](char ch) {
        return ch <= '9' ? ch - '0' : (ch | 32) - 'a' + 10;
      };
      auto lab_of = [&](const McColor& c) {
        double r = lin((hd(c.hex[1]) * 16 + hd(c.hex[2])) / 255.0);
        double g = lin((hd(c.hex[3]) * 16 + hd(c.hex[4])) / 255.0);
        double b = lin((hd(c.hex[5]) * 16 + hd(c.hex[6])) / 255.0);
        double x = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047;
        double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        double z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883;
        auto f = [](double t) {
          return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0;
        };
        double fx = f(x), fy = f(y), fz = f(z);
        return std::array<double, 3>{116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
      };
      auto de = [&](const McColor& a, const McColor& b) {
        auto la = lab_of(a), lb = lab_of(b);
        return std::sqrt(std::pow(la[0] - lb[0], 2) + std::pow(la[1] - lb[1], 2) +
                         std::pow(la[2] - lb[2], 2));
      };
      double min_far = 1e9, max_dup_head = 0, min_dup_other = 1e9;
      for (int i = 0; i < NFAR; ++i)
        for (int j = i + 1; j < NFAR; ++j) min_far = std::min(min_far, de(far21[i], far21[j]));
      for (const auto& d : dup19)
        for (int j = 0; j < NFAR; ++j) {
          double v = de(d, far21[j]);
          max_dup_head = std::max(max_dup_head, v < 20.0 ? v : 0);
          min_dup_other = std::min(min_dup_other, v < 20.0 ? 1e9 : v);
        }
      check(min_far >= 41.0, "9.0 color table self-check: far colors pairwise ΔE ≥ 41 (above threshold 40)",
            "min=" + jnum(min_far));
      check(max_dup_head >= 8.0 && max_dup_head <= 15.0,
            "9.0 color table self-check: each near-duplicate has ΔE ∈ [8,15] to some head (nearby but distinct colors)");
      check(min_dup_other >= 41.0, "9.0 color table self-check: near-duplicates ΔE ≥ 41 to the other heads (no false merge)");
    }

    // Carrier: n far colors (prefix) + all near-duplicates = 40-color flat GLB (one material per mesh)
    auto build_n = [&](int nfar, bool with_dups) {
      GlbBuilder g;
      std::vector<int> pos = {g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0})};
      std::string nodes, roots;
      int nm = 0;
      auto push = [&](const McColor& c) {
        int m = g.mat_factor(c.f[0], c.f[1], c.f[2], 1.0);
        g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pos[0]) +
                   "},\"material\":" + std::to_string(m) + "}]");
        if (nm) nodes += ",";
        nodes += node_leaf(nm);
        if (nm) roots += ",";
        roots += std::to_string(nm);
        ++nm;
      };
      for (int i = 0; i < nfar; ++i) push(far21[i]);
      if (with_dups)
        for (int i = 0; i < NDUP; ++i) push(dup19[i]);
      return g.build(nodes, "[" + roots + "]");  // roots needs the brackets (see the §1 case)
    };

    // 9.1 Retain the all 40 distinct colors, including nearby shades.
    {
      std::vector<uint8_t> glb = build_n(NFAR, true);
      auto r = run_glb(glb);
      check(r.has_value(), "9.1 40-color default converts", r ? "" : r.error().message);
      if (r) {
        const auto& ca = r.value().report["count_align"];
        const auto& slots = r.value().report["filament_slots"];
        check(ca.value("n_source", -1) == 40 && ca.value("m_template", -1) == 64 &&
                  ca.value("k_out", -1) == 40 && ca.value("status", std::string()) == "trim" &&
                  !ca.value("forced", true) && ca["merges"].empty(),
              "9.1 all 40 selected colors pass through assembly unchanged");
        std::set<std::string> got, want;
        for (const auto& slot : slots) got.insert(slot.value("color", std::string()));
        for (const auto& color : far21) want.insert(color.hex);
        for (int i = 0; i < NDUP; ++i) want.insert(dup19[i].hex);
        check(slots.size() == 40 && got == want, "9.1 retains the all 40 distinct source colors");
        auto again = run_glb(glb);
        check(again && again.value().report["filament_slots"] == slots,
              "9.1 retained colors and slot order are deterministic");
      }
    }

    // 9.2 max_colors=16: paint-time quantize stops opening entries at the cap
    //     → palette = the first 16 heads, the rest map nearest; align_count direct
    {
      std::vector<uint8_t> glb = build_n(NFAR, true);
      u1c::Json opt = u1c::Json{{"max_colors", 16}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(glb, opt);
      check(r.has_value(), "9.2 max_colors=16 converts", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& ca = r.value().report["count_align"];
        const u1c::Json& slots = r.value().report["filament_slots"];
        bool head16 = slots.size() == 16;  // set equality: dominant-first rotates the order
        if (head16) {
          std::vector<std::string> got, want;
          for (int i = 0; i < 16; ++i) {
            got.push_back(slots[static_cast<size_t>(i)].value("color", std::string()));
            want.push_back(far21[i].hex);
          }
          std::sort(got.begin(), got.end());
          std::sort(want.begin(), want.end());
          head16 = got == want;
        }
        check(ca.value("n_source", -1) == 16 && ca.value("m_template", -1) == 16 &&
                  ca.value("k_out", -1) == 16 &&
                  ca.value("status", std::string()) == "direct" &&
                  ca.value("forced", true) == false && ca["merges"].size() == 0 && head16,
              "9.2 palette capped at the first 16 heads; slots = far21[0..15] as a set");
      }
    }

    // 9.3 ≤N direct pass-through: 12 colors default → trim (k=12, m=64 — the
    //     old template 8-slot limit is lifted); 3 colors max_colors=3 →
    //     direct (n == m, no clustering)
    {
      std::vector<uint8_t> glb12 = build_n(12, false);
      u1c::Result<u1c::conv::ThreemfBuffer> r12 = run_glb(glb12);
      check(r12.has_value(), "9.3 12-color default converts", r12.has_value() ? "" : r12.error().message);
      if (r12) {
        const u1c::Json& ca = r12.value().report["count_align"];
        const u1c::Json& slots = r12.value().report["filament_slots"];
        check(ca.value("n_source", -1) == 12 && ca.value("m_template", -1) == 64 &&
                  ca.value("k_out", -1) == 12 &&
                  ca.value("status", std::string()) == "trim" && slots.size() == 12,
              "9.3 12 colors ≤ 64 → trim 1:1 pass-through (no longer bound by the template 8-slot limit)");
      }
      std::vector<uint8_t> glb3 = build_n(3, false);
      u1c::Json opt3 = u1c::Json{{"max_colors", 3}};
      u1c::Result<u1c::conv::ThreemfBuffer> r3 = run_glb(glb3, opt3);
      check(r3.has_value(), "9.3 3-color max_colors=3 converts", r3.has_value() ? "" : r3.error().message);
      if (r3) {
        const u1c::Json& ca = r3.value().report["count_align"];
        check(ca.value("k_out", -1) == 3 && ca.value("status", std::string()) == "direct",
              "9.3 n == m → direct (1:1, no clustering)");
      }
    }

    // Nearby shades must fill the cap without threshold-based merging.
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      std::string nodes, roots;
      std::set<std::string> expected;
      for (int i = 0; i < 40; ++i) {
        double srgb = (64 + i) / 255.0;
        double linear = std::pow((srgb + 0.055) / 1.055, 2.4);
        int mt = g.mat_factor(linear, linear, linear, 1);
        g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                   "},\"material\":" + std::to_string(mt) + "}]");
        if (i) { nodes += ","; roots += ","; }
        nodes += node_leaf(i);
        roots += std::to_string(i);
        if (i < 32) {
          char color[8];
          std::snprintf(color, sizeof color, "#%02X%02X%02X", 64 + i, 64 + i, 64 + i);
          expected.insert(color);
        }
      }
      auto glb = g.build(nodes, "[" + roots + "]");
      for (bool textures : {true, false}) {
        auto r = run_glb(glb, u1c::Json{{"paint_textures", textures}, {"max_colors", 32}});
        check(r.has_value(), "9.3 nearby shades convert with painting on or off", r ? "" : r.error().message);
        if (r) {
          std::set<std::string> got;
          for (const auto& slot : r.value().report["filament_slots"])
            got.insert(slot.value("color", std::string()));
          check(got == expected, "9.3 40 nearby shades retain exactly the first 32");
        }
      }
    }

    // Overflow maps to the nearest selected entry; selected shades never merge.
    {
      std::vector<std::string> palette;
      std::vector<uint8_t> mapping;
      const std::vector<std::string> colors = {"#404040", "#444444", "#434343", "#404040"};
      u1c::conv::detail::select_palette(colors, 2, palette, mapping);
      check(palette == std::vector<std::string>{"#404040", "#444444"} &&
                mapping == std::vector<uint8_t>{0, 1, 1, 0},
            "9.3 close retained colors stay distinct; overflow maps nearest and duplicates reuse slots");
      std::vector<u1c::fil::SourceSlot> slots;
      for (int i = 0; i < 3; ++i)
        slots.push_back({i, "PLA", "PLA", "PLA", colors[static_cast<size_t>(i)]});
      const auto plan = u1c::fil::select_count(slots, 2);
      check(plan.out_count == 2 && plan.slots[0].color == colors[0] &&
                plan.slots[1].color == colors[1] &&
                plan.groups == std::vector<std::vector<int>>{{0}, {1, 2}},
            "9.3 assembly overflow preserves selected entries without a second clustering pass");
      u1c::conv::detail::select_palette({}, 32, palette, mapping);
      check(palette.empty() && mapping.empty(), "9.3 empty palette selection clears outputs");
    }

    // Different triangle areas do not change first-seen color selection.
    {
      GlbBuilder g;
      std::string nodes, roots;
      std::set<std::string> expected;
      for (int i = 0; i < 40; ++i) {
        int pa = g.pos_acc({0, 0, 0, (i + 1) / 1024.0f, 0, 0, 0, 0.125f, 0});
        double u = (64 + i) / 255.0;
        double linear = std::pow((u + 0.055) / 1.055, 2.4);
        int mt = g.mat_factor(linear, linear, linear, 1);
        g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                   "},\"material\":" + std::to_string(mt) + "}]");
        if (i) { nodes += ","; roots += ","; }
        nodes += node_leaf(i);
        roots += std::to_string(i);
        if (i < 32) {
          char color[8];
          std::snprintf(color, sizeof color, "#%02X%02X%02X", 64 + i, 64 + i, 64 + i);
          expected.insert(color);
        }
      }
      auto glb = g.build(nodes, "[" + roots + "]");
      for (bool textures : {true, false}) {
        auto r = run_glb(glb, u1c::Json{{"paint_textures", textures}, {"max_colors", 32}});
        check(r.has_value(), "9.3 first-seen selection converts", r ? "" : r.error().message);
        if (r) {
          std::set<std::string> got;
          for (const auto& slot : r.value().report["filament_slots"])
            got.insert(slot.value("color", std::string()));
          check(got == expected && r.value().report["total_triangles"] == 40,
                "9.3 retain the first 32 colors regardless of area without adding triangles, with textures on or off");
          auto again = run_glb(glb, u1c::Json{{"paint_textures", textures}, {"max_colors", 32}});
          check(again && again.value().report["filament_slots"] == r.value().report["filament_slots"],
                "9.3 first-seen palette is deterministic");
        }
      }
    }

    // Reject input overflow before reducing the requested output palette.
    {
      auto build_colors = [](int count) {
        GlbBuilder g;
        int pa = g.pos_acc({0, 0, 0, 0.125f, 0, 0, 0, 0.125f, 0});
        std::string nodes, roots;
        for (int i = 0; i < count; ++i) {
          double u = (32 + i) / 255.0;
          double linear = std::pow((u + 0.055) / 1.055, 2.4);
          int mt = g.mat_factor(linear, linear, linear, 1);
          g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                     "},\"material\":" + std::to_string(mt) + "}]");
          if (i) { nodes += ","; roots += ","; }
          nodes += node_leaf(i);
          roots += std::to_string(i);
        }
        return g.build(nodes, "[" + roots + "]");
      };
      for (auto opt : {u1c::Json::object(), u1c::Json{{"max_colors", 64}}}) {
        auto accepted = run_glb(build_colors(64), opt);
        check(accepted && accepted.value().report["filament_slots"].size() == 64,
              "9.4 default and explicit cap 64 preserve all 64 colors");
        check(err_is(run_glb(build_colors(65), opt), u1c::ErrKind::GlbColorLimitExceeded,
                     "exceeds 64 distinct sampled colors"),
              "9.4 input limit remains 64 with the new output default");
      }
      for (bool textures : {true, false}) {
        auto opt = u1c::Json{{"paint_textures", textures}, {"max_colors", 1}};
        auto accepted = run_glb(build_colors(64), opt);
        check(accepted && accepted.value().report["filament_slots"].size() == 1,
              "9.4 exactly 64 input colors accepted with a smaller output cap");
        check(err_is(run_glb(build_colors(65), opt), u1c::ErrKind::GlbColorLimitExceeded,
                     "exceeds 64 distinct sampled colors"),
              "9.4 65 input colors rejected before output palette reduction");
      }
      const std::string input = tmp + "/too_many_colors.glb";
      const std::string output = tmp + "/too_many_colors.3mf";
      const auto glb = build_colors(65);
      const bool written = u1c::fsio::write_file(
          input, std::string_view(reinterpret_cast<const char*>(glb.data()), glb.size()));
      check(written, "9.4 write input with too many colors", input);
      if (written) {
        std::filesystem::remove(output);
        auto rejected = u1c::conv::glb_to_3mf(input, output);
        check(!rejected && rejected.error().kind == u1c::ErrKind::GlbColorLimitExceeded &&
                  !std::filesystem::exists(output),
              "9.4 rejected input does not create an output file");
      }
    }

    // 9.4 Error surface: 0 / -1 / 65 / 1.5 / "16" / true → InvalidArgument "1-64"
    {
      std::vector<uint8_t> glb = build_n(2, false);
      const std::pair<u1c::Json, const char*> bads[] = {
          {u1c::Json{{"max_colors", 0}}, "0"},
          {u1c::Json{{"max_colors", -1}}, "-1"},
          {u1c::Json{{"max_colors", 65}}, "65"},
          {u1c::Json{{"max_colors", 1.5}}, "1.5"},
          {u1c::Json{{"max_colors", "16"}}, "\"16\""},
          {u1c::Json{{"max_colors", true}}, "true"},
      };
      for (const auto& [opt, tag] : bads) {
        std::string what = std::string("9.4 max_colors=") + tag + " → InvalidArgument";
        check(err_is(run_glb(glb, opt), u1c::ErrKind::InvalidArgument,
                     "1-64"),
              what.c_str(), "");
      }
    }
  }

  // ---- 10. texture face painting (paint_color) ---------------------------------
  {
    auto warns_has = [](const u1c::Json& rep, const char* needle) {
      for (const auto& w : rep["warnings"])
        if (w.get<std::string>().find(needle) != std::string::npos) return true;
      return false;
    };

    // 10.1 Encoding gold table: whole-triangle states (Orca bitstream closed
    // form; anchors cross-checked against TriangleSelector::serialize output)
    {
      const std::pair<int, const char*> gold[] = {{1, "4"},  {2, "8"},  {3, "0C"}, {4, "1C"},
                                                  {7, "4C"}, {16, "DC"}, {17, "EC"}, {18, "0FC"},
                                                  {32, "EFC"}, {33, "0FFC"}};
      bool enc = true, dec = true;
      for (int n = 1; n <= 255; ++n) {
        for (const auto& [v, s] : gold)
          if (v == n) enc = enc && u1c::conv::detail::paint_color_of(n) == s;
        dec = dec && u1c::conv::detail::parse_paint_color(u1c::conv::detail::paint_color_of(n)) == n;
      }
      check(enc, "10.1 paint_color_of gold anchors (single nibble, terminal chunk, F-chain)");
      check(dec, "10.1 parse_paint_color inverts paint_color_of over 1..255");
      check(u1c::conv::detail::paint_color_of(0).empty() &&
                u1c::conv::detail::paint_color_of(256).empty() &&
                u1c::conv::detail::paint_color_of(-1).empty(),
            "10.1 out-of-range slots encode to empty");
      const char* bad[] = {"", "C", "3", "0F", "4F", "FC", "0G", "4c"};
      bool all_bad = true;
      for (const char* b : bad)
        all_bad = all_bad && u1c::conv::detail::parse_paint_color(b) == 0;
      check(all_bad, "10.1 malformed paint_color strings decode to 0");
    }

    // 10.2 Checkerboard: 2 texels (red|green), one triangle per texel at pure
    // texel-center UVs → 2 palette entries, 2 slots; dominant (red, tie →
    // smaller index) drives extruder 1 and its triangle omits the attribute
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0,
                          0.3f, 0, 0, 0.4f, 0, 0, 0.3f, 0.1f, 0});
      int ua = g.uv_acc({0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f,
                         0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f});
      int im = g.image(make_png(2, 1, {255, 0, 0, 0, 255, 0}));
      int tx = g.texture(im);  // no sampler → glTF default REPEAT
      int mt = g.mat_texture(1, 1, 1, 1, tx);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 ",\"TEXCOORD_0\":" + std::to_string(ua) +
                 "},\"material\":" + std::to_string(mt) + "}]", "paint_board");
      std::vector<uint8_t> glb = g.build("{\"name\":\"paint_board\",\"mesh\":0}", "[0]");
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(glb);
      check(r.has_value(), "10.2 checkerboard textured GLB converts",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        check(!warns_has(rep, "baseColorTexture"),
              "10.2 parse-time texture warning erased (every textured prim painted)");
        const u1c::Json& pnt = rep["paint"];
        check(pnt.value("assets", -1) == 1 && pnt.value("palette", -1) == 2 &&
                  pnt.value("clamped", true) == false && pnt["used_slots"].size() == 2,
              "10.2 paint report {assets:1, palette:2, used_slots 2, clamped:false}");
        check(rep["models"][0].value("paint_colors", -1) == 2 &&
                  rep["models"][0].value("extruder", -2) == 0,
              "10.2 models row: paint_colors 2, extruder 0 (report is 0-based)");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/paint.3mf", r.value().data);
        check(doc.has_value(), "10.2 painted output opens",
              doc.has_value() ? "" : doc.error().message);
        if (doc) {
          std::vector<std::string> pc =
              object_paint_colors(doc.value(), "3D/Objects/paint_board.model");
          check(pc.size() == 2 && pc[0].empty() && pc[1] == "8",
                "10.2 default-slot triangle omits paint_color; green triangle = state 2 \"8\"");
          u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
          check(ps && ps.value()["filament_colour"].size() == 2 &&
                    ps.value()["filament_colour"][0] == "#FF0000" &&
                    ps.value()["filament_colour"][1] == "#00FF00",
                "10.2 filament_colour = [#FF0000, #00FF00] (no basematerials carrier)");
          check(object_extruder(doc.value()) == "1",
                "10.2 model_settings extruder = 1 (dominant palette color's slot)");
        }
      }
    }

    // 10.3 Hue convergence: 16 fully-saturated hues, one triangle per texel;
    // adjacent ΔE > 10 → first 8 open the palette (max_colors cap), the rest
    // map nearest. HSL→RGB implemented test-side (q/p formula, no kernel code)
    {
      auto hsl_byte = [](double h_deg) {
        double h = h_deg / 360.0, q = 1.0, p = 0.0;  // s=1, l=0.5
        auto ch = [&](double t) {
          if (t < 0) t += 1;
          if (t > 1) t -= 1;
          if (t < 1.0 / 6) return p + (q - p) * 6 * t;
          if (t < 0.5) return q;
          if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
          return p;
        };
        return std::array<int, 3>{static_cast<int>(ch(h + 1.0 / 3) * 255 + 0.5),
                                  static_cast<int>(ch(h) * 255 + 0.5),
                                  static_cast<int>(ch(h - 1.0 / 3) * 255 + 0.5)};
      };
      const int NH = 16;
      std::vector<float> pos, uv;
      std::vector<uint8_t> img;
      for (int i = 0; i < NH; ++i) {
        float x = i * 0.1f;
        float u = (i + 0.5f) / NH;  // exact texel center: u*16-0.5 = i
        for (int c = 0; c < 3; ++c) {
          pos.insert(pos.end(), {x, 0, 0});
          uv.insert(uv.end(), {u, 0.5f});
        }
        pos[static_cast<size_t>(9 * i) + 3] += 0.05f;  // vert 1 +x
        pos[static_cast<size_t>(9 * i) + 8] = 0.05f;   // vert 2 +y
        auto rgb = hsl_byte(i * 360.0 / NH);
        img.insert(img.end(), {static_cast<uint8_t>(rgb[0]), static_cast<uint8_t>(rgb[1]),
                               static_cast<uint8_t>(rgb[2])});
      }
      GlbBuilder g;
      int pa = g.pos_acc(pos);
      int ua = g.uv_acc(uv);
      int im = g.image(make_png(NH, 1, img));
      int tx = g.texture(im);
      int mt = g.mat_texture(1, 1, 1, 1, tx);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 ",\"TEXCOORD_0\":" + std::to_string(ua) +
                 "},\"material\":" + std::to_string(mt) + "}]", "hues");
      std::vector<uint8_t> glb = g.build("{\"name\":\"hues\",\"mesh\":0}", "[0]");
      u1c::Json opt = u1c::Json{{"max_colors", 8}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(glb, opt);
      check(r.has_value(), "10.3 16-hue GLB max_colors=8 converts",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        const u1c::Json& pnt = rep["paint"];
        const u1c::Json& ca = rep["count_align"];
        check(pnt.value("palette", -1) == 8 && ca.value("k_out", -1) == 8 &&
                  ca.value("status", std::string()) == "direct",
              "10.3 palette retains the first 8 distinct colors; 8 distinct slots pass 1:1 (direct)");
        check(rep["models"][0].value("paint_colors", -1) == 8 &&
                  pnt["used_slots"].size() == 8,
              "10.3 all 8 slots exercised by the painted asset");
        std::set<std::string> valid;
        for (int j = 1; j <= 8; ++j) valid.insert(u1c::conv::detail::paint_color_of(j));
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/hues.3mf", r.value().data);
        bool paint_ok = doc.has_value();
        if (paint_ok) {
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/hues.model");
          paint_ok = pc.size() == static_cast<size_t>(NH);
          bool seen_empty = false;
          for (const std::string& v : pc) {
            if (v.empty()) {
              seen_empty = true;
            } else if (!valid.count(v)) {
              paint_ok = false;
            }
          }
          paint_ok = paint_ok && seen_empty;  // dominant slot triangles omit the attribute
        }
        check(paint_ok, "10.3 16 triangles: values ⊆ slots 1..8 encodings, default slot omitted",
              doc.has_value() ? "" : doc.error().message);
        u1c::Result<u1c::conv::ThreemfBuffer> again = run_glb(glb, opt);
        bool det = again.has_value();
        if (det) {
          u1c::Result<u1c::ThreemfDoc> d2 =
              load_buffer(tmp + "/hues2.3mf", again.value().data);
          det = d2.has_value() && doc.has_value() && same_entries(doc.value(), d2.value());
        }
        check(det, "10.3 quantization deterministic across calls (identical entry bytes)");
      }
    }

    // 10.4 Single-color texture → palette 1 → zero paint_color attributes;
    // paint_textures=false = legacy path byte-identical to a flat-color GLB
    {
      auto build_red = [](bool textured) {
        GlbBuilder g;
        int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0,
                            0.3f, 0, 0, 0.4f, 0, 0, 0.3f, 0.1f, 0});
        std::string prim = "{\"attributes\":{\"POSITION\":" + std::to_string(pa);
        if (textured) {
          int ua = g.uv_acc({0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f,
                             0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f});
          int im = g.image(make_png(1, 1, {255, 0, 0}));
          int tx = g.texture(im);
          int mt = g.mat_texture(1, 0, 0, 1, tx);  // red factor = the painted fallback color
          prim += ",\"TEXCOORD_0\":" + std::to_string(ua) + "},\"material\":" +
                  std::to_string(mt);
        } else {
          int mt = g.mat_factor(1, 0, 0, 1);
          prim += "},\"material\":" + std::to_string(mt);
        }
        prim += "}";
        g.add_mesh("[" + prim + "]", "flat_red");
        return g.build("{\"name\":\"flat_red\",\"mesh\":0}", "[0]");
      };
      std::vector<uint8_t> glb = build_red(true);
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(glb);
      check(r.has_value(), "10.4 single-color texture converts",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& pnt = r.value().report["paint"];
        check(pnt.value("palette", -1) == 1 && pnt["used_slots"].size() == 1,
              "10.4 palette collapses to 1; used_slots [1]");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/flat.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc =
              object_paint_colors(doc.value(), "3D/Objects/flat_red.model");
          ok = pc.size() == 2 && pc[0].empty() && pc[1].empty() &&
               object_extruder(doc.value()) == "1";
        }
        check(ok, "10.4 both triangles on the default slot → no paint_color attributes, extruder 1");
      }
      u1c::Json off = u1c::Json{{"paint_textures", false}};
      u1c::Result<u1c::conv::ThreemfBuffer> r2 = run_glb(glb, off);
      check(r2.has_value(), "10.4 paint_textures=false converts",
            r2.has_value() ? "" : r2.error().message);
      if (r2) {
        const u1c::Json& rep = r2.value().report;
        check(warns_has(rep, "uses a baseColorTexture, approximated by the flat baseColorFactor color"),
              "10.4 legacy baseColorTexture warning back verbatim");
        check(!rep.contains("paint") && !rep["models"][0].contains("paint_colors"),
              "10.4 no paint report keys on the legacy path");
        u1c::Result<u1c::conv::ThreemfBuffer> rf = run_glb(build_red(false));
        u1c::Result<u1c::ThreemfDoc> d_off = load_buffer(tmp + "/flat_off.3mf", r2.value().data);
        u1c::Result<u1c::ThreemfDoc> d_flat = load_buffer(tmp + "/flat_ref.3mf", rf.value().data);
        check(d_off.has_value() && d_flat.has_value() &&
                  same_entries(d_off.value(), d_flat.value()),
              "10.4 texture GLB with paint off ≡ flat-factor GLB byte-for-byte per entry");
      }
      check(err_is(run_glb(glb, u1c::Json{{"paint_textures", 1}}),
                   u1c::ErrKind::InvalidArgument, "options.paint_textures: must be a boolean"),
            "10.4 non-boolean paint_textures → InvalidArgument", "");
    }

    // 10.5 Fallback family: undecodable/uri images, missing/non-finite
    // TEXCOORD_0, basisu extension — every defect keeps the flat path, the
    // old warning text verbatim and zero paint keys (attribute count
    // mismatch is rejected by cgltf validation itself, before the kernel's
    // own count guard)
    {
      auto fb_build = [](const char* mode) {
        GlbBuilder g;
        int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0,
                            0.3f, 0, 0, 0.4f, 0, 0, 0.3f, 0.1f, 0});
        std::string attrs = "\"POSITION\":" + std::to_string(pa);
        if (std::strcmp(mode, "no-uv") != 0) {
          int ua = std::strcmp(mode, "nan-uv") == 0
                       ? g.uv_acc({std::nanf(""), 0.5f, 0.25f, 0.5f, 0.25f, 0.5f,
                                   0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f})
                       : g.uv_acc({0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f,
                                   0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f});
          attrs += ",\"TEXCOORD_0\":" + std::to_string(ua);
        }
        std::string extra;
        int mt;
        if (std::strcmp(mode, "uri") == 0) {  // texture 0 injected via extra
          mt = g.mat_texture(1, 0, 0, 1, 0);
          extra = ",\"images\":[{\"uri\":\"x.png\"}],\"textures\":[{\"source\":0}]";
        } else {
          std::vector<uint8_t> bytes =
              std::strcmp(mode, "badpng") == 0 || std::strcmp(mode, "basisu") == 0
                  ? std::vector<uint8_t>{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n',
                                         0, 0, 0, 0, 0, 0, 0, 0}
                  : make_png(2, 1, {255, 0, 0, 0, 255, 0});
          int tx = g.texture(g.image(bytes));
          mt = g.mat_texture(1, 0, 0, 1, tx);
          if (std::strcmp(mode, "basisu") == 0)
            extra = ",\"extensionsUsed\":[\"KHR_texture_basisu\"]";
        }
        g.add_mesh("[{\"attributes\":{" + attrs + "},\"material\":" + std::to_string(mt) +
                   "}]", "fb");
        return g.build("{\"name\":\"fb\",\"mesh\":0}", "[0]", extra);
      };
      const std::pair<const char*, const char*> cases[] = {
          {"badpng", ""}, {"no-uv", ""}, {"nan-uv", ""}, {"uri", ""},
          {"basisu", "unsupported extension KHR_texture_basisu"}};
      for (const auto& [mode, extra_needle] : cases) {
        std::string tag = std::string("10.5 ") + mode;
        u1c::Result<u1c::conv::ThreemfBuffer> rr =
            run_glb(fb_build(mode));
        check(rr.has_value(), (tag + " converts").c_str(),
              rr.has_value() ? "" : rr.error().message);
        if (rr) {
          const u1c::Json& rep = rr.value().report;
          check(warns_has(rep, "uses a baseColorTexture, approximated by the flat baseColorFactor color"),
                (tag + ": legacy warning kept verbatim").c_str());
          check(!rep.contains("paint") && !rep["models"][0].contains("paint_colors"),
                (tag + ": flat path, no paint keys").c_str());
          bool flat = false;
          for (const auto& s : rep["filament_slots"])
            if (s.value("color", std::string()) == "#FF0000") flat = true;
          check(flat, (tag + ": flat factor #FF0000 in the slot table").c_str());
          if (extra_needle[0])
            check(warns_has(rep, extra_needle), (tag + ": extension warning present").c_str());
        }
      }
    }

    // 10.6 COLOR_0 (no texture): texel defaults white → color = factor ×
    // vertex color in linear space; VEC4 alpha ignored
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int pb = g.pos_acc({0.5f, 0, 0, 0.6f, 0, 0, 0.5f, 0.1f, 0});
      int ca = g.color_acc({1, 0, 0, 1, 0, 0, 1, 0, 0}, 3);
      int cb = g.color_acc({0, 1, 0, 0.3f, 0, 1, 0, 0.3f, 0, 1, 0, 0.3f}, 4);
      int ma = g.mat_factor(0.5, 0.5, 0.5, 1.0);
      int mb = g.mat_factor(1, 1, 1, 1.0);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 ",\"COLOR_0\":" + std::to_string(ca) + "},\"material\":" +
                 std::to_string(ma) + "}]", "vc3");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) +
                 ",\"COLOR_0\":" + std::to_string(cb) + "},\"material\":" +
                 std::to_string(mb) + "}]", "vc4");
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(
          g.build("[{\"name\":\"vc3\",\"mesh\":0},{\"name\":\"vc4\",\"mesh\":1}]", "[0,1]"));
      check(r.has_value(), "10.6 vertex-colored GLB converts",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        check(rep["paint"].value("palette", -1) == 2 &&
                  rep["paint"].value("assets", -1) == 1 &&
                  rep["models"].size() == 1 &&
                  rep["models"][0].value("paint_colors", -1) == 2,
              "10.6 both vcolor prims painted into one merged model, 2 palette entries");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/vcol.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/vc3.model");
          ok = ps && ps.value()["filament_colour"].size() == 2 &&
               ps.value()["filament_colour"][0] == "#BC0000" &&   // (1,0,0) × 0.5 linear
               ps.value()["filament_colour"][1] == "#00FF00" &&   // alpha 0.3 ignored
               pc.size() == 2 && pc[0].empty() && pc[1] == "8";
        }
        check(ok, "10.6 filament_colour = [#BC0000, #00FF00] (linear multiply, alpha ignored)",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 10.7 Wrap modes at u=1.25 on a 2×1 red|green image: REPEAT folds to
    // texel 0 (red), CLAMP pins to texel 1 (green), MIRRORED folds
    // 0.75 onto texel 1 (green)
    {
      GlbBuilder g;
      int im = g.image(make_png(2, 1, {255, 0, 0, 0, 255, 0}));
      int t0 = g.texture(im);               // no sampler → glTF default REPEAT
      int t1 = g.texture(im, g.sampler(33071, 33071));   // CLAMP_TO_EDGE
      int t2 = g.texture(im, g.sampler(33648, 33648));   // MIRRORED_REPEAT
      const char* names[3] = {"wrap_def", "wrap_clamp", "wrap_mirror"};
      std::string nodes;
      for (int i = 0; i < 3; ++i) {
        float x = i * 0.5f;
        int pa = g.pos_acc({x, 0, 0, x + 0.1f, 0, 0, x, 0.1f, 0});
        int ua = g.uv_acc({1.25f, 0.5f, 1.25f, 0.5f, 1.25f, 0.5f});
        int mt = g.mat_texture(1, 1, 1, 1, i == 0 ? t0 : i == 1 ? t1 : t2);
        g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                   ",\"TEXCOORD_0\":" + std::to_string(ua) +
                   "},\"material\":" + std::to_string(mt) + "}]", names[i]);
        nodes += (i ? "," : "") + std::string("{\"name\":\"") + names[i] +
                 "\",\"mesh\":" + std::to_string(i) + "}";
      }
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build(nodes, "[0,1,2]"));
      check(r.has_value(), "10.7 wrap-mode GLB converts",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        const u1c::Json& slots = rep["filament_slots"];
        check(slots.size() == 2 &&
                  slots[0].value("color", std::string()) == "#00FF00" &&
                  slots[1].value("color", std::string()) == "#FF0000" &&
                  rep["models"].size() == 1 &&
                  rep["models"][0].value("extruder", -2) == 0,
              "10.7 samples [REPEAT, CLAMP, MIRRORED] → dominant green slot first, extruder 0 (0-based)");
        check(rep["paint"].value("palette", -1) == 2,
              "10.7 two distinct sample colors (#FF0000 / #00FF00)");
      }
    }

    // 10.8 color_overrides win over painting: tri_paint cleared, drop warning,
    // explicit color becomes the only slot
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0,
                          0.3f, 0, 0, 0.4f, 0, 0, 0.3f, 0.1f, 0});
      int ua = g.uv_acc({0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f,
                         0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f});
      int tx = g.texture(g.image(make_png(2, 1, {255, 0, 0, 0, 255, 0})));
      int mt = g.mat_texture(1, 1, 1, 1, tx);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 ",\"TEXCOORD_0\":" + std::to_string(ua) +
                 "},\"material\":" + std::to_string(mt) + "}]", "paint_board");
      u1c::Json ov = u1c::Json{{"color_overrides", u1c::Json{{"paint_board", "#123456"}}}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(
          g.build("{\"name\":\"paint_board\",\"mesh\":0}", "[0]"), ov);
      check(r.has_value(), "10.8 override over painting converts",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        check(warns_has(rep, "texture painting dropped in favor of the explicit color") &&
                  !warns_has(rep, "baseColorTexture"),
              "10.8 drop warning emitted; texture warning still erased");
        check(!rep.contains("paint") && rep["filament_slots"].size() == 1,
              "10.8 painting gone, a single explicit-color slot");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/ovr.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc =
              object_paint_colors(doc.value(), "3D/Objects/paint_board.model");
          ok = pc.size() == 2 && pc[0].empty() && pc[1].empty();
        }
        check(ok, "10.8 no paint_color attributes after the override");
      }
    }

    // 10.9 Mirrored variant shares the painting: one textured mesh instanced
    // by a positive and a negative-scale node → equal tri_paint on both
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0,
                          0.3f, 0, 0, 0.4f, 0, 0, 0.3f, 0.1f, 0});
      int ua = g.uv_acc({0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f,
                         0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f});
      int tx = g.texture(g.image(make_png(2, 1, {255, 0, 0, 0, 255, 0})));
      int mt = g.mat_texture(1, 1, 1, 1, tx);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 ",\"TEXCOORD_0\":" + std::to_string(ua) +
                 "},\"material\":" + std::to_string(mt) + "}]", "tm");
      std::string nodes =
          "[{\"name\":\"tm\",\"mesh\":0,\"scale\":[1,1,1]},"
          "{\"name\":\"tm\",\"mesh\":0,\"scale\":[-1,1,1]}]";
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build(nodes, "[0,1]"));
      check(r.has_value(), "10.9 mirrored textured GLB converts",
            r.has_value() ? "" : r.error().message);
      if (r) {
        check(r.value().report["paint"].value("assets", -1) == 1,
              "10.9 mirrored instances painted inside the single merged model");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/mir.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/tm.model");
          std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/tm.model");
          ok = pc.size() == 4 && pc[0].empty() && pc[1] == "8" &&
               pc[2].empty() && pc[3] == "8" &&  // the mirrored copy carries the same painting
               t.size() == 4 && t[2] == Tri{{6, 8, 7}} && t[3] == Tri{{9, 11, 10}};
        }
        check(ok, "10.9 merged tm: paint {\"\", \"8\", \"\", \"8\"}, mirrored copy flips winding",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 10.10 Under the cap no merging: two close reds (ΔE ≈ 2 < 10) on one
    // triangle each stay two distinct palette entries without threshold merging
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0,
                          0.3f, 0, 0, 0.4f, 0, 0, 0.3f, 0.1f, 0});
      int ua = g.uv_acc({0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f,
                         0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f});
      int tx = g.texture(g.image(make_png(2, 1, {255, 0, 0, 248, 0, 0})));
      int mt = g.mat_texture(1, 1, 1, 1, tx);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 ",\"TEXCOORD_0\":" + std::to_string(ua) +
                 "},\"material\":" + std::to_string(mt) + "}]", "close_reds");
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build("{\"name\":\"close_reds\",\"mesh\":0}", "[0]"));
      check(r.has_value(), "10.10 close-red GLB converts",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& pnt = r.value().report["paint"];
        check(pnt.value("palette", -1) == 2 && pnt["used_slots"].size() == 2,
              "10.10 2 distinct colors ≤ cap → palette 2, both slots used");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/close.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc =
              object_paint_colors(doc.value(), "3D/Objects/close_reds.model");
          u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
          ok = pc.size() == 2 && pc[0].empty() && pc[1] == "8" && ps &&
               ps.value()["filament_colour"].size() == 2 &&
               ps.value()["filament_colour"][0] == "#FF0000" &&
               ps.value()["filament_colour"][1] == "#F80000";
        }
        check(ok, "10.10 colors pass through unmerged (#FF0000 / #F80000), pc {\"\", \"8\"}",
              doc.has_value() ? "" : doc.error().message);
      }
    }
  }

  // ---- 11. multi-mesh merge: one painted model ---------------------------------
  {
    // Carrier: gray (#BCBCBC material) + plain (#808080 no material)
    auto build_two = []() {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int pb = g.pos_acc({0.5f, 0, 0, 0.6f, 0, 0, 0.5f, 0.1f, 0});
      int mt = g.mat_factor(0.5, 0.5, 0.5, 1.0);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"material\":" + std::to_string(mt) + "}]", "gray");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) + "}}]", "plain");
      std::string nodes =
          "[{\"name\":\"gray\",\"mesh\":0},{\"name\":\"plain\",\"mesh\":1}]";
      return g.build(nodes, "[0,1]");
    };
    auto part_count = [](const u1c::ThreemfDoc& doc) {
      size_t n = 0;
      for (const auto& e : doc.entries)
        if (e.first.rfind("3D/Objects/", 0) == 0) ++n;
      return n;
    };
    auto count_substr = [](const std::string& s, const char* needle) {
      size_t n = 0, at = 0;
      while ((at = s.find(needle, at)) != std::string::npos) {
        ++n;
        ++at;
      }
      return n;
    };

    // 11.1 structure: one model row, one part file, one component (root anchor)
    // + one build item; both mesh colors land in the paint palette
    {
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(build_two());
      check(r.has_value(), "11.1 two-mesh GLB converts", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        const u1c::Json& m0 = rep["models"];
        const u1c::Json& objs = rep["objects"];
        check(m0.size() == 1 && m0[0].value("name", std::string()) == "gray" &&
                  m0[0].value("triangles", -1) == 2 && m0[0].value("vertices", -1) == 6 &&
                  m0[0].value("dropped_degenerate", -1) == 0 &&
                  objs.size() == 1 && objs[0].value("kind", std::string()) == "assembly" &&
                  objs[0]["parts"].size() == 1,
              "11.1 models/objects rows collapse to one part under the root assembly");
        const u1c::Json& pnt = rep["paint"];
        check(pnt.value("assets", -1) == 1 && pnt.value("palette", -1) == 2 &&
                  pnt.value("clamped", true) == false && pnt["used_slots"].size() == 2,
              "11.1 paint report {assets:1, palette:2, used_slots 2}");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/m2.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          const std::string* xml = doc.value().get_text("3D/3dmodel.model");
          std::vector<std::vector<double>> tf = component_transforms(doc.value());
          // The carrier spans 600 mm: auto-fit factor 1000 x 100/600
          ok = part_count(doc.value()) == 1 &&
               doc.value().get_text("3D/Objects/gray.model") != nullptr && tf.size() == 1 &&
               xml &&
               xml->find("166.667 0 0 0 0 166.667 0 -166.667 0 0 0 0") != std::string::npos &&
               count_substr(*xml, "<item ") == 1;
        }
        check(ok, "11.1 one part file, one component with the root anchor, one build item",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 11.2 transform bake: per-node translations land in the merged vertex
    // buffer (tolerance vs %g rounding)
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]", "one");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]", "two");
      float t1[3] = {0.5f, -0.25f, 0.75f}, t2[3] = {-1, 2, 0};
      float q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
      std::string nodes = "[" + node_trs("a", 0, t1, q, s) + "," +
                          node_trs("b", 1, t2, q, s) + "]";
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build(nodes, "[0,1]"));
      check(r.has_value(), "11.2 translated pair converts", r.has_value() ? "" : r.error().message);
      if (r) {
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/bake.3mf", r.value().data);
        std::vector<std::array<double, 3>> v = object_vertices(doc.value(), "3D/Objects/one.model");
        std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/one.model");
        bool ok = v.size() == 6 && t.size() == 2 && t[0] == Tri{{0, 1, 2}} && t[1] == Tri{{3, 4, 5}};
        const double want[6][3] = {{0.5, -0.25, 0.75}, {0.6, -0.25, 0.75}, {0.5, -0.15, 0.75},
                                   {-1, 2, 0}, {-0.9, 2, 0}, {-1, 2.1, 0}};
        for (int i = 0; ok && i < 6; ++i)
          for (int c = 0; c < 3; ++c)
            ok = ok && std::fabs(v[static_cast<size_t>(i)][c] - want[i][c]) < 1e-6;
        check(ok, "11.2 per-node translations baked into the merged vertices");
      }
    }

    // 11.3 instances: one mesh referenced twice → geometry duplicated, both
    // placements at their own offsets
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int ia = g.idx_acc({0, 1, 2});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"indices\":" + std::to_string(ia) + "}]", "box");
      float t1[3] = {0, 0, 0}, t2[3] = {0.5f, 0, 0};
      float q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
      std::string nodes = "[" + node_trs("a", 0, t1, q, s) + "," +
                          node_trs("b", 0, t2, q, s) + "]";
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build(nodes, "[0,1]"));
      check(r.has_value(), "11.3 instanced mesh converts", r.has_value() ? "" : r.error().message);
      if (r) {
        check(r.value().report["models"][0].value("triangles", -1) == 2 &&
                  r.value().report["models"][0].value("vertices", -1) == 6,
              "11.3 two placements of one mesh double the geometry");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/inst.3mf", r.value().data);
        std::vector<std::array<double, 3>> v = object_vertices(doc.value(), "3D/Objects/box.model");
        double xmin1 = 1e9, xmax1 = -1e9, xmin2 = 1e9, xmax2 = -1e9;
        for (int i = 0; i < 3; ++i) {
          xmin1 = std::min(xmin1, v[static_cast<size_t>(i)][0]);
          xmax1 = std::max(xmax1, v[static_cast<size_t>(i)][0]);
        }
        for (int i = 3; i < 6; ++i) {
          xmin2 = std::min(xmin2, v[static_cast<size_t>(i)][0]);
          xmax2 = std::max(xmax2, v[static_cast<size_t>(i)][0]);
        }
        check(v.size() == 6 && std::fabs(xmax1 - 0.1) < 1e-6 &&
                  std::fabs(xmin2 - 0.5) < 1e-6 && std::fabs(xmax2 - 0.6) < 1e-6,
              "11.3 both instance copies sit at their own node offsets");
      }
    }

    // 11.4 flat colors → paint: every triangle indexed; a single flat mesh
    // keeps the legacy slot path (no paint keys)
    {
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(build_two());
      check(r.has_value(), "11.4 flat pair converts", r.has_value() ? "" : r.error().message);
      if (r) {
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/fp.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/gray.model");
          u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
          ok = pc.size() == 2 && pc[0].empty() && pc[1] == "8" && ps &&
               ps.value()["filament_colour"].size() == 2 &&
               ps.value()["filament_colour"][0] == "#BCBCBC" &&
               ps.value()["filament_colour"][1] == "#808080";
        }
        check(ok, "11.4 flat mesh colors ride the palette (dominant omitted, other = \"8\")",
              doc.has_value() ? "" : doc.error().message);
      }
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int mt = g.mat_factor(0.5, 0.5, 0.5, 1.0);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"material\":" + std::to_string(mt) + "}]", "solo");
      u1c::Result<u1c::conv::ThreemfBuffer> r2 =
          run_glb(g.build("{\"name\":\"solo\",\"mesh\":0}", "[0]"));
      check(r2.has_value() && r2.value().report["models"].size() == 1 &&
                !r2.value().report.contains("paint") &&
                r2.value().report["filament_slots"].size() == 1,
            "11.4 single flat mesh: no merge, no paint keys, one slot",
            r2.has_value() ? "" : r2.error().message);
    }

    // 11.5 override = region repaint: the named variant's triangles switch
    // color; the palette compacts (no dead entries)
    {
      u1c::Json ov = u1c::Json{{"color_overrides", u1c::Json{{"plain", "#445566"}}}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(build_two(), ov);
      check(r.has_value(), "11.5 region override converts", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& slots = r.value().report["filament_slots"];
        check(slots.size() == 2 &&
                  slots[0].value("color", std::string()) == "#BCBCBC" &&
                  slots[1].value("color", std::string()) == "#445566" &&
                  r.value().report["paint"].value("palette", -1) == 2,
              "11.5 plain region repainted #445566; #808080 compacted away");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/reg.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/gray.model");
          ok = pc.size() == 2 && pc[0].empty() && pc[1] == "8";
        }
        check(ok, "11.5 gray keeps the default slot, plain triangle = \"8\"",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 11.6 suffix keys: overrides address scan-variant names (_mirrored); the
    // two mirror halves take independent colors
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int ia = g.idx_acc({0, 1, 2});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"indices\":" + std::to_string(ia) + "}]", "box");
      float sp[3] = {1, 1, 1}, sn[3] = {-1, 1, 1}, tz[3] = {0, 0, 0}, qi[4] = {0, 0, 0, 1};
      std::string nodes = "[" + node_trs("a", 0, tz, qi, sp) + "," +
                          node_trs("b", 0, tz, qi, sn) + "]";
      u1c::Json ov = u1c::Json{{"color_overrides",
                                u1c::Json{{"box", "#AA0000"}, {"box_mirrored", "#00AA00"}}}};
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build(nodes, "[0,1]"), ov);
      check(r.has_value(), "11.6 mirror-suffix overrides convert",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& slots = r.value().report["filament_slots"];
        check(r.value().report["models"].size() == 1 && slots.size() == 2 &&
                  slots[0].value("color", std::string()) == "#AA0000" &&
                  slots[1].value("color", std::string()) == "#00AA00",
              "11.6 box / box_mirrored keys repaint their halves independently");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/suf.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/box.model");
          ok = pc.size() == 2 && pc[0].empty() && pc[1] == "8";
        }
        check(ok, "11.6 first half default slot, mirrored half = \"8\"",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 11.7 mirror + instances interleaved: winding flips exactly on the
    // negative-scale placements
    {
      GlbBuilder g;
      std::vector<float> pos;
      for (int k = 0; k < 2; ++k) {  // two triangles, vertices 0..5
        float x = k * 0.2f;
        pos.insert(pos.end(), {x, 0, 0, x + 0.1f, 0, 0, x, 0.1f, 0});
      }
      int pa = g.pos_acc(pos);
      int ia = g.idx_acc({0, 1, 2, 3, 4, 5});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"indices\":" + std::to_string(ia) + "}]", "mix");
      float sp[3] = {1, 1, 1}, sn[3] = {-1, 1, 1}, tz[3] = {0, 0, 0}, qi[4] = {0, 0, 0, 1};
      float ty[3] = {0, 0.5f, 0};
      std::string nodes = "[" + node_trs("p", 0, tz, qi, sp) + "," +
                          node_trs("m", 0, ty, qi, sn) + "," +
                          node_trs("q", 0, tz, qi, sp) + "]";
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build(nodes, "[0,1,2]"));
      check(r.has_value(), "11.7 pos/mirrored/pos converts", r.has_value() ? "" : r.error().message);
      if (r) {
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/mix.3mf", r.value().data);
        std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/mix.model");
        check(t.size() == 6 && t[0] == Tri{{0, 1, 2}} && t[1] == Tri{{3, 4, 5}} &&
                  t[2] == Tri{{6, 8, 7}} && t[3] == Tri{{9, 11, 10}} &&
                  t[4] == Tri{{12, 13, 14}} && t[5] == Tri{{15, 16, 17}},
              "11.7 only the middle (negative-scale) placement flips winding");
      }
    }

    // 11.8 paint_textures=false: merge still happens; flat/vertex colors still
    // paint, texture sampling is what gets disabled
    {
      u1c::Json off = u1c::Json{{"paint_textures", false}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(build_two(), off);
      check(r.has_value(), "11.8 paint-off flat pair converts",
            r.has_value() ? "" : r.error().message);
      if (r)
        check(r.value().report["models"].size() == 1 &&
                  r.value().report["paint"].value("palette", -1) == 2,
              "11.8 paint off: still merged, flat colors still painted");
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0,
                          0.3f, 0, 0, 0.4f, 0, 0, 0.3f, 0.1f, 0});
      int pb = g.pos_acc({1, 0, 0, 1.1f, 0, 0, 1, 0.1f, 0,
                          1.3f, 0, 0, 1.4f, 0, 0, 1.3f, 0.1f, 0});
      int ua = g.uv_acc({0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f,
                         0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f});
      int ub = g.uv_acc({0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f,
                         0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f});
      int tx = g.texture(g.image(make_png(2, 1, {255, 0, 0, 0, 255, 0})));
      int mt = g.mat_texture(1, 1, 1, 1, tx);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 ",\"TEXCOORD_0\":" + std::to_string(ua) +
                 "},\"material\":" + std::to_string(mt) + "}]", "t1");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) +
                 ",\"TEXCOORD_0\":" + std::to_string(ub) +
                 "},\"material\":" + std::to_string(mt) + "}]", "t2");
      std::string nodes = "[{\"name\":\"t1\",\"mesh\":0},{\"name\":\"t2\",\"mesh\":1}]";
      u1c::Result<u1c::conv::ThreemfBuffer> r2 =
          run_glb(g.build(nodes, "[0,1]"), off);
      check(r2.has_value(), "11.8 paint-off textured pair converts",
            r2.has_value() ? "" : r2.error().message);
      if (r2) {
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/toff.3mf", r2.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/t1.model");
          u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
          ok = pc.size() == 4 && pc == std::vector<std::string>{"", "", "", ""} && ps &&
               ps.value()["filament_colour"].size() == 1 &&
               ps.value()["filament_colour"][0] == "#FFFFFF";
        }
        check(ok && r2.value().report["paint"].value("palette", -1) == 1,
              "11.8 paint off: textures not sampled, factor white paints every triangle",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 11.9 single-mesh regression: the legacy layout survives verbatim
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int ia = g.idx_acc({0, 1, 2});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"indices\":" + std::to_string(ia) + "}]", "box");
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build("{\"name\":\"box\",\"mesh\":0}", "[0]"));
      check(r.has_value(), "11.9 single mesh converts", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/solo.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/box.model");
          ok = part_count(doc.value()) == 1 && t.size() == 1 && t[0] == Tri{{0, 1, 2}};
        }
        check(ok && rep["models"].size() == 1 && !rep.contains("paint") &&
                  rep["filament_slots"].size() == 1,
              "11.9 one placement: no merge, no paint, legacy slot table",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 11.10 buffer ≡ file on the merged path (entry bytes + report equality)
    {
      std::vector<uint8_t> glb = build_two();
      std::string glb_path = tmp + "/merge_case.glb";
      u1c::fsio::write_file(
          glb_path,
          std::string_view(reinterpret_cast<const char*>(glb.data()), glb.size()));
      std::string out_path = tmp + "/merge_file.3mf";
      u1c::Result<u1c::Json> fr = u1c::conv::glb_to_3mf(glb_path, out_path);
      u1c::Result<u1c::conv::ThreemfBuffer> br = run_glb(glb);
      check(fr.has_value() && br.has_value(), "11.10 merged file/buffer dual path converts",
            fr.has_value() || br.has_value() ? "" : fr.error().message);
      if (fr && br) {
        u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(out_path);
        u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/merge_buf.3mf", br.value().data);
        check(fd.has_value() && bd.has_value() && same_entries(fd.value(), bd.value()),
              "11.10 merged file and in-memory outputs are byte-identical per entry");
        u1c::Json frn = fr.value();
        frn["output"] = "<memory>";
        frn.erase("source");
        check(frn == br.value().report, "11.10 merged report keys match except output/source");
      }
    }

    // 11.11 max_colors=1: the palette collapses to one slot, every triangle
    // rides the default. The first distinct color is retained.
    {
      u1c::Json opt = u1c::Json{{"max_colors", 1}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(build_two(), opt);
      check(r.has_value(), "11.11 cap=1 converts", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        check(rep["paint"].value("palette", -1) == 1 &&
                  rep["filament_slots"].size() == 1 &&
                  rep["filament_slots"][0].value("color", std::string()) == "#BCBCBC",
              "11.11 cap 1: palette 1, single #BCBCBC slot");
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/cap1.3mf", r.value().data);
        bool ok = doc.has_value();
        if (ok) {
          std::vector<std::string> pc = object_paint_colors(doc.value(), "3D/Objects/gray.model");
          ok = pc.size() == 2 && pc[0].empty() && pc[1].empty() &&
               object_extruder(doc.value()) == "1";
        }
        check(ok, "11.11 all triangles on the default slot (no attributes), extruder 1",
              doc.has_value() ? "" : doc.error().message);
      }
    }

    // 11.12 naming: scene name wins; else first placement's mesh base name
    // (unnamed → mesh_N; multi-prim strips the _N suffix)
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int pb = g.pos_acc({1, 0, 0, 1.1f, 0, 0, 1, 0.1f, 0});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) + "}}]");
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(g.build("[{\"mesh\":0},{\"mesh\":1}]", "[0,1]"));
      check(r.has_value() && r.value().report["models"].size() == 1 &&
                r.value().report["models"][0].value("name", std::string()) == "mesh_1",
            "11.12 unnamed meshes → merged name = first mesh base name (mesh_1)",
            r.has_value() ? "" : r.error().message);

      GlbBuilder g2;
      int pc2 = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int pd2 = g2.pos_acc({1, 0, 0, 1.1f, 0, 0, 1, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pc2) + "}}]", "alpha");
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pd2) + "}}]", "beta");
      std::string json =
          "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,"
          "\"scenes\":[{\"name\":\"Scene\",\"nodes\":[0,1]}],"
          "\"nodes\":[{\"name\":\"alpha\",\"mesh\":0},{\"name\":\"beta\",\"mesh\":1}],"
          "\"meshes\":[" + g2.meshes + "],\"accessors\":[" + g2.accessors +
          "],\"bufferViews\":[" + g2.views +
          "],\"buffers\":[{\"byteLength\":" + std::to_string(g2.bin.size()) + "}]}";
      u1c::Result<u1c::conv::ThreemfBuffer> r2 =
          run_glb(pack_glb(json, g2.bin));
      check(r2.has_value() && r2.value().report["models"].size() == 1 &&
                r2.value().report["models"][0].value("name", std::string()) == "Scene",
            "11.12 named scene wins over mesh names",
            r2.has_value() ? "" : r2.error().message);

      GlbBuilder g3;
      int pe = g3.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int pf = g3.pos_acc({1, 0, 0, 1.1f, 0, 0, 1, 0.1f, 0});
      int m1 = g3.mat_factor(1, 0, 0, 1);
      int m2 = g3.mat_factor(0, 1, 0, 1);
      g3.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pe) +
                  "},\"material\":" + std::to_string(m1) + "},"
                  "{\"attributes\":{\"POSITION\":" + std::to_string(pf) +
                  "},\"material\":" + std::to_string(m2) + "}]",
                  "mp");
      u1c::Result<u1c::conv::ThreemfBuffer> r3 =
          run_glb(g3.build("{\"name\":\"n\",\"mesh\":0}", "[0]"));
      check(r3.has_value() && r3.value().report["models"].size() == 1 &&
                r3.value().report["models"][0].value("name", std::string()) == "mp" &&
                r3.value().report["models"][0].value("triangles", -1) == 2,
            "11.12 multi-primitive mesh → merged name = base name (suffix stripped)",
            r3.has_value() ? "" : r3.error().message);
    }
  }

  // ---- 12. Model sizing -------------------------------------------------------
  {
    auto size_is = [](const u1c::Json& rep, const char* key, double x, double y, double z) {
      if (!rep.contains(key) || rep[key].size() != 3) return false;
      return std::fabs(rep[key][0].get<double>() - x) < 1e-2 &&
             std::fabs(rep[key][1].get<double>() - y) < 1e-2 &&
             std::fabs(rep[key][2].get<double>() - z) < 1e-2;
    };
    auto has_warning = [](const u1c::Json& rep, const char* needle) {
      for (const auto& w : rep["warnings"])
        if (w.get<std::string>().find(needle) != std::string::npos) return true;
      return false;
    };
    // Lowest world Z of an object file's vertices through its component transform
    auto world_min_z = [&](const std::vector<uint8_t>& data, const char* entry) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/sizing.3mf", data);
      std::vector<std::vector<double>> tf = component_transforms(doc.value());
      std::vector<std::array<double, 3>> vs = object_vertices(doc.value(), entry);
      double mn = 1e30;
      for (const auto& v : vs)
        mn = std::min(mn, v[0] * tf[0][2] + v[1] * tf[0][5] + v[2] * tf[0][8] + tf[0][11]);
      return vs.empty() ? 1e30 : mn;
    };
    // Single triangle spanning 2 m (X) x 1 m (glTF Y = output Z)
    auto big_tri = [] {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 2, 0, 0, 0, 1, 0});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]");
      return g.build(node_leaf(0), "[0]");
    };

    // 12.1 Under the bed: meter size and root scale unchanged
    {
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(tri_glb(nullptr, nullptr, nullptr));
      check(r.has_value() && size_is(r.value().report, "source_size_mm", 100, 0, 100) &&
                size_is(r.value().report, "size_mm", 100, 0, 100) &&
                !has_warning(r.value().report, "exceeds the printable volume"),
            "12.1 under-bed model keeps its meter size, no fit warning",
            r.has_value() ? "" : r.error().message);
    }

    // 12.2 Grounding: a model translated below the bed lands on Z=0
    {
      float q[4] = {0, 0, 0, 1}, sc[3] = {1, 1, 1}, t[3] = {0, -0.05f, 0};
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(tri_glb(q, sc, t));
      check(r.has_value() &&
                std::fabs(world_min_z(r.value().data, "3D/Objects/mesh_1.model")) < 1e-2,
            "12.2 lowest point is grounded at Z=0", r.has_value() ? "" : r.error().message);
    }

    // 12.3 Over the bed: uniform fit to 100 mm + warning
    {
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(big_tri());
      check(r.has_value() && size_is(r.value().report, "source_size_mm", 2000, 0, 1000) &&
                size_is(r.value().report, "size_mm", 100, 0, 50) &&
                has_warning(r.value().report, "scaled to a 100 mm longest edge"),
            "12.3 over-bed model fits to a 100 mm longest edge with a warning",
            r.has_value() ? "" : r.error().message);
      if (r) {
        u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/sizing_fit.3mf", r.value().data);
        std::vector<std::vector<double>> tf = component_transforms(doc.value());
        check(tf.size() == 1 && std::fabs(tf[0][0] - 50) < 1e-6,
              "12.3 root transform carries factor 1000 x 100/2000 = 50");
      }
    }

    // 12.4 Explicit target: shrinks and enlarges, no fit warning
    {
      u1c::Result<u1c::conv::ThreemfBuffer> a =
          run_glb(big_tri(), u1c::Json{{"target_size_mm", 75}});
      check(a.has_value() && size_is(a.value().report, "size_mm", 75, 0, 37.5) &&
                !has_warning(a.value().report, "exceeds the printable volume"),
            "12.4 target_size_mm overrides the default fit",
            a.has_value() ? "" : a.error().message);
      u1c::Result<u1c::conv::ThreemfBuffer> b =
          run_glb(tri_glb(nullptr, nullptr, nullptr), u1c::Json{{"target_size_mm", 150.5}});
      check(b.has_value() && size_is(b.value().report, "size_mm", 150.5, 0, 150.5),
            "12.4 target_size_mm enlarges a small model",
            b.has_value() ? "" : b.error().message);
    }

    // 12.5 Explicit target over the bed: honored, warned
    {
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          run_glb(big_tri(), u1c::Json{{"target_size_mm", 500}});
      check(r.has_value() && size_is(r.value().report, "size_mm", 500, 0, 250) &&
                has_warning(r.value().report, "options.target_size_mm: model size"),
            "12.5 oversized explicit target is honored with a warning",
            r.has_value() ? "" : r.error().message);
    }

    // 12.6 Merged scene: bounds span every placement; the root xf carries the factor
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 1, 0, 0, 0, 1, 0});
      int pb = g.pos_acc({0, 0, 0, 1, 0, 0, 0, 1, 0});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]", "a");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) + "}}]", "b");
      float q[4] = {0, 0, 0, 1}, sc[3] = {1, 1, 1}, ta[3] = {0, -1, 0}, tb[3] = {3, 0, 0};
      std::string nodes = "[" + node_trs("na", 0, ta, q, sc) + "," +
                          node_trs("nb", 1, tb, q, sc) + "]";
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(g.build(nodes, "[0,1]"));
      check(r.has_value() && r.value().report["models"].size() == 1 &&
                size_is(r.value().report, "source_size_mm", 4000, 0, 2000) &&
                size_is(r.value().report, "size_mm", 100, 0, 50),
            "12.6 merged scene sizes the union of all placements",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const std::string name = r.value().report["models"][0].value("name", std::string());
        const std::string entry = "3D/Objects/" + name + ".model";
        check(std::fabs(world_min_z(r.value().data, entry.c_str())) < 1e-2,
              "12.6 merged scene is grounded at Z=0");
      }
    }

    // 12.7 Unreferenced vertices do not count toward the size
    {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0, 9, 9, 9});
      int ia = g.idx_acc({0, 1, 2});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"indices\":" + std::to_string(ia) + "}]");
      u1c::Result<u1c::conv::ThreemfBuffer> r = run_glb(g.build(node_leaf(0), "[0]"));
      check(r.has_value() && size_is(r.value().report, "size_mm", 100, 0, 100),
            "12.7 size ignores vertices no triangle references",
            r.has_value() ? "" : r.error().message);
    }

    // 12.8 glb_scan reports the unscaled size
    {
      std::vector<uint8_t> glb = big_tri();
      std::string path = tmp + "/scan_size.glb";
      u1c::fsio::write_file(
          path, std::string_view(reinterpret_cast<const char*>(glb.data()), glb.size()));
      u1c::Result<u1c::Json> sc = u1c::conv::glb_scan(path);
      check(sc.has_value() && size_is(sc.value(), "source_size_mm", 2000, 0, 1000),
            "12.8 glb_scan reports source_size_mm", sc.has_value() ? "" : sc.error().message);
    }

    // 12.9 Invalid target_size_mm values
    {
      const std::vector<u1c::Json> bad_values = {
          0, -1, "100", true, nullptr, std::numeric_limits<double>::infinity(),
          -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()};
      for (const u1c::Json& v : bad_values) {
        u1c::Json opt = u1c::Json::object();
        opt["target_size_mm"] = v;
        check(err_is(run_glb(big_tri(), opt), u1c::ErrKind::InvalidArgument,
                     "options.target_size_mm: must be a number greater than 0"),
              ("12.9 target_size_mm=" + v.dump() + " → InvalidArgument").c_str());
      }
      check(err_is(run_glb(tri_glb(nullptr, nullptr, nullptr),
                            u1c::Json{{"target_size_mm", std::numeric_limits<double>::max()}}),
                   u1c::ErrKind::InvalidArgument, "scaling exceeds the numeric range"),
            "12.9 finite target that overflows scaling is rejected");
    }
  }

  // Nearest sampling must not blend texels, including wrapped UV boundaries.
  {
    using namespace u1c::conv::detail;
    const std::array<uint8_t, 12> rgb = {255, 0, 0, 0, 255, 0,
                                         0, 0, 255, 255, 255, 255};
    TexSampler sampler;
    sampler.w = sampler.h = 2;
    sampler.rgb = rgb.data();
    sampler.srgb_lut = paint_srgb_lut();
    auto is_texel = [&](double u, double v, size_t index) {
      double color[3];
      sample_uv(sampler, u, v, color);
      for (int c = 0; c < 3; ++c)
        if (color[c] != sampler.srgb_lut[rgb[3 * index + c]]) return false;
      return true;
    };
    check(is_texel(0.49, 0.49, 0) && is_texel(0.5, 0.49, 1) &&
              is_texel(0.49, 0.5, 2) && is_texel(0.5, 0.5, 3),
          "nearest sampling preserves source colors at texel boundaries");
    check(is_texel(1, 1, 0) && is_texel(-0.01, -0.01, 3),
          "nearest REPEAT wraps positive and negative UVs");
    sampler.wrap_s = sampler.wrap_t = 33071;
    check(is_texel(1, 1, 3) && is_texel(-0.1, -0.1, 0),
          "nearest CLAMP pins UVs to edge texels");
    sampler.wrap_s = sampler.wrap_t = 33648;
    check(is_texel(1, 1, 3) && is_texel(1.75, -0.25, 0),
          "nearest MIRRORED_REPEAT reflects UVs and keeps endpoints");
    sampler.w = sampler.h = 1;
    check(is_texel(1, 1, 0), "nearest sampling supports a one-pixel texture");
  }

  // ---- 13. Adaptive texture subdivision --------------------------------------
  {
    using namespace u1c::conv::detail;
    std::vector<uint8_t> rgb(32 * 32 * 3, 255);
    for (int y = 11; y < 14; ++y)
      for (int x = 7; x < 10; ++x) {
        rgb[3 * (y * 32 + x) + 1] = 0;
        rgb[3 * (y * 32 + x) + 2] = 0;
      }
    TexSampler sampler;
    sampler.w = sampler.h = 32;
    sampler.rgb = rgb.data();
    sampler.srgb_lut = paint_srgb_lut();
    Mesh a, b;
    a.pos = {0, 0, 0, 1, 0, 0, 0, 1, 0}; a.idx = {0, 1, 2};
    b.pos = {1, 0, 0, 1, 1, 0, 0, 1, 0}; b.idx = {0, 1, 2};
    std::vector<float> uv = {5, 0, 6, 0, 5, 1}, empty_uv, empty_colors;
    std::vector<float> vc = {0, 0, 0.5f, 1, 0, 0.5f, 0, 1, 0.5f};
    auto original = a;
    auto stopped = refine_texture_meshes({{&a, &uv, &vc, &sampler}}, 0);
    check(stopped.limited && stopped.added == 0 && a.idx == original.idx && a.pos == original.pos,
          "13.1 subdivision budget leaves complete triangles unchanged");
    auto result = refine_texture_meshes({{&a, &uv, &vc, &sampler}, {&b, &empty_uv, &empty_colors, nullptr}});
    check(result.added > 0 && result.added < 2046 && !result.limited,
          "13.2 interior color island found despite identical corner/centroid samples; adaptive below uniform grid");
    using P = std::array<float, 3>;
    std::map<std::pair<P, P>, int> edges;
    double area = 0;
    bool winding = true, interpolated = true;
    for (const auto* m : {&a, &b}) {
      for (size_t t = 0; t < m->idx.size(); t += 3) {
        P p[3];
        for (int c = 0; c < 3; ++c) {
          uint32_t ix = m->idx[t + c];
          p[c] = {m->pos[3 * ix], m->pos[3 * ix + 1], m->pos[3 * ix + 2]};
        }
        double cross = (p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) -
                       (p[1][1] - p[0][1]) * (p[2][0] - p[0][0]);
        winding = winding && cross > 0;
        area += cross / 2;
        for (int c = 0; c < 3; ++c) {
          P x = p[c], y = p[(c + 1) % 3];
          if (y < x) std::swap(x, y);
          ++edges[{x, y}];
        }
      }
    }
    bool conforming = true;
    for (const auto& entry : edges) {
      const P& p = entry.first.first;
      const P& q = entry.first.second;
      bool boundary = (p[0] == q[0] && (p[0] == 0 || p[0] == 1)) ||
                      (p[1] == q[1] && (p[1] == 0 || p[1] == 1));
      conforming = conforming && entry.second == (boundary ? 1 : 2);
    }
    for (size_t i = 0; i < a.pos.size() / 3; ++i)
      interpolated = interpolated && uv[2 * i] == 5 + a.pos[3 * i] && uv[2 * i + 1] == a.pos[3 * i + 1] &&
                     vc[3 * i] == a.pos[3 * i] && vc[3 * i + 1] == a.pos[3 * i + 1] && vc[3 * i + 2] == 0.5f;
    check(conforming && winding && std::fabs(area - 1) < 1e-9,
          "13.3 material/UV seam edges conform, positive winding and area preserved");
    check(interpolated, "13.4 midpoint UV and linear vertex colors interpolate with positions");

    std::fill(rgb.begin(), rgb.end(), uint8_t{255});
    auto flat = original;
    std::vector<float> flat_uv = {0, 0, 1, 0, 0, 1};
    auto uniform = refine_texture_meshes({{&flat, &flat_uv, &empty_colors, &sampler}});
    check(uniform.added == 0 && !uniform.limited && flat.idx == original.idx,
          "13.5 constant texture does not inflate geometry");

    // A coarse square exercises refinement and exact source-color preservation.
    std::vector<uint8_t> quadrant(32 * 32 * 3);
    const uint8_t colors[4][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}};
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 32; ++x)
        for (int c = 0; c < 3; ++c)
          quadrant[3 * (y * 32 + x) + c] = colors[(y / 16) * 2 + x / 16][c];
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0, 0.1f, 0.1f, 0});
    int ua = g.uv_acc({5, 0, 6, 0, 5, 1, 6, 1});
    int ia = g.idx_acc({0, 1, 2, 1, 3, 2});
    int tx = g.texture(g.image(make_png(32, 32, quadrant)));
    int mt = g.mat_texture(1, 1, 1, 1, tx);
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               ",\"TEXCOORD_0\":" + std::to_string(ua) + "},\"indices\":" +
               std::to_string(ia) + ",\"material\":" + std::to_string(mt) + "}]", "detail");
    auto glb = g.build(node_leaf(0), "[0]");
    auto converted = run_glb(glb);
    check(converted.has_value(), "13.6 coarse textured square converts", converted ? "" : converted.error().message);
    if (converted) {
      const auto& rep = converted.value().report;
      std::set<std::string> palette;
      for (const auto& slot : rep["filament_slots"]) palette.insert(slot["color"].get<std::string>());
      check(rep["total_triangles"].get<int>() > 2 &&
                palette == std::set<std::string>{"#FF0000", "#00FF00", "#0000FF", "#FFFFFF"},
            "13.7 refinement preserves exactly the four source colors without a palette cap");
      auto doc = load_buffer(tmp + "/detail.3mf", converted.value().data);
      if (doc) {
        auto tris = object_triangles(doc.value(), "3D/Objects/detail.model");
        auto paint = object_paint_colors(doc.value(), "3D/Objects/detail.model");
        int default_slot = std::stoi(object_extruder(doc.value()));
        bool valid = paint.size() == tris.size();
        for (const auto& color : paint) {
          int slot = color.empty() ? default_slot : parse_paint_color(color);
          valid = valid && slot >= 1 && static_cast<size_t>(slot) <= rep["filament_slots"].size();
        }
        check(valid, "13.8 exported triangles reference valid retained color slots");
        auto again = run_glb(glb);
        auto doc2 = again ? load_buffer(tmp + "/detail_again.3mf", again.value().data) :
                           u1c::Result<u1c::ThreemfDoc>(u1c::fail(u1c::ErrKind::Internal, "conversion failed"));
        check(doc2 && same_entries(doc.value(), doc2.value()), "13.9 subdivision and palette are deterministic");
      } else check(false, "13.8 exported geometry loads", doc.error().message);
    }
    auto disabled = run_glb(glb, u1c::Json{{"paint_textures", false}});
    check(disabled && disabled.value().report["total_triangles"] == 2,
          "13.10 disabled texture painting preserves coarse geometry");
  }

  if (g_failed) {
    std::printf("\nFAILED: %d\n", g_failed);
    return 2;
  }
  std::printf("\nall passed\n");
  return 0;
}
