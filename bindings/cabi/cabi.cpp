// 3mf_engine.dll -- thin C ABI layer for dynamic-loading hosts
// (LoadLibrary/GetProcAddress, other-language FFI); renamed from the mounted
// repo's 3mf_agent.dll. Zero core changes: UTF-8 pass-through only, report
// dict -> JSON serialization, Result failure -> error text (kind dropped --
// the C ABI has a text-only channel).
//
// Memory contract: the report strings returned on success by u1c_stl_to_3mf
// / u1c_glb_to_3mf / u1c_threemf_to_3mf / u1c_mesh_to_3mf /
// u1c_mesh_to_3mf_json are allocated on this DLL's heap; the caller must
// **not** free/delete them -- release via u1c_free (the DLL and the host CRT
// may differ). All exports are thread-safe (idempotent init; no shared
// mutable state).
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "u1c/converters.hpp"
#include "u1c/export.hpp"
#include "u1c/error.hpp"
#include "u1c/threemf_engine.hpp"
#include "u1c/u1c.hpp"

namespace {

// Copy msg into err within cap, truncating to keep the NUL; NULL err / cap 0 = drop
void set_err(char* err, size_t cap, const char* msg) {
  if (!err || cap == 0) return;
  size_t n = std::strlen(msg);
  if (n >= cap) n = cap - 1;
  std::memcpy(err, msg, n);
  err[n] = '\0';
}

#if U1C_FEATURE_MESH
// Scene-graph JSON -> SceneNode (u1c_mesh_to_3mf_json only; recursive
// isomorph; type/shape/depth messages mirror the pyd bridge -- the C ABI is
// text-only, semantic errors come from the kernel)
u1c::conv::SceneNode fill_scene_node(const u1c::Json& j, const std::string& where,
                                     int depth) {
  if (depth > 32) throw std::invalid_argument(where + ": hierarchy too deep (> 32)");
  if (!j.is_object()) throw std::invalid_argument(where + " must be a dict");
  for (auto it = j.begin(); it != j.end(); ++it) {
    const std::string& key = it.key();
    if (key != "name" && key != "resource" && key != "transform" &&
        key != "children" && key != "plate" && key != "property")
      throw std::invalid_argument(where + " unknown field " + key);
  }
  u1c::conv::SceneNode n;
  if (j.contains("name") && !j.at("name").is_null()) {
    if (!j.at("name").is_string())
      throw std::invalid_argument(where + ".name must be a string");
    n.name = j.at("name").get<std::string>();
  }
  if (j.contains("resource") && !j.at("resource").is_null()) {
    if (!j.at("resource").is_number_integer() || j.at("resource").is_boolean())
      throw std::invalid_argument(where + ".resource must be an integer");
    std::int64_t v = j.at("resource").get<std::int64_t>();
    if (v < 0) throw std::invalid_argument(where + ".resource must not be negative");
    n.resource = static_cast<size_t>(v);
  }
  if (j.contains("plate") && !j.at("plate").is_null()) {
    if (!j.at("plate").is_number_integer() || j.at("plate").is_boolean())
      throw std::invalid_argument(where + ".plate must be an integer");
    std::int64_t v = j.at("plate").get<std::int64_t>();
    if (v < 1 || v > 0xFFFFFFFFLL)
      throw std::invalid_argument(where + ".plate must be >=1 (0/unset = plate 1)");
    n.plate = static_cast<u1c::conv::PlateId>(v);
  }
  if (j.contains("property") && !j.at("property").is_null()) {
    if (!j.at("property").is_object())
      throw std::invalid_argument(where + ".property must be a dict");
    n.property = j.at("property");  // key/value validation at table level lives in the kernel
  }
  if (j.contains("transform") && !j.at("transform").is_null()) {
    const u1c::Json& tf = j.at("transform");
    if (!tf.is_object())
      throw std::invalid_argument(where + ".transform must be a dict");
    for (auto it = tf.begin(); it != tf.end(); ++it) {
      const std::string& key = it.key();
      if (key != "translation" && key != "rotation" && key != "scale")
        throw std::invalid_argument(where + ".transform unknown field " + key);
    }
    const char* tk[3] = {"translation", "rotation", "scale"};
    double* dst[3] = {n.transform.translation, n.transform.rotation, n.transform.scale};
    for (int k = 0; k < 3; ++k) {
      if (!tf.contains(tk[k])) continue;
      const u1c::Json& arr = tf.at(tk[k]);
      std::string w = where + ".transform." + tk[k];
      if (!arr.is_array() || arr.size() != 3)
        throw std::invalid_argument(w + " must be a list of 3 numbers");
      for (int i = 0; i < 3; ++i) {
        const u1c::Json& h = arr.at(i);
        if (!h.is_number())
          throw std::invalid_argument(w + " must be a list of 3 numbers");
        double v = h.get<double>();
        if (!std::isfinite(v))
          throw std::invalid_argument(where + ".transform contains NaN/Inf");
        dst[k][i] = v;
      }
    }
  }
  if (j.contains("children") && !j.at("children").is_null()) {
    const u1c::Json& ch = j.at("children");
    if (!ch.is_array())
      throw std::invalid_argument(where + ".children must be a list");
    n.children.reserve(ch.size());
    for (size_t i = 0; i < ch.size(); ++i)
      n.children.push_back(fill_scene_node(
          ch.at(i), where + ".children[" + std::to_string(i) + "]", depth + 1));
  }
  return n;
}
#endif  // U1C_FEATURE_MESH
}  // namespace

