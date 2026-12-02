// u1c converter layer public interface (u1c::conv). Layout: types first, then function declarations.
//
// Four conversion capabilities, all sharing one assembly pipeline (template/settings/
// color-grouped filament slots/plate-center relocation):
//  · STL parts → Orca project 3MF: stl_to_3mf (manifest file variant, v2 tree protocol
//    {assets[] asset table, nodes[] scene tree} — authoritative definition in the schema
//    and README under examples/convert-stl/) / stl_to_3mf_buffer (in-memory bytes variant)
//  · In-memory indexed mesh → 3MF: mesh_to_3mf (writes to disk) / mesh_to_3mf_buffer (in memory)
//  · GLB (glTF 2.0 binary) → 3MF: glb_to_3mf / glb_to_3mf_buffer (GlbRequest,
//    bytes in memory) + glb_scan
//  · 3MF → 3MF: threemf_to_3mf (project migration / generic model dual mode) /
//    threemf_to_3mf_buffer (bytes in and out of memory: source comes via
//    ThreemfRequest.source_bytes) + threemf_to_document (uncompressed entries) + probe_3mf
//
// Asset prerequisite: call u1c::init(asset root) first; without init → err(Init). Errors
// are always returned explicitly via Result: structural/semantic violations →
// InvalidArgument; corrupted content → Parse; referenced target missing → NotFound; IO
// failure → Io. Input strings are always UTF-8. p:UUID is derived deterministically from
// the request content — the same request yields byte-for-byte identical output across
// calls; calls may run concurrently after init. Each capability's mapping boundaries and
// report details are in the matching README sections.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"
#include "u1c/threemf_document.hpp"

namespace u1c::conv {

enum class SourceForm {
  Project,
  GenericModel,
};

enum class SourceSlicer {
  Unknown,
  SnapmakerOrca,
  BambuStudio,
  OrcaSlicer,
  Creality,
};

struct ThreemfProbe {
  SourceForm form = SourceForm::GenericModel;
  SourceSlicer slicer = SourceSlicer::Unknown;
  std::string application;
  bool slicer_inferred = false;

  /** @return Whether explicit metadata or the legacy profile signature identifies Snapmaker Orca. */
  bool is_snapmaker() const { return slicer == SourceSlicer::SnapmakerOrca; }
};

/** @brief In-memory 3MF conversion with JSON selections, optional process_config baseline, and flat process overrides. */
struct ThreemfRequest {
  std::vector<uint8_t> source_bytes;
  Json options = Json::object();
};

struct MeshTransform {
  double translation[3] = {0, 0, 0};
  double rotation[3] = {0, 0, 0};
  double scale[3] = {1, 1, 1};
};

using PlateId = uint32_t;

struct SceneNode {
  std::string name;
  std::optional<size_t> resource;
  MeshTransform transform;
  std::optional<PlateId> plate;
  Json property = Json::object();
  std::vector<SceneNode> children;
};

struct MeshData {
  std::string name;
  std::string color;
  std::vector<float> pos;
  std::vector<uint32_t> idx;
};

struct MeshRequest {
  std::vector<MeshData> meshes;
  std::string output;
  std::string unit = "millimeter";
  Json options = Json::object();
  std::vector<SceneNode> nodes;
};

struct StlAsset {
  std::vector<uint8_t> bytes;
  std::string name;
  std::string color;
};

struct StlRequest {
  std::vector<StlAsset> assets;
  std::vector<SceneNode> nodes;
  std::string unit = "millimeter";
  Json options = Json::object();
};

/**
 * @brief In-memory GLB conversion. options.target_size_mm sets the longest edge
 * (uniform scale); without it, models over the printable volume fit to 100 mm.
 * Models are always grounded at Z=0; the report carries source_size_mm/size_mm.
 * options.paint_textures (default true) adaptively subdivides textured meshes;
 * options.max_colors (1-64, default 64) retains distinct colors without threshold clustering;
 * overflow maps to the nearest retained color, selecting in first-seen traversal order.
 * More than 64 distinct sampled RGB colors returns ErrorCode::GlbColorLimitExceeded
 * before palette selection.
 * Subdivision limits are reported in warnings; paint_textures=false skips refinement.
 */
struct GlbRequest {
  std::vector<uint8_t> glb_bytes;
  Json options = Json::object();
};

/** @brief Converted entries in archive order; owns all payloads without packing or writing an output archive. */
struct ThreemfDocument {
  Json report;
  ThreemfEntries entries;
};

struct ThreemfBuffer {
  Json report;
  std::vector<uint8_t> data;
};

/** @brief Borrowed uncompressed bytes and package-relative path. */
struct EntryView {
  std::string_view path;
  std::string_view bytes;
};

/** @brief Borrowed source configuration and root metadata; geometry is supplied separately by the host. */
struct ProjectInput {
  std::string_view project_settings;
  std::optional<std::string_view> model_settings;
  EntryView root_model;
};

/** @brief Exact world-space XY bounds and maximum Z in build-item order; empty bounds denote absent geometry. */
struct InstanceBounds {
  std::string object_id;
  std::optional<std::array<double, 5>> bounds;
};

struct PlacedEntryPlan;

enum class EntryOperation { Keep, Replace, Remove };

/** @brief One entry's conversion result; replacement bytes belong to the caller. */
struct EntryEdit {
  EntryOperation operation = EntryOperation::Keep;
  std::string bytes;
  std::vector<std::string> warnings;
};

/** @brief Project settings edit, applied process keys, and serialized conversion details. */
struct ProjectSettingsEdit {
  EntryEdit edit;
  std::vector<std::string> kernel_process_keys;
  std::string report_json;
};

/** @brief Immutable analysis shared by the entries of one source project. */
class EntryConversionPlan {
 public:
  EntryConversionPlan(const EntryConversionPlan&) = default;
  EntryConversionPlan(EntryConversionPlan&&) noexcept = default;
  EntryConversionPlan& operator=(const EntryConversionPlan&) = default;
  EntryConversionPlan& operator=(EntryConversionPlan&&) noexcept = default;

