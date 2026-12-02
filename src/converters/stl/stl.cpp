// Manifest-driven STL → Orca project 3MF assembly conversion front end (the
// v2 tree protocol is documented in examples/convert-stl/'s
// assembly.schema.json / README: {version:"2.0", unit, output, settings,
// assets[], nodes[]}; the v1 flat surface is rejected). stl_to_3mf is the
// manifest-file variant adapter of stl_to_3mf_buffer: manifest JSON parsing →
// output path resolution → assets bytes read on the fly → direct call to
// stl_to_3mf_buffer_impl (manifest-mode report: source key + binary/bytes
// columns on models rows) → output generation (pack bytes written to disk +
// the report's output key replaced with the actual path).
// The stl_to_3mf_buffer body also lives in this file: preflight (listing /
// metadata, mirroring the mesh entry message surface) + a synthesized Scene
// scene tree (assets resource table + nodes through the tree synthesizer
// scene_from_nodes (assemble.h), shared with the mesh front end) → parse_stl
// (binary/ASCII detection, exact bit-pattern vertex welding, degenerate
// triangle filtering — released as soon as reading finishes) → the assemble
// in-memory output variant (the surface for filesystem-less hosts such as
// wasm; the manifest-file variant's input stays wholly resident via
// StlRequest, the same shape as the in-memory variant). The assembly
// pipeline (settings / templates / color-clustering filament slots /
// plate-center relocation / packing) lives in the sunk assembly core
// converters/mesh/ (assemble.h), shared with the in-memory mesh entry
// mesh_to_3mf.
//
// STL parsing essentials: the detection order must not change — size formula
// first (correctly recognizes binary files whose 80-byte header starts with
// "solid"), otherwise an ASCII "solid" prefix is required; ASCII scans line
// by line for vertex tokens (case-insensitive, other tokens loosely
// ignored). Vertices are welded by 3×float32 bit pattern (~6× dedup, no
// NaN/±0 traps); welding happens right after reading and the raw bytes are
// released immediately (streaming memory control). The public protocol
// surface and report structure are documented in include/u1c/converters.hpp.
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "converters/mesh/assemble.h"

#include "u1c/converters.hpp"
#include "u1c/error.hpp"
#include "util/fsio.h"
#include "util/text.h"