#if U1C_FEATURE_CONVERT
namespace {

/** @return Parsed native engine options or a typed JSON parse error. */
u1c::Result<u1c::Json> parse_engine_options(const std::string& options_json) {
  if (options_json.empty()) {
    return u1c::Json::object();
  }
  try {
    return u1c::Json::parse(options_json);
  } catch (const u1c::Json::exception& e) {
    return u1c::fail(u1c::ErrorCode::MalformedInput, std::string("options_json: ") + e.what());
  }
}

class ThreemfEngineImpl final : public u1c::ThreemfEngine {
 public:
  std::string version() const override { return u1c::version(); }

  u1c::Result<void> init(const std::string& asset_root, const std::string& presets_dir) override {
    if (asset_root.empty()) {
      return u1c::fail(u1c::ErrorCode::InvalidAssetConfiguration, "asset root must not be empty");
    }
    u1c::init(asset_root, presets_dir);  // static setup only, no IO, never throws
    return {};
  }

  u1c::Result<u1c::conv::ThreemfProbe> probe_3mf(const std::string& path) override {
    return u1c::guarded([&] { return u1c::conv::probe_3mf(path); });
  }

  u1c::Result<std::string> threemf_to_3mf(const std::string& source_path, const std::string& out_path,
                                          const std::string& options_json) override {
    u1c::Json options = u1c::Json::object();
    if (!options_json.empty()) {
      try {
        options = u1c::Json::parse(options_json);
      } catch (const std::exception& e) {  // malformed user data -> Parse (guarded would say Internal)
        return u1c::fail(u1c::ErrorCode::MalformedInput, std::string("options_json: ") + e.what());
      }
    }
    return u1c::guarded([&]() -> u1c::Result<std::string> {
      u1c::Result<u1c::Json> rep = u1c::conv::threemf_to_3mf(source_path, out_path, options);
      if (!rep) return u1c::fail(rep.error());
      // replace handler: source file names may be non-UTF-8; strict dump would
      // throw on the success path (same reason as u1c_threemf_to_3mf)
      return rep.value().dump(2, ' ', false, u1c::Json::error_handler_t::replace);
    });
  }

  u1c::Result<u1c::ThreemfDocumentResult> threemf_to_document(const std::string& source_path,
                                                              const std::string& options_json) override {
    return u1c::guarded([&]() -> u1c::Result<u1c::ThreemfDocumentResult> {
      auto options = parse_engine_options(options_json);
      if (!options) {
        return u1c::fail(options.error());
      }
      auto result = u1c::conv::threemf_to_document(source_path, options.value());
      if (!result) {
        return u1c::fail(result.error());
      }
      return u1c::ThreemfDocumentResult{result.value().report.dump(2, ' ', false, u1c::Json::error_handler_t::replace),
                                        std::move(result.value().entries)};
    });
  }

  u1c::Result<u1c::conv::EntryConversionPlan> prepare_entry_conversion(const u1c::conv::ProjectInput& source,
                                                                       const std::string& options_json) override {
    return u1c::guarded([&]() -> u1c::Result<u1c::conv::EntryConversionPlan> {
      auto options = parse_engine_options(options_json);
      if (!options) {
        return u1c::fail(options.error());
      }
      return u1c::conv::prepare_entry_conversion(source, options.value());
    });
  }

