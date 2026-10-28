// u1c converter layer public interface (u1c::conv). Layout: types first, then function declarations.
//
// Four conversion capabilities, all sharing one assembly pipeline (template/settings/
// color-grouped filament slots/plate-center relocation):
//  · STL parts → Orca project 3MF: stl_to_3mf (manifest file variant, v2 tree protocol
//    {assets[] asset table, nodes[] scene tree} — authoritative definition in the schema
//    and README under examples/convert-stl/) / stl_to_3mf_buffer (in-memory bytes variant)
//  · In-memory indexed mesh → 3MF: mesh_to_3mf (writes to disk) / mesh_to_3mf_buffer (in memory)
//  · GLB (glTF 2.0 binary) → 3MF: glb_to_3mf / glb_to_3mf_buffer + glb_scan
//  · 3MF → 3MF: convert_3mf_to_3mf (project migration / generic model dual mode) + probe_3mf
//  · Unified dispatch convert(Kind, Request)
//
// Asset prerequisite: call u1c::init(asset root) first; without init → err(Init). Errors
// are always returned explicitly via Result: structural/semantic violations →
// InvalidArgument; corrupted content → Parse; referenced target missing → NotFound; IO
// failure → Io. Input strings are always UTF-8. p:UUID is derived deterministically from
// the request content — the same request yields byte-for-byte identical output across
// calls; calls may run concurrently after init. Each capability's mapping boundaries and
// report details are in the matching README sections.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::conv {

// ---- Types ----------------------------------------------------------------------

// Converter kind (dispatch key for convert; register new formats here)
enum class Kind {
  Threemf,  // 3MF→3MF project migration (u1-convert)
  Stl,      // STL part→3MF project assembly
  Glb,      // GLB (glTF 2.0 binary)→3MF project assembly
};

// 3MF source form (dispatch rule of convert_3mf_to_3mf)
enum class SourceForm {
  Project,       // Project 3MF (Bambu/Orca, contains project_settings.config) → migration
  GenericModel,  // Model-only 3MF (3MF Core geometry only) → assembly
};

// Request for convert / convert_3mf_to_3mf
struct Request {
  std::string source;  // Threemf: source 3mf; Stl: manifest path; Glb: GLB path
  std::string output;  // empty = each conversion's default output semantics
  std::string template_path;  // empty = built-in default template (Threemf only)
  std::string rules_path;     // empty = default rules asset (Threemf only)
  // Optional re-selections (unset = automatic suggestion; application order
  // machine→process→filament category→filament preset — a later one's validation
  // depends on the earlier ones, triggering their recomputation)
  std::optional<std::string> machine_id;
  std::optional<std::string> process_preset;
  std::optional<Json> filament_overrides;  // {"source slot index": category} (keys normalized via int())
  std::optional<Json> filament_presets;    // array of per-output-slot filament preset ids
  // Process-key passthrough overrides ({key: value}): key domain = the full key table of
  // rules/orca_override_fields.json (same table, same function as settings); role-less
  // direct-write keys mean the same on both paths. Empty/unset = no overrides.
  std::optional<Json> overrides;
};

// Node transform relative to the parent node (same semantics as manifest transform: scale
// first → fixed-axis X→Y→Z rotation (degrees) → translation; row-vector convention
// p' = p·S·Rx·Ry·Rz + t)
struct MeshTransform {
  double translation[3] = {0, 0, 0};
  double rotation[3] = {0, 0, 0};
  double scale[3] = {1, 1, 1};
};

using PlateId = uint32_t;  // plate index (1-based)

