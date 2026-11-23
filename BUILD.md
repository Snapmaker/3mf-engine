# u1c-kernel Build Guide

## Build

CMake ≥ 3.24, C++17, no other external dependencies (third-party code fully
vendored).

Native targets support Windows, macOS and Linux. The shared-library target
remains `3mf_engine` on every platform; `U1C_BUILD_DLL` retains its existing
name for compatibility.

| Platform | Toolchain baseline | Shared-library filename |
|---|---|---|
| Windows | Visual Studio 2022, x64 | `3mf_engine.dll` |
| macOS | Apple Clang with C++17, macOS 12+, Intel or Apple Silicon | `lib3mf_engine.dylib` |
| Linux | GCC 11+ or Clang with a C++17 standard library | `lib3mf_engine.so` |

Windows, from a Visual Studio developer shell:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

Linux or macOS:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

For a macOS universal library, configure with
`-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0`.
The default architecture follows the selected toolchain. Floating-point option
validation uses the classic locale and does not require floating-point
`std::from_chars` support from libc++.

- Standalone: test exes land in `bin/`, the static library in `build/lib/`;
- When mounted by a host repo via `add_subdirectory`, no output directories
  are set; build products land at the location agreed by the mounting side;
- Under MSVC: `/utf-8 /W4 /permissive- /wd4996` (see `u1c_target` in
  `src/CMakeLists.txt`);
- Native static layers use position-independent code and propagate the
  platform thread dependency, including when linked into a shared library;
- Native exports use Windows export/calling-convention annotations or POSIX
  symbol visibility. Hosts must use the same compiler, standard-library ABI
  and runtime when calling the C++ `ThreemfEngine` interface.

## Preset Snapshot (Self-Test Prerequisite)

presets are provided by the consumer and never committed to this repo. Before
running tests standalone, temporarily place the host repo's snapshot at the
default path (`presets/` is already ignored by `.gitignore`):

```powershell
Copy-Item -Recurse ..\snapmaker-3mf-agent\presets presets
```

If not placed: cases that do not depend on presets run as usual;
preset-dependent cases report `ErrKind::Init` at first use (expected
behavior).

## Feature Toggles

Four feature units that can be configured independently via cmake and
released independently (all ON by default):

| Toggle | Targets controlled | Effect when OFF |
|---|---|---|
| `U1C_FEATURE_STL` | `u1c_conv_stl` | conv_stl not built; u1c_stl_tests not built by default |
| `U1C_FEATURE_MESH` | `mesh.cpp` of conv_mesh | assembly core still built with STL/GLB; u1c_mesh_tests not built by default |
| `U1C_FEATURE_GLB` | `u1c_conv_glb` | conv_glb not built; u1c_glb_tests not built by default |
| `U1C_FEATURE_CONVERT` | `u1c_conv_threemf` + `u1c_engine` | migration pipeline and session engine not built; u1c_tests not built by default |

- The feature-#ifdef hard rule allows only two places: the bridge export
  surface (host repo bindings) and CLI subcommand dispatch (host repo) —
  zero ifdefs anywhere in the kernel tree;
- The deprecated shim `U1C_STL_ONLY=ON` is equivalent to
  `STL=ON MESH=ON CONVERT=OFF`;
- At least one feature must be enabled; otherwise configuration fails with
  FATAL;
- `U1C_BUILD_TESTS` (derived from the feature surface by default) controls the
  4 white-box test exes.

## Monolith Build (U1C_MONOLITH)

Layered is the default (one static lib per layer). For DLL-host trees that
want a single project in their solution (Orca mounts the kernel as a
submodule), `-DU1C_MONOLITH=ON` compiles the whole kernel plus the vendored
deps (pugixml / miniz / yaml-cpp, same file sets as `third_party/`) straight
into the one `3mf_engine` target:

```powershell
cmake -S . -B build-mono -A x64 -DU1C_MONOLITH=ON
cmake --build build-mono --config Release --target 3mf_engine
```

- No per-layer static libs, no vendored targets, no `projectcore::engine`
  aggregate — the solution carries exactly one kernel project;
- The layer source lists are shared between both shapes (`src/sources.cmake`);
- `U1C_DLL_DEPLOY_DIR` (cache PATH): post-build copy destination for the dll
  or native shared library. The destination directory is created if needed;
  the same option accepts `.dll`, `.dylib`, and `.so` builds;
- `U1C_BUILD_TESTS` is forced OFF and `U1C_BUILD_DLL` ON; not available under
  Emscripten (the WASM artifact needs the layered per-target `.a` outputs —
  the reason layered stays the default).

## Emscripten

