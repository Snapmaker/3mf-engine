# u1c-kernel

Bambu 3mf → Snapmaker U1 **process parameter migration** C++ kernel (u1c) — a pure
kernel repo: source + tracked rules assets + vendored third-party code (the U1
template and the bilingual label table are consumer-supplied; see the asset
contract below). It is designed for host repos such as snapmaker-3mf-agent to
integrate by mounting it as a submodule (add_subdirectory); standalone build
for self-testing is also supported.

This is not a format converter: the U1 official template provides identity and
hardware fields, and the kernel migrates only the **process whitelist +
geometry + filament**. The 115 whitelist fields (action: copy / remap_enum /
enum_guard / fix_zero / fix_negative / collapse_then_copy / skip) are defined in
`rules/u1_craft_migration.yaml` — this repo's core asset.

## Four Core Capabilities

- **STL → 3MF assembly**: `u1c::conv::stl_to_3mf` (manifest v2 tree protocol;
  in-memory bytes variant `stl_to_3mf_buffer`);
- **In-memory mesh → 3MF**: `mesh_to_3mf` / `mesh_to_3mf_buffer` (direct
  pass-through without touching disk; `MeshRequest` resource table +
  `SceneNode` scene graph);
- **GLB → 3MF assembly**: `glb_to_3mf` / `glb_to_3mf_buffer` (`GlbRequest`
  bytes + options, glTF 2.0 binary, pure in-memory in and out, naturally
  suited to wasm);
- **3MF → 3MF migration**: `threemf_to_3mf` / `threemf_to_3mf_buffer` (single
  entry point with dual modes — project 3MF process migration / model-only 3MF
  assembly; the buffer variant is bytes in and out: source via
  `ThreemfRequest.source_bytes`, artifact in `ThreemfBuffer.data`;
  `probe_3mf` probes the source form) + session engine `u1c::engine` (12
  session functions).

See the header comments under `include/u1c/` for detailed protocols and
boundaries. Bridging (pyd / CLI / DLL / embind), host examples, e2e and golden
replay, and the WASM artifact pipeline live in the host repo
snapmaker-3mf-agent.

## In-Memory GLB and 3MF Interfaces

Both interfaces accept binary input and a JSON options object, returning a
report and the generated 3MF bytes:

```cpp
struct GlbRequest {
  std::vector<uint8_t> glb_bytes;
  Json options = Json::object();
};

struct ThreemfRequest {
  std::vector<uint8_t> source_bytes;
  Json options = Json::object();
};

struct ThreemfBuffer {
  Json report;
  std::vector<uint8_t> data;
};

Result<ThreemfBuffer> glb_to_3mf_buffer(const GlbRequest& req);
Result<ThreemfBuffer> threemf_to_3mf_buffer(const ThreemfRequest& req);
```

The types and functions above belong to `u1c::conv`. Call `u1c::init` first.
An empty options object uses defaults. GLB options retain their existing
flat settings and color/painting options. With `paint_textures: true` (the
default), textured meshes are adaptively subdivided where the image varies,
down to approximately one texel per triangle edge. Shared edges within a
mesh are split consistently across UV and material seams. UVs and vertex
colors are interpolated; each resulting triangle samples its texture at
the centroid. All GLB models select distinct colors in first-seen
mesh/primitive/triangle traversal order, whether or not refinement occurs.
Color coverage area does not affect selection.

GLB conversion returns `ErrKind::GlbColorLimitExceeded` when more than 64 distinct RGB
colors are sampled, before limiting the palette or applying color overrides.
The count uses per-triangle colors after conversion to 8-bit RGB, including
material and vertex colors and enabled texture sampling. No 3MF is written
on this error; an existing output file is left unchanged. C++ consumers can
branch on `error().kind`; legacy DLL text errors and the current JS bridge
only expose the message, so those adapters must forward the kind to expose
it to a frontend.

Texture painting uses nearest-neighbor sampling at each refined triangle's
UV centroid, preserving source texel colors without interpolation blends.
Adaptive texture subdivision is unchanged. Material factors and vertex
colors still multiply the sampled color and may change the final RGB.

`max_colors` caps the shared palette (1–64, default 64). Exact duplicate
colors share an entry; similar colors are not merged by a color-difference
threshold. Keep all distinct colors up to the cap; above it, retain the
first `max_colors` entries in the order above and map remaining colors to
the nearest retained color (CIE76). For a four-color limit, pass
`{"max_colors": 4}`. GLB filament assembly uses the same selection policy;
other conversion formats retain their existing clustering behavior.
Refinement allows at most 16 passes per mesh
and 500,000 additional triangles across decoded meshes; reaching a limit
adds a warning that some texture detail may be lost. `paint_textures: false`
disables texture sampling and refinement. The file, buffer and DLL entry
points share this behavior without a signature change.

3MF options accept:

- `template_path`, `rules_path`: optional asset paths;
- `machine_id`, `process_preset`: optional machine and process selections;
- `filament_overrides`: source slot index strings mapped to filament categories
  (project migration only);
- `filament_presets`: an array of output-slot preset IDs (generic models accept
  a single preset);
- `conversion_mode`: process migration scope for project 3MFs; filaments always
  map to system presets, and the report echoes the mode. No effect on generic
  models:
  - `system` (default): use the system process preset, migrate no source values;
  - `modified`: migrate whitelisted keys listed in the source's
    `different_settings_to_system`;
  - `full`: migrate every whitelisted key the source defines;