namespace u1c::conv {
namespace {

using namespace u1c::conv::detail;

bool eq_ci(const char* a, const char* b, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    char ca = a[i], cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

// ---- Manifest parsing (structural layer, schema semantics hand-written) ----

Result<void> parse_vec3(const Json& arr, double out[3], const std::string& path,
                        const char* what) {
  if (!arr.is_array() || arr.size() != 3) {
    return bad(path, u1c::ErrorCode::InvalidTransform, std::string(what) + " must be an array of exactly 3 numbers");
  }
  for (int i = 0; i < 3; ++i) {
    if (!arr.at(i).is_number()) {
      return bad(path, u1c::ErrorCode::InvalidTransform, std::string(what) + " must be an array of exactly 3 numbers");
    }
    out[i] = arr.at(i).get<double>();
  }
  return {};
}

Result<Xf> parse_transform(const Json& j, const std::string& path) {
  if (!j.is_object()) {
    return bad(path, u1c::ErrorCode::InvalidTransform, "transform must be an object");
  }
  if (Result<void> ok = reject_unknown(j, {"translation", "rotation", "scale"}, path); !ok)
    return fail(ok.error());
  Xf xf;
  if (j.contains("translation")) {
    if (Result<void> ok = parse_vec3(j.at("translation"), xf.t, path + ".translation", "translation");
        !ok)
      return fail(ok.error());
  }
  if (j.contains("rotation")) {
    if (Result<void> ok = parse_vec3(j.at("rotation"), xf.r, path + ".rotation", "rotation"); !ok)
      return fail(ok.error());
  }
  if (j.contains("scale")) {
    if (Result<void> ok = parse_vec3(j.at("scale"), xf.s, path + ".scale", "scale"); !ok)
      return fail(ok.error());
  }
  return xf;
}

// Parsed product of the v2 manifest: the StlRequest input surface (assets
// bytes are read on the fly by the caller) + the output key
struct ParsedManifest {
  StlRequest req;      // unit/options/assets(name+color)/nodes tree
  std::string output;  // empty = default output.3mf
};

// Node object → SceneNode (key names align with the public nodes surface
// (wasm parse_nodes / cabi): {name, resource, transform, plate, property,
// children}). Structural-layer type checks happen here; semantic validation
// (either-or / out-of-range / leaf carrying name / group name domain, etc.)
// lives in scene_from_nodes; depth > 32 is intercepted first to guard against
// stack overflow (message identical to the kernel's)
Result<SceneNode> parse_node(const Json& j, const std::string& path, int depth) {
  if (depth > 32) {
    return fail(u1c::ErrorCode::SceneLimitExceeded, path + ": hierarchy too deep (> 32)");
  }
  if (!j.is_object()) {
    return bad(path, u1c::ErrorCode::InvalidOptionType, "must be an object");
  }
  if (Result<void> ok = reject_unknown(
          j, {"name", "resource", "transform", "plate", "property", "children"}, path); !ok)
    return fail(ok.error());
  SceneNode n;
  if (j.contains("name")) {
    const Json& nj = j.at("name");
    if (!nj.is_string()) {
      return bad(path + ".name", u1c::ErrorCode::InvalidOptionType, "must be a string");
    }
    n.name = nj.get_ref<const std::string&>();
  }
  if (j.contains("resource")) {
    const Json& rj = j.at("resource");
    if (!rj.is_number_unsigned() || rj.is_boolean()) {
      return bad(path + ".resource", u1c::ErrorCode::InvalidSceneStructure,
                 "must be a non-negative integer (assets index)");
    }
    n.resource = rj.get<size_t>();
  }
  if (j.contains("transform")) {
    Result<Xf> xf = parse_transform(j.at("transform"), path + ".transform");
    if (!xf) return fail(xf.error());
    n.transform = to_mesh_transform(xf.value());
  }
  if (j.contains("plate")) {
    const Json& pj = j.at("plate");
    if (!pj.is_number_integer() || pj.is_boolean() || pj.get<long long>() < 1 || pj.get<long long>() > 0xFFFFFFFFLL) {
      return bad(path + ".plate", u1c::ErrorCode::InvalidSceneStructure, "must be an integer ≥ 1");
    }
    n.plate = static_cast<PlateId>(pj.get<long long>());
  }
  if (j.contains("property")) {
    const Json& pp = j.at("property");
    if (!pp.is_object()) {
      return bad(path + ".property", u1c::ErrorCode::InvalidOptionType, "must be an object");
    }
    n.property = pp;  // key-value content (process key domain / on-disk shape) is validated at table level in kernel step 3.5
  }
  if (j.contains("children")) {
    const Json& cj = j.at("children");
    if (!cj.is_array()) {
      return bad(path + ".children", u1c::ErrorCode::InvalidOptionType, "must be an array");
    }
    n.children.reserve(cj.size());
    for (size_t c = 0; c < cj.size(); ++c) {
      Result<SceneNode> cn =
          parse_node(cj.at(c), path + ".children[" + std::to_string(c) + "]", depth + 1);
      if (!cn) return fail(cn.error());
      n.children.push_back(std::move(cn.value()));
    }
  }
  return n;
}

Result<ParsedManifest> parse_manifest(const Json& root) {
  if (!root.is_object()) {
    return bad("<root>", u1c::ErrorCode::InvalidOptionType, "top level must be an object");
  }
  // The version gate comes before reject_unknown: a v1 manifest
  // (models/assemblies keys) must land on the retirement migration message,
  // not "unknown field models"
  if (!root.contains("version")) {
    return bad("<root>", u1c::ErrorCode::RequiredArgumentMissing, "missing required field version");
  }
  const Json& version = root.at("version");
  if (version.is_string() && version.get_ref<const std::string&>() == "1.0") {
    return bad("version", u1c::ErrorCode::UnsupportedInputVersion,
               "manifest version 1.0 is retired: switch to the 2.0 tree protocol "
               "(see examples/convert-stl/demo/assembly.json for a sample)");
  }
  if (!version.is_string() || version.get_ref<const std::string&>() != "2.0") {
    return bad("version", u1c::ErrorCode::UnsupportedInputVersion, "must be \"2.0\"");
  }
  if (Result<void> ok =
          reject_unknown(root, {"version", "unit", "output", "settings", "assets", "nodes"},
                         "<root>");
      !ok)
    return fail(ok.error());

  ParsedManifest pm;
  if (root.contains("unit")) {
    const Json& u = root.at("unit");
    if (!u.is_string()) {
      return bad("unit", u1c::ErrorCode::InvalidOptionType, "must be a string");
    }
    std::string s = u.get<std::string>();
    if (!known_unit(s)) {
      return bad("unit", u1c::ErrorCode::UnsupportedInputFeature, "unknown unit: " + s);
    }
    pm.req.unit = std::move(s);
  }
  if (root.contains("output")) {
    const Json& o = root.at("output");
    if (!o.is_string() || !ends_with(o.get_ref<const std::string&>(), ".3mf")) {
      return bad("output", u1c::ErrorCode::InvalidOutputPath, "must end with .3mf");
    }
    pm.output = o.get<std::string>();
  }
  if (root.contains("settings")) {
    const Json& sj = root.at("settings");
    if (!sj.is_object()) {
      return bad("settings", u1c::ErrorCode::InvalidOptionType, "must be an object");
    }
    // The key domain is ruled entirely by the table (slot keys + direct-write process keys in any flat layout, see parse_settings)
    Result<Settings> st = parse_settings(sj);
    if (!st) return fail(st.error());
    pm.req.options = sj;
  }

  if (!root.contains("assets")) {
    return bad("assets", u1c::ErrorCode::RequiredArgumentMissing, "missing required field assets");
  }
  const Json& assets = root.at("assets");
  if (!assets.is_array() || assets.empty()) {
    return bad("assets", u1c::ErrorCode::EmptyModel, "must be a non-empty array");
  }
  pm.req.assets.reserve(assets.size());
  for (size_t i = 0; i < assets.size(); ++i) {
    const Json& j = assets.at(i);
    std::string path = "assets[" + std::to_string(i) + "]";
    if (!j.is_object()) {
      return bad(path, u1c::ErrorCode::InvalidOptionType, "must be an object");
    }
    if (Result<void> ok = reject_unknown(j, {"name", "color"}, path); !ok)
      return fail(ok.error());
    StlAsset e;
    if (!j.contains("name")) {
      return bad(path, u1c::ErrorCode::RequiredArgumentMissing, "missing required field name");
    }
    const Json& namej = j.at("name");
    if (!namej.is_string()) {
      return bad(path + ".name", u1c::ErrorCode::InvalidOptionType, "must be a string");
    }
    e.name = namej.get_ref<const std::string&>();
    if (!ends_with(e.name, ".stl")) {
      return bad(path + ".name", u1c::ErrorCode::InvalidInputPath, "must end with .stl: " + e.name);
    }
    if (!j.contains("color")) {
      return bad(path, u1c::ErrorCode::RequiredArgumentMissing, "missing required field color");
    }
    const Json& color = j.at("color");
    if (!color.is_string() || !is_hex6_color(color.get_ref<const std::string&>())) {
      return bad(path + ".color", u1c::ErrorCode::InvalidOptionValue, "color must look like #RRGGBB");
    }
    e.color = color.get<std::string>();
    pm.req.assets.push_back(std::move(e));
  }

  if (root.contains("nodes")) {  // optional/empty = flat layout (every resource becomes its own model)
    const Json& nodes = root.at("nodes");
    if (!nodes.is_array()) {
      return bad("nodes", u1c::ErrorCode::InvalidOptionType, "must be an array");
    }
    pm.req.nodes.reserve(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
      Result<SceneNode> n = parse_node(nodes.at(i), "nodes[" + std::to_string(i) + "]", 0);
      if (!n) return fail(n.error());
      pm.req.nodes.push_back(std::move(n.value()));
    }
  }
  return pm;
}

// ---- STL parsing + vertex welding --------------------------------------------

struct VKey {  // 3×float32 bit pattern (memcmp semantics; std::hash<float> is
  uint32_t b[3];  // not used — numeric equality folds ±0 and traps NaN)
  bool operator==(const VKey& o) const {
    return b[0] == o.b[0] && b[1] == o.b[1] && b[2] == o.b[2];
  }
};

struct VKeyHash {  // splitmix64-style final mix, bit-uniform
  size_t operator()(const VKey& k) const {
    uint64_t h = 0x9E3779B97F4A7C15ULL;
    for (uint32_t x : k.b) {
      h ^= x;
      h *= 0xFF51AFD7ED558CCDULL;
      h ^= h >> 29;
    }
    return static_cast<size_t>(h);
  }
};

Result<ParsedStl> parse_stl(const std::string& path, const std::string& bytes) {
  ParsedStl out;
  out.bytes = bytes.size();
  Mesh& mesh = out.mesh;
  std::unordered_map<VKey, uint32_t, VKeyHash> weld;

  auto feed = [&](const float v[3]) -> uint32_t {
    VKey key;
    std::memcpy(key.b, v, sizeof key.b);
    auto it = weld.find(key);
    if (it != weld.end()) return it->second;
    uint32_t id = static_cast<uint32_t>(mesh.pos.size() / 3);
    mesh.pos.insert(mesh.pos.end(), v, v + 3);
    weld.emplace(key, id);
    return id;
  };
  auto finish_triangle = [&](uint32_t v0, uint32_t v1, uint32_t v2) {
    if (v0 == v1 || v1 == v2 || v0 == v2) {  // 3MF MUST: v1/v2/v3 pairwise distinct
      ++out.dropped_degenerate;
      return;
    }
    mesh.idx.push_back(v0);
    mesh.idx.push_back(v1);
    mesh.idx.push_back(v2);
  };
  auto finite = [&](const float v[3]) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
  };

  // Detection (order must not change): the size formula comes first — it
  // correctly recognizes binary files whose 80-byte header starts with
  // "solid". If the exact formula mismatches but the face data still lands
  // fully in bounds (n>0 and 84+50n ≤ size), treat it as binary too — the
  // trailing-pad byte variant must not stray into the ASCII branch; bytes
  // 80..83 of ASCII text are almost always large values (printable
  // characters/newlines) and will not falsely hit
  bool is_binary = false;
  if (bytes.size() >= 84) {
    uint32_t n = 0;
    std::memcpy(&n, bytes.data() + 80, 4);
    uint64_t need = 84 + 50ULL * n;
    if (need == bytes.size() || (n > 0 && need < bytes.size())) is_binary = true;
  }
  // UTF-8 BOM (re-saved by a text editor): stripped before "solid" detection
  // (the body scan only recognizes vertex, unaffected)
  size_t bom = (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
                        static_cast<unsigned char>(bytes[1]) == 0xBB &&
                        static_cast<unsigned char>(bytes[2]) == 0xBF)
                   ? 3
                   : 0;
  if (!is_binary && !(bytes.size() >= bom + 5 && eq_ci(bytes.data() + bom, "solid", 5))) {
    return fail(u1c::ErrorCode::MalformedInput, "unrecognized STL format: " + text::py_path_str(path));
  }
  out.binary = is_binary;

  if (is_binary) {
    uint32_t n = 0;
    std::memcpy(&n, bytes.data() + 80, 4);
    weld.reserve(n);
    const char* rec = bytes.data() + 84;
    for (uint32_t t = 0; t < n; ++t, rec += 50) {  // 12B normal skipped + 3×12B vertices + 2B attr ignored
      uint32_t vi[3];
      for (int c = 0; c < 3; ++c) {
        float v[3];
        std::memcpy(v, rec + 12 + c * 12, sizeof v);
        if (!finite(v)) {
          return fail(u1c::ErrorCode::InvalidGeometry,
                      "STL coordinates not finite (NaN/Inf): " + text::py_path_str(path));
        }
        vi[c] = feed(v);
      }
      finish_triangle(vi[0], vi[1], vi[2]);
    }
  } else {
    // ASCII: scan line by line for vertex tokens (case-insensitive), other tokens ignored (lenient)
    size_t line_no = 0, vcount = 0;
    uint32_t tri[3];
    const char* p = bytes.c_str();
    const char* end = p + bytes.size();
    while (p < end) {
      const char* nl = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
      const char* eol = nl ? nl : end;
      ++line_no;
      const char* q = p;
      while (q < eol && (*q == ' ' || *q == '\t' || *q == '\r')) ++q;
      if (eol - q >= 6 && eq_ci(q, "vertex", 6)) {
        const char* cursor = q + 6;
        float v[3];
        for (int c = 0; c < 3; ++c) {
          char* stop = nullptr;
          double d = std::strtod(cursor, &stop);
          if (stop == cursor) {
            return fail(
                u1c::ErrorCode::InvalidGeometry,
                "STL line " + std::to_string(line_no) + " vertex has too few coordinates: " + text::py_path_str(path));
          }
          cursor = stop;
          v[c] = static_cast<float>(d);
        }
        if (!finite(v)) {
          return fail(u1c::ErrorCode::InvalidGeometry,
                      "STL coordinates not finite (NaN/Inf): " + text::py_path_str(path));
        }
        tri[vcount % 3] = feed(v);
        if (++vcount % 3 == 0) finish_triangle(tri[0], tri[1], tri[2]);
      }
      p = nl ? nl + 1 : end;
    }
    if (vcount == 0 || vcount % 3 != 0) {
      return fail(u1c::ErrorCode::InvalidGeometry,
                  "STL has no valid triangles or the vertex count is not a multiple of 3: " + text::py_path_str(path));
    }
  }
  if (mesh.idx.empty()) {
    return fail(u1c::ErrorCode::EmptyModel,
                "STL has no valid triangles (empty file or all degenerate): " + text::py_path_str(path));
  }
  return out;
}

// ---- Path utilities -----------------------------------------------------------

using text::dirname_of;  // Former local copy converged into util (same as the glb side)

// name is relative to the manifest directory: '\'→'/', rejects absolute paths / drive letters / .. escapes, folds ./
Result<std::string> resolve_rel(const std::string& dir, const std::string& name) {
  if (!name.empty() && (name[0] == '/' || name[0] == '\\')) {
    return fail(u1c::ErrorCode::InvalidInputPath, "manifest: path must not be absolute: " + name);
  }
  std::string norm;
  std::string seg;
  for (size_t i = 0; i <= name.size(); ++i) {
    char c = i < name.size() ? name[i] : '/';
    if (c == '/' || c == '\\') {
      if (seg == "..") {
        return fail(u1c::ErrorCode::InvalidInputPath, "manifest: path must not contain ..: " + name);
      }
      if (!seg.empty() && seg != ".") {
        if (seg.back() == ':') {
          return fail(u1c::ErrorCode::InvalidInputPath, "manifest: path must not be absolute: " + name);
        }
        if (!norm.empty()) norm += '/';
        norm += seg;
      }
      seg.clear();
    } else {
      seg += c;
    }
  }
  if (norm.empty()) {
    return fail(u1c::ErrorCode::InvalidInputPath, "manifest: path is empty: " + name);
  }
  return dir + "/" + norm;
}

// In-memory bytes variant body (defined below; non-empty source_path = the
// manifest-mode report surface when called directly by the manifest-file
// variant: source key + binary/bytes columns on models rows)
Result<ThreemfBuffer> stl_to_3mf_buffer_impl(const StlRequest& req,
                                             const std::string& source_path);

// Manifest-driven entry implementation: read + parse the manifest (v2 tree)
// → output path resolution → assets bytes read on the fly → direct call to
// stl_to_3mf_buffer_impl → output generation. The public surface stl_to_3mf
// sits behind only a guarded funnel.
Result<Json> stl_to_3mf_impl(const std::string& manifest_path, const std::string& out_path) {
  // 1. Read + parse the manifest (the structural layer does not touch assets)
  if (!fsio::exists(manifest_path)) {
    return fail(u1c::ErrorCode::InputFileNotFound, "file not found: " + text::py_path_str(manifest_path));
  }
  if (fsio::is_dir(manifest_path)) {
    return fail(u1c::ErrorCode::InvalidInputPath,
                "manifest path is a directory, not a file: " + text::py_path_str(manifest_path));
  }
  std::string manifest_bytes;
  if (!fsio::read_file(manifest_path, manifest_bytes)) {
    return fail(u1c::ErrorCode::InputReadFailed, "unable to read file: " + text::py_path_str(manifest_path));
  }
  Json root;
  try {
    root = Json::parse(manifest_bytes);
  } catch (const Json::exception&) {
    return fail(u1c::ErrorCode::MalformedInput, "manifest is not valid JSON: " + text::py_path_str(manifest_path));
  }
  Result<ParsedManifest> pm_r = parse_manifest(root);
  if (!pm_r) return fail(pm_r.error());
  ParsedManifest pm = std::move(pm_r.value());

  // 2. Output path: explicit argument → manifest.output → output.3mf next to the manifest
  std::string dir = dirname_of(manifest_path);
  std::string out;
  if (!out_path.empty()) {
    out = out_path;
  } else {
    Result<std::string> o = resolve_rel(dir, pm.output.empty() ? "output.3mf" : pm.output);
    if (!o) return fail(o.error());
    out = std::move(o.value());
  }

  // 3. assets bytes read on the fly (name is relative to the manifest
  //    directory; resolve_rel rejects absolute paths / .. / drive letters
  //    with the messages kept as-is; geometry content is not blocked at the
  //    structural layer — STL parse errors are on the Parse surface and are
  //    carried by load_mesh)
  for (StlAsset& a : pm.req.assets) {
    Result<std::string> full_r = resolve_rel(dir, a.name);
    if (!full_r) return fail(full_r.error());
    const std::string full = std::move(full_r.value());
    if (!fsio::exists(full)) {
      return fail(u1c::ErrorCode::InputFileNotFound, "STL file does not exist: " + text::py_path_str(full));
    }
    if (fsio::is_dir(full)) {
      return fail(u1c::ErrorCode::InvalidInputPath, "STL path is a directory: " + text::py_path_str(full));
    }
    if (!fsio::read_file(full, a.bytes)) {
      return fail(u1c::ErrorCode::InputReadFailed, "unable to read file: " + text::py_path_str(full));
    }
  }

  // 4. Direct call into the stl_to_3mf_buffer body (manifest_path passed
  //    through = manifest-mode report: source key + binary/bytes columns on
  //    models rows)
  Result<ThreemfBuffer> buf_r = stl_to_3mf_buffer_impl(pm.req, manifest_path);
  if (!buf_r) return fail(buf_r.error());
  ThreemfBuffer buf = std::move(buf_r.value());

  // 5. Output generation: data written to disk (= same tail as
  //    ThreemfDoc::save: mkdir parents + write pack bytes, identical Io
  //    messages — the bytes share the same origin as the data returned by
  //    stl_to_3mf_buffer); the report's output key is replaced with the
  //    actual path
  const std::vector<uint8_t>& data = buf.data;
  size_t slash = out.find_last_of("/\\");
  if (slash != std::string::npos && slash > 0) fsio::make_dirs(out.substr(0, slash));
  if (!fsio::write_file(out, std::string_view(reinterpret_cast<const char*>(data.data()), data.size()))) {
    return fail(u1c::ErrorCode::OutputWriteFailed, "unable to write file: " + text::py_path_str(out));
  }

  Json rep = std::move(buf.report);
  rep["output"] = out;  // the assemble in-memory output variant writes "<memory>"; the on-disk variant replaces it with the actual path
  return rep;
}

// ---- In-memory STL bytes → 3MF (stl_to_3mf_buffer) ----------------------------

// In-memory bytes variant body: preflight (listing / metadata, mirroring the
// mesh entry message surface) + a synthesized Scene scene tree (assets
// resource table + nodes tree synthesizer) → parse_stl geometry source → the
// assemble in-memory output variant. Geometry content is not blocked at
// preflight — STL parse errors are on the Parse surface and are carried by
// load_mesh. Non-empty source_path = direct call from the stl manifest-file
// variant (manifest-mode report: source key + binary/bytes columns on models
// rows); in that form names are file paths and the valid_object_name gate
// lets them through (the core stem_of sanitizes before writing to disk).
Result<ThreemfBuffer> stl_to_3mf_buffer_impl(const StlRequest& req,
                                             const std::string& source_path) {
  if (req.assets.empty()) {
    return fail(u1c::ErrorCode::EmptyModel, "assets: must be a non-empty array");
  }
  if (!known_unit(req.unit)) {
    return fail(u1c::ErrorCode::UnsupportedInputFeature, "unit: unknown unit: " + req.unit);
  }
  if (!req.options.is_object()) {
    return fail(u1c::ErrorCode::InvalidOptionType, "options: must be an object");
  }
  Settings st;
  if (!req.options.empty()) {
    // The key domain is ruled entirely by the table (slot keys + direct-write process keys in any flat layout, see parse_settings)
    Result<Settings> st_r = parse_settings(req.options);
    if (!st_r) return fail(st_r.error());
    st = std::move(st_r.value());
  }

  // Per-asset preflight: name defaulting → validity/uniqueness → color (plate numbers live on the nodes side)
  Scene sc;
  sc.unit = req.unit;
  sc.settings = st;
  sc.assets.reserve(req.assets.size());
  for (size_t i = 0; i < req.assets.size(); ++i) {
    const StlAsset& d = req.assets[i];
    std::string name = d.name.empty() ? "stl_" + std::to_string(i + 1) : d.name;
    std::string where = "assets[" + std::to_string(i) + "]";
    if (source_path.empty() && !valid_object_name(name)) {
      return fail(u1c::ErrorCode::InvalidSceneStructure, where +
                                                             ".name: name is empty or contains illegal characters"
                                                             " (control characters and \\ / : * ? \" < > |): " +
                                                             name);
    }
    for (const AssetEntry& e : sc.assets)
      if (e.name == name) {
        return fail(u1c::ErrorCode::InvalidSceneStructure, "assets: duplicate model name: " + name);
      }
    std::string color = d.color.empty() ? "#808080" : d.color;
    if (!is_hex6_color(color)) {
      return fail(u1c::ErrorCode::InvalidOptionValue, where + ".color: color must look like #RRGGBB");
    }
    sc.assets.push_back(AssetEntry{std::move(name), std::move(color)});
  }

  // nodes scene graph → Scene.nodes top-level forest (shared tree
  // synthesizer, semantics/messages same as the mesh front end; the v2
  // manifest-file variant and the in-memory variant share the nodes surface —
  // parent-consistency warnings are likewise emitted by the core); empty =
  // flat layout (walk never intervenes, assets[].name/color are the whole
  // truth)
  if (Result<void> ok =
          scene_from_nodes(sc, req.nodes, req.assets.size(), "assets");
      !ok)
    return fail(ok.error());

  // Geometry source: bytes copied into parse_stl (error message anchor = the object name); released as soon as the lambda returns
  auto load_mesh = [&](size_t i) -> Result<ParsedStl> {
    const StlAsset& d = req.assets[i];
    std::string bytes(reinterpret_cast<const char*>(d.bytes.data()), d.bytes.size());
    return parse_stl(sc.assets[i].name, bytes);
  };
  std::vector<uint8_t> data;
  Result<Json> rep = assemble(sc, std::string(), load_mesh, source_path, &data);
  if (!rep) return fail(rep.error());
  return ThreemfBuffer{std::move(rep.value()), std::move(data)};
}

}  // namespace

Result<Json> stl_to_3mf(const std::string& manifest_path, const std::string& out_path) {
  return guarded([&]() -> Result<Json> { return stl_to_3mf_impl(manifest_path, out_path); });
}

Result<ThreemfBuffer> stl_to_3mf_buffer(const StlRequest& req) {
  return guarded([&]() -> Result<ThreemfBuffer> {
    return stl_to_3mf_buffer_impl(req, std::string());
  });
}

}  // namespace u1c::conv