// Generic scene-graph node (glTF node style, shared protocol of the in-memory front ends):
// hierarchy decoupled from geometry resources — resource indexes into the owning Request's
// asset table (meshes[] / assets[]); resource and children may coexist (a group carrying
// its own geometry); having neither is invalid
struct SceneNode {
  std::string name;  // group name; empty → "assembly_<group index (1-based, pre-order)>"; must be empty on leaf nodes
  std::optional<size_t> resource;  // asset table index; nullopt = pure group node
  MeshTransform transform;         // relative to the parent node; top-level leaf = the standalone model's own transform
  std::optional<PlateId> plate;  // plate index (1-based; nullopt/0 = plate 1, out-of-int-range
                                 // values rejected with "must be ≥1"); effective at top level
                                 // only, set inside a group it is ignored with a warning
  Json property = Json::object();  // per-node properties {process key: "on-disk-form string"} —
                                   // key domain same as the request-level options' direct-write
                                   // process keys (table-driven validation); top-level
                                   // leaf/group = object-level, in-group leaf = part-level
                                   // (written to model_settings' <object>/<part> blocks); a
                                   // nested group does not form its own group, ignored with a
                                   // warning if set
  std::vector<SceneNode> children;
};

// Single in-memory mesh (indexed mesh, SoA flat layout; no welding — vertices written in input order)
struct MeshData {
  std::string name;   // object name; empty → "mesh_<i+1>" (i = index in meshes)
  std::string color;  // model color #RRGGBB; empty → "#808080" (gray, single filament)
  std::vector<float> pos;     // 3N: vertex xyz, flat
  std::vector<uint32_t> idx;  // 3T: triangle vertex indices
};

struct MeshRequest {
  std::vector<MeshData> meshes;  // ≥ 1: geometry asset table (referenced by nodes via index)
  std::string output;  // required: output 3mf path (in-memory input has no manifest directory to default from)
  std::string unit = "millimeter";
  Json options = Json::object();  // optional: same shape as manifest settings (full key-table
                                  // driven); empty object = all defaults
  std::vector<SceneNode> nodes;   // hierarchy; empty = flat (each mesh a standalone model,
                                  // assembly output byte-for-byte identical to the legacy form)
};

// Single STL part (in-memory bytes form)
struct StlAsset {
  std::vector<uint8_t> bytes;  // STL binary or ASCII bytes
  std::string name;   // object name; empty → "stl_<i+1>" (i = index in assets)
  std::string color;  // model color #RRGGBB; empty → "#808080" (gray, single filament)
};

struct StlRequest {
  std::vector<StlAsset> assets;  // ≥ 1: STL asset table (referenced by nodes via index)
  std::vector<SceneNode> nodes;  // hierarchy; empty = flat (each asset a standalone model)
  std::string unit = "millimeter";
  Json options = Json::object();  // optional: same shape as manifest settings; empty = all defaults
};

// In-memory delivery form of the 3mf output: report dict + 3mf project file binary (the
// complete zip archive byte stream; save-to-disk = the same pack written to a file). Entry
// contents are byte-for-byte stable across calls; zip metadata timestamps are wall-clock
// at second granularity.
struct ThreemfBuffer {
  Json report;                // report dict (varies by producer)
  std::vector<uint8_t> data;  // 3mf project file binary
};

// ---- Functions ------------------------------------------------------------------

// manifest (v2 tree protocol) + a set of STL parts → a project 3MF that Orca/BambuStudio
// opens directly. Empty out_path = use the manifest's output field (default output.3mf,
// relative to the manifest directory). Report dict (baseline shape of every in-memory
// front end's report):
//   {source, output, unit, settings{...}, models[{...}], assemblies[],
//    objects[{object_id, kind, name, parts[{model, part_id, instance_id,
//    extruder}]}], placement{...}, filament_slots[{...}], count_align{...},
//    total_triangles, diff_to_system, events[], warnings[]}
// (the assemblies key is emitted only when groups exist; not for flat requests)
Result<Json> stl_to_3mf(const std::string& manifest_path, const std::string& out_path = "");

