# Direct In-Memory 3MF Document Import into Orca

Status: Kernel API and unified ThreemfEngine interface implemented in this worktree.
Orca reader and GUI integration remain proposed and are outside this change.

The public entry carrier is `include/u1c/threemf_document.hpp`; the DLL interface
is `include/u1c/threemf_engine.hpp`. The existing file/buffer APIs and
the new document API share `ThreemfOutput` delivery and the archive path filter.
Document conversion accepts a source file path only. See README for usage.

Date: 2026-11-09

## 1. Objective

Allow u1c to return a converted 3MF as uncompressed, owned file entries and allow
Snapmaker Orca to parse those entries directly. Eliminate the intermediate output
archive's compression, filesystem write, filesystem read, and decompression.

The source 3MF still needs to be read and decompressed. Model XML and configuration
content still need to be parsed by Orca. This proposal changes the handoff between
the converter and importer, not the conversion rules or Orca's model semantics.

The document API accepts source file paths only. The existing file and ZIP-buffer
conversion APIs remain available, including byte input on the original buffer API.

## 2. Current Integration

The current Windows integration builds the kernel submodule as `3mf_engine.dll`.
`U1Converter` loads the DLL at runtime and resolves `u1c_make_threemf_engine`.
The returned `ThreemfEngine` interface exposes initialization, probing, and
file-to-file conversion. The GUI initializes it with `resources/u1c` and the
installed Snapmaker system presets, falling back to the shipped presets.

When the user selects conversion, the GUI currently:

1. Runs `U1Converter::convert` on a worker thread.
2. Calls `threemf_to_3mf` with `conversion_mode: "modified"`.
3. Writes `<source-stem>_U1.3mf` beside the source file.
4. Replaces the pending import path with the converted file path.
5. Uses `Model::read_from_archive` and the existing 3MF importer to load it.
6. Updates the printer selection and displays the conversion report.

```mermaid
flowchart LR
    A[Source ZIP] --> B[u1c extraction and conversion]
    B --> C[ZIP compression]
    C --> D[Write converted 3MF]
    D --> E[Orca reads and decompresses ZIP]
    E --> F[Parse and assemble project]
```

The kernel already has an in-memory ZIP API, `threemf_to_3mf_buffer`. It avoids
writing the output archive, but still compresses the result and requires the host
to decompress it. It does not meet the selected requirement.

## 3. Scope and Boundaries

### In scope

- A public kernel API returning uncompressed entries and the conversion report.
- Both project migration and generic-model conversion paths.
- Document conversion methods on the existing ThreemfEngine C++ DLL interface.
- An Orca reader that exposes either ZIP entries or memory entries to the same
  Bambu/Snapmaker parser.
- GUI handoff, ownership, failure handling, and unsaved-project behavior.
- Regression tests for artifact parity and import equivalence.

### Outside this change

- Returning Orca `Model`, `ModelVolume`, or configuration classes from u1c.
- Moving Orca parsing or slicing implementations into the kernel.
- Changing filament mappings, migration rules, geometry relocation, or carry lists.
- Replacing the separate Prusa importer for normal file imports.
- Removing all Orca temporary files, backup files, or extracted attachments.
- Adding CLI, Python, or WASM bridges to this kernel repository.
- Expanding the current Windows GUI integration to other platforms.

Some Orca configuration readers currently use temporary files, and attachment,
thumbnail, or G-code consumers can require paths. Those uses remain supported.
The acceptance criterion is no intermediate converted **3MF archive**, not zero
filesystem activity throughout the application.

## 4. Target Architecture

```mermaid
flowchart TD
    A[Source file; ZIP bytes for existing buffer API] --> B[u1c shared conversion pipeline]
    B --> C[Final uncompressed document]
    C --> D[Document API: move entries to caller]
    C --> E[Existing buffer API: pack ZIP]
    C --> F[Existing file API: pack and save]
    D --> G[Orca memory entry reader]
    H[Existing 3MF file] --> I[Orca ZIP entry reader]
    G --> J[Shared Bambu/Snapmaker parser]
    I --> J
    J --> K[Model, configuration, presets, plate data]
    K --> L[GUI project restoration]
```

The interoperation format remains the 3MF entry schema. The kernel owns conversion
and format production; Orca owns interpretation into its editable scene and
configuration system. Neither side shares private in-memory model classes.

## 5. Proposed Kernel API