- flat process keys such as `wall_loops` and `layer_height`, validated by
  `rules/orca_override_fields.json`. Values use their on-disk types, usually
  strings; numeric values are not automatically converted to strings.

For example:

```cpp
u1c::conv::ThreemfRequest req;
req.source_bytes = source_bytes;
req.options = {{"machine_id", "Snapmaker U1 (0.4 nozzle)"},
               {"filament_presets", {"Generic PLA"}},
               {"wall_loops", "3"}, {"layer_height", "0.16"}};
auto result = u1c::conv::threemf_to_3mf_buffer(req);
// On success: result.value().report and result.value().data.
```

3MF input still dispatches automatically between project migration and generic
model assembly. Generic models also accept the flat assembly slots `nozzle`
and `filament_preset`; project migration uses `machine_id` and
`filament_presets` instead. Do not specify both forms for the same selection.
Both interfaces reject non-object options and `source`/`output`/`source_bytes`
keys inside options. The memory interface also rejects empty source bytes. It writes no artifact to
disk; the report has `output: "<memory>"` and no `source` key.

The file entry follows the GLB interface and shares the memory entry's options:

```cpp
Result<Json> threemf_to_3mf(const std::string& source_path,
                          const std::string& out_path = "",
                          const Json& options = Json::object());
```

An empty output path uses `converted_u1.3mf`. C++ callers of the former
request-based file interface pass paths as arguments, move selections into
`options`, and flatten `overrides` into it. There is no separate public file
request type. The DLL file-conversion JSON contract is unchanged.

## Asset Contract and init

`u1c::init(asset_root, presets_dir = "")` ([include/u1c/u1c.hpp](include/u1c/u1c.hpp)):

- `asset_root`: the asset root, containing `rules/` and `template/` (shipped
  with this repo);
- `presets_dir`: the preset snapshot directory (parent directory of
  machine/filament/process), **provided by the consumer — this repo never
  commits presets** — empty = default `<asset_root>/presets/snapmaker` (for
  standalone self-testing, just place the snapshot temporarily at that path; it
  is already ignored by .gitignore); non-empty must be an absolute path;
  idempotent, lazy loading; missing assets error out at first use.

Asset authority is three-way: `rules/u1_craft_migration.yaml` and
`rules/orca_override_fields.json` are authoritative in this repo;
`rules/orca_field_labels.json` and `template/` are **consumer-supplied like
presets** (never committed here; authoritative copies live at
`snapmaker-3mf-agent:assets/u1c/`, and the host syncs them into this tree for
local runs — `tools/sync_internal_assets.py` in the host repo); the `presets/`
snapshot is likewise maintained by each host repo.

## Standalone Build and Self-Testing

```powershell
# Borrow consumer-supplied assets from the host repo (never committed here):
# presets/ from the host root, field_labels + template from the host assets dir
Copy-Item -Recurse ..\snapmaker-3mf-agent\presets presets
Copy-Item ..\snapmaker-3mf-agent\assets\u1c\rules\orca_field_labels.json rules\
Copy-Item -Recurse ..\snapmaker-3mf-agent\assets\u1c\template template

cmake -S . -B build -A x64
cmake --build build --config Release

bin\u1c_mesh_tests.exe
bin\u1c_glb_tests.exe
bin\u1c_stl_tests.exe
bin\u1c_threemf_tests.exe
bin\u1c_tests.exe machines   # force asset loading (rules/presets/template)
```

Feature toggles `U1C_FEATURE_{STL,MESH,GLB,CONVERT}` (four feature units,
independently configurable and independently publishable) and
`U1C_BUILD_TESTS` are detailed in BUILD.md. Golden replay and the four-bridge
e2e are driven by the host repo; this repo's test exes form the white-box
reference layer.

## Mounted Integration (submodule)

Host repo mounting (see the snapmaker-3mf-agent root CMakeLists):

```cmake
set(U1C_KERNEL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/u1c-kernel" CACHE PATH "")
add_subdirectory("${U1C_KERNEL_DIR}")
```

- The kernel carries its own `project(u1c VERSION x.y.z)`; the version is
  visible to the mounting side via the cache variable `U1C_KERNEL_VERSION`;
- Feature toggles are plain option caches: to change a default, the host must
  `set(... CACHE BOOL ... FORCE)` before `add_subdirectory`;
- When mounted, the kernel **sets no output directory variables** — build
  products land at the location agreed by the mounting side (directory
  properties are evaluated at target-creation time);
- Under Emscripten builds the kernel tree automatically adds `-fexceptions`
  (exceptions cross TU boundaries; consumers rely on C++ exception support);
- C++ host integration: take `include/u1c/` + the kernel static library +
  `third_party/nlohmann/json.hpp`; see BUILD.md for link order;
- Consumers should link the aggregate target `projectcore::engine` (the full
  closure under the current feature switches) instead of naming the ten
  internal targets; for dynamic-loading hosts the repo also builds the C ABI
  shim `3mf_engine.dll` (`bindings/cabi`, toggle `U1C_BUILD_DLL`). Hosts that
  want a single project in their solution mount with `U1C_MONOLITH=ON`
  (kernel + vendored deps compiled straight into the dll;
  `U1C_DLL_DEPLOY_DIR` adds a post-build copy) — see BUILD.md.

## Directory

See the directory tree at the end of BUILD.md.

## License

Apache License 2.0 — see [LICENSE](LICENSE), [NOTICE](NOTICE) and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). This is an original,
clean-room implementation; [CONTRIBUTING.md](CONTRIBUTING.md) states the
provenance rules and `tools/check_provenance.py` is the mechanical gate.