Under the Emscripten toolchain (emcmake), the kernel tree automatically gets
`-fexceptions` — the throw points of kernel lazy loading / nlohmann /
yaml-cpp cross TU boundaries; enabling exception tables only at the outer
layer is incomplete, and after the final link the throw paths would all
become aborts. The WASM static-library artifact pipeline lives in the host
repo snapmaker-3mf-agent.

## C++ Host Integration

Take three things: `include/u1c/` (public headers), the kernel static
library, and `third_party/nlohmann/json.hpp` (dependency of the public header
`u1c/json.hpp`, keeping the headers self-contained). Link order (dependencies
first):

```
u1c_engine u1c_conv_threemf u1c_conv_stl u1c_conv_glb
u1c_conv_mesh u1c_config_modifier u1c_template_gen u1c_preset_reader u1c_base
u1c_pugixml u1c_miniz yaml-cpp
```

(`u1c_engine` comes with CONVERT; the actual trimmed target set follows the
feature surface.)
At runtime, call `u1c::init(asset_root, presets_dir)` first — see README
"Asset Contract and init".

## Testing

CTest provides an asset-free platform suite and four conversion suites:

```sh
# No presets or template required; exercises paths, ZIP IO, numeric parsing,
# shared-library exports, and the engine factory when enabled.
ctest --test-dir build -C Release -L platform --output-on-failure

# Requires consumer-supplied presets/, template/, and rules/orca_field_labels.json.
ctest --test-dir build -C Release -L assets --output-on-failure
```

The conversion suites accept explicit asset locations through CMake:

```sh
cmake -S . -B build -DU1C_TEST_ASSET_ROOT=/absolute/assets \
  -DU1C_TEST_PRESETS_DIR=/absolute/presets/snapmaker
```

CTest passes the native library path to the 3MF suite automatically when
`U1C_BUILD_DLL=ON`. With `U1C_BUILD_DLL=OFF`, the same suites test static
linking. `u1c_platform_tests` can also accept a separately built monolithic
library: `bin/u1c_platform_tests /absolute/lib3mf_engine.so engine` (use the
platform's filename). Omit `engine` when CONVERT is disabled.

Run both layered and `-DU1C_MONOLITH=ON` builds on each target platform.
Monolithic builds disable test compilation; reuse the layered build's platform
and 3MF test executables to exercise the monolithic library. These commands
describe the validation procedure, not a record of completed platform runs.

4 framework-free assert-style exes (`tests/`), with automatic
asset-root/presets-root detection: if `bin/..` contains `rules/`, it is the
standalone repo root; otherwise `bin/../u1c-kernel` is tried (host-mounted
layout); presets are probed at `bin/../presets/snapmaker`. m2_dump
(`u1c_tests.exe`) is the white-box reference dumper; golden replay is driven
by the host repo's `tests/replay.py` (this repo's exes land in the host's
`bin/`).

The 3MF executable also checks uncompressed document output against ZIP output,
including binary entries, path filtering, migration fixtures, and concurrent calls.
To exercise file, document, and entry APIs through the runtime-loaded `ThreemfEngine`, pass the
asset root, preset root, and DLL path explicitly:

```powershell
bin\u1c_threemf_tests.exe "$PWD" "$PWD\presets\snapmaker" "$PWD\bin\3mf_engine.dll"
```

The shared library is optional for the regular test invocation. Build it with
`cmake --build build --config Release --target 3mf_engine` before running the
engine checks.

## Directory

```
u1c-kernel/
├─ CMakeLists.txt        Root build (standalone detection / feature toggles / third_party mounting)
├─ include/u1c/          Public headers (the only outward-facing surface)
├─ src/                  Pure C++ kernel (zero binding code; 9 self-managed targets, see src/CMakeLists.txt)
│  ├─ base/              Asset surface (init/version) + 3mf container + labels
│  ├─ util/              et/fmt/fsio/html/scan/text
│  ├─ components/        preset_reader / template_gen / config_modifier
│  ├─ converters/        mesh (assembly core) / stl / glb / threemf
│  │  └─ obj/            Reserved (one-directory-per-format extension convention)
│  └─ engine/            12 session functions (api/sessions)
├─ rules/                u1_craft_migration.yaml + orca full key tables (authoritative assets)
├─ template/             snapmaker-u1-template.3mf (authoritative assets)
├─ third_party/          pugixml / miniz / yaml-cpp / nlohmann / cgltf
└─ tests/                4 white-box test exes (presets provided by the consumer)
```

The presets/ preset snapshot is **not in this repo** — provided by the
consumer (see "Preset Snapshot" above).