  u1c::Result<u1c::conv::EntryEdit> convert_project_settings(std::string_view source,
                                                             const u1c::conv::EntryConversionPlan& plan) override {
    return u1c::conv::convert_project_settings(source, plan);
  }

  u1c::Result<u1c::conv::EntryEdit> convert_model_settings(std::string_view source,
                                                           const u1c::conv::EntryConversionPlan& plan) override {
    return u1c::conv::convert_model_settings(source, plan);
  }

  u1c::Result<u1c::conv::EntryEdit> convert_model(u1c::conv::EntryView source,
                                                  const u1c::conv::EntryConversionPlan& plan) override {
    return u1c::conv::convert_model(source, plan);
  }

  u1c::Result<u1c::conv::ThreemfProbe> probe_project(std::string_view root_model,
                                                     std::string_view project_settings) override {
    return u1c::conv::probe_project(root_model, project_settings);
  }

  u1c::Result<u1c::conv::EntryEdit> convert_project_metadata(u1c::conv::EntryView source,
                                                             const u1c::conv::EntryConversionPlan& plan) override {
    return u1c::conv::convert_project_metadata(source, plan);
  }

  u1c::Result<u1c::conv::ProjectSettingsEdit> convert_project_settings_with_process(
      std::string_view source, const u1c::conv::EntryConversionPlan& plan) override {
    return u1c::conv::convert_project_settings_with_process(source, plan);
  }
};
}  // namespace
#endif  // U1C_FEATURE_CONVERT