// In-memory bytes variant of stl_to_3mf: STL parts come in from memory (for hosts without
// a filesystem, such as wasm). The file variant stl_to_3mf calls this function directly
// (v2 manifest → StlRequest parsing + output bytes written to disk; the file-variant
// report adds the source key and binary/bytes on models rows). Report =
// mesh_to_3mf_buffer's report shape; metadata
// validation failure → InvalidArgument (error path points at assets[i]; empty name
// defaults to stl_<i+1>, empty color to #808080), corrupted STL bytes → Parse.
Result<ThreemfBuffer> stl_to_3mf_buffer(const StlRequest& request);

// In-memory indexed mesh → 3MF (assembly pipeline same as stl_to_3mf). Report = the
// stl_to_3mf report minus the source key, and models rows without binary/bytes
// (STL-file-specific facts); the assemblies key is emitted when nodes contain groups
// (not emitted for flat). Validation violations → InvalidArgument (error path points at
// meshes[i] / nodes[...]; for nodes-side semantics see the SceneNode comment).
Result<Json> mesh_to_3mf(const MeshRequest& req);

// In-memory output variant of mesh_to_3mf: nothing written to disk; the output is
// returned as a ThreemfBuffer (report key-for-key identical to mesh_to_3mf, except
// output = "<memory>"). req.output must be empty (non-empty
// → InvalidArgument — disk-write intent goes through mesh_to_3mf).
Result<ThreemfBuffer> mesh_to_3mf_buffer(const MeshRequest& req);

// GLB → 3MF: structure-preserving scene-graph mapping (always hung under a synthetic
// root assembly that carries the glTF meters +Y-up → 3MF millimeters +Z-up conversion).
// Multi-placement scenes (several meshes/primitives/instances/mirror signs) merge into
// ONE model: per-placement transforms baked (mirror flips the winding), every mesh
// color — texture, COLOR_0 or flat factor — rides the per-triangle paint_color palette
// (Bambu/Orca face-paint carrier); single-placement scenes keep the flat slot path.
// Empty out_path = <stem>.3mf in the input's directory. options: settings keys (same as
// manifest) + color_overrides{part name: #RRGGBB} (merged scenes repaint the named
// variant's triangle region; names = the glb_scan list) + max_colors (1-32, default 32;
// caps the paint palette) + paint_textures (boolean, default true; false disables
// texture sampling only — merged scenes still paint flat/vertex colors).
// Report = mesh report shape + source key (= glb_path).
Result<Json> glb_to_3mf(const std::string& glb_path, const std::string& out_path = "",
                        const Json& options = Json::object());

// In-memory output variant of glb_to_3mf (report same as glb_to_3mf, except no source
// key and output = "<memory>"; req validation identical).
Result<ThreemfBuffer> glb_to_3mf_buffer(const std::vector<uint8_t>& glb_bytes,
                                        const Json& options = Json::object());

// GLB pre-scan (no assembly, no 3mf output): {models: [{name, color}], warnings: [...]}
// — the variant name list (including dedup/multi-primitive/mirroring suffixes) is
// exactly the key domain of color_overrides; conversion merges multi-placement scenes
// into one model, but overrides keep addressing these variant names.
Result<Json> glb_scan(const std::string& glb_path);

// 3MF→3MF one-shot migration (no session): report same as engine::convert. Source zip
// containing Metadata/project_settings.config → project-migration path (open_project +
// set_* in order + convert); otherwise the generic-model path (3MF Core geometry →
// assembly pipeline, report carries "mode":"generic" and "source"; Request re-selection
// semantics on this path in the README).
Result<Json> convert_3mf_to_3mf(const Request& req);

// 3MF source-form probing (public face of convert_3mf_to_3mf's dispatch rule; shared by
// CLI routing and web-ui upload splitting).
Result<SourceForm> probe_3mf(const std::string& path);

// Unified dispatch (centralized switch registry): Kind::Threemf → convert_3mf_to_3mf;
// Kind::Stl → stl_to_3mf(source, output); Kind::Glb → glb_to_3mf(source,
// output). A Kind disabled by feature trimming → InvalidArgument "unknown converter type".
Result<Json> convert(Kind kind, const Request& req);

}  // namespace u1c::conv