 private:
  struct Data;
  explicit EntryConversionPlan(std::shared_ptr<const Data> data);
  std::shared_ptr<const Data> data_;

  friend Result<EntryConversionPlan> prepare_entry_conversion(const ProjectInput& source, const Json& options);
  friend Result<ProjectSettingsEdit> convert_project_settings_with_process(std::string_view source,
                                                                           const EntryConversionPlan& plan);
  friend Result<EntryEdit> convert_model_settings(std::string_view source, const EntryConversionPlan& plan);
  friend Result<std::string> entry_application(const EntryConversionPlan& plan);
  friend Result<PlacedEntryPlan> finish_entry_geometry(const std::vector<InstanceBounds>& instances,
                                                       const EntryConversionPlan& plan);
};

struct PlacedEntryPlan {
  EntryConversionPlan plan;
  std::vector<std::array<double, 2>> offsets;
  std::vector<std::string> warnings;
  /** @brief Source-to-output filament IDs; zero restores defaults, empty means identity. */
  std::vector<unsigned int> filament_remap;
};

/** @return A new immutable plan with placement and wipe-tower data, without reading any model XML. */
Result<PlacedEntryPlan> finish_entry_geometry(const std::vector<InstanceBounds>& instances,
                                              const EntryConversionPlan& plan);
/** @return Recognized Application value to apply before host model parsing. */
Result<std::string> entry_application(const EntryConversionPlan& plan);

Result<Json> stl_to_3mf(const std::string& manifest_path, const std::string& out_path = "");

Result<ThreemfBuffer> stl_to_3mf_buffer(const StlRequest& request);

Result<Json> mesh_to_3mf(const MeshRequest& req);

Result<ThreemfBuffer> mesh_to_3mf_buffer(const MeshRequest& req);

Result<Json> glb_to_3mf(const std::string& glb_path, const std::string& out_path = "",
                        const Json& options = Json::object());

Result<ThreemfBuffer> glb_to_3mf_buffer(const GlbRequest& req);

Result<Json> glb_scan(const std::string& glb_path);

/** @param options Same configuration object as ThreemfRequest.options; default output is converted_u1.3mf. */
Result<Json> threemf_to_3mf(const std::string& source_path, const std::string& out_path = "",
                            const Json& options = Json::object());

/** @return Report and generated 3MF bytes; no source or output paths are accepted in options. */
Result<ThreemfBuffer> threemf_to_3mf_buffer(const ThreemfRequest& req);

/** @return Uncompressed converted document; report output is <memory> and includes the source path. */
Result<ThreemfDocument> threemf_to_document(const std::string& source_path, const Json& options = Json::object());

/** @return Analyzed state for one editable project. Source views must outlive this call only. */
Result<EntryConversionPlan> prepare_entry_conversion(const ProjectInput& source, const Json& options = Json::object());

/** @return Project settings edit with applied process keys and serialized conversion details. */
Result<ProjectSettingsEdit> convert_project_settings_with_process(std::string_view source,
                                                                  const EntryConversionPlan& plan);

/** @return On-demand edit for the supplied model settings; skip the call when the entry is absent. */
Result<EntryEdit> convert_model_settings(std::string_view source, const EntryConversionPlan& plan);

/** @brief Read only the ZIP entries needed for source detection. Requires no init.
 * @return Source form and slicer metadata; legacy identification is heuristic. */
Result<ThreemfProbe> probe_3mf(const std::string& path);

/** @return Source metadata for an editable project from uncompressed entry bytes. */
Result<ThreemfProbe> probe_project(std::string_view root_model, std::string_view project_settings);

}  // namespace u1c::conv
