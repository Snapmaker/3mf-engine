# u1c-kernel

Bambu 3mf → Snapmaker U1 **process parameter migration** C++ kernel (u1c) — a pure
kernel repo: source + rules/template assets + vendored third-party code. It is
designed for host repos such as snapmaker-3mf-agent to integrate by mounting it
as a submodule (add_subdirectory); standalone build for self-testing is also
supported.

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
- **GLB → 3MF assembly**: `glb_to_3mf` / `glb_to_3mf_buffer` (glTF 2.0 binary,
  pure in-memory in and out, naturally suited to wasm);
- **3MF → 3MF migration**: `convert_3mf_to_3mf` (single entry point with dual
  modes — project 3MF process migration / model-only 3MF assembly; `probe_3mf`
  probes the source form) + session engine `u1c::engine` (12 session
  functions).

See the header comments under `include/u1c/` for detailed protocols and
boundaries. Bridging (pyd / CLI / DLL / embind), host examples, e2e and golden
replay, and the WASM artifact pipeline live in the host repo
snapmaker-3mf-agent.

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

Authoritative assets: `rules/` and `template/` are authoritative in this repo
(the reference for cross-checking the dual copies in u1-convert); the
`presets/` snapshot is maintained by each host repo (the authoritative copy
lives at the snapmaker-3mf-agent repo root).

## Standalone Build and Self-Testing

```powershell
# Borrow the preset snapshot from outside (never committed; source: presets/ at the host repo root)
Copy-Item -Recurse ..\snapmaker-3mf-agent\presets presets

cmake -S . -B build -A x64
cmake --build build --config Release

bin\u1c_mesh_tests.exe
bin\u1c_glb_tests.exe
bin\u1c_stl_tests.exe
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
  `third_party/nlohmann/json.hpp`; see BUILD.md for link order.

## Directory

See the directory tree at the end of BUILD.md.
