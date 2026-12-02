# Project Rules

## Overview

C++17 kernel that converts STL, in-memory meshes, GLB and 3MF into Snapmaker Orca project 3MFs for the U1. It is a pure kernel: bridges (pyd, CLI, embind), end-to-end tests, golden replay and the WASM pipeline live in the host repo snapmaker-3mf-agent, and are out of scope here.

- Public API: `include/u1c/`; start at `converters.hpp`. Protocol details are in README.md, build options and the directory tree in BUILD.md.
- Layers: `base` and `util` → `components` (`preset_reader`, `template_gen`, `config_modifier`) → `converters` → `engine`. Source lists are in `src/sources.cmake`.
- Errors return explicitly through `u1c::Result`. Recoverable deviations go into the report's `warnings`, never silently.
- Output is deterministic: the same request yields identical entry bytes, and calls may run concurrently after `u1c::init`.

## Build and Test

MSVC builds need a Visual Studio developer environment (`vcvars64.bat`). Assets are consumer-supplied: see "Standalone Build and Self-Testing" in README.md.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
bin\u1c_threemf_tests.exe
bin\u1c_mesh_tests.exe
bin\u1c_glb_tests.exe
bin\u1c_stl_tests.exe
python tools\check_provenance.py
```

- Re-run the configure step after changing `src/sources.cmake`.
- Tests are framework-free assert exes. Each prints `FAIL` lines and exits non-zero; passing ends with `all passed`.
- Add 3MF regression cases to `tests/threemf_buffer_test.cpp`, synthesizing fixtures in memory; no sample files are committed.
- `check_provenance.py` reads tracked files, so stage deleted or new files before running it.
- Static analysis: `clang-tidy -p <build dir> <files>` from a developer environment, using `.clang-tidy`. Visual Studio ships it under `VC\Tools\Llvm\x64\bin`, and the build dir needs `compile_commands.json` (`-G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON`). It is not wired into the build; existing findings remain.
- Known issue: `3mf_engine` fails to compile at `bindings/cabi/cabi.cpp:675`. Use `cmake --build <dir> -- -k 0` with Ninja, or build test targets directly, and check that test exes were actually rebuilt.

## 3MF Project Migration

`threemf_to_3mf` picks a path by whether `Metadata/project_settings.config` exists: project migration (`converters/threemf/pipeline.cpp`) or generic model assembly (`generic.cpp`). Migration uses the U1 template as its base, carries source content into it and edits in place. It does not rebuild the project from a model.

| Module | Responsibility |
|---|---|
| `geometry` | Per-plate relocation by rewriting `<item>` transforms only |
| `mixed_filament` | Colour mixing to Snapmaker virtual filaments, plus number remapping |
| `project_carry` | Per-layer G-code, per-object files, `Application` |
| `source_validation` | Paint range, finite geometry, material substitution warnings |
| `components/config_modifier` | Filament section, process whitelist, `different_settings_to_system` |

- Warning and event append order is part of the report; do not reorder existing steps.
- Process keys migrate only through `rules/u1_craft_migration.yaml`; `conversion_mode` scopes them. Keep kernel code free of per-key logic where a rules table can express it.
- A new source file to carry must be added explicitly: anything outside the carry list is dropped from the output.

## Orca Format Facts

Verify against a local Snapmaker OrcaSlicer checkout (mainly `src/libslic3r/Format/bbs_3mf.cpp`) before relying on these after an upgrade.

- `Application` must start with `BambuStudio-` or `Snapmaker_Orca-`. Otherwise the importer splits multi-instance objects, renames single objects and bakes transforms. Keep recognised values: the version also selects old-file translation.
- Layer height, brim and cut files are keyed by object index or id, so object order must stay stable. Malformed content can make the importer reject the project or read out of bounds; validate before carrying.
- Unknown options in `layer_config_ranges.xml` make the importer throw. Filter them through `rules/orca_override_fields.json`.
- `paint_color` lives on triangles in `3D/*.model`, not in `model_settings.config`. It reads back to front as nibbles, and a split node's high bits are not a state.
- Physical filaments come first; virtual ones are numbered after them from `mixed_filament_definitions`. When numbers change, remap object and part extruders, feature filament options, paint, layer G-code and range extruders together.
- Flow-variant filament options are concatenated per-filament segments described by `filament_flow_step_size`, so their length can exceed the slot count. Index them with `fil::flow_segment_start`. Lengths must match exactly, or the slicer falls back to one value per filament.
- `wipe_tower_x/y` are plate-local, while plate deltas from `geometry` are world coordinates.

## Provenance

- This is a clean-room implementation under Apache-2.0. OrcaSlicer, Bambu Studio, PrusaSlicer and Slic3r sources may be read to learn formats, but code, comments and verbatim data tables must never be copied. See CONTRIBUTING.md.

## Commit Messages

- Write commit messages in English.
- Commit messages must not carry attribution: do not add `Co-Authored-By`, `Generated with`, or any other attribution trailers; the message ends with the body.
- Short subject + itemized bullets: keep the subject short; list the body point by point, with each bullet also a short subject (ideally within 15 words); no long sentences or full-paragraph prose.

## Code Comments

- Comments in generated code must be concise and clear: state the function and how it is implemented; no background narrative, process records, or redundant decoration.
- Function comments use Doxygen format: `/** */` block comments + command markers such as `@param`/`@return`.
- Keep function comments within about 20 words where possible: what a function does is usually self-evident from its name; a comment states only what the name cannot tell (implementation approach, boundaries, side effects).

## Code Style

- `.clang-format` defines the style (Google base, 100 columns). Format only changed lines with `git clang-format`; do not reformat whole files or unrelated code. Visual Studio ships it under `VC\Tools\Llvm\x64\bin`; add that directory to `PATH` so git finds the command.
- New code always braces `if`, `else`, `for` and `while` bodies, even single statements. Do not add braces to existing code in bulk; update it only on lines you already change.

## Asset Discipline

- The presets/ preset snapshot is never committed (provided by the consumer; already ignored by .gitignore). rules/orca_field_labels.json and template/ are consumer-supplied the same way (ignored); the remaining rules/ files are this repo's authoritative assets.
- `samples/` holds local test models and is ignored; do not commit them.

## Working With the User

- The user writes in Chinese; reply in Chinese. Identifiers, comments, commit messages and docs stay in English.
- Commit only when asked. Work on the current branch; create a new branch only when explicitly requested.
- Slicer behaviour cannot be confirmed here without a Snapmaker Orca install. Say plainly when a result was not checked by real slicing.