The following signatures describe the implemented kernel interface.

```cpp
namespace u1c::conv {

struct ThreemfEntry {
  std::string path;
  std::string data;
};

struct ThreemfDocument {
  Json report;
  std::vector<ThreemfEntry> entries;
};

Result<ThreemfDocument> threemf_to_document(
    const std::string& source_path,
    const Json& options = Json::object());

}  // namespace u1c::conv
```

### Entry contract

| Property | Contract |
| --- | --- |
| Content | Uncompressed bytes, including binary images and embedded NUL bytes |
| Paths | UTF-8 package-relative entry names; not host filesystem paths |
| Completeness | All entries that the corresponding converted archive would contain |
| Ordering | Preserve the existing deterministic output entry order |
| Duplicates | No duplicate entry paths |
| Ownership | The returned value owns every path and payload |
| Mutability | The host treats entries as immutable during import |
| Lifetime | Entries remain alive until parsing and all parallel submodel tasks complete |
| Failure | Return `Result` failure without exposing a partially successful document |

Entries include relationships, content types, model XML, project settings,
model settings, carried per-object files, thumbnails, and permitted attachments.
The new API must not broaden the existing source carry list.

`std::string` is a binary container here. Readers must use explicit sizes, not
`strlen`, when passing entry contents to XML parsers or copying attachments.

### Request and report behavior

- Reuse the existing options validation and conversion-mode semantics.
- Require the same asset initialization as existing conversion APIs.
- Document output always includes the source file path in the report.
- Set report `output` to `"<memory>"`, consistent with the existing buffer API.
- Preserve warning/event ordering, generic-mode markers, and field differences.
- Do not invent an output filename in the report when no file was created.
- Transfer entry payload ownership rather than copying the entire document.

### Output-entry validation

Direct import must not expose entries that existing packing would omit. In
particular, `ThreemfDoc::pack` currently skips certain unsafe archive paths.
Simply moving `ThreemfDoc::entries` out before packing could bypass that behavior.

Introduce a shared output-entry selection/validation step used by document,
buffer, and file output. Preserve existing output compatibility in this change;
any change to rejection or warning policy should be explicit and separately
tested. Do not silently normalize paths in only one output route.

The host reader should independently reject ambiguous duplicate names and paths
that escape the package root before any attachment extraction.

## 6. Kernel Refactoring

### Project migration

`pipeline.cpp::convert` currently builds the output `ThreemfDoc`, writes the final
project settings, then calls `pack` or `save`. Separate final-document construction
from output delivery. Keep configuration migration, carry operations, validation,
relocation, and report accumulation in their current order.

### Generic-model conversion

`generic.cpp::convert_generic` delegates to the shared mesh assembly pipeline.
`assemble.cpp` constructs its final `ThreemfDoc` before packing. Add an internal
document-producing route there as well so generic 3MF input does not fall back to
pack-and-unpack behavior.

This must preserve existing STL, mesh, and GLB callers of assembly. Adding new
public document APIs for those formats is not required.

### Shared dispatch

Keep option parsing, rules loading, source extraction, and project/generic
dispatch in the shared single-shot path. Avoid a second implementation of
conversion just for document output.

Prefer one explicit output selection or a document-returning internal function
over adding multiple independently nullable output pointers. Existing file and
buffer APIs should adapt the shared result without changing their public contract.

## 7. DLL Delivery and Compatibility

Expose all DLL conversion methods on `ThreemfEngine`, declared in
`include/u1c/threemf_engine.hpp`, through the existing factory:

```cpp
extern "C" u1c::ThreemfEngine* u1c_make_threemf_engine();
```

Append the path-based `threemf_to_document` method after the existing virtual
methods. Keep their order unchanged. The new method returns:

```cpp
struct ThreemfDocumentResult {
  std::string report_json;
  std::vector<conv::ThreemfEntry> entries;
};
```

Use serialized JSON options and reports so no vendored `Json` value crosses the
DLL boundary. The plain entry carrier remains in `u1c/threemf_document.hpp`.
Initialization, probing, file conversion, and document conversion all use the same
DLL-owned engine instance. The host must not delete it and must keep the module
loaded while returned values are alive.

The extended vtable requires coordinated host/DLL deployment. Rebuild both with
the updated header before calling document methods. The factory symbol is
unchanged, so finding it does not prove the loaded DLL supports these methods.
The existing semantic version is not an ABI capability check either.