extern "C" {

// Version string (static storage, do not free)
U1C_API const char* U1C_CALL u1c_version(void) {
  static const std::string v = u1c::version();
  return v.c_str();
}

// Initialize the asset root (directory holding rules/ presets/ template/ =
// repo root) and the preset snapshot directory (presets_dir NULL/empty =
// default <assets_root>/presets/snapmaker; non-empty must be an absolute
// path, a relative one fails the first conversion with InvalidArgument).
// Idempotent, no IO. u1c_stl_to_3mf / u1c_mesh_to_3mf depend on assets
// (template/presets/rules) and require this call first, otherwise the first
// conversion request fails with "u1c not initialized". Returns 0 on
// success; NULL/empty assets_root returns 1.
U1C_API int U1C_CALL u1c_init(const char* assets_root, const char* presets_dir) {
  if (!assets_root || !*assets_root) return 1;
  u1c::init(assets_root, presets_dir ? presets_dir : "");
  return 0;
}

// STL -> 3MF assembly conversion (protocol and semantics in
// include/u1c/converters.hpp; requires u1c_init first). Success: returns a
// heap-allocated UTF-8 report JSON (indent=2, NUL-terminated), free with
// u1c_free; failure: returns NULL, err_message (if given, truncated
// NUL-safe) carries the error text. manifest_path must not be NULL;
// out_path NULL/"" = the manifest's output convention. Export is
// feature-gated (no export when U1C_FEATURE_STL=OFF -- bridge-level #if is
// position-tolerant)
#if U1C_FEATURE_STL
U1C_API char* U1C_CALL u1c_stl_to_3mf(const char* manifest_path, const char* out_path, char* err_message,
                                      size_t err_cap) {
  if (!manifest_path || !*manifest_path) {
    set_err(err_message, err_cap, "manifest_path must not be empty");
    return nullptr;
  }
  try {
    u1c::Result<u1c::Json> rep_r = u1c::conv::stl_to_3mf(manifest_path, out_path ? out_path : "");
    if (!rep_r) {
      set_err(err_message, err_cap, rep_r.error().message().c_str());
      return nullptr;
    }
    // replace handler: the report string may contain non-UTF-8 names from
    // source files; strict would throw type_error.316 on the success path
    // and leave the host with just NULL
    std::string json = rep_r.value().dump(2, ' ', false, u1c::Json::error_handler_t::replace);
    char* buf = static_cast<char*>(std::malloc(json.size() + 1));
    if (!buf) {
      set_err(err_message, err_cap, "out of memory (report string allocation failed)");
      return nullptr;
    }
    std::memcpy(buf, json.c_str(), json.size() + 1);
    return buf;
  } catch (const std::exception& e) {
    set_err(err_message, err_cap, e.what());
    return nullptr;
  } catch (...) {
    set_err(err_message, err_cap, "unknown internal error");
    return nullptr;
  }
}
#endif  // U1C_FEATURE_STL

// GLB (glTF 2.0 binary) -> 3MF assembly conversion (protocol and semantics
// in the GLB section of the include/u1c/converters.hpp header comment;
// requires u1c_init first). Success: heap-allocated UTF-8 report JSON
// (indent=2, NUL-terminated), free with u1c_free; failure: returns NULL,
// err_message (if given, truncated NUL-safe) carries the error text.
// glb_path must not be NULL; out_path NULL/"" = <stem>.3mf next to the GLB.
// options_json NULL/"" = all defaults (max_colors default 32), else a JSON
// object string shaped like the pyd options (key/value validation is
// adjudicated by the kernel, text surfaced via err_message) -- see the _ex
// variant. The in-memory version (glb_to_3mf_buffer) has no C ABI export --
// the text-only C ABI cannot carry a binary artifact; in-memory scenarios
// go through the wasm/embind bridge. Export is feature-gated (no export
// when U1C_FEATURE_GLB=OFF -- bridge-level #if is position-tolerant)
#if U1C_FEATURE_GLB
U1C_API char* U1C_CALL u1c_glb_to_3mf_ex(const char* glb_path, const char* out_path, const char* options_json,
                                         char* err_message, size_t err_cap);

U1C_API char* U1C_CALL u1c_glb_to_3mf(const char* glb_path, const char* out_path, char* err_message, size_t err_cap) {
  return u1c_glb_to_3mf_ex(glb_path, out_path, nullptr, err_message, err_cap);
}

// options variant of u1c_glb_to_3mf (second export of the same capability --
// the legacy 4-arg symbol keeps the ABI stable, new capabilities are added
// in cabi.cpp as needed): options_json NULL/"" = all defaults; not JSON /
// not an object -> NULL + err (same bridge message source as
// u1c_mesh_to_3mf's options_json)
U1C_API char* U1C_CALL u1c_glb_to_3mf_ex(const char* glb_path, const char* out_path, const char* options_json,
                                         char* err_message, size_t err_cap) {
  if (!glb_path || !*glb_path) {
    set_err(err_message, err_cap, "glb_path must not be empty");
    return nullptr;
  }
  try {
    u1c::Json options = u1c::Json::object();
    if (options_json && *options_json) {
      try {
        options = u1c::Json::parse(options_json);
      } catch (const u1c::Json::exception&) {
        throw std::invalid_argument("options_json is not valid JSON");
      }
      if (!options.is_object()) throw std::invalid_argument("options_json must be a JSON object");
    }
    u1c::Result<u1c::Json> rep_r = u1c::conv::glb_to_3mf(glb_path, out_path ? out_path : "",
                                                         options);
    if (!rep_r) {
      set_err(err_message, err_cap, rep_r.error().message().c_str());
      return nullptr;
    }
    // replace handler: the report string may contain non-UTF-8 names from
    // source files; strict would throw type_error.316 on the success path
    // and leave the host with just NULL
    std::string json = rep_r.value().dump(2, ' ', false, u1c::Json::error_handler_t::replace);
    char* buf = static_cast<char*>(std::malloc(json.size() + 1));
    if (!buf) {
      set_err(err_message, err_cap, "out of memory (report string allocation failed)");
      return nullptr;
    }
    std::memcpy(buf, json.c_str(), json.size() + 1);
    return buf;
  } catch (const std::exception& e) {
    set_err(err_message, err_cap, e.what());
    return nullptr;
  } catch (...) {
    set_err(err_message, err_cap, "unknown internal error");
    return nullptr;
  }
}
#endif  // U1C_FEATURE_GLB

// In-memory meshes -> 3MF assembly conversion (protocol and semantics:
// mesh_to_3mf in include/u1c/converters.hpp; requires u1c_init first).
// Multiple meshes pass as an array-of-pointers; mesh data must stay valid
// for the call duration (the bridge copies each mesh, the kernel never
// references the original buffers afterwards). Per mesh i, four elements:
// positions[i] holds 3*vertex_counts[i] floats and indices[i] holds
// 3*triangle_counts[i] uint32_t (element counts, not bytes); the
// names/colors arrays may be NULL (elements may be NULL -> default
// mesh_<i+1> / #808080). output_path is required non-empty (in-memory
// input has no manifest directory default); options_json NULL/"" = all
// defaults, else a JSON string shaped like the manifest settings
// (table-driven key domain -- slots/validation in converters.hpp; illegal
// key/value messages match the manifest path):
//   {"nozzle": "0.4", "filament_preset": "Generic PLA",
//    "layer_height": "0.08", "wall_loops": "3"}
// Success: heap-allocated UTF-8 report JSON (indent=2, NUL-terminated),
// free with u1c_free; failure: returns NULL, err_message (if given,
// truncated NUL-safe) carries the error text (array shape / missing output
// / non-JSON options_json are bridge messages; the rest match the manifest
// path).
// Export is feature-gated (no export when U1C_FEATURE_MESH=OFF --
// bridge-level #if is position-tolerant)
#if U1C_FEATURE_MESH
U1C_API char* U1C_CALL
u1c_mesh_to_3mf(size_t mesh_count,               // >= 1
                const float* const* positions,   // [mesh_count] vertex coords (xyz flat)
                const uint32_t* const* indices,  // [mesh_count] triangle vertex indices
                const size_t* vertex_counts,     // [mesh_count] vertex counts
                const size_t* triangle_counts,   // [mesh_count] triangle counts
                const char* const* names,        // [mesh_count] array may be NULL, elements may be NULL
                const char* const* colors,       // [mesh_count] array may be NULL, elements may be NULL
                const char* output_path,         // required non-empty
                const char* options_json,        // NULL/"" = all defaults
                char* err_message, size_t err_cap) {
  if (mesh_count == 0) {
    set_err(err_message, err_cap, "mesh_count must not be 0");
    return nullptr;
  }
  if (!positions || !indices || !vertex_counts || !triangle_counts) {
    set_err(err_message, err_cap, "positions/indices/vertex_counts/triangle_counts must not be NULL");
    return nullptr;
  }
  for (size_t i = 0; i < mesh_count; ++i) {
    if ((vertex_counts[i] != 0 && positions[i] == nullptr) ||
        (triangle_counts[i] != 0 && indices[i] == nullptr)) {
      set_err(err_message, err_cap,
              ("meshes[" + std::to_string(i) + "] positions/indices missing").c_str());
      return nullptr;
    }
  }
  if (!output_path || !*output_path) {
    set_err(err_message, err_cap, "output_path must not be empty (in-memory input has no manifest directory default)");
    return nullptr;
  }
  try {
    u1c::conv::MeshRequest req;
    req.output = output_path;
    if (options_json && *options_json) {
      try {
        req.options = u1c::Json::parse(options_json);
      } catch (const u1c::Json::exception&) {
        throw std::invalid_argument("options_json is not valid JSON");
      }
      if (!req.options.is_object()) throw std::invalid_argument("options_json must be a JSON object");
    }
    req.meshes.resize(mesh_count);
    for (size_t i = 0; i < mesh_count; ++i) {
      u1c::conv::MeshData& d = req.meshes[i];
      d.pos.assign(positions[i], positions[i] + 3 * vertex_counts[i]);
      d.idx.assign(indices[i], indices[i] + 3 * triangle_counts[i]);
      if (names && names[i]) d.name = names[i];
      if (colors && colors[i]) d.color = colors[i];
    }
    u1c::Result<u1c::Json> rep_r = u1c::conv::mesh_to_3mf(req);
    if (!rep_r) {
      set_err(err_message, err_cap, rep_r.error().message().c_str());
      return nullptr;
    }
    // replace handler: the report string may contain non-UTF-8 names from
    // source files; strict would throw type_error.316 on the success path
    // and leave the host with just NULL
    std::string json = rep_r.value().dump(2, ' ', false, u1c::Json::error_handler_t::replace);
    char* buf = static_cast<char*>(std::malloc(json.size() + 1));
    if (!buf) {
      set_err(err_message, err_cap, "out of memory (report string allocation failed)");
      return nullptr;
    }
    std::memcpy(buf, json.c_str(), json.size() + 1);
    return buf;
  } catch (const std::exception& e) {
    set_err(err_message, err_cap, e.what());
    return nullptr;
  } catch (...) {
    set_err(err_message, err_cap, "unknown internal error");
    return nullptr;
  }
}
// JSON-request variant of the in-memory meshes -> 3MF assembly conversion
// (structured form of u1c_mesh_to_3mf; protocol and semantics:
// MeshRequest/SceneNode in include/u1c/converters.hpp; requires u1c_init
// first). request_json is the request object as a JSON string:
//   {"output": "out.3mf",                  // required non-empty
//    "unit": "millimeter",                 // default millimeter
//    "options": {"nozzle": "0.4", ...},    // default = all defaults (table-driven, see above)
//    "meshes": [                           // required >= 1
//      {"name": "box", "color": "#ff0000", // name/color optional -> defaults
//       "positions": [0, 0, 0, ...],       // required: number array, xyz flat
//       "indices": [0, 1, 2, ...]}],       // required: integer array, triangle indices
//    "nodes": [                            // optional = flat layout (each mesh lands independently)
//      {"name": "gear",                    // group name; leaf nodes must omit/leave empty
//       "mesh": 0,                         // meshes index; omitted = pure group node
//       "transform": {"translation": [5, 0, 0], "rotation": [0, 0, 90],
//                     "scale": [1, 1, 1]}, // all three keys optional = identity
//       "plate": 2,                        // plate number (>=1, omitted/0 = plate 1; top-level
//                                          // only, see converters.hpp)
//       "property": {"layer_height": "0.16"},  // per-node properties (craft keys -> on-disk string
//                                            // form; top-level = object level, in-group leaf =
//                                            // part level, key/value validation in the kernel)
//       "children": [{...same shape, recursive...}, {"mesh": 1}]},
//      {"mesh": 2, "transform": {"translation": [30, 0, 0]}}]}
// Success: heap-allocated UTF-8 report JSON (indent=2, NUL-terminated),
// free with u1c_free; failure: returns NULL, err_message (if given,
// truncated NUL-safe) carries the error text (request not JSON / missing or
// mistyped fields / depth > 32 are bridge messages, verbatim mirrors of the
// pyd bridge; the rest match mesh_to_3mf).
// Export is feature-gated (no export when U1C_FEATURE_MESH=OFF --
// bridge-level #if is position-tolerant)
U1C_API char* U1C_CALL u1c_mesh_to_3mf_json(const char* request_json, char* err_message, size_t err_cap) {
  if (!request_json || !*request_json) {
    set_err(err_message, err_cap, "request_json must not be empty");
    return nullptr;
  }
  try {
    u1c::Json j;
    try {
      j = u1c::Json::parse(request_json);
    } catch (const u1c::Json::exception&) {
      throw std::invalid_argument("request_json is not valid JSON");
    }
    if (!j.is_object()) throw std::invalid_argument("request must be a JSON object");
    std::string output;
    if (j.contains("output") && !j.at("output").is_null()) {
      if (!j.at("output").is_string())
        throw std::invalid_argument("request field type error: output");
      output = j.at("output").get<std::string>();
    }
    if (output.empty()) {
      set_err(err_message, err_cap, "output_path must not be empty (in-memory input has no manifest directory default)");
      return nullptr;
    }
    if (!j.contains("meshes") || !j.at("meshes").is_array() || j.at("meshes").empty())
      throw std::invalid_argument("request.meshes must be a non-empty array");
    u1c::conv::MeshRequest req;
    req.output = output;
    if (j.contains("unit") && !j.at("unit").is_null()) {
      if (!j.at("unit").is_string())
        throw std::invalid_argument("request field type error: unit");
      req.unit = j.at("unit").get<std::string>();
    }
    if (j.contains("options") && !j.at("options").is_null()) {
      if (!j.at("options").is_object())
        throw std::invalid_argument("request field type error: options");
      req.options = j.at("options");
    }
    const u1c::Json& meshes = j.at("meshes");
    req.meshes.resize(meshes.size());
    for (size_t i = 0; i < meshes.size(); ++i) {
      const u1c::Json& d = meshes.at(i);
      std::string where = "meshes[" + std::to_string(i) + "]";
      if (!d.is_object()) throw std::invalid_argument(where + " must be a dict");
      for (auto it = d.begin(); it != d.end(); ++it) {
        const std::string& key = it.key();
        if (key != "name" && key != "color" && key != "positions" && key != "indices")
          throw std::invalid_argument(where + " unknown field " + key);
      }
      u1c::conv::MeshData& md = req.meshes[i];
      if (d.contains("name") && !d.at("name").is_null()) {
        if (!d.at("name").is_string())
          throw std::invalid_argument(where + ".name must be a string");
        md.name = d.at("name").get<std::string>();
      }
      if (d.contains("color") && !d.at("color").is_null()) {
        if (!d.at("color").is_string())
          throw std::invalid_argument(where + ".color must be a string");
        md.color = d.at("color").get<std::string>();
      }
      if (!d.contains("positions"))
        throw std::invalid_argument(where + ".positions missing (required)");
      if (!d.at("positions").is_array())
        throw std::invalid_argument(where + ".positions must be a sequence of numbers");
      for (const u1c::Json& h : d.at("positions")) {
        if (!h.is_number())
          throw std::invalid_argument(where + ".positions must be a sequence of numbers");
        double v = h.get<double>();
        if (!std::isfinite(v) || std::fabs(v) > FLT_MAX)
          throw std::invalid_argument(where + ".positions contains NaN/Inf or exceeds the float32 range");
        md.pos.push_back(static_cast<float>(v));
      }
      if (!d.contains("indices"))
        throw std::invalid_argument(where + ".indices missing (required)");
      if (!d.at("indices").is_array())
        throw std::invalid_argument(where + ".indices must be a sequence of integers");
      for (const u1c::Json& h : d.at("indices")) {
        if (!h.is_number_integer() || h.is_boolean())
          throw std::invalid_argument(where + ".indices must be a sequence of integers");
        std::int64_t v = h.get<std::int64_t>();
        if (v < 0 || v > 0xFFFFFFFFLL)
          throw std::invalid_argument(where + ".indices contains values outside the uint32 range");
        md.idx.push_back(static_cast<std::uint32_t>(v));
      }
    }
    if (j.contains("nodes") && !j.at("nodes").is_null()) {
      if (!j.at("nodes").is_array())
        throw std::invalid_argument("request.nodes must be an array");
      const u1c::Json& nodes = j.at("nodes");
      req.nodes.reserve(nodes.size());
      for (size_t i = 0; i < nodes.size(); ++i)
        req.nodes.push_back(
            fill_scene_node(nodes.at(i), "nodes[" + std::to_string(i) + "]", 0));
    }
    u1c::Result<u1c::Json> rep_r = u1c::conv::mesh_to_3mf(req);
    if (!rep_r) {
      set_err(err_message, err_cap, rep_r.error().message().c_str());
      return nullptr;
    }
    // replace handler: the report string may contain non-UTF-8 names from
    // source files; strict would throw type_error.316 on the success path
    // and leave the host with just NULL
    std::string json = rep_r.value().dump(2, ' ', false, u1c::Json::error_handler_t::replace);
    char* buf = static_cast<char*>(std::malloc(json.size() + 1));
    if (!buf) {
      set_err(err_message, err_cap, "out of memory (report string allocation failed)");
      return nullptr;
    }
    std::memcpy(buf, json.c_str(), json.size() + 1);
    return buf;
  } catch (const std::exception& e) {
    set_err(err_message, err_cap, e.what());
    return nullptr;
  } catch (...) {
    set_err(err_message, err_cap, "unknown internal error");
    return nullptr;
  }
}
#endif  // U1C_FEATURE_MESH

// 3MF -> 3MF single-shot migration (protocol and semantics:
// threemf_to_3mf in include/u1c/converters.hpp; requires u1c_init
// first). request_json is the request object as a JSON string, fields
// containing source/output paths and flat conversion options (omitted selections
// use automatic suggestions):
//   {"source": "in.3mf",                  // required: source 3mf
//    "output": "out.3mf",                 // default "converted_u1.3mf"
//    "template_path": "", "rules_path": "",
//    "machine_id": "", "process_preset": "",
//    "filament_overrides": {"0": "PLA"},  // source slot -> filament class
//    "filament_presets": ["Generic PLA"], // per-output-slot preset ids
//    "wall_loops": "3", ...}              // flat craft keys / slot keys: any key beyond
//                                         // the fields above (key domain fully adjudicated
//                                         // by the table, same table and same validation as
//                                         // the settings flat keys -- see ThreemfRequest.options)
// Success: heap-allocated UTF-8 report JSON (indent=2, NUL-terminated),
// free with u1c_free; failure: returns NULL, err_message (if given,
// truncated NUL-safe) carries the error text (missing/mistyped request
// fields are bridge messages; the rest match the session path).
// Export is feature-gated (no export when U1C_FEATURE_CONVERT=OFF --
// bridge-level #if is position-tolerant)
#if U1C_FEATURE_CONVERT
U1C_API char* U1C_CALL u1c_threemf_to_3mf(const char* request_json, char* err_message, size_t err_cap) {
  if (!request_json || !*request_json) {
    set_err(err_message, err_cap, "request_json must not be empty");
    return nullptr;
  }
  try {
    const u1c::Json j = u1c::Json::parse(request_json);
    if (!j.is_object()) throw std::invalid_argument("request must be a JSON object");
    auto str_or = [&j](const char* key) -> std::string {  // default/empty string; type mismatch throws
      if (!j.contains(key) || j.at(key).is_null()) return "";
      if (!j.at(key).is_string())
        throw std::invalid_argument(std::string("request field type error: ") + key);
      return j.at(key).get<std::string>();
    };
    const std::string source = str_or("source");
    if (source.empty()) throw std::invalid_argument("request missing required field source");
    const std::string output = str_or("output");
    for (const char* key : {"template_path", "rules_path", "machine_id", "process_preset"})
      (void)str_or(key);
    if (j.contains("filament_overrides") && !j.at("filament_overrides").is_null()) {
      if (!j.at("filament_overrides").is_object())
        throw std::invalid_argument("request field type error: filament_overrides");
    }
    if (j.contains("filament_presets") && !j.at("filament_presets").is_null()) {
      if (!j.at("filament_presets").is_array())
        throw std::invalid_argument("request field type error: filament_presets");
    }
    u1c::Json options = j;
    options.erase("source");
    options.erase("output");
    u1c::Result<u1c::Json> rep_r = u1c::conv::threemf_to_3mf(source, output, options);
    if (!rep_r) {
      set_err(err_message, err_cap, rep_r.error().message().c_str());
      return nullptr;
    }
    // replace handler: the report string may contain non-UTF-8 names from
    // source files; strict would throw type_error.316 on the success path
    // and leave the host with just NULL
    std::string json = rep_r.value().dump(2, ' ', false, u1c::Json::error_handler_t::replace);
    char* buf = static_cast<char*>(std::malloc(json.size() + 1));
    if (!buf) {
      set_err(err_message, err_cap, "out of memory (report string allocation failed)");
      return nullptr;
    }
    std::memcpy(buf, json.c_str(), json.size() + 1);
    return buf;
  } catch (const std::exception& e) {
    set_err(err_message, err_cap, e.what());
    return nullptr;
  } catch (...) {
    set_err(err_message, err_cap, "unknown internal error");
    return nullptr;
  }
}
#endif  // U1C_FEATURE_CONVERT

// 3MF source-form probe (public face of threemf_to_3mf's dispatch rule;
// see SourceForm in converters.hpp). Needs no assets, no u1c_init required.
// Returns 0 = Project (project 3MF with project_settings.config ->
// migration path); 1 = GenericModel (model-only 3MF -> assembly path);
// -1 = failure (unopenable zip etc., err_message text matches
// ThreemfDoc::load). path must not be NULL/empty.
// Export is feature-gated (no export when U1C_FEATURE_CONVERT=OFF --
// bridge-level #if is position-tolerant)
#if U1C_FEATURE_CONVERT
U1C_API int U1C_CALL u1c_probe_3mf(const char* path, char* err_message, size_t err_cap) {
  if (!path || !*path) {
    set_err(err_message, err_cap, "path must not be empty");
    return -1;
  }
  try {
    u1c::Result<u1c::conv::ThreemfProbe> r = u1c::conv::probe_3mf(path);
    if (!r) {
      set_err(err_message, err_cap, r.error().message().c_str());
      return -1;
    }
    return r.value().form == u1c::conv::SourceForm::Project ? 0 : 1;
  } catch (const std::exception& e) {
    set_err(err_message, err_cap, e.what());
    return -1;
  } catch (...) {
    set_err(err_message, err_cap, "unknown internal error");
    return -1;
  }
}
#endif  // U1C_FEATURE_CONVERT

// Release a string allocated by this DLL (pairs with malloc; NULL-safe)
U1C_API void U1C_CALL u1c_free(void* p) { std::free(p); }

#if U1C_FEATURE_CONVERT
U1C_API u1c::ThreemfEngine* U1C_CALL u1c_make_threemf_engine() {
  static ThreemfEngineImpl engine;
  return &engine;
}

U1C_API std::uint32_t U1C_CALL u1c_threemf_engine_abi_version() { return u1c::threemf_engine_abi_version; }
#endif  // U1C_FEATURE_CONVERT
}
