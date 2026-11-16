// In-memory mesh entry points (mesh_to_3mf / mesh_to_3mf_buffer; public
// declarations in include/u1c/converters.hpp): when the host process already
// holds indexed meshes, skip the STL temp-file hop and go straight to the
// assembly core (the Scene scene tree of assemble.h). The request is a scene
// graph: meshes geometry asset table + nodes hierarchy (glTF node style,
// SceneNode.resource index references; the tree synthesizer scene_from_nodes
// is in assemble.h, shared with the STL bytes-version front end). The two
// exits share pre-validation and the geometry source, differing only in the
// delivery form (output path on disk / ThreemfBuffer in-memory return); the
// mutually exclusive output semantics are validated up front by each exit.
// The error surface is independent of the manifest protocol (messages point
// at meshes[i] / nodes[...] / top-level fields); the four-key validation of
// options reuses the manifest path (reject_unknown/parse_settings, message
// text verbatim-identical).
#include <cmath>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "converters/mesh/assemble.h"

#include "u1c/converters.hpp"
#include "u1c/error.hpp"

namespace u1c::conv {
namespace {

using namespace u1c::conv::detail;

// Shared body: pre-validation (output semantics handled up front by each
// exit) + synthesize the Scene scene tree -> assemble (steps 3-9 shared
// with stl_to_3mf).
Result<Json> run_mesh(const MeshRequest& req, const std::string& out,
                      std::vector<uint8_t>* out_buf) {
  if (req.meshes.empty()) {
    return fail(u1c::ErrorCode::EmptyModel, "meshes: must be a non-empty array");
  }
  if (!known_unit(req.unit)) {
    return fail(u1c::ErrorCode::UnsupportedInputFeature, "unit: unknown unit: " + req.unit);
  }
  if (!req.options.is_object()) {
    return fail(u1c::ErrorCode::InvalidOptionType, "options: must be an object");
  }
  Settings st;
  if (!req.options.empty()) {
    // Key domain adjudicated entirely by the table (slot keys + direct-write
    // process keys laid out flat; see parse_settings)
    Result<Settings> st_r = parse_settings(req.options);
    if (!st_r) return fail(st_r.error());
    st = std::move(st_r.value());
  }

  // Per-mesh pre-validation: name defaulting -> validity/uniqueness ->
  // color -> array shape/finiteness/index domain -> degenerate counting
  // (semantics aligned with parse_stl's finish_triangle; an all-degenerate
  // mesh is an empty mesh and errors)
  Scene sc;
  sc.unit = req.unit;
  sc.settings = st;
  sc.assets.reserve(req.meshes.size());
  for (size_t i = 0; i < req.meshes.size(); ++i) {
    const MeshData& d = req.meshes[i];
    std::string name = d.name.empty() ? "mesh_" + std::to_string(i + 1) : d.name;
    std::string where = "meshes[" + std::to_string(i) + "]";
    if (!valid_object_name(name)) {
      return fail(u1c::ErrorCode::InvalidSceneStructure, where +
                                                             ".name: name is empty or contains illegal characters "
                                                             "(control chars and \\ / : * ? \" < > |): " +
                                                             name);
    }
    for (const AssetEntry& e : sc.assets)
      if (e.name == name) {
        return fail(u1c::ErrorCode::InvalidSceneStructure, "meshes: duplicate model name: " + name);
      }
    std::string color = d.color.empty() ? "#808080" : d.color;
    if (!is_hex6_color(color)) {
      return fail(u1c::ErrorCode::InvalidOptionValue, where + ".color: color must look like #RRGGBB");
    }
    if (d.pos.size() % 3 != 0) {
      return fail(u1c::ErrorCode::InvalidGeometry,
                  where + ".positions: vertex coordinate count must be a multiple of 3");
    }
    if (d.idx.size() % 3 != 0) {
      return fail(u1c::ErrorCode::InvalidGeometry, where + ".indices: triangle index count must be a multiple of 3");
    }
    for (float v : d.pos)
      if (!std::isfinite(v)) {
        return fail(u1c::ErrorCode::InvalidGeometry, where + ".positions: non-finite coordinate (NaN/Inf)");
      }
    const size_t nv = d.pos.size() / 3;
    size_t kept = 0;
    for (size_t t = 0; t + 2 < d.idx.size(); t += 3) {
      uint32_t a = d.idx[t], b = d.idx[t + 1], c = d.idx[t + 2];
      if (a >= nv || b >= nv || c >= nv) {
        return fail(u1c::ErrorCode::InvalidGeometry,
                    where + ".indices: index out of range (vertex count " + std::to_string(nv) + ")");
      }
      if (a != b && b != c && a != c) ++kept;  // 3MF MUST: v1/v2/v3 pairwise distinct
    }
    if (kept == 0) {
      return fail(u1c::ErrorCode::EmptyModel, where + ": no valid triangles (empty mesh or all degenerate)");
    }
    sc.assets.push_back(AssetEntry{std::move(name), std::move(color)});
  }

  // nodes scene graph -> Scene.nodes top-level forest (shared tree
  // synthesizer, same implementation as the STL bytes-version front end;
  // semantics/messages see the assemble.h comments)
  if (Result<void> ok =
          scene_from_nodes(sc, req.nodes, req.meshes.size(), "meshes");
      !ok)
    return fail(ok.error());

  // Geometry source: one copy of the pre-validated mesh + degenerate-triangle
  // filtering (indices re-stored, no welding)
  auto load_mesh = [&](size_t i) -> Result<ParsedStl> {
    const MeshData& d = req.meshes[i];
    ParsedStl p;
    p.mesh.pos = d.pos;
    p.mesh.idx.reserve(d.idx.size());
    for (size_t t = 0; t + 2 < d.idx.size(); t += 3) {
      if (d.idx[t] == d.idx[t + 1] || d.idx[t + 1] == d.idx[t + 2] ||
          d.idx[t] == d.idx[t + 2]) {
        ++p.dropped_degenerate;
        continue;
      }
      p.mesh.idx.push_back(d.idx[t]);
      p.mesh.idx.push_back(d.idx[t + 1]);
      p.mesh.idx.push_back(d.idx[t + 2]);
    }
    return p;
  };
  return assemble(sc, out, load_mesh, std::string(), out_buf);
}

// On-disk exit: output is required (no manifest directory to default from)
Result<Json> mesh_to_3mf_impl(const MeshRequest& req) {
  if (req.output.empty()) {
    return fail(u1c::ErrorCode::InvalidOutputPath,
                "output: must be non-empty (in-memory mesh input has no manifest directory default)");
  }
  return run_mesh(req, req.output, nullptr);
}

// In-memory output exit: output must be empty (the artifact is in the return
// value data; for on-disk intent use mesh_to_3mf)
Result<ThreemfBuffer> mesh_to_3mf_buffer_impl(const MeshRequest& req) {
  if (!req.output.empty()) {
    return fail(u1c::ErrorCode::InvalidOutputPath,
                "output: must be empty (the in-memory output version does not write to disk; the artifact is in the "
                "return value data)");
  }
  std::vector<uint8_t> data;
  Result<Json> rep = run_mesh(req, std::string(), &data);
  if (!rep) return fail(rep.error());
  return ThreemfBuffer{std::move(rep.value()), std::move(data)};
}
}  // namespace

Result<Json> mesh_to_3mf(const MeshRequest& req) {
  return guarded([&]() -> Result<Json> { return mesh_to_3mf_impl(req); });
}

Result<ThreemfBuffer> mesh_to_3mf_buffer(const MeshRequest& req) {
  return guarded([&]() -> Result<ThreemfBuffer> { return mesh_to_3mf_buffer_impl(req); });
}

}  // namespace u1c::conv