| Host / DLL combination | Behavior |
| --- | --- |
| Existing host / updated DLL | Existing method order is retained; cross-version ABI compatibility must not be assumed |
| Updated host / updated DLL | All methods use the same engine and factory |
| Updated host / older DLL | Unsupported for document calls; deploy the matching DLL before calling them |

Retain the existing requirement for compatible compilers, standard libraries,
CRTs, and build settings. There is no separate document factory or silent fallback
to intermediate archive output in this design.

## 8. Orca Entry Reader

Introduce an internal reader abstraction in Orca, independent of u1c classes.
Its responsibilities are:

1. Enumerate entries and expose names and uncompressed lengths.
2. Resolve entry names according to the existing import lookup behavior.
3. Read an entry into a destination or feed it to an XML parsing callback.
4. Materialize an entry when an existing downstream consumer requires a file.

Provide a ZIP implementation backed by the current miniz code and a memory
implementation backed by the converted entry collection. Build a lookup index
without duplicating payloads. Each parallel submodel parser may keep its own
parser state while sharing the immutable memory reader.

Refactor archive access inside `_BBS_3MF_Importer` and `ObjectImporter`, including
relationship reads, root/submodel parsing, metadata/config extraction, thumbnails,
and attachments. Preserve the existing parser and model-assembly algorithms.

Account explicitly for ZIP-only behavior such as extra-field filename handling
and archive statistics. Memory entries have explicit UTF-8 names and no ZIP extra
fields. Do not manufacture ZIP headers or a temporary uncompressed ZIP to fit the
old interface: that would retain the archive handoff rather than implement direct
entry access.

### Import entry point

Add a sibling of `Model::read_from_archive`, provisionally
`Model::read_from_3mf_entries`. It should accept an Orca-owned reader/view contract,
load strategy, and the same output configuration, plate, preset, and progress
channels needed by normal project import.

Converted u1c documents are target Bambu/Snapmaker projects, so this route uses
the Bambu/Snapmaker importer directly. Ordinary file imports keep their existing
Prusa detection and routing.

Keep the original source path as provenance/display context, not as the path of
an already saved converted project. Audit every use of the importer filename,
including volume source paths, reload commands, backup origin metadata, and
project filenames. A later reload must not quietly replace converted content
with unconverted source geometry or settings.

## 9. GUI Integration and Project State

Replace the conversion result's output-file dependency with an owned document
and serialized report. Cover both the explicit project-open and drag/drop import
paths; both currently can invoke U1 conversion.

The intended sequence is:

1. Probe the source and let the user select conversion as today.
2. Convert on a worker thread using the existing `modified` migration mode.
3. On conversion success, retain the document and prepare the target printer.
4. Parse the document into temporary model/configuration/plate outputs.
5. Apply the successful import through the normal GUI restoration logic.
6. Display the same warning summary and report entry point.
7. Release document payloads after all consumers have finished reading them.

Cancellation and failures must not publish partially parsed state. Preserve the
existing project-save confirmation behavior, and keep the previous project intact
where the import lifecycle allows preparation before replacement. Do not show a
success notification for a conversion whose subsequent Orca import failed.

### Saving behavior

Open the converted result as an unsaved project. A display title such as
`<source-stem>_U1` is acceptable, but no corresponding file is assumed to exist.

- Do not ask to overwrite `<source-stem>_U1.3mf` during conversion.
- The first Save operation must select a destination through the normal Save As
  flow; it must not overwrite the source by default.
- Use Orca's normal exporter when the user saves.
- Do not add a nonexistent converted path to recent files.
- Backup/recovery must preserve converted state without relying on reopening a
  nonexistent converted archive.

These are required integration details, not optional cleanup after the API work.

## 10. Validation Plan

### Kernel regression tests

Add synthesized cases to `tests/threemf_buffer_test.cpp`:

- Project migration and generic-model document output both succeed.
- Entry names, ordering, and payload bytes match the corresponding packed output
  after decoding, excluding only deliberate report path differences.
- Reports match the buffer route after removing `source`, including warning/event order.
- Repeated calls and concurrent calls after initialization remain deterministic.
- Cross-file models, multiple instances, mixed filaments, paint, per-object
  files, thumbnails, and binary attachments survive according to the carry rules.
- Empty input, malformed ZIP/XML/JSON, invalid options, and invalid references
  preserve the relevant existing error behavior.
- Output path filtering is consistent across document, buffer, and file delivery.
- The document route never calls ZIP output packing or creates an output archive.

Run the existing 3MF suite and the affected mesh/STL/GLB suites because the generic
route shares assembly. Build the DLL and validate file and document calls through the same factory.
Run provenance checks under the repository's tracked-file rules at implementation
time; do not stage unrelated user changes to satisfy that check.

### Orca reader and import tests

Use the same converted document through a packed-file reader and the memory
reader. Compare semantic results rather than transient IDs or backup paths:

- Object, volume, and instance counts and names.
- Mesh vertices/indices, effective transforms, and printable states.
- Object/part extruders and per-facet paint/support/seam data.
- Project, object, part, and layer-range configuration.
- Plate assignments, local plate settings, and wipe-tower locations.
- Preset restoration, embedded resources, and conversion-report visibility.

Exercise parallel submodel loading, cancellation, malformed/missing entries,
binary payload handling, matching host/DLL deployment, and reader lifetime.

### GUI and real slicing

Manually verify project-open and drag/drop conversion, failed import, first Save,
Save As, recent files, backup recovery, and object reload behavior. Confirm that
no converted 3MF is created until the user saves.

Use an installed Snapmaker Orca to compare representative slicing results after
file-based versus direct import. This document records no completed runtime or
slicing validation.

### Performance

Measure representative single-model, multi-part, multi-plate, and heavily painted
projects. Record conversion time, handoff/import time, output bytes written, and
peak resident memory. Do not promise a speedup percentage before measurement.

The document and Orca's parsed model coexist during import; removing compressed
buffers does not guarantee a lower peak memory footprint. Avoid payload copies
and release the document promptly after import.

## 11. Implementation Sequence

| Phase | Deliverable | Completion criterion |
| --- | --- | --- |
| 1 | Kernel final-document construction and public APIs | Project/generic parity tests pass; existing APIs remain compatible |
| 2 | Unified ThreemfEngine document methods | Factory, ownership, initialization, and matching DLL deployment verified |
| 3 | Orca ZIP/memory reader abstraction | Existing file import remains functional; direct reader passes parity tests |
| 4 | Model and GUI direct-import route | Both GUI paths work without a converted archive; save/recovery semantics verified |
| 5 | Runtime and performance validation | Real import/slicing comparison and timing/memory results recorded |

Keep each phase reviewable. An isolated kernel API does not complete the feature:
the Orca consumer and GUI lifecycle changes are required to deliver direct import.

## 12. Source Map

Paths below are repository-relative implementation locations inspected for this
proposal. They describe the current local checkouts, not a guarantee about other
Orca versions.

| Repository | Path | Role |
| --- | --- | --- |
| Kernel | `include/u1c/converters.hpp` | Public conversion requests and results |
| Kernel | `include/u1c/threemf_engine.hpp` | Existing dynamic-loading C++ interface |
| Kernel | `src/base/threemf.h`, `src/base/threemf.cpp` | Entry storage, ZIP extraction, packing, and saving |
| Kernel | `src/converters/threemf/single_shot.cpp` | Options, input loading, and project/generic dispatch |
| Kernel | `src/converters/threemf/pipeline.cpp` | Project migration and output delivery |
| Kernel | `src/converters/threemf/generic.cpp` | Generic-model scene construction |
| Kernel | `src/converters/mesh/assemble.cpp` | Shared assembly and final document construction |
| Kernel | `bindings/cabi/cabi.cpp` | Current DLL factory implementation |
| Kernel | `tests/threemf_buffer_test.cpp` | In-memory fixture regression tests |
| Orca | `src/CMakeLists.txt` | Kernel DLL build/deployment integration |
| Orca | `src/slic3r/Utils/U1Converter.cpp`, `U1Converter.hpp` | DLL loading, probing, and conversion adapter |
| Orca | `src/slic3r/GUI/Plater.cpp` | Conversion UI, import dispatch, and project state |
| Orca | `src/libslic3r/Model.cpp`, `Model.hpp` | Model import entry points |
| Orca | `src/libslic3r/Format/bbs_3mf.cpp`, `bbs_3mf.hpp` | Archive reads, XML/config parsing, and model assembly |

Orca format behavior may be inspected to define interoperability. Implementation
in the Apache-2.0 kernel must remain clean-room: do not copy Orca code, comments,
or verbatim data tables into the kernel.
