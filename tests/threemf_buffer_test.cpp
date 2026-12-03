// threemf_to_3mf_buffer in-memory output parity (framework-free assert
// style, same as stl_buffer_test):
//   1. file entry ≡ buffer entry: identical archive entries (name order +
//      per-entry bytes) and identical reports except output ("<memory>") and
//      source (the buffer face reads bytes → no source key);
//   2. determinism: the same request across calls yields identical entry
//      bytes (p:UUID is derived from the request content);
//   3. options validation and file-path rejection on the buffer interface;
//   4. report shape: output = "<memory>", mode = "generic", no source key;
//      no artifact written to disk;
//   5. negatives through the buffer entry: garbage bytes → Threemf("not a
//      valid 3mf/zip", no path in message); package without a 3D model → Parse.
// Both generic assembly and migration of its generated project are covered.
// Usage: u1c_threemf_tests [asset_root [presets_dir [library_path]]]; shared library checks are optional.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <future>
#include <optional>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "platform.h"
#include "pugixml.hpp"

#include "base/threemf.h"
#include "base/assets.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/process_presets.h"
#include "components/config_modifier/filament.h"
#include "components/config_modifier/config_modifier.h"
#include "converters/threemf/mixed_filament.h"
#include "converters/threemf/apply_overrides.h"
#include "components/preset_reader/presets.h"
#include "u1c/converters.hpp"  // u1c::conv::threemf_to_3mf(_buffer)
#include "u1c/error.hpp"
#include "u1c/threemf_engine.hpp"
#include "u1c/u1c.hpp"  // u1c::init
#include "util/fsio.h"

namespace {

int g_failed = 0;

void check(bool ok, const char* what, const std::string& detail = "") {
  std::printf("%s %s%s%s\n", ok ? "OK  " : "FAIL", what,
              detail.empty() ? "" : " — ", detail.c_str());
  if (!ok) ++g_failed;
}

using u1c::test::exe_dir;
using u1c::test::has_dir;

std::string exe_asset_root() {
  // Two-hop probe: bin/.. with rules/ = standalone repo root; otherwise
  // bin/../u1c-kernel (mounting-side layout); if neither hits, return the
  // first hop — init's lazy-loading error message covers it
  std::string up = exe_dir() + "/..";
  if (has_dir(up + "/rules")) return up;
  if (has_dir(up + "/u1c-kernel/rules")) return up + "/u1c-kernel";
  return up;
}

std::string exe_presets_dir() {
  // Preset snapshots are the consumer's responsibility: the mounting-side
  // layout keeps them at bin/../presets/snapmaker; a standalone borrowed copy
  // falls back to the default <asset root>/presets/snapmaker — return empty
  // to use the default
  std::string p = exe_dir() + "/../presets/snapmaker";
  return has_dir(p) ? p : "";
}

template <typename T>
bool err_is(const u1c::Result<T>& r, u1c::ErrKind k, const char* needle) {
  return !r && r.error().kind() == k && r.error().message().find(needle) != std::string::npos;
}

/** @brief Verify lazy-load failures remain explicit, repeatable, and retryable without caching invalid tables. */
void test_asset_failures(const std::string& tmp) {
  using u1c::ErrKind;
  u1c::init("", "");
  auto root = u1c::assets::root();
  auto machine = u1c::mpres::variants();
  auto process = u1c::ppres::presets_for(u1c::mpres::default_machine());
  auto filament = u1c::presets::fil_presets();
  check(!root && root.error().kind() == ErrKind::Init && root.error().code() == u1c::ErrorCode::NotInitialized,
        "missing initialization returns structured error");
  check(!root && !machine && !process && !filament && machine.error().code() == root.error().code() &&
            machine.error().message() == root.error().message() && process.error().code() == root.error().code() &&
            process.error().message() == root.error().message() && filament.error().code() == root.error().code() &&
            filament.error().message() == root.error().message(),
        "all preset loaders propagate initialization failure");
  u1c::init(tmp, "relative-presets");
  auto relative = u1c::presets::fil_presets();
  check(!relative && relative.error().kind() == ErrKind::Init &&
            relative.error().code() == u1c::ErrorCode::InvalidAssetConfiguration,
        "relative preset path returns failure");

  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::path(tmp) / ("asset-errors-" + std::to_string(nonce));
  u1c::init(dir.u8string(), dir.u8string());
  const std::string printer = u1c::mpres::default_machine();
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto missing_machine = u1c::mpres::lookup(printer);
    auto missing_process = u1c::ppres::lookup(u1c::ppres::default_process_preset(), printer);
    check(!missing_machine && missing_machine.error().code() == u1c::ErrorCode::RequiredMachinePresetMissing,
          "missing machine fails repeatedly");
    check(!missing_process && missing_process.error().code() == u1c::ErrorCode::RequiredProcessPresetMissing,
          "invalid process ladder is not cached");
  }
  check(u1c::fsio::make_dirs((dir / "machine").u8string()), "create synthetic machine directory");
  check(u1c::fsio::make_dirs((dir / "process").u8string()), "create synthetic process directory");
  u1c::Json machine_cfg{{"instantiation", "true"}, {"nozzle_diameter", {"0.4"}}};
  u1c::Json process_cfg{{"instantiation", "true"}, {"compatible_printers", {printer}}, {"layer_height", "0.2"}};
  check(u1c::fsio::write_file((dir / "machine" / (printer + ".json")).u8string(), machine_cfg.dump()),
        "write synthetic machine preset");
  check(u1c::fsio::write_file((dir / "process" / (u1c::ppres::default_process_preset() + ".json")).u8string(),
                              process_cfg.dump()),
        "write synthetic process preset");
  auto retried_machine = u1c::mpres::lookup(printer);
  auto retried_process = u1c::ppres::lookup(u1c::ppres::default_process_preset(), printer);
  check(retried_machine && retried_machine.value() && retried_process && retried_process.value(),
        "loading retries successfully after assets appear without reinitialization");
  auto unknown_machine = u1c::mpres::lookup("unknown machine");
  auto unknown_process = u1c::ppres::lookup("unknown process", printer);
  check(unknown_machine && !unknown_machine.value() && unknown_process && !unknown_process.value(),
        "unknown preset remains successful null lookup after valid loading");
  auto required_unknown = u1c::ppres::require_preset("unknown process", printer);
  check(!required_unknown && required_unknown.error().code() == u1c::ErrorCode::UnknownProcessPreset,
        "required unknown process has specific code");
  process_cfg["compatible_printers"] = u1c::Json::array({"another printer"});
  check(u1c::fsio::write_file((dir / "process" / "incompatible.json").u8string(), process_cfg.dump()),
        "write incompatible process preset");
  auto incompatible = u1c::ppres::require_preset("incompatible", printer);
  check(!incompatible && incompatible.error().code() == u1c::ErrorCode::IncompatibleProcessPreset,
        "existing incompatible process differs from unknown process");
}

/** @brief Exercise generic assembly with a snapshot containing only nozzle-qualified filament IDs. */
void test_qualified_default_filament(const std::string& assets, const std::string& tmp,
                                     u1c::conv::ThreemfRequest request) {
  namespace fs = std::filesystem;
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = fs::u8path(tmp) / ("qualified-filament-" + std::to_string(nonce));
  const std::string printer = u1c::mpres::default_machine();
  const std::string filament = "Generic PLA @U1 0.4 nozzle";
  auto write_preset = [&](const char* group, const std::string& id, u1c::Json config) {
    fs::create_directories(dir / group);
    config["instantiation"] = "true";
    return u1c::fsio::write_file((dir / group / (id + ".json")).u8string(), config.dump());
  };
  const bool written =
      write_preset("machine", printer, {{"nozzle_diameter", {"0.4"}}}) &&
      write_preset("process", u1c::ppres::default_process_preset(),
                   {{"compatible_printers", {printer}}, {"layer_height", "0.2"}}) &&
      write_preset("filament", "Generic PLA @U1 0.2 nozzle",
                   {{"compatible_printers", {"Snapmaker U1 (0.2 nozzle)"}}, {"filament_type", {"PLA"}}}) &&
      write_preset("filament", filament, {{"compatible_printers", {printer}}, {"filament_type", {"PLA"}}});
  check(written, "write nozzle-qualified preset fixture");
  if (written) {
    u1c::init(assets, dir.u8string());
    auto converted = u1c::conv::threemf_to_3mf_buffer(request);
    check(converted && converted.value().report.at("settings").at("filament_preset") == filament,
          "generic assembly selects the compatible Generic PLA variant", converted ? "" : converted.error().message());
    request.options = {{"filament_presets", {"Generic PLA"}}};
    auto missing = u1c::conv::threemf_to_3mf_buffer(request);
    check(!missing && missing.error().code() == u1c::ErrorCode::UnknownFilamentPreset,
          "an explicitly requested missing preset still fails exact lookup");
  }
  fs::remove_all(dir);
}

/** @brief Check structured failures, forwarding, exception funnels, and container error codes. */
void test_error_contract() {
  using u1c::ErrKind;
  using u1c::Result;
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidOptionType) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidOptionValue) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnknownOption) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::ConflictingOptions) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::RequiredArgumentMissing) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidInputPath) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidOutputPath) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnknownMachine) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnknownProcessPreset) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::IncompatibleProcessPreset) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnknownFilamentPreset) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::IncompatibleFilamentPreset) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::NoCompatibleFilamentPreset) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidFilamentAssignment) == ErrKind::InvalidArgument);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidSession) == ErrKind::Session);
  static_assert(u1c::error_kind(u1c::ErrorCode::InputFileNotFound) == ErrKind::NotFound);
  static_assert(u1c::error_kind(u1c::ErrorCode::InputReadFailed) == ErrKind::Io);
  static_assert(u1c::error_kind(u1c::ErrorCode::OutputWriteFailed) == ErrKind::Io);
  static_assert(u1c::error_kind(u1c::ErrorCode::ArchiveCreationFailed) == ErrKind::Io);
  static_assert(u1c::error_kind(u1c::ErrorCode::NotInitialized) == ErrKind::Init);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidAssetConfiguration) == ErrKind::Init);
  static_assert(u1c::error_kind(u1c::ErrorCode::RequiredAssetMissing) == ErrKind::Init);
  static_assert(u1c::error_kind(u1c::ErrorCode::RequiredAssetReadFailed) == ErrKind::Init);
  static_assert(u1c::error_kind(u1c::ErrorCode::RequiredAssetInvalid) == ErrKind::Init);
  static_assert(u1c::error_kind(u1c::ErrorCode::RequiredMachinePresetMissing) == ErrKind::Init);
  static_assert(u1c::error_kind(u1c::ErrorCode::RequiredProcessPresetMissing) == ErrKind::Init);
  static_assert(u1c::error_kind(u1c::ErrorCode::Invalid3mfArchive) == ErrKind::Threemf);
  static_assert(u1c::error_kind(u1c::ErrorCode::Duplicate3mfEntry) == ErrKind::Threemf);
  static_assert(u1c::error_kind(u1c::ErrorCode::Required3mfEntryMissing) == ErrKind::Threemf);
  static_assert(u1c::error_kind(u1c::ErrorCode::Invalid3mfReference) == ErrKind::Threemf);
  static_assert(u1c::error_kind(u1c::ErrorCode::Cyclic3mfReference) == ErrKind::Threemf);
  static_assert(u1c::error_kind(u1c::ErrorCode::MalformedInput) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnsupportedInputVersion) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnsupportedInputFeature) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidGeometry) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidTransform) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::EmptyModel) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvalidSceneStructure) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::SceneLimitExceeded) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::GlbColorLimitExceeded) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnrecognizedFilamentConfiguration) == ErrKind::Parse);
  static_assert(u1c::error_kind(u1c::ErrorCode::InvariantViolation) == ErrKind::Internal);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnexpectedException) == ErrKind::Internal);
  static_assert(u1c::error_kind(u1c::ErrorCode::UnknownException) == ErrKind::Internal);
  static_assert(!std::is_constructible_v<u1c::Error, ErrKind, std::string>,
                "Error construction requires an explicit code through the factory");
  const std::string message = "Missing entry: \"model\"\nUTF-8: \xe6\xa8\xa1\xe5\x9e\x8b";
  Result<int> failed = u1c::fail(u1c::ErrorCode::Required3mfEntryMissing, message);
  check(!failed && failed.error().kind() == ErrKind::Threemf, "error retains kind");
  check(failed.error().code() == u1c::ErrorCode::Required3mfEntryMissing && failed.error().message() == message,
        "typed error preserves diagnostic text");
  Result<void> forwarded = u1c::fail(failed.error());
  check(!forwarded && forwarded.error().code() == failed.error().code() && forwarded.error().message() == message,
        "forwarding preserves code and message");
  auto returned = u1c::guarded([&]() -> Result<int> { return u1c::fail(failed.error()); });
  check(!returned && returned.error().code() == failed.error().code(), "guarded preserves returned failure");
  auto standard = u1c::guarded([]() -> Result<void> { throw std::runtime_error("diagnostic"); });
  check(!standard && standard.error().kind() == ErrKind::Internal &&
            standard.error().code() == u1c::ErrorCode::UnexpectedException &&
            standard.error().message() == "diagnostic",
        "standard exception has stable code");
  auto unknown = u1c::guarded([]() -> Result<void> { throw 42; });
  check(!unknown && unknown.error().kind() == ErrKind::Internal &&
            unknown.error().code() == u1c::ErrorCode::UnknownException,
        "unknown exception has stable code");
  auto same_kind = u1c::make_error(u1c::ErrorCode::Invalid3mfArchive, message);
  check(same_kind.kind() == failed.error().kind() && same_kind.code() != failed.error().code(),
        "one kind supports distinct error codes");
  auto reworded = u1c::make_error(failed.error().code(), "different diagnostic");
  check(reworded.kind() == failed.error().kind(), "diagnostic text cannot change classification");
  static_assert(!std::is_convertible_v<int, u1c::ErrorCode>);
  static_assert(!std::is_constructible_v<u1c::Error, u1c::ErrorCode, std::string>);
  u1c::ThreemfDoc doc;
  auto missing = doc.get_json("missing.json");
  check(!missing && missing.error().code() == u1c::ErrorCode::Required3mfEntryMissing,
        "missing entry has specific code");
  doc.set_text("invalid.json", "{");
  auto invalid = doc.get_json("invalid.json");
  check(!invalid && invalid.error().code() == u1c::ErrorCode::MalformedInput, "invalid entry JSON has specific code");
  const uint8_t bytes[] = {1, 2, 3};
  auto archive = u1c::ThreemfDoc::load_raw(bytes, sizeof(bytes));
  check(!archive && archive.error().code() == u1c::ErrorCode::Invalid3mfArchive, "invalid archive has specific code");
}

// Entry-level archive equality (name order + per-entry bytes; a whole-file
// comparison would be disturbed by zip's second-resolution timestamps)
bool same_entries(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first || a.entries[i].second != b.entries[i].second)
      return false;
  return true;
}

// Buffer output written to disk then loaded (entry comparison/validity checks all go through ThreemfDoc::load)
u1c::Result<u1c::ThreemfDoc> load_buffer(const std::string& path,
                                         const std::vector<uint8_t>& bytes) {
  if (!u1c::fsio::write_file(path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
    return u1c::fail(u1c::ErrorCode::OutputWriteFailed, "failed to write buffer: " + path);
  }
  return u1c::ThreemfDoc::load(path);
}

// File bytes → ThreemfRequest.source_bytes
std::vector<uint8_t> file_bytes(const std::string& path) {
  std::string raw;
  if (!u1c::fsio::read_file(path, raw)) return {};
  return std::vector<uint8_t>(raw.begin(), raw.end());
}

/** @return Whether ordered document entries match the decoded archive without copying payloads. */
bool same_document_entries(const u1c::conv::ThreemfEntries& entries, const u1c::ThreemfDoc& archive) {
  if (entries.size() != archive.entries.size()) {
    return false;
  }
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].path != archive.entries[i].first || entries[i].data != archive.entries[i].second) {
      return false;
    }
  }
  return true;
}

/** @return Temporary path for a synthesized source archive; called before concurrent readers start. */
std::string document_fixture(const u1c::conv::ThreemfRequest& request) {
  static size_t sequence = 0;
  const auto path = std::filesystem::temp_directory_path() / "u1c_threemf_buffer_test" /
                    ("document-source-" + std::to_string(++sequence) + ".3mf");
  check(u1c::fsio::write_file(path.u8string(), std::string(request.source_bytes.begin(), request.source_bytes.end())),
        "document source fixture written");
  return path.u8string();
}

/** @brief Compare path-based document delivery against ZIP output, preserving warning order and file-input errors. */
void check_document_parity(const u1c::conv::ThreemfRequest& request,
                           const u1c::Result<u1c::conv::ThreemfBuffer>& packed) {
  const std::string source = document_fixture(request);
  auto document = u1c::conv::threemf_to_document(source, request.options);
  if (!packed) {
    auto file_result = u1c::conv::threemf_to_3mf(source, source + ".out", request.options);
    check(!document && !file_result && document.error().kind() == file_result.error().kind() &&
              document.error().message() == file_result.error().message(),
          "document and file-input failures match");
    return;
  }
  check(document.has_value(), "document conversion succeeds", document ? "" : document.error().message());
  if (!document) {
    return;
  }
  auto archive = u1c::ThreemfDoc::load_raw(packed.value().data.data(), packed.value().data.size());
  check(archive && same_document_entries(document.value().entries, archive.value()),
        "document entries match packed output in order and bytes");
  check(document.value().report.value("source", std::string()) == source, "document report preserves source path");
  document.value().report.erase("source");
  check(document.value().report == packed.value().report, "document report matches buffer report except source");
}

/** @brief Exercise entry conversion on a project created by the loaded engine. */
void test_entry_library(u1c::ThreemfEngine& engine, const u1c::ThreemfDoc& archive) {
  const auto* project = archive.get_text(u1c::PROJECT_SETTINGS);
  const auto* model_settings = archive.get_text(u1c::MODEL_SETTINGS);
  const auto* root = archive.get_text(u1c::MODEL);
  check(project && model_settings && root, "shared library file output contains project entries");
  if (!project || !model_settings || !root) {
    return;
  }
  const u1c::conv::ProjectInput source{*project, *model_settings, {u1c::MODEL, *root}};
  auto invalid = engine.prepare_entry_conversion(source, "{");
  check(!invalid && invalid.error().code() == u1c::ErrorCode::MalformedInput,
        "shared library rejects malformed entry options");
  auto plan = engine.prepare_entry_conversion(source);
  check(plan.has_value(), "shared library prepares an entry conversion plan", plan ? "" : plan.error().message());
  if (plan) {
    check(engine.convert_model_settings(*model_settings, plan.value()).has_value(),
          "shared library converts model settings");
    check(engine.entry_application(plan.value()).has_value(), "streaming vtable exposes Application metadata");
    auto early = engine.convert_project_settings_with_process(*project, plan.value());
    check(!early && early.error().code() == u1c::ErrorCode::InvalidSession,
          "shared library requires host geometry before settings conversion");
    auto finished = engine.finish_entry_geometry({}, plan.value());
    check(finished.has_value(), "streaming vtable completes empty geometry");
    if (finished) {
      check(engine.convert_project_settings_with_process(*project, finished.value().plan).has_value(),
            "shared library converts project settings with process keys");
    }
  }
}

/** @brief Exercise file, document, and entry conversion through the runtime-loaded engine. */
void test_engine_library(const std::string& library_path, const std::string& assets, const std::string& presets,
                         const std::string& source, const std::string& output,
                         const u1c::conv::ThreemfRequest& request) {
  u1c::test::SharedLibrary module(library_path);
  check(static_cast<bool>(module), "3MF shared library loads", module.error());
  if (!module) {
    return;
  }
  {
    using EngineFactory = decltype(&u1c_make_threemf_engine);
    auto factory = module.symbol<EngineFactory>("u1c_make_threemf_engine");
    check(factory != nullptr, "shared library exports the unified engine factory");
    if (factory) {
      auto* engine = factory();
      check(!engine->version().empty(), "unified engine exposes version");
      auto probe = engine->probe_3mf(source);
      check(probe.has_value(), "unified engine probes source before initialization");
      auto memory_probe =
          engine->probe_project("<model><metadata name=\"Application\">Snapmaker_Orca-2.4.0</metadata></model>", "{}");
      check(memory_probe && memory_probe.value().is_snapmaker(), "shared library probes project entries in memory");
      auto initialized = engine->init(assets, presets);
      check(initialized.has_value(), "unified engine initializes shared library state");
      if (initialized) {
        auto old_result = engine->threemf_to_3mf(source, output, request.options.dump());
        check(old_result.has_value(), "original shared library file API still works",
              old_result ? "" : old_result.error().message());
        auto expected = u1c::conv::threemf_to_document(source, request.options);
        auto result = engine->threemf_to_document(source, request.options.dump());
        auto archive = u1c::ThreemfDoc::load_raw(output);
        check(expected && result && archive, "shared library document API succeeds");
        if (expected && result && archive) {
          check(same_document_entries(result.value().entries, archive.value()),
                "shared library document API matches original file output");
          auto report = u1c::Json::parse(result.value().report_json);
          check(report.value("source", std::string()) == source, "shared library file input preserves source");
          check(report == expected.value().report,
                "shared library serialized report preserves source and memory output");
        }
        if (archive) {
          test_entry_library(*engine, archive.value());
        }
        auto bad_json = engine->threemf_to_document(source, "{");
        auto bad_options = engine->threemf_to_document(source, "[]");
        auto missing = engine->threemf_to_document("");
        auto expected_missing = u1c::conv::threemf_to_document("");
        check(!bad_json && bad_json.error().kind() == u1c::ErrKind::Parse,
              "shared library malformed options return Parse");
        check(!bad_options && bad_options.error().kind() == u1c::ErrKind::InvalidArgument,
              "shared library non-object options return InvalidArgument");
        check(!missing && !expected_missing && missing.error().kind() == expected_missing.error().kind() &&
                  missing.error().message() == expected_missing.error().message(),
              "shared library empty path preserves file-input error");
      }
    }
  }
}

// ---- Minimal pure-model 3MF source (constants mirror generic3mf_e2e.py) ----

const char* kCt =
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType="
    "\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"model\" ContentType="
    "\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/></Types>";
const char* kRels =
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Target=\"/3D/3dmodel.model\" Id=\"rel0\" "
    "Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>"
    "</Relationships>";
const double kCubeV[8][3] = {{0, 0, 0}, {10, 0, 0}, {10, 10, 0}, {0, 10, 0},
                             {0, 0, 10}, {10, 0, 10}, {10, 10, 10}, {0, 10, 10}};
const int kCubeT[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4},
                           {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};

std::string cube_mesh() {
  std::string verts;
  char v[96];
  for (const auto& p : kCubeV) {
    std::snprintf(v, sizeof v, "<vertex x=\"%g\" y=\"%g\" z=\"%g\"/>", p[0], p[1], p[2]);
    verts += v;
  }
  std::string tris;
  char t[64];
  for (const auto& f : kCubeT) {
    std::snprintf(t, sizeof t, "<triangle v1=\"%d\" v2=\"%d\" v3=\"%d\"/>", f[0], f[1], f[2]);
    tris += t;
  }
  return "<mesh><vertices>" + verts + "</vertices><triangles>" + tris + "</triangles></mesh>";
}

std::string wrap_model(const std::string& resources, const std::string& build) {
  return "<model unit=\"millimeter\" xml:lang=\"en-US\" "
         "xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\">"
         "<resources>" +
         resources + "</resources><build>" + build + "</build></model>";
}

// [Content_Types] + rels + one model entry, no Metadata/project_settings.config
// (the generic branch trigger); load_raw is a plain zip read, so assembling
// via ThreemfDoc needs no extra container entries
void make_3mf(const std::string& path, const std::string& model_xml, bool with_model = true,
              bool with_rels = true) {
  u1c::ThreemfDoc doc;
  doc.set_text("[Content_Types].xml", kCt);
  if (with_rels) doc.set_text("_rels/.rels", kRels);
  if (with_model) doc.set_text("3D/3dmodel.model", model_xml);
  if (u1c::Result<void> saved = doc.save(path); !saved) {
    std::printf("FAIL fixture save %s — %s\n", path.c_str(), saved.error().message().c_str());
    ++g_failed;
  }
}

/** @brief Checks slicer precedence, legacy inference, and malformed probe inputs without assets. */
void test_probe(const std::string& path) {
  using namespace u1c::conv;
  const u1c::Json legacy = {{"printer_model", "Snapmaker U1"},
                            {"mixed_filament_definitions", ""},
                            {"filament_colour_mode", u1c::Json::array({"single"})}};
  auto run = [&](const std::string& application, const u1c::Json& settings, const std::string& extra,
                 SourceSlicer slicer, bool inferred) {
    u1c::ThreemfDoc doc;
    doc.set_text("_rels/.rels", kRels);
    doc.set_text(u1c::MODEL,
                 "<m:model xmlns:m=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\">"
                 "<m:metadata name=\"Application\">" +
                     application + "</m:metadata>" + extra + "<resources/><build/></m:model>");
    if (!settings.is_null()) {
      doc.set_json(u1c::PROJECT_SETTINGS, settings);
    }
    check(doc.save(path).has_value(), "probe fixture saved");
    auto result = probe_3mf(path);
    check(result && result.value().slicer == slicer && result.value().slicer_inferred == inferred &&
              result.value().application == application &&
              result.value().is_snapmaker() == (slicer == SourceSlicer::SnapmakerOrca) &&
              result.value().form == (settings.is_null() ? SourceForm::GenericModel : SourceForm::Project),
          "probe identifies source", application);
    if (const auto* settings_bytes = doc.get_text(u1c::PROJECT_SETTINGS)) {
      auto memory = probe_project(*doc.get_text(u1c::MODEL), *settings_bytes);
      check(memory && result && memory.value().form == result.value().form &&
                memory.value().slicer == result.value().slicer &&
                memory.value().slicer_inferred == result.value().slicer_inferred &&
                memory.value().application == result.value().application,
            "in-memory and archive probes identify the same project source", application);
    }
  };
  const std::string orca = "<metadata name=\"OrcaSlicer\">2.4.2</metadata>";
  run("Snapmaker_Orca-2.4.0", legacy, orca, SourceSlicer::SnapmakerOrca, false);
  run("Snapmaker_Orca-2.4.0", nullptr, "", SourceSlicer::SnapmakerOrca, false);
  run("BambuStudio-2.3.5", legacy, "", SourceSlicer::SnapmakerOrca, true);
  run("BambuStudio-2.3.6", legacy, "", SourceSlicer::SnapmakerOrca, true);
  run("BambuStudio-02.06.00.51", legacy, orca, SourceSlicer::OrcaSlicer, false);
  run("Creality_Print V7.2.2.5483 Release", legacy, orca, SourceSlicer::Creality, false);
  run("BambuStudio-02.04.00.70", {{"printer_model", "Bambu Lab A1"}}, "", SourceSlicer::BambuStudio, false);
  run("BambuStudio-2.3.6", {{"printer_model", "Snapmaker U1"}}, "", SourceSlicer::BambuStudio, false);
  auto partial = legacy;
  partial.erase("filament_colour_mode");
  run("BambuStudio-2.3.6", partial, "", SourceSlicer::BambuStudio, false);
  partial = legacy;
  partial["mixed_filament_definitions"] = u1c::Json::array();
  run("BambuStudio-2.3.6", partial, "", SourceSlicer::BambuStudio, false);
  partial = legacy;
  partial["printer_model"] = "Bambu Lab A1";
  run("BambuStudio-2.3.6", partial, "", SourceSlicer::BambuStudio, false);
  run("Other", legacy, "", SourceSlicer::Unknown, false);
  run("", nullptr, "", SourceSlicer::Unknown, false);
  run("Snapmaker_OrcaClone", legacy, "", SourceSlicer::Unknown, false);
  u1c::ThreemfDoc doc;
  doc.set_text("_rels/.rels",
               "<Relationships><Relationship Type=\"x/3dmodel\" "
               "Target=\"/3D/custom.model\"/></Relationships>");
  doc.set_text("3D/custom.model",
               "<model><metadata name=\"Application\">"
               "Snapmaker_Orca-2.4.0</metadata></model>");
  check(doc.save(path).has_value(), "probe custom root saved");
  auto custom = probe_3mf(path);
  check(custom && custom.value().is_snapmaker(), "probe follows root relationship");
  doc.set_text("3D/custom.model",
               "<model><metadata name=\"Application\">"
               "BambuStudio-2.3.6</metadata></model>");
  doc.set_text(u1c::PROJECT_SETTINGS, "{broken");
  check(doc.save(path).has_value(), "probe invalid settings saved");
  check(!probe_3mf(path), "probe rejects invalid legacy settings");
  check(!probe_project(*doc.get_text("3D/custom.model"), "{broken"), "in-memory probe rejects invalid legacy settings");
  doc.set_text("3D/custom.model", "<broken");
  check(doc.save(path).has_value(), "probe invalid XML saved");
  check(!probe_3mf(path), "probe rejects invalid XML");
  doc.remove("3D/custom.model");
  check(doc.save(path).has_value(), "probe missing root saved");
  check(!probe_3mf(path), "probe rejects missing root");

  u1c::ThreemfDoc selective;
  selective.set_text("3D/Objects/unread.model", "unread object");
  selective.set_text(u1c::MODEL, "<model><metadata name=\"Application\">Snapmaker_Orca-2.4.0</metadata></model>");
  auto damaged = selective.pack();
  check(damaged && !damaged.value().empty(), "probe selective fixture packed");
  if (damaged && !damaged.value().empty()) {
    // Corrupt the first entry's local header and leave its central directory record intact.
    auto& bytes = damaged.value();
    bytes.front() ^= 1;
    check(u1c::fsio::write_file(path, {reinterpret_cast<const char*>(bytes.data()), bytes.size()}),
          "probe selective fixture written");
    auto probe = probe_3mf(path);
    check(probe && probe.value().is_snapmaker() && probe.value().form == SourceForm::GenericModel,
          "probe skips an unrelated object entry");
    auto full = u1c::ThreemfDoc::load_raw(path);
    check(!full && full.error().code() == u1c::ErrorCode::Invalid3mfArchive,
          "full 3MF loading still rejects the damaged object entry");
  }

  for (const bool legacy_application : {false, true}) {
    u1c::ThreemfDoc project;
    project.set_json(u1c::PROJECT_SETTINGS, legacy);
    const std::string application = legacy_application ? "BambuStudio-2.3.6" : "Snapmaker_Orca-2.4.0";
    project.set_text(u1c::MODEL, "<model><metadata name=\"Application\">" + application + "</metadata></model>");
    auto packed = project.pack();
    check(packed && !packed.value().empty(), "probe project fixture packed");
    if (packed && !packed.value().empty()) {
      auto& bytes = packed.value();
      bytes.front() ^= 1;
      check(u1c::fsio::write_file(path, {reinterpret_cast<const char*>(bytes.data()), bytes.size()}),
            "probe project fixture written");
      auto probe = probe_3mf(path);
      if (legacy_application) {
        check(!probe && probe.error().code() == u1c::ErrorCode::Invalid3mfArchive,
              "legacy inference requires readable project settings");
      } else {
        check(probe && probe.value().is_snapmaker() && probe.value().form == SourceForm::Project,
              "explicit producer needs only the presence of project settings");
      }
    }
  }

  selective.entries.emplace_back("3D/Objects/unread.model", "duplicate object");
  check(selective.save(path).has_value(), "probe duplicate entry fixture saved");
  auto duplicate = probe_3mf(path);
  check(!duplicate && duplicate.error().code() == u1c::ErrorCode::Duplicate3mfEntry,
        "probe detects duplicate entry names from the ZIP directory");
  check(u1c::fsio::write_file(path, "not a zip"), "probe invalid ZIP saved");
  check(!probe_3mf(path), "probe rejects invalid ZIP");
}

/** @brief Exercises all mapping tiers with synthetic compatible and incompatible candidates */
void test_filament_mapping() {
  auto loaded = u1c::load_rules();
  check(loaded.has_value(), "mapping rules load");
  if (!loaded) {
    return;
  }
  const auto& rules = loaded.value();
  auto analyze = [&](const std::string& type, const std::string& name) {
    return u1c::fil::analyze_source(u1c::Json{{"filament_type", {type}}, {"filament_settings_id", {name}}}, rules)
        .front();
  };
  auto slot = analyze("ABS", "Bambu ABS-XXX @BBL");
  check(slot.source_name == "Bambu ABS-XXX @BBL", "mapping retains the original display name");
  check(slot.match_name == "abs-xxx" && slot.category == "ABS", "mapping preserves unlisted subtype");
  auto custom = analyze("ABS", "Bambu Custom-Grade @BBL");
  check(custom.match_name == "custom-grade" && custom.category == "ABS",
        "mapping preserves custom grade names while retaining the source category");
  const auto third_party = analyze("ABS", "OtherBrand ABS  XXX @Printer");
  check(third_party.match_name == "abs-xxx", "mapping strips other source brands and normalizes spacing");
  const auto support = analyze("PLA", "Bambu Support For PLA @BBL");
  check(support.match_name == "support-for-pla" && support.category == "Support",
        "mapping preserves support names containing the base material");
  const std::string machine = "Snapmaker U1 (0.6 nozzle)";
  auto candidate = [&](const std::string& id, bool compatible = true) {
    u1c::presets::FilamentPreset p;
    p.id = id;
    p.compatible_printers = {compatible ? machine : "Snapmaker U1 (0.4 nozzle)"};
    return p;
  };
  std::vector<u1c::presets::FilamentPreset> candidates = {candidate("Snapmaker ABS-XXX @U1 0.4 nozzle", false),
                                                          candidate("Snapmaker ABS_XXX @U1 0.6 nozzle"),
                                                          candidate("Snapmaker ABS @U1 0.6 nozzle"),
                                                          candidate("Generic ABS @U1 0.6 nozzle"),
                                                          candidate("Generic PLA @U1 0.6 nozzle"),
                                                          candidate("Snapmaker ABS-GF @U1 0.6 nozzle"),
                                                          candidate("Generic ABS-GF @U1 0.6 nozzle"),
                                                          candidate("Other ABS @U1 0.6 nozzle")};
  auto verify = [&](const char* label, const std::string& expected, const std::string& tier) {
    std::vector<std::string> warnings;
    auto result = u1c::fil::select_preset(slot, rules, machine, candidates, &warnings);
    check(result && result.value()->id == expected, label, result ? result.value()->id : result.error().message());
    check(tier.empty() ? warnings.empty() : warnings.size() == 1 && warnings[0].find(tier) != std::string::npos,
          "mapping fallback warning identifies tier");
  };
  verify("mapping tier 1 uses compatible exact subtype", "Snapmaker ABS_XXX @U1 0.6 nozzle", "");
  candidates.erase(candidates.begin() + 1);
  verify("mapping tier 2 uses Snapmaker base", "Snapmaker ABS @U1 0.6 nozzle", "tier 2");
  candidates.erase(candidates.begin() + 1);
  verify("mapping tier 3 uses Generic base", "Generic ABS @U1 0.6 nozzle", "tier 3");
  candidates.erase(candidates.begin() + 1);
  verify("mapping tier 4 ignores special grades and other brands", "Generic PLA @U1 0.6 nozzle", "tier 4");
  candidates[1].compatible_printers.clear();
  auto missing = u1c::fil::select_preset(slot, rules, machine, candidates);
  check(!missing && missing.error().message().find("Generic PLA fallback unavailable") != std::string::npos,
        "mapping rejects missing compatible PLA fallback");

  slot = analyze("Mystery", "Bambu Mystery @BBL");
  check(slot.category.empty(), "mapping unknown category does not become PLA early");
  candidates = {candidate("Snapmaker Mystery @U1"), candidate("Snapmaker PLA Basic @U1"), candidate("Generic PLA @U1")};
  verify("mapping unknown material can match exactly", "Snapmaker Mystery @U1", "");
  candidates.erase(candidates.begin());
  verify("mapping unknown material goes directly to Generic PLA", "Generic PLA @U1", "tier 4");

  slot = analyze("PLA-Metal", "Bambu PLA-Metal @BBL");
  candidates = {candidate("Snapmaker PLA Silk @U1"), candidate("Snapmaker PLA Basic @U1"),
                candidate("Generic PLA @U1")};
  verify("mapping does not substitute a different finish", "Snapmaker PLA Basic @U1", "tier 2");
  slot = analyze("PLA-Silk", "Bambu PLA Silk @BBL");
  slot.category = "ABS";
  candidates.push_back(candidate("Snapmaker ABS @U1"));
  verify("mapping category override disables original exact match", "Snapmaker ABS @U1", "tier 2");
  std::reverse(candidates.begin(), candidates.end());
  verify("mapping is independent of candidate order", "Snapmaker ABS @U1", "tier 2");

  slot = analyze("PLA", "Bambu PLA Silk+ @System");
  candidates = {candidate("Snapmaker PLA Silk @U1"), candidate("Snapmaker PLA Basic @U1")};
  verify("mapping retains the Silk finish of Silk+", "Snapmaker PLA Silk @U1", "");
  candidates.push_back(candidate("Snapmaker PLA Silk+ @U1"));
  verify("mapping prefers the exact Silk+ grade over its alias", "Snapmaker PLA Silk+ @U1", "");
  candidates.back().compatible_printers.clear();
  candidates.front().compatible_printers.clear();
  verify("mapping skips incompatible Silk grades", "Snapmaker PLA Basic @U1", "tier 2");

  slot = analyze("PLA", "Hyper PLA @SPARKX i8 0.4 nozzle");
  candidates = {candidate("Snapmaker PLA High Speed @U1", false), candidate("Generic PLA High Speed @U1"),
                candidate("Snapmaker PLA Basic @U1")};
  verify("Hyper PLA retains the compatible high-speed grade", "Generic PLA High Speed @U1", "");
  candidates.front().compatible_printers = {machine};
  verify("Hyper PLA prefers the compatible Snapmaker grade", "Snapmaker PLA High Speed @U1", "");
  slot.category = "ABS";
  candidates.push_back(candidate("Generic ABS @U1"));
  verify("a category override skips the high-speed alias", "Generic ABS @U1", "tier 3");

  slot = analyze("PA", "Bambu Support For PA/PET @BBL A1");
  candidates = {candidate("Snapmaker Support For PLA @U1"), candidate("Generic Support For PA/PET @U1"),
                candidate("Generic PA @U1")};
  verify("PA/PET support keeps its dedicated grade when available", "Generic Support For PA/PET @U1", "");
  candidates[1].compatible_printers.clear();
  verify("PA/PET support avoids incompatible support grades", "Generic PA @U1", "tier 3");

  slot = analyze("ABS", "Bambu ABS-FR @Source Printer");
  candidates = {candidate("Generic ABS-FR @U1"), candidate("Snapmaker ABS @U1")};
  verify("ABS-FR retains a compatible Generic FR grade", "Generic ABS-FR @U1", "");

  slot = analyze("PCTG", "3D-Fuel Pro PCTG Matte @System");
  check(slot.category == "PCTG", "mapping recognizes PCTG Matte as PCTG");
  candidates = {candidate("Generic PC @U1"), candidate("Generic PCTG @U1"), candidate("Generic PLA @U1")};
  verify("mapping keeps the PCTG base material", "Generic PCTG @U1", "tier 3");
  candidates[1].compatible_printers.clear();
  verify("mapping reports missing compatible PCTG", "Generic PLA @U1", "tier 4");

  slot = analyze("PLA", "  gEnErIc PLA @Source Printer  ");
  candidates = {candidate("Snapmaker PLA @U1"), candidate("Snapmaker PLA Basic @U1"),
                candidate("Generic PLA @U1 0.4 nozzle", false), candidate("Generic PLA @U1 0.6 nozzle")};
  verify("mapping preserves compatible Generic identity before Snapmaker", "Generic PLA @U1 0.6 nozzle", "");
  int exact_tier = 0;
  auto exact = u1c::fil::select_preset(slot, rules, machine, candidates, nullptr, &exact_tier);
  check(exact && exact_tier == 1, "mapping same preset identity reports tier 1", exact ? "" : exact.error().message());
  std::reverse(candidates.begin(), candidates.end());
  verify("mapping same-name selection ignores candidate order", "Generic PLA @U1 0.6 nozzle", "");
  candidates.erase(candidates.begin());
  verify("mapping incompatible same name uses existing exact fallback", "Snapmaker PLA @U1", "");
  candidates.pop_back();
  verify("mapping missing same name uses existing category fallback", "Snapmaker PLA Basic @U1", "tier 2");

  slot = analyze("PLA", "OtherBrand PLA @Source Printer");
  candidates = {candidate("Snapmaker PLA Basic @U1"), candidate("OtherBrand PLA @U1 0.6 nozzle"),
                candidate("Generic PLA @U1 0.6 nozzle")};
  verify("mapping searches all compatible brands for same name", "OtherBrand PLA @U1 0.6 nozzle", "");
  slot.category = "ABS";
  candidates.push_back(candidate("Snapmaker ABS @U1"));
  verify("mapping category override disables same preset identity", "Snapmaker ABS @U1", "tier 2");

  u1c::ConversionContext ctx;
  ctx.machine_id = machine;
  ctx.slots.push_back(slot);
  auto incompatible = u1c::pipe::apply_preset_selection(ctx, u1c::Json::array({"Generic PLA"}));
  check(!incompatible && incompatible.error().message().find("incompatible") != std::string::npos,
        "mapping rejects explicitly selected incompatible preset");
  // Brand prefixes must not override an explicit PLA type or prevent same-name matching.
  for (const std::string name : {"Panchroma PLA @Snapmaker U1", "Panchroma PLA Celestial @Snapmaker U1",
                                 "PANCHROMA PLA @Snapmaker U1", "Panchroma @Snapmaker U1"}) {
    slot = analyze("PLA", name);
    check(slot.category == "PLA" && slot.source_category == "PLA", "mapping does not classify Panchroma as PA", name);
    candidates = {candidate("Generic PA @U1"), candidate("Snapmaker PLA Basic @U1"), candidate("Generic PLA @U1")};
    verify("Panchroma falls back to the PLA family", "Snapmaker PLA Basic @U1", "tier 2");
  }
  slot = analyze("PLA", "Panchroma PLA Celestial @Source Printer");
  candidates.push_back(candidate("Panchroma PLA Celestial @U1"));
  verify("Panchroma retains an available compatible same-name preset", "Panchroma PLA Celestial @U1", "");

  for (const std::string type : {"PA", "PA6", "PA12", "PA-CF", "PA6-CF", "PA12-CF", "PAHT-CF"}) {
    const auto nylon = analyze(type, "Generic " + type + " @Source Printer");
    check(nylon.category == "PA", "mapping retains genuine nylon families", type);
  }
  const auto unknown_brand = analyze("", "Panchroma @Source Printer");
  check(unknown_brand.category.empty(), "unknown Panchroma material is not inferred as PA");
}

/** @brief Checks sparse source indices and atomic category updates. */
void test_filament_override_validation() {
  u1c::ConversionContext ctx;
  ctx.rules.subtype_categories = {{"PLA", "PLA"}, {"PETG", "PETG"}};
  u1c::fil::SourceSlot slot;
  slot.subtype = "PLA";
  slot.category = "PLA";
  ctx.slots.push_back(slot);
  slot.index = 2;
  ctx.slots.push_back(slot);
  auto applied = u1c::pipe::apply_filament_overrides(ctx, {{" +02 ", "PETG"}});
  check(applied && ctx.slots[1].category == "PETG", "overrides accept normalized physical source indices");
  ctx.preset_ids = std::vector<std::string>{"selected"};
  const auto previous_overrides = ctx.type_overrides;
  const auto previous_base = ctx.slot_base;
  const auto previous_presets = ctx.preset_ids;
  const std::vector<u1c::Json> invalid = {{{"1", "PLA"}},
                                          {{"-1", "PLA"}},
                                          {{"4294967296", "PLA"}},
                                          {{"99999999999999999999999999999", "PLA"}},
                                          {{"bad", "PLA"}},
                                          {{"0", "PLA"}, {"00", "PETG"}},
                                          {{"0", "PETG"}, {"2", "unknown"}},
                                          {{"0", ""}},
                                          {{"0", "pla"}},
                                          {{"0", 1}},
                                          {{"0", true}},
                                          {{"0", nullptr}},
                                          {{"0", u1c::Json::array()}},
                                          {{"0", u1c::Json::object()}}};
  for (const auto& value : invalid) {
    auto result = u1c::pipe::apply_filament_overrides(ctx, value);
    check(!result && result.error().kind() == u1c::ErrKind::InvalidArgument, "overrides reject invalid slot/category",
          value.dump());
    check(ctx.type_overrides == previous_overrides && ctx.slot_base == previous_base &&
              ctx.preset_ids == previous_presets && ctx.slots[0].category == "PLA" && ctx.slots[1].category == "PETG",
          "rejected overrides preserve all selection state", value.dump());
  }
  auto empty = u1c::pipe::apply_filament_overrides(ctx, u1c::Json::object());
  check(empty && ctx.type_overrides == previous_overrides && ctx.preset_ids == previous_presets,
        "empty overrides preserve selection state");
  auto reset = u1c::pipe::apply_filament_overrides(ctx, nullptr);
  check(reset && !ctx.type_overrides && !ctx.preset_ids && ctx.slot_base.empty() && ctx.slots[0].category == "PLA" &&
            ctx.slots[1].category == "PLA",
        "null overrides restore original sparse slots");
}

/** @brief Check byte preservation and targeted filament remapping without preset assets. */
void test_model_settings_remapping() {
  const auto contains = [](const std::string* text, const std::string& needle) {
    return text && text->find(needle) != std::string::npos;
  };
  const std::string unchanged =
      "<?xml version='1.0'?>\n<!-- preserve formatting -->\n"
      "<config><object id='1'><metadata value='01' key='extruder'/>"
      "<metadata key='wall_filament' value='0'/><metadata key='support_filament' value='-1'/>"
      "<part id='1'><metadata key='extruder' value='99'/></part></object>"
      "<plate><metadata key='filament_maps' value='4 2 1 3'/></plate></config>";
  u1c::fil::FilamentPlan plan;
  plan.out_count = 4;
  plan.groups = {{0}, {1}, {2}, {3}};
  plan.source_numbers = {0, 1, 2, 3, 4};
  u1c::ThreemfDoc doc;
  doc.set_text(u1c::MODEL_SETTINGS, unchanged);
  std::vector<std::string> warnings;
  auto identity = u1c::cmod::remap_model_settings(doc, plan, warnings);
  check(identity && *doc.get_text(u1c::MODEL_SETTINGS) == unchanged && warnings.empty(),
        "identity numbering preserves XML bytes and custom plate mappings");

  plan.source_numbers.clear();
  auto direct = u1c::cmod::remap_model_settings(doc, plan, warnings);
  check(direct && *doc.get_text(u1c::MODEL_SETTINGS) == unchanged && warnings.empty(),
        "direct physical slots preserve original model settings without a mixed-number table");

  plan.source_numbers = {0, 1, 4, 2, 3};
  plan.out_count = 3;
  plan.groups = {{0}, {2}, {3}};
  auto unused = u1c::cmod::remap_model_settings(doc, plan, warnings);
  check(unused && *doc.get_text(u1c::MODEL_SETTINGS) == unchanged && warnings.empty(),
        "unused renumbering preserves bytes, defaults, unknown references and leading zeros");

  const std::string changed =
      "<config><object id=\"1\"><metadata key=\"extruder\" value=\"02\"/>"
      "<metadata key=\"wall_filament\" value=\"3\"/>"
      "<metadata key=\"sparse_infill_filament\" value=\"2\"/>"
      "<metadata key=\"solid_infill_filament\" value=\"4\"/>"
      "<metadata key=\"support_filament\" value=\"3\"/>"
      "<metadata key=\"support_interface_filament\" value=\"4\"/>"
      "<metadata key=\"wipe_tower_filament\" value=\"2\"/>"
      "<part id=\"1\"><metadata key=\"extruder\" value=\"4\"/>"
      "<metadata key=\"wall_loops\" value=\"2\"/></part></object>"
      "<plate><metadata key=\"filament_maps\" value=\"4 2 1 3\"/></plate></config>";
  doc.set_text(u1c::MODEL_SETTINGS, changed);
  auto mapped = u1c::cmod::remap_model_settings(doc, plan, warnings);
  const auto* result = doc.get_text(u1c::MODEL_SETTINGS);
  check(mapped && contains(result, "key=\"extruder\" value=\"4\"") && contains(result, "key=\"extruder\" value=\"3\""),
        "mixed numbering remaps object and part extruders");
  for (const auto& field : std::vector<std::pair<std::string, int>>{{"wall_filament", 2},
                                                                    {"sparse_infill_filament", 4},
                                                                    {"solid_infill_filament", 3},
                                                                    {"support_filament", 2},
                                                                    {"support_interface_filament", 3},
                                                                    {"wipe_tower_filament", 4}}) {
    check(contains(result, "key=\"" + field.first + "\" value=\"" + std::to_string(field.second) + "\""),
          "feature filament reference follows changed numbering", field.first);
  }
  check(contains(result, "key=\"filament_maps\" value=\"4 2 1 3\"") &&
            contains(result, "key=\"wall_loops\" value=\"2\"") && warnings.size() == 1,
        "renumbering preserves plate mappings and unrelated options and reports changes");
}

/** @brief Missing Creality components remove virtual rows and reset references instead of selecting a survivor. */
void test_missing_mixed_components() {
  const u1c::Json config{{"mixed_filament_definitions", "0,2,0,1,50,0,g,w,m2,d0,o0,u1;1,2,1,1,30,0,g,w,m2,d0,o0,u2"}};
  const auto mixed = u1c::mixed::make_plan(config, u1c::conv::SourceSlicer::Creality, 2);
  check(mixed.numbers == std::vector<int>({0, 1, 2, 0, 3}) && mixed.rows.size() == 1 && mixed.renumbered,
        "disabled incomplete Creality row resets to default while later virtual IDs move down");
  u1c::fil::FilamentPlan plan;
  plan.groups = {{0}, {1}};
  plan.out_count = 2;
  plan.source_numbers = mixed.numbers;
  u1c::ThreemfDoc doc;
  doc.set_text(u1c::MODEL_SETTINGS,
               "<config><object id='1'><metadata key='extruder' value='3'/>"
               "<metadata key='wall_filament' value='3'/><metadata key='support_filament' value='4'/>"
               "<part id='1'><metadata key='extruder' value='4'/>"
               "<metadata key='support_interface_filament' value='3'/></part></object></config>");
  std::vector<std::string> warnings;
  const auto converted = u1c::cmod::remap_model_settings(doc, plan, warnings);
  pugi::xml_document xml;
  check(converted && xml.load_string(doc.get_text(u1c::MODEL_SETTINGS)->c_str()), "deleted mixed references convert");
  auto object = xml.child("config").child("object");
  check(object.find_child_by_attribute("metadata", "key", "extruder").attribute("value").as_int(-1) == 0 &&
            !object.find_child_by_attribute("metadata", "key", "wall_filament") &&
            !object.child("part").find_child_by_attribute("metadata", "key", "support_interface_filament"),
        "deleted mixed object reference defaults and feature overrides disappear");
  check(
      object.find_child_by_attribute("metadata", "key", "support_filament").attribute("value").as_int() == 3 &&
          object.child("part").find_child_by_attribute("metadata", "key", "extruder").attribute("value").as_int() == 3,
      "surviving feature and part references are renumbered once");
  std::string layers =
      "<custom_gcodes_per_layer><plate><layer type='2' extruder='3'/>"
      "<layer type='2' extruder='4'/></plate></custom_gcodes_per_layer>";
  check(u1c::mixed::remap_layer_gcode(layers, mixed) && xml.load_string(layers.c_str()), "layer selectors convert");
  auto plate = xml.child("custom_gcodes_per_layer").child("plate");
  check(plate.child("layer").attribute("extruder").as_int() == 3 && !plate.child("layer").next_sibling("layer"),
        "removed mixed tool changes disappear and surviving tool changes move down");
}

}  // namespace

int main(int argc, char** argv) {
  test_error_contract();
  test_model_settings_remapping();
  test_missing_mixed_components();
  namespace fs = std::filesystem;
  std::string tmp = (fs::temp_directory_path() / "u1c_threemf_buffer_test").u8string();
  u1c::fsio::make_dirs(tmp);
  test_probe(tmp + "/probe.3mf");
  test_asset_failures(tmp);
  std::string src = tmp + "/src.3mf";
  make_3mf(src, wrap_model("<object id=\"1\" type=\"model\">" + cube_mesh() + "</object>", "<item objectid=\"1\"/>"));
  u1c::conv::ThreemfRequest br;
  br.source_bytes = file_bytes(src);
  const std::string assets = argc > 1 ? argv[1] : exe_asset_root();
  test_qualified_default_filament(assets, tmp, br);
  u1c::init(assets, argc > 2 ? argv[2] : exe_presets_dir());

  {
    const u1c::Json cfg{{"filament_flow_step_size", {"3", "2", "1"}}};
    check(u1c::fil::flow_segment_start(cfg, 2) == 5, "flow segment sums preceding counts");
    for (const char* step : {"", "bad", "3x", "99999999999999999999", "0", "-2"}) {
      const u1c::Json invalid{{"filament_flow_step_size", {step, "2"}}};
      check(u1c::fil::flow_segment_start(invalid, 2) == 3, "invalid flow step uses one entry", step);
    }
  }
  test_filament_mapping();
  test_filament_override_validation();

  // ---- 1. file entry ≡ buffer entry -------------------------------------------------
  const std::string file_output = tmp + "/out_file.3mf";
  u1c::Result<u1c::Json> f = u1c::conv::threemf_to_3mf(src, file_output);
  check(f.has_value(), "1.1 file entry succeeds", f.has_value() ? "" : f.error().message());
  u1c::Result<u1c::conv::ThreemfBuffer> b = u1c::conv::threemf_to_3mf_buffer(br);
  check(b.has_value(), "1.2 buffer entry succeeds", b.has_value() ? "" : b.error().message());
  if (f && b) {
    u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(tmp + "/out_file.3mf");
    u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/out_buf.3mf", b.value().data);
    check(fd.has_value() && bd.has_value(), "1.3 both artifacts open via ThreemfDoc::load");
    if (fd && bd) check(same_entries(fd.value(), bd.value()),
                        "1.4 buffer ≡ file (entry names + per-entry bytes)");
    u1c::Json frn = f.value();
    frn["output"] = "<memory>";
    frn.erase("source");  // bytes input carries no path → the buffer report has no source key
    check(frn == b.value().report, "1.5 reports equal except output/source");
  }

  {
    check_document_parity(br, b);
    auto from_path = u1c::conv::threemf_to_document(src);
    check(from_path.has_value(), "document file-input API succeeds");
    if (from_path && f) {
      auto expected = f.value();
      expected["output"] = "<memory>";
      check(from_path.value().report == expected, "document file-input report preserves source");
    }

    auto source_doc = u1c::ThreemfDoc::load_raw(br.source_bytes.data(), br.source_bytes.size());
    if (source_doc) {
      const std::string binary("PNG\0\xfftail", 9);
      source_doc.value().set_text("Metadata/thumbnail.png", binary);
      source_doc.value().set_text("3D/Objects/part.model",
                                  wrap_model("<object id=\"7\" type=\"model\">" + cube_mesh() + "</object>", ""));
      source_doc.value().set_text(
          "3D/3dmodel.model",
          wrap_model("<object id=\"1\" type=\"model\"><components>"
                     "<component objectid=\"7\" path=\"/3D/Objects/part.model\"/>"
                     "</components></object>",
                     "<item objectid=\"1\"/><item objectid=\"1\" transform=\"1 0 0 0 1 0 0 0 1 20 0 0\"/>"));
      u1c::conv::ThreemfRequest complex;
      complex.source_bytes = source_doc.value().pack().value();
      complex.options = {{"conversion_mode", "full"}, {"wall_loops", "4"}};
      auto packed = u1c::conv::threemf_to_3mf_buffer(complex);
      check_document_parity(complex, packed);
      const std::string complex_source = document_fixture(complex);
      auto document = u1c::conv::threemf_to_document(complex_source, complex.options);
      if (document) {
        complex.source_bytes.clear();
        fs::remove(complex_source);
        const auto thumbnail = std::find_if(document.value().entries.begin(), document.value().entries.end(),
                                            [](const auto& e) { return e.path == "Metadata/plate_1.png"; });
        check(thumbnail != document.value().entries.end() && thumbnail->data == binary,
              "document owns binary thumbnail after source release");
      }
      if (packed) {
        auto project_doc = u1c::ThreemfDoc::load_raw(packed.value().data.data(), packed.value().data.size());
        if (project_doc) {
          project_doc.value().set_text("Auxiliaries/document.bin", binary);
          u1c::conv::ThreemfRequest project;
          project.source_bytes = project_doc.value().pack().value();
          auto migrated = u1c::conv::threemf_to_3mf_buffer(project);
          check_document_parity(project, migrated);
          auto expected = migrated
                              ? u1c::ThreemfDoc::load_raw(migrated.value().data.data(), migrated.value().data.size())
                              : u1c::Result<u1c::ThreemfDoc>(u1c::fail(migrated.error()));
          const std::string project_source = document_fixture(project);
          std::vector<std::future<u1c::Result<u1c::conv::ThreemfDocument>>> jobs;
          for (int i = 0; i < 4; ++i) {
            jobs.push_back(std::async(std::launch::async, [&project_source, &project] {
              return u1c::conv::threemf_to_document(project_source, project.options);
            }));
          }
          for (auto& job : jobs) {
            auto concurrent = job.get();
            if (concurrent) {
              check(concurrent.value().report.value("source", std::string()) == project_source,
                    "concurrent document report preserves source path");
              concurrent.value().report.erase("source");
            }
            check(concurrent && expected && same_document_entries(concurrent.value().entries, expected.value()) &&
                      concurrent.value().report == migrated.value().report,
                  "concurrent document conversion preserves entries and report");
          }
        }
      }
    }

    const auto previous = fs::current_path();
    const auto isolated = fs::path(tmp) / "document-no-output";
    fs::create_directories(isolated);
    std::vector<fs::path> before;
    for (const auto& file : fs::directory_iterator(isolated)) {
      before.push_back(file.path());
    }
    fs::current_path(isolated);
    auto unwritten = u1c::conv::threemf_to_document(src);
    std::vector<fs::path> after;
    for (const auto& file : fs::directory_iterator(isolated)) {
      after.push_back(file.path());
    }
    fs::current_path(previous);
    check(unwritten && before == after, "document API does not create default output files");

    u1c::ThreemfDoc filtered;
    filtered.set_text("3D/model.model", "model");
    filtered.set_text("/absolute", "skip");
    filtered.set_text("Auxiliaries/../escape", "skip");
    filtered.set_text("Auxiliaries\\..\\escape", "skip");
    filtered.set_text("Auxiliaries/..", "skip");
    filtered.set_text("Auxiliaries/binary", std::string("a\0b", 3));
    filtered.set_text("Auxiliaries/empty", "");
    auto packed = filtered.pack();
    auto entries = std::move(filtered).release_entries();
    check(entries.size() == 3, "document output filters archive-escaping paths");
    if (packed) {
      auto archive = u1c::ThreemfDoc::load_raw(packed.value().data(), packed.value().size());
      check(archive && same_document_entries(entries, archive.value()),
            "document and ZIP output share path filtering and binary handling");
    }
    for (auto bad : {u1c::conv::ThreemfRequest{}, u1c::conv::ThreemfRequest{{1, 2, 3}}}) {
      check_document_parity(bad, u1c::conv::threemf_to_3mf_buffer(bad));
    }
    if (argc > 3) {
      test_engine_library(argv[3], argc > 1 ? argv[1] : exe_asset_root(), argc > 2 ? argv[2] : exe_presets_dir(), src,
                          tmp + "/library-file.3mf", br);
    }
  }

  // ---- 2. determinism -----------------------------------------------------------------
  {
    u1c::Result<u1c::conv::ThreemfBuffer> b2 = u1c::conv::threemf_to_3mf_buffer(br);
    check(b2.has_value(), "2.1 second buffer call succeeds", b2.has_value() ? "" : b2.error().message());
    if (b && b2) {
      u1c::Result<u1c::ThreemfDoc> d1 = load_buffer(tmp + "/det1.3mf", b.value().data);
      u1c::Result<u1c::ThreemfDoc> d2 = load_buffer(tmp + "/det2.3mf", b2.value().data);
      check(d1 && d2 && same_entries(d1.value(), d2.value()),
            "2.2 same request → identical entry bytes");
    }
  }

  // ---- 3. options validation -----------------------------------------------------------
  {
    auto rejects = [&](const u1c::Json& options, const char* needle, const char* label) {
      u1c::conv::ThreemfRequest bad = br;
      bad.options = options;
      auto buffer_error = u1c::conv::threemf_to_3mf_buffer(bad);
      check_document_parity(bad, buffer_error);
      auto file_error = u1c::conv::threemf_to_3mf(src, tmp + "/x.3mf", options);
      check(err_is(buffer_error, u1c::ErrKind::InvalidArgument, needle) && !file_error &&
                file_error.error().kind() == buffer_error.error().kind() &&
                file_error.error().message() == buffer_error.error().message(),
            label);
    };
    rejects(u1c::Json{{"output", tmp + "/x.3mf"}}, "options.output",
            "3.1 buffer rejects output paths in options");
    rejects(u1c::Json{{"source", src}}, "options.source",
            "3.2 buffer rejects source paths in options");
    for (const auto& options : {u1c::Json(nullptr), u1c::Json::array(),
                                u1c::Json("invalid"), u1c::Json(1)})
      rejects(options, "options: must be an object", "3.3 options must be an object");
    for (const char* key : {"machine_id", "process_preset", "template_path", "rules_path"})
      rejects(u1c::Json{{key, 1}}, "must be a string", "3.4 selection/path type validated");
    rejects(u1c::Json{{"filament_overrides", u1c::Json::array()}}, "must be an object",
            "3.5 filament overrides type validated");
    rejects(u1c::Json{{"filament_presets", "Generic PLA"}}, "must be an array",
            "3.6 filament presets type validated");
    rejects(u1c::Json{{"unknown_option", 1}}, "unknown_option",
            "3.7 unknown options rejected by settings whitelist");
    rejects(u1c::Json{{"wall_loops", 7}}, "must be a string",
            "3.7 numeric process value rejected without normalization");
    rejects(u1c::Json{{"filament_overrides", {{"0", "PLA"}}}}, "no source-project filament slots",
            "3.8 generic input rejects source filament overrides");
    u1c::conv::ThreemfRequest empty;
    check(err_is(u1c::conv::threemf_to_3mf_buffer(empty),
                 u1c::ErrKind::InvalidArgument, "source_bytes must not be empty"),
          "3.9 empty bytes rejected without file input fallback");
  }

  // ---- 4. report shape + nothing on disk ----------------------------------------------
  if (b) {
    check(b.value().report.value("output", std::string()) == "<memory>",
          "4.1 report output = <memory>");
    check(b.value().report.value("mode", std::string()) == "generic", "4.2 mode = generic");
    check(!b.value().report.contains("source"), "4.3 no source key (bytes input)");
  }
  check(!fs::exists(tmp + "/x.3mf"), "4.4 buffer request wrote no artifact");
  {
    const fs::path previous_dir = fs::current_path();
    fs::current_path(tmp);
    auto default_output = u1c::conv::threemf_to_3mf(src);
    fs::current_path(previous_dir);
    check(default_output && fs::exists(tmp + "/converted_u1.3mf") &&
              default_output.value().value("output", std::string()) == "converted_u1.3mf",
          "4.5 omitted file output retains converted_u1.3mf default");
  }

  // ---- 5. negatives through the buffer entry -------------------------------------------
  {
    u1c::conv::ThreemfRequest garbage;
    garbage.source_bytes = {'P', 'K', 3, 4, 'j', 'u', 'n', 'k'};
    check(err_is(u1c::conv::threemf_to_3mf_buffer(garbage), u1c::ErrKind::Threemf,
                 "not a valid 3mf/zip"),
          "5.1 garbage bytes → Threemf error (message without path)");
    // No rels either — with a rels target find_root_model defers to the later
    // "3MF entry missing" error instead of the Parse branch asserted here
    std::string nomodel = tmp + "/nomodel.3mf";
    make_3mf(nomodel, "", false, false);
    u1c::conv::ThreemfRequest nm;
    nm.source_bytes = file_bytes(nomodel);
    check(err_is(u1c::conv::threemf_to_3mf_buffer(nm), u1c::ErrKind::Threemf, "missing 3D model"),
          "5.2 package without a model entry → Parse");
  }

  // ---- 6. JSON settings reach generic output ------------------------------------------
  {
    u1c::conv::ThreemfRequest configured = br;
    configured.options = {{"machine_id", "Snapmaker U1 (0.4 nozzle)"},
                          {"process_preset", "sm_0.16_optimal"},
                          {"filament_presets", {"Generic PLA"}},
                          {"wall_loops", "7"}, {"layer_height", "0.16"}};
    auto converted = u1c::conv::threemf_to_3mf_buffer(configured);
    check(converted.has_value(), "6.1 JSON selections and process overrides succeed",
          converted ? "" : converted.error().message());
    if (converted) {
      auto doc = u1c::ThreemfDoc::load_raw(converted.value().data.data(), converted.value().data.size());
      auto cfg = doc ? doc.value().get_json("Metadata/project_settings.config")
                     : u1c::Result<u1c::Json>(u1c::fail(doc.error()));
      check(cfg && cfg.value().value("wall_loops", std::string()) == "7" &&
                cfg.value().value("layer_height", std::string()) == "0.16",
            "6.2 generated project contains requested process values");

      const std::string configured_output = tmp + "/configured_file.3mf";
      auto file_report = u1c::conv::threemf_to_3mf(src, configured_output, configured.options);
      auto file_doc = u1c::ThreemfDoc::load(configured_output);
      check(file_report && doc && file_doc && same_entries(doc.value(), file_doc.value()),
            "6.3 file and buffer share JSON options and produce identical entries");
    }
    configured.options = {{"process_config", {{"wall_loops", "6"}}}};
    auto baseline = u1c::conv::threemf_to_3mf_buffer(configured);
    check(baseline.has_value(), "generic assembly accepts host process baseline");
    if (baseline) {
      auto doc = u1c::ThreemfDoc::load_raw(baseline.value().data.data(), baseline.value().data.size());
      auto cfg = doc.value().get_json("Metadata/project_settings.config");
      check(cfg && cfg.value()["wall_loops"] == "6", "generic assembly retains baseline process values");
    }
    configured.options = {{"process_config", u1c::Json("invalid")}};
    check(!u1c::conv::threemf_to_3mf_buffer(configured), "non-object baseline input is rejected");
    configured.options = {{"process_config",
                           {{"wall_loops", "-1"},
                            {"support_type", "future_host_enum"},
                            {"process_preset", "sm_0.16_optimal"},
                            {"host_only_field", "retained by host"}}}};
    auto lenient = u1c::conv::threemf_to_3mf_buffer(configured);
    check(lenient.has_value(), "host process baseline skips strict field validation",
          lenient ? "" : lenient.error().message());
    if (lenient) {
      auto doc = u1c::ThreemfDoc::load_raw(lenient.value().data.data(), lenient.value().data.size());
      auto cfg = doc.value().get_json("Metadata/project_settings.config");
      check(cfg && cfg.value()["wall_loops"] == "-1" && cfg.value()["support_type"] == "future_host_enum" &&
                !cfg.value().contains("process_preset") && !cfg.value().contains("host_only_field"),
            "host process baseline retains non-standard values and skips selection/unknown keys");
      check(lenient.value().report["process_config_keys"] == u1c::Json::array({"support_type", "wall_loops"}),
            "host process baseline reports accepted process keys without selection/unknown keys");
    }
    configured.options = {{"nozzle", "0.4"}, {"filament_preset", "Generic PLA"}};
    auto slots = u1c::conv::threemf_to_3mf_buffer(configured);
    check(slots.has_value(), "6.4 flat assembly slot options accepted", slots ? "" : slots.error().message());
  }

  // ---- 7. JSON options also reach project migration -----------------------------------
  if (f) {
    u1c::conv::ThreemfRequest project;
    project.source_bytes = file_bytes(file_output);
    project.options = {{"machine_id", "Snapmaker U1 (0.4 nozzle)"},
                       {"process_preset", "sm_0.16_optimal"},
                       {"filament_overrides", {{"0", "PLA"}}},
                       {"filament_presets", {"Generic PLA"}}, {"wall_loops", "9"}};
    auto migrated = u1c::conv::threemf_to_3mf_buffer(project);
    check(migrated.has_value(), "7.1 project migration accepts JSON options",
          migrated ? "" : migrated.error().message());
    if (migrated) {
      auto doc = u1c::ThreemfDoc::load_raw(migrated.value().data.data(), migrated.value().data.size());
      auto cfg = doc ? doc.value().get_json("Metadata/project_settings.config")
                     : u1c::Result<u1c::Json>(u1c::fail(doc.error()));
      check(cfg && cfg.value().value("wall_loops", std::string()) == "9",
            "7.2 project migration applies JSON process overrides");
      check(!migrated.value().report.contains("source") &&
                migrated.value().report.value("output", std::string()) == "<memory>",
            "7.3 project migration returns memory report");
      const std::string migrated_output = tmp + "/migrated_file.3mf";
      auto file_report = u1c::conv::threemf_to_3mf(file_output, migrated_output, project.options);
      auto file_doc = u1c::ThreemfDoc::load(migrated_output);
      check(file_report && doc && file_doc && same_entries(doc.value(), file_doc.value()),
            "7.4 project file and buffer conversions share JSON options");
      if (file_report) {
        auto normalized = file_report.value();
        normalized["output"] = "<memory>";
        normalized.erase("source");
        check(normalized == migrated.value().report,
              "7.5 project reports equal except output/source");
      }
    }
  }

  if (f) {
    const std::vector<u1c::Json> invalid = {{{"wall_loops", "-1"}},
                                            {{"wall_loops", "1001"}},
                                            {{"wall_loops", "1.5"}},
                                            {{"wall_loops", "2.0"}},
                                            {{"wall_loops", "2e0"}},
                                            {{"wall_loops", "2%"}},
                                            {{"layer_height", "nan"}},
                                            {{"layer_height", "inf"}},
                                            {{"layer_height", "-inf"}},
                                            {{"layer_height", "1e999"}},
                                            {{"layer_height", "0.2%"}},
                                            {{"layer_height", "0x1p0"}},
                                            {{"layer_height", "+-1"}},
                                            {{"layer_height", ""}},
                                            {{"layer_height", "0.2x"}},
                                            {{"sparse_infill_density", "101%"}},
                                            {{"sparse_infill_density", "10%%"}},
                                            {{"slow_down_layers", u1c::Json::array({"2", "1.5"})}},
                                            {{"default_acceleration", u1c::Json::array({"3000", "-1"})}},
                                            {{"default_acceleration", u1c::Json::array({"3000", "nan"})}}};
    for (const std::string& input : {src, file_output}) {
      u1c::conv::ThreemfRequest req;
      req.source_bytes = file_bytes(input);
      for (const auto& options : invalid) {
        req.options = options;
        auto result = u1c::conv::threemf_to_3mf_buffer(req);
        check(err_is(result, u1c::ErrKind::InvalidArgument, "settings."),
              "numeric overrides reject invalid values in both conversion paths", options.dump());
        check_document_parity(req, result);
        auto file_result = u1c::conv::threemf_to_3mf(input, tmp + "/invalid_options.3mf", options);
        check(!file_result && !result && file_result.error().kind() == result.error().kind() &&
                  file_result.error().message() == result.error().message(),
              "numeric override errors match across file and buffer APIs");
      }
      for (const char* boundary : {"0", "1000", "+2"}) {
        req.options = {{"wall_loops", boundary},
                       {"sparse_infill_density", "100%"},
                       {"line_width", "120%"},
                       {"layer_height", "2e-1"},
                       {"default_acceleration", u1c::Json::array({"0", "3000"})}};
        auto result = u1c::conv::threemf_to_3mf_buffer(req);
        check(result.has_value(), "numeric override boundaries and percent forms are accepted",
              result ? "" : result.error().message());
        if (result) {
          auto doc = u1c::ThreemfDoc::load_raw(result.value().data.data(), result.value().data.size());
          auto cfg = doc.value().get_json("Metadata/project_settings.config");
          check(cfg && cfg.value()["wall_loops"] == boundary && cfg.value()["line_width"] == "120%" &&
                    cfg.value()["layer_height"] == "2e-1",
                "validated numeric strings are preserved verbatim");
        }
      }
    }
    u1c::conv::ThreemfRequest project;
    project.source_bytes = file_bytes(file_output);
    for (const u1c::Json& overrides : std::vector<u1c::Json>{
             {{"-1", "PLA"}}, {{"99999", "PLA"}}, {{"0", "unknown"}}, {{"0", 1}}, {{"0", "PLA"}, {"00", "PETG"}}}) {
      project.options = {{"filament_overrides", overrides}};
      auto result = u1c::conv::threemf_to_3mf_buffer(project);
      check(err_is(result, u1c::ErrKind::InvalidArgument, "filament_overrides."),
            "project API rejects invalid filament overrides", overrides.dump());
      check_document_parity(project, result);
    }
  }

  // ---- 8. conversion_mode scopes project process migration -----------------------------
  if (f) {
    // Source: wall_loops listed as modified, sparse_infill_density only defined
    auto make_source = [&](bool with_list) {
      const std::vector<uint8_t> base = file_bytes(file_output);
      auto doc = u1c::ThreemfDoc::load_raw(base.data(), base.size());
      auto cfg = doc.value().get_json("Metadata/project_settings.config");
      u1c::Json j = cfg.value();
      j["wall_loops"] = "17";
      j["sparse_infill_density"] = "33%";
      if (with_list)
        j["different_settings_to_system"] = u1c::Json::array({"wall_loops;not_a_whitelist_key", "", ""});
      else
        j.erase("different_settings_to_system");
      doc.value().set_json("Metadata/project_settings.config", j);
      return doc.value().pack().value();
    };
    struct Out {
      bool ok = false;
      u1c::Json report, config;
      std::string walls, density;
    };
    auto run_mode = [&](std::vector<uint8_t> bytes, u1c::Json options) {
      Out out;
      u1c::conv::ThreemfRequest req;
      req.source_bytes = std::move(bytes);
      req.options = std::move(options);
      auto r = u1c::conv::threemf_to_3mf_buffer(req);
      if (!r) return out;
      auto doc = u1c::ThreemfDoc::load_raw(r.value().data.data(), r.value().data.size());
      auto cfg = doc.value().get_json("Metadata/project_settings.config");
      out.ok = cfg.has_value();
      out.report = r.value().report;
      out.config = cfg.value();
      out.walls = cfg.value()["wall_loops"].is_string() ? cfg.value()["wall_loops"].get<std::string>()
                                                        : cfg.value()["wall_loops"].dump();
      out.density = cfg.value().value("sparse_infill_density", std::string());
      return out;
    };
    auto has_warning = [](const u1c::Json& rep, const char* needle) {
      for (const auto& w : rep["warnings"])
        if (w.get<std::string>().find(needle) != std::string::npos) return true;
      return false;
    };
    const std::vector<uint8_t> listed = make_source(true);

    // Local settings precede migration; invalid or unmodified source values retain that baseline.
    u1c::Json local_options = {
        {"conversion_mode", "modified"},
        {"process_config",
         {{"wall_loops", "6"}, {"sparse_infill_density", "21%"}, {"host_only_field", "retained by host"}}}};
    Out local = run_mode(listed, local_options);
    check(local.ok && local.walls == "17" && local.density == "21%",
          "local process baseline retains unmodified values and accepts valid source edits");
    check(local.ok && local.report["process_config_keys"] == u1c::Json::array({"sparse_infill_density", "wall_loops"}),
          "baseline report identifies accepted fields for host restoration");
    {
      using namespace u1c::conv;
      auto archive = u1c::ThreemfDoc::load_raw(listed.data(), listed.size()).value();
      auto settings = archive.get_json(u1c::PROJECT_SETTINGS).value();
      settings["top_shell_layers"] = "9";
      settings["different_settings_to_system"][0] = "wall_loops;top_shell_layers;not_a_whitelist_key";
      const auto bytes = settings.dump();
      const auto* model_settings = archive.get_text(u1c::MODEL_SETTINGS);
      const ProjectInput input{bytes,
                               model_settings ? std::optional<std::string_view>(*model_settings) : std::nullopt,
                               {u1c::MODEL, *archive.get_text(u1c::MODEL)}};
      auto plan = prepare_entry_conversion(input, local_options);
      check(plan.has_value(), "entry plan accepts a local process baseline", plan ? "" : plan.error().message());
      if (plan) {
        auto placed = finish_entry_geometry({}, plan.value());
        check(placed.has_value(), "local process entry plan completes geometry");
        auto result = placed ? convert_project_settings_with_process(bytes, placed.value().plan)
                             : u1c::Result<ProjectSettingsEdit>(u1c::fail(placed.error()));
        check(result && result.value().edit.operation == EntryOperation::Replace,
              "entry conversion returns settings using the local baseline");
        if (result && result.value().edit.operation == EntryOperation::Replace) {
          const auto converted = u1c::Json::parse(result.value().edit.bytes);
          check(converted["wall_loops"] == "17" && converted["sparse_infill_density"] == "21%" &&
                    converted["top_shell_layers"] == "9",
                "entry conversion prioritizes migrated fields and retains the local baseline for unmodified fields");
          check(result.value().kernel_process_keys ==
                    std::vector<std::string>{"sparse_infill_density", "top_shell_layers", "wall_loops"},
                "entry conversion identifies accepted local and migrated keys for the host");
          const auto report = u1c::Json::parse(result.value().report_json);
          check(report["machine"]["selected"].is_string() && report["machine"]["target_nozzle"].is_string() &&
                    report["filament_slots"].is_array() && report["process_preset"]["print_settings_id"].is_string() &&
                    report["craft"]["total"].get<int>() >= 2,
                "entry conversion reports the target, filament mapping, and migrated process settings");
        }
      }
    }
    Out local_only = run_mode(make_source(false), local_options);
    check(local_only.ok && local_only.walls == "6" && local_only.density == "21%",
          "missing source differences preserve the local baseline");
    auto invalid_doc = u1c::ThreemfDoc::load_raw(listed.data(), listed.size());
    auto invalid_cfg = invalid_doc.value().get_json("Metadata/project_settings.config").value();
    invalid_cfg["wall_loops"] = "-1";
    invalid_doc.value().set_json("Metadata/project_settings.config", invalid_cfg);
    Out invalid_local = run_mode(invalid_doc.value().pack().value(), local_options);
    check(invalid_local.ok && invalid_local.walls == "6", "invalid source value falls back to local process baseline");
    local_options["wall_loops"] = "9";
    Out local_override = run_mode(listed, local_options);
    check(local_override.ok && local_override.walls == "9", "explicit overrides follow baseline and migration");
    u1c::Json lenient_options = {
        {"conversion_mode", "modified"},
        {"process_config",
         {{"wall_loops", "-1"},
          {"sparse_infill_density", "invalid_host_value"},
          {"support_type", "future_host_enum"},
          {"process_preset", "sm_0.16_optimal"},
          {"top_shell_layers", nullptr}}}};
    Out lenient_local = run_mode(listed, lenient_options);
    check(lenient_local.ok && lenient_local.walls == "17" && lenient_local.density == "invalid_host_value" &&
              lenient_local.config["support_type"] == "future_host_enum" &&
              !lenient_local.config.contains("process_preset") &&
              lenient_local.report["process_config_keys"] ==
                  u1c::Json::array({"sparse_infill_density", "support_type", "wall_loops"}),
          "project migration accepts host process baseline without strict field validation");

    auto speed_doc = u1c::ThreemfDoc::load_raw(listed.data(), listed.size());
    auto speed_cfg = speed_doc.value().get_json("Metadata/project_settings.config").value();
    speed_cfg["support_speed"] = u1c::Json::array({"80", "150"});
    speed_cfg["support_interface_speed"] = u1c::Json::array({60, 80});
    speed_cfg["slow_down_layers"] = "4";
    speed_cfg["different_settings_to_system"][0] = "support_speed;support_interface_speed;slow_down_layers";
    speed_doc.value().set_json("Metadata/project_settings.config", speed_cfg);
    const auto speed_source = speed_doc.value().pack().value();
    u1c::Json speed_options = {{"conversion_mode", "modified"},
                               {"process_config",
                                {{"process_flow_support", u1c::Json::array({"standard"})},
                                 {"support_speed", u1c::Json::array({"150", "150"})},
                                 {"support_interface_speed", u1c::Json::array({"80"})},
                                 {"slow_down_layers", u1c::Json::array({"2"})}}}};
    const Out single_flow = run_mode(speed_source, speed_options);
    check(single_flow.ok && single_flow.config["support_speed"] == u1c::Json::array({"80"}) &&
              single_flow.config["support_interface_speed"] == u1c::Json::array({"60"}) &&
              single_flow.config["slow_down_layers"] == u1c::Json::array({"4"}) &&
              single_flow.report["craft"]["actions"]["collapse_then_copy"] == 2,
          "single-flow baseline accepts migrated flow fields as project vectors");
    std::string process_diffs;
    if (single_flow.ok && single_flow.config.contains("different_settings_to_system")) {
      process_diffs = ";" + single_flow.config["different_settings_to_system"][0].get<std::string>() + ";";
    }
    check(process_diffs.find(";support_speed;") != std::string::npos &&
              process_diffs.find(";support_interface_speed;") != std::string::npos,
          "single-flow migration records support speeds for Orca preset merging");

    auto& speed_baseline = speed_options["process_config"];
    speed_baseline["process_flow_support"] = u1c::Json::array({"standard", "high_flow"});
    speed_baseline["support_speed"] = u1c::Json::array({"150", "210"});
    speed_baseline["support_interface_speed"] = u1c::Json::array({"80", "100"});
    const Out dual_flow = run_mode(speed_source, speed_options);
    check(dual_flow.ok && dual_flow.config["support_speed"] == speed_baseline["support_speed"] &&
              dual_flow.config["support_interface_speed"] == speed_baseline["support_interface_speed"] &&
              dual_flow.config["slow_down_layers"] == speed_baseline["slow_down_layers"] &&
              dual_flow.report["craft"]["actions"]["keep_template"] == 3,
          "declared dual-flow baseline preserves both paired and single-entry fields");

    speed_cfg["different_settings_to_system"][0] =
        "default_acceleration;outer_wall_acceleration;inner_wall_acceleration";
    speed_cfg["default_acceleration"] = {"8500"};
    speed_cfg["outer_wall_acceleration"] = {"3000"};
    speed_cfg["inner_wall_acceleration"] = {"3500"};
    speed_doc.value().set_json(u1c::PROJECT_SETTINGS, speed_cfg);
    const auto accelerations = speed_doc.value().pack().value();
    u1c::Json accel_options = {{"conversion_mode", "modified"},
                               {"process_preset", "0.10mm Color Mixing @Snapmaker U1 (0.4 nozzle)"},
                               {"process_config",
                                {{"default_acceleration", {"4000", "4000"}},
                                 {"outer_wall_acceleration", {"2000", "2000"}},
                                 {"inner_wall_acceleration", {"4000", "4000"}}}}};
    for (bool empty_declaration : {false, true}) {
      if (empty_declaration) {
        accel_options["process_config"]["process_flow_support"] = u1c::Json::array();
      }
      const Out accel = run_mode(accelerations, accel_options);
      check(accel.ok && accel.config["default_acceleration"] == speed_cfg["default_acceleration"] &&
                accel.config["outer_wall_acceleration"] == speed_cfg["outer_wall_acceleration"] &&
                accel.config["inner_wall_acceleration"] == speed_cfg["inner_wall_acceleration"] &&
                accel.report["craft"]["actions"]["collapse_then_copy"] == 3,
            "implicit standard flow migrates all three accelerations despite duplicate baseline entries");
    }

    Out def = run_mode(listed, u1c::Json::object());
    check(def.ok && def.walls != "17" && def.density != "33%" &&
              def.report["craft"].value("total", -1) == 0 &&
              def.report.value("conversion_mode", std::string()) == "system",
          "8.1 default is system: no source process values migrated");
    Out sys = run_mode(listed, u1c::Json{{"conversion_mode", "system"}});
    check(sys.ok && sys.report == def.report, "8.2 explicit system equals the default");

    Out mod = run_mode(listed, u1c::Json{{"conversion_mode", "modified"}});
    check(mod.ok && mod.walls == "17" && mod.density != "33%" &&
              mod.report["craft"].value("total", -1) == 1 &&
              mod.report.value("conversion_mode", std::string()) == "modified",
          "8.3 modified migrates only whitelisted listed keys");

    Out full = run_mode(listed, u1c::Json{{"conversion_mode", "full"}});
    check(full.ok && full.walls == "17" && full.density == "33%" &&
              full.report["craft"].value("total", -1) > 1 &&
              full.report.value("conversion_mode", std::string()) == "full",
          "8.4 full migrates every whitelisted key");

    Out none = run_mode(make_source(false), u1c::Json{{"conversion_mode", "modified"}});
    check(none.ok && none.walls != "17" && none.report["craft"].value("total", -1) == 0 &&
              has_warning(none.report, "no different_settings_to_system"),
          "8.5 modified without a source diff list warns and migrates nothing");

    const std::vector<std::pair<std::string, u1c::Json>> invalid_values = {
        {"wall_loops", "abc"},
        {"wall_loops", "2x"},
        {"wall_loops", "2%"},
        {"wall_loops", "1.5"},
        {"wall_loops", 1.5},
        {"wall_loops", true},
        {"wall_loops", nullptr},
        {"wall_loops", u1c::Json::object()},
        {"wall_loops", u1c::Json::array()},
        {"wall_loops", u1c::Json::array({"17", "bad"})},
        {"wall_loops", u1c::Json::array({u1c::Json::array({"17"})})},
        {"layer_height", "NaN"},
        {"layer_height", "inf"},
        {"layer_height", "1e9999"},
        {"layer_height", "0.2mm"},
        {"layer_height", "0.2%"},
        {"layer_height", "+-1"},
        {"sparse_infill_density", "20%%"},
        {"sparse_infill_density", ""},
        {"enable_support", "yes"},
        {"enable_support", 2},
        {"enable_support", nullptr},
        {"wall_generator", "999"},
        {"wall_generator", 1},
        {"wall_generator", "unknown"},
        {"seam_position", "assemble_zgap"},
        {"seam_position", "unknown"},
        {"top_surface_pattern", "zig-zag"},
        {"bottom_surface_pattern", "zig-zag"},
        {"internal_solid_infill_pattern", "zig-zag"},
        {"skirt_type", "separate"},
        {"skirt_type", "perimeter"},
        {"fuzzy_skin", "unknown"},
        {"support_type", "unknown"},
        {"support_style", "unknown"},
        {"sparse_infill_pattern", "unknown"},
        {"brim_type", "unknown"},
    };
    for (const std::string mode : {"modified", "full"}) {
      for (const auto& [key, value] : invalid_values) {
        auto doc = u1c::ThreemfDoc::load_raw(listed.data(), listed.size());
        auto cfg = doc.value().get_json("Metadata/project_settings.config").value();
        cfg[key] = value;
        cfg["different_settings_to_system"] = u1c::Json::array({key, "", ""});
        doc.value().set_json("Metadata/project_settings.config", cfg);
        Out invalid = run_mode(doc.value().pack().value(), u1c::Json{{"conversion_mode", mode}});
        const std::string detail = mode + " " + key + "=" + value.dump();
        check(invalid.ok && invalid.config.contains(key) == sys.config.contains(key) &&
                  invalid.config.value(key, u1c::Json()) == sys.config.value(key, u1c::Json()),
              "8.10 invalid migration preserves baseline", detail);
        bool reported = false;
        for (const auto& diff : invalid.report["craft"]["diffs"]) {
          if (diff["field"] == key) {
            reported = diff["action"] == "skip" && diff["source_value"] == value &&
                       diff["out_value"] == diff["template_value"] &&
                       diff["note"].get<std::string>().find("; not migrated, baseline kept") != std::string::npos;
          }
        }
        check(reported && has_warning(invalid.report, ("process parameter " + key + ":").c_str()),
              "8.11 invalid migration reports reason and source", detail);
      }
    }
    struct LegalValue {
      std::string key;
      u1c::Json value;
      std::optional<u1c::Json> encoded = std::nullopt;
    };
    const std::vector<LegalValue> legal_values = {
        {"wall_loops", 17, u1c::Json("17")},
        {"wall_loops", 17.0, u1c::Json("17")},
        {"wall_loops", "+17"},
        {"wall_loops", u1c::Json::array({"17", "18"})},
        {"layer_height", "2e-1"},
        {"layer_height", 0.2, u1c::Json("0.2")},
        {"sparse_infill_density", "33%"},
        {"sparse_infill_density", 33, u1c::Json("33%")},
        {"enable_support", true, u1c::Json("1")},
        {"enable_support", false, u1c::Json("0")},
        {"enable_support", 1, u1c::Json("1")},
        {"enable_support", "0"},
        {"wall_generator", "arachne"},
        {"wall_transition_angle", "20"},
        {"min_feature_size", "30%"},
        {"support_bottom_interface_spacing", "0"},
        {"support_object_first_layer_gap", "0.3"},
        {"support_interface_loop_pattern", true, u1c::Json("1")},
        {"enforce_support_layers", "3"},
        {"raft_first_layer_expansion", "-1"},
        {"slicing_mode", "even_odd"},
        {"min_skirt_length", "42"},
        {"ironing_inset", "0"},
        {"ironing_inset", "0.3"},
        {"counterbore_hole_bridging", "partiallybridge"},
        {"extra_solid_infills", "5#2"},
        {"seam_slope_start_height", "15%"},
        // Preserve aligned-back semantics without degrading to rear-only placement.
        {"seam_position", "aligned_back"},
        {"seam_position", "back"},
        // Native enum values migrate unchanged when explicitly modified in the source.
        {"top_surface_pattern", "hilbertcurve"},
        {"top_surface_pattern", "archimedeanchords"},
        {"top_surface_pattern", "octagramspiral"},
        {"bottom_surface_pattern", "hilbertcurve"},
        {"bottom_surface_pattern", "archimedeanchords"},
        {"bottom_surface_pattern", "octagramspiral"},
        {"internal_solid_infill_pattern", "hilbertcurve"},
        {"internal_solid_infill_pattern", "archimedeanchords"},
        {"internal_solid_infill_pattern", "octagramspiral"},
        {"skirt_type", "perobject"},
        {"fuzzy_skin", "allwalls"},
        {"support_type", "tree_auto"},
        {"support_type", "tree(manual)"},
        {"support_style", "tree_organic"},
        {"support_style", "grid"},
        {"support_style", "default"},
        {"sparse_infill_pattern", "gyroid"},
        {"line_width", "0"},
    };
    for (const auto& [key, value, encoded] : legal_values) {
      auto doc = u1c::ThreemfDoc::load_raw(listed.data(), listed.size());
      auto cfg = doc.value().get_json("Metadata/project_settings.config").value();
      cfg[key] = value;
      cfg["different_settings_to_system"] = u1c::Json::array({key, "", ""});
      doc.value().set_json("Metadata/project_settings.config", cfg);
      Out legal = run_mode(doc.value().pack().value(), u1c::Json{{"conversion_mode", "modified"}});
      const u1c::Json original = value.is_array() ? value[0] : value;
      u1c::Json expected = encoded.value_or(original);
      if (key == "support_type" && value == "tree_auto") {
        expected = "tree(auto)";
      } else if (key == "support_style" && value == "tree_organic") {
        expected = "organic";
      } else if (key == "line_width") {
        expected = sys.config[key];
      }
      check(legal.ok && legal.config[key] == expected && legal.report["craft"]["diffs"][0]["action"] != "skip",
            "8.12 legal values and explicit mappings migrate", key + "=" + value.dump());
      if (encoded) {
        check(legal.ok && legal.report["craft"]["diffs"][0]["source_value"] == original &&
                  legal.report["craft"]["diffs"][0]["out_value"] == expected,
              "8.13 migration reports the original JSON type and the encoded output", key + "=" + value.dump());
      }
    }

    auto anchor_doc = u1c::ThreemfDoc::load_raw(listed.data(), listed.size());
    auto anchor_cfg = anchor_doc.value().get_json("Metadata/project_settings.config").value();
    anchor_cfg.erase("infill_anchor_max");
    anchor_cfg["sparse_infill_anchor_max"] = "300%";
    anchor_cfg["different_settings_to_system"] = u1c::Json::array({"sparse_infill_anchor_max", "", ""});
    anchor_doc.value().set_json("Metadata/project_settings.config", anchor_cfg);
    const u1c::Json modified_options = {{"conversion_mode", "modified"}};
    Out aliased_anchor = run_mode(anchor_doc.value().pack().value(), modified_options);
    check(aliased_anchor.ok && aliased_anchor.config["infill_anchor_max"] == "300%" &&
              aliased_anchor.report["craft"]["diffs"][0]["field"] == "infill_anchor_max",
          "modified mode migrates maximum infill anchor through the Bambu alias");

    anchor_cfg["infill_anchor_max"] = "8";
    anchor_cfg["different_settings_to_system"][0] = "infill_anchor_max;sparse_infill_anchor_max";
    anchor_doc.value().set_json("Metadata/project_settings.config", anchor_cfg);
    Out direct_anchor = run_mode(anchor_doc.value().pack().value(), modified_options);
    check(direct_anchor.ok && direct_anchor.config["infill_anchor_max"] == "8",
          "direct maximum infill anchor takes precedence over its alias");

    // Invalid migrated values must leave the system baseline intact.
    for (const std::string mode : {"modified", "full"}) {
      for (const std::string density : {"-1%", "101%"}) {
        auto doc = u1c::ThreemfDoc::load_raw(listed.data(), listed.size());
        auto cfg = doc.value().get_json("Metadata/project_settings.config").value();
        cfg["wall_loops"] = "-1";
        cfg["sparse_infill_density"] = density;
        cfg["different_settings_to_system"] = u1c::Json::array({"wall_loops;sparse_infill_density", "", ""});
        doc.value().set_json("Metadata/project_settings.config", cfg);
        Out invalid = run_mode(doc.value().pack().value(), u1c::Json{{"conversion_mode", mode}});
        check(invalid.ok && invalid.walls == sys.walls && invalid.density == sys.density,
              "8.8 out-of-range values preserve baseline", mode + " " + density);
        int skipped = 0;
        for (const auto& diff : invalid.report["craft"]["diffs"]) {
          if (diff["field"] == "wall_loops" || diff["field"] == "sparse_infill_density") {
            const bool expected_source =
                diff["field"] == "wall_loops" ? diff["source_value"] == "-1" : diff["source_value"] == density;
            if (diff["action"] == "skip" && expected_source && diff["out_value"] == diff["template_value"] &&
                diff["note"].get<std::string>().find("out of range [") != std::string::npos) {
              ++skipped;
            }
          }
        }
        check(skipped == 2, "8.9 report records skipped values, bounds and baseline");
      }
    }
    for (const std::string density : {"0%", "100%"}) {
      auto doc = u1c::ThreemfDoc::load_raw(listed.data(), listed.size());
      auto cfg = doc.value().get_json("Metadata/project_settings.config").value();
      cfg["sparse_infill_density"] = density;
      cfg["different_settings_to_system"] = u1c::Json::array({"sparse_infill_density", "", ""});
      doc.value().set_json("Metadata/project_settings.config", cfg);
      Out boundary = run_mode(doc.value().pack().value(), u1c::Json{{"conversion_mode", "modified"}});
      check(boundary.ok && boundary.density == density, "8.10 inclusive range boundary is migrated", density);
    }

    Out over = run_mode(listed, u1c::Json{{"wall_loops", "9"}});
    check(over.ok && over.walls == "9", "8.6 flat overrides still apply in system mode");

    Out null_mode = run_mode(listed, u1c::Json{{"conversion_mode", nullptr}});
    check(null_mode.ok && null_mode.report == def.report, "8.7 null conversion_mode = default");

    for (const u1c::Json& v : std::vector<u1c::Json>{"bad", 1, true}) {
      u1c::conv::ThreemfRequest req;
      req.source_bytes = listed;
      req.options = u1c::Json::object();
      req.options["conversion_mode"] = v;
      check(err_is(u1c::conv::threemf_to_3mf_buffer(req), u1c::ErrKind::InvalidArgument,
                   "options.conversion_mode: must be one of"),
            ("8.7 conversion_mode=" + v.dump() + " → InvalidArgument").c_str());
    }

    u1c::conv::ThreemfRequest generic = br;
    generic.options = {{"conversion_mode", "full"}};
    auto g = u1c::conv::threemf_to_3mf_buffer(generic);
    check(g && has_warning(g.value().report, "conversion_mode has no effect"),
          "8.8 generic 3MF accepts the mode with a warning", g ? "" : g.error().message());
  }

  // ---- 9. project migration: layer G-code, wipe towers, paint range, finite geometry ---
  if (f) {
    const std::string kOneItem = "<item objectid=\"1\" transform=\"1 0 0 0 1 0 0 0 1 100 100 0\"/>";
    const std::string kCubeObject = "<object id=\"1\" type=\"model\">" + cube_mesh() + "</object>";
    struct Fixture {
      std::string model;
      std::string settings;
      u1c::Json cfg_patch = u1c::Json::object();
      std::vector<std::pair<std::string, std::string>> extra;
    };
    auto convert_fixture = [&](const Fixture& fx) {
      const std::vector<uint8_t> base = file_bytes(file_output);
      auto doc = u1c::ThreemfDoc::load_raw(base.data(), base.size());
      std::vector<std::string> stale;
      for (const auto& entry : doc.value().entries)
        if (entry.first.rfind("3D/", 0) == 0) stale.push_back(entry.first);
      for (const auto& name : stale) doc.value().remove(name);
      doc.value().set_text("3D/3dmodel.model", fx.model);
      doc.value().set_text("Metadata/model_settings.config", fx.settings);
      u1c::Json cfg = doc.value().get_json("Metadata/project_settings.config").value();
      cfg.update(fx.cfg_patch);
      doc.value().set_json("Metadata/project_settings.config", cfg);
      for (const auto& [name, data] : fx.extra) doc.value().set_text(name, data);
      u1c::conv::ThreemfRequest req;
      req.source_bytes = doc.value().pack().value();
      auto packed = u1c::conv::threemf_to_3mf_buffer(req);
      check_document_parity(req, packed);
      return packed;
    };
    auto load_output = [](const u1c::conv::ThreemfBuffer& out) {
      return u1c::ThreemfDoc::load_raw(out.data.data(), out.data.size()).value();
    };
    auto has_warning = [](const u1c::Json& rep, const char* needle) {
      for (const auto& w : rep["warnings"])
        if (w.get<std::string>().find(needle) != std::string::npos) return true;
      return false;
    };
    auto plate_block = [](int plate, int instance) {
      return "<plate><metadata key=\"plater_id\" value=\"" + std::to_string(plate) +
             "\"/><model_instance><metadata key=\"object_id\" value=\"1\"/><metadata key=\"instance_id\" value=\"" +
             std::to_string(instance) + "\"/></model_instance></plate>";
    };
    const std::string kObjectSettings = "<object id=\"1\"><metadata key=\"extruder\" value=\"1\"/></object>";
    const std::string kOnePlate = "<config>" + kObjectSettings + plate_block(1, 0) + "</config>";
    const std::string kCubeModel = wrap_model(kCubeObject, kOneItem);

    // Layer G-code travels verbatim; only source-printer G-code warns
    const std::string kLayers =
        "<custom_gcodes_per_layer><plate><plate_info id=\"1\"/>"
        "<layer top_z=\"5\" type=\"2\" extruder=\"1\" color=\"#FF0000\" extra=\"\" gcode=\"tool_change\"/>"
        "<mode value=\"MultiAsSingle\"/></plate></custom_gcodes_per_layer>";
    {
      auto plain = convert_fixture({kCubeModel, kOnePlate});
      check(plain && !load_output(plain.value()).has("Metadata/custom_gcode_per_layer.xml"),
            "9.1 no layer G-code in source -> no entry in output", plain ? "" : plain.error().message());
      auto carried = convert_fixture({kCubeModel, kOnePlate, u1c::Json::object(),
                                      {{"Metadata/custom_gcode_per_layer.xml", kLayers}}});
      if (carried) {
        u1c::ThreemfDoc doc = load_output(carried.value());
        const std::string* text = doc.get_text("Metadata/custom_gcode_per_layer.xml");
        check(text && *text == kLayers, "9.2 layer G-code carried verbatim");
      } else {
        check(false, "9.2 layer G-code carried verbatim", carried.error().message());
      }
      check(carried && !has_warning(carried.value().report, "per-layer"),
            "9.3 tool changes do not warn");
      std::string custom = kLayers;
      custom.replace(custom.find("type=\"2\""), 8, "type=\"4\"");
      auto warned = convert_fixture({kCubeModel, kOnePlate, u1c::Json::object(),
                                     {{"Metadata/custom_gcode_per_layer.xml", custom}}});
      check(warned && has_warning(warned.value().report, "per-layer custom G-code"),
            "9.4 custom G-code entries warn");
    }

    // Identical plate-local towers stay identical on every plate of a 2x2 grid
    {
      auto towers = [&](bool with_plates) {
        const double kPitchX = 350 * 1.2, kPitchY = 320 * 1.2;
        std::string items;
        std::string plates;
        for (int i = 0; i < 4; ++i) {
          char item[160];
          std::snprintf(item, sizeof item, "<item objectid=\"1\" transform=\"1 0 0 0 1 0 0 0 1 %g %g 0\"/>",
                        150 + (i % 2) * kPitchX, 140 - (i / 2) * kPitchY);
          items += item;
          plates += plate_block(i + 1, i);
        }
        Fixture fx{wrap_model(kCubeObject, items),
                   "<config>" + kObjectSettings + (with_plates ? plates : std::string()) + "</config>"};
        fx.cfg_patch = {{"printable_area", {"0x0", "350x0", "350x320", "0x320"}},
                        {"wipe_tower_x", {"120", "120", "120", "120"}},
                        {"wipe_tower_y", {"110", "110", "110", "110"}}};
        return convert_fixture(fx);
      };
      for (bool with_plates : {true, false}) {
        auto out = towers(with_plates);
        const std::string label =
            std::string("9.5 towers match across plates, ") + (with_plates ? "plate table" : "clustering");
        check(out.has_value(), (label + ": converted").c_str(), out ? "" : out.error().message());
        if (!out) continue;
        u1c::Json cfg = load_output(out.value()).get_json("Metadata/project_settings.config").value();
        const u1c::Json xs = cfg["wipe_tower_x"], ys = cfg["wipe_tower_y"];
        bool same = xs.size() == 4 && ys.size() == 4;
        for (size_t i = 1; same && i < 4; ++i) same = xs[i] == xs[0] && ys[i] == ys[0];
        check(same, label.c_str(), xs.dump() + " " + ys.dump());
        check(same && !has_warning(out.value().report, "wipe towers"),
              (label + ": no clamping").c_str());
      }
    }

    // Paint state decoding: the output has one filament slot
    {
      auto paint_warns = [&](const char* code) {
        std::string mesh = cube_mesh();
        const std::string first = "<triangle v1=\"0\" v2=\"2\" v3=\"1\"";
        mesh.replace(mesh.find(first), first.size(), first + " paint_color=\"" + code + "\"");
        auto out = convert_fixture({wrap_model("<object id=\"1\" type=\"model\">" + mesh + "</object>", kOneItem),
                                    kOnePlate});
        return out && has_warning(out.value().report, "face painting references");
      };
      const u1c::Json slots = load_output(u1c::conv::threemf_to_3mf_buffer(br).value())
                                  .get_json("Metadata/project_settings.config")
                                  .value()["filament_colour"];
      check(slots.size() == 1, "9.6 fixture has one filament slot", slots.dump());
      check(!paint_warns("4"), "9.7 state 1 in range");
      check(paint_warns("8"), "9.8 state 2 out of range");
      check(paint_warns("CFC"), "9.9 extended state 30 out of range");
      check(paint_warns("841"), "9.10 out-of-range leaf inside a split node");
      check(!paint_warns("44D"), "9.11 split node special-side bits are not a state");
    }

    // Non-finite geometry is rejected wherever it sits
    {
      auto rejected = [&](const u1c::Result<u1c::conv::ThreemfBuffer>& out) {
        return err_is(out, u1c::ErrKind::Parse, "non-finite geometry");
      };
      std::string nan_vertex = kCubeModel;
      nan_vertex.replace(nan_vertex.find("x=\"10\""), 6, "x=\"nan\"");
      check(rejected(convert_fixture({nan_vertex, kOnePlate})), "9.12 NaN vertex rejected");

      std::string nan_item = kCubeModel;
      nan_item.replace(nan_item.find(" 100 100 0"), 10, " nan 100 0");
      check(rejected(convert_fixture({nan_item, kOnePlate})), "9.13 NaN item transform rejected");

      std::string huge = kCubeModel;
      huge.replace(huge.find("x=\"10\""), 6, "x=\"1e999\"");
      check(rejected(convert_fixture({huge, kOnePlate})), "9.14 overflowing exponent rejected");

      std::string sub_model = wrap_model(kCubeObject, "");
      sub_model.replace(sub_model.find("x=\"10\""), 6, "x=\"-inf\"");
      const std::string root = wrap_model(
          "<object id=\"2\" type=\"model\"><components><component path=\"/3D/Objects/a.model\" objectid=\"1\" "
          "transform=\"1 0 0 0 1 0 0 0 1 0 0 0\"/></components></object>",
          "<item objectid=\"2\" transform=\"1 0 0 0 1 0 0 0 1 100 100 0\"/>");
      const std::string settings2 =
          "<config><object id=\"2\"><metadata key=\"extruder\" value=\"1\"/></object><plate>"
          "<metadata key=\"plater_id\" value=\"1\"/><model_instance><metadata key=\"object_id\" value=\"2\"/>"
          "<metadata key=\"instance_id\" value=\"0\"/></model_instance></plate></config>";
      check(rejected(convert_fixture({root, settings2, u1c::Json::object(), {{"3D/Objects/a.model", sub_model}}})),
            "9.15 infinite vertex in a referenced model rejected");

      std::string exponent = kCubeModel;
      exponent.replace(exponent.find("x=\"10\""), 6, "x=\"1e1\"");
      auto finite = convert_fixture({exponent, kOnePlate});
      check(finite.has_value(), "9.16 finite exponent accepted", finite ? "" : finite.error().message());
    }
  }

  // ---- 10. legacy layout and colour mixing -----------------------------------------------
  if (f) {
    auto convert_project = [&](const std::string& model, const std::string& settings, const u1c::Json& patch,
                               const std::vector<std::pair<std::string, std::string>>& extra = {},
                               const u1c::Json& options = u1c::Json::object()) {
      const std::vector<uint8_t> base = file_bytes(file_output);
      auto doc = u1c::ThreemfDoc::load_raw(base.data(), base.size());
      std::vector<std::string> stale;
      for (const auto& entry : doc.value().entries)
        if (entry.first.rfind("3D/", 0) == 0) stale.push_back(entry.first);
      for (const auto& name : stale) doc.value().remove(name);
      doc.value().set_text("3D/3dmodel.model", model);
      doc.value().set_text("Metadata/model_settings.config", settings);
      u1c::Json cfg = doc.value().get_json("Metadata/project_settings.config").value();
      cfg.update(patch);
      doc.value().set_json("Metadata/project_settings.config", cfg);
      for (const auto& [name, data] : extra) doc.value().set_text(name, data);
      u1c::conv::ThreemfRequest req;
      req.options = options;
      req.source_bytes = doc.value().pack().value();
      auto packed = u1c::conv::threemf_to_3mf_buffer(req);
      check_document_parity(req, packed);
      return packed;
    };
    auto output_doc = [](const u1c::conv::ThreemfBuffer& out) {
      return u1c::ThreemfDoc::load_raw(out.data.data(), out.data.size()).value();
    };
    auto output_cfg = [&](const u1c::conv::ThreemfBuffer& out) {
      return output_doc(out).get_json("Metadata/project_settings.config").value();
    };
    auto contains = [](const std::string* text, const std::string& needle) {
      return text && text->find(needle) != std::string::npos;
    };
    auto warned = [](const u1c::Json& rep, const char* needle) {
      for (const auto& w : rep["warnings"])
        if (w.get<std::string>().find(needle) != std::string::npos) return true;
      return false;
    };
    const std::string kSettings =
        "<config><object id=\"1\"><metadata key=\"extruder\" value=\"2\"/><part id=\"1\" subtype=\"normal_part\">"
        "<metadata key=\"extruder\" value=\"3\"/></part></object><plate><metadata key=\"plater_id\" value=\"1\"/>"
        "<model_instance><metadata key=\"object_id\" value=\"1\"/><metadata key=\"instance_id\" value=\"0\"/>"
        "</model_instance></plate></config>";

    // Older layouts: empty root resources, item points straight at the sub-model
    {
      const std::string root =
          "<model unit=\"millimeter\" xml:lang=\"en-US\" "
          "xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" "
          "xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\"><resources/><build>"
          "<item objectid=\"1\" p:path=\"/3D/Objects/a.model\" transform=\"1 0 0 0 1 0 0 0 1 300 280 0\"/>"
          "</build></model>";
      const std::string sub = wrap_model("<object id=\"1\" type=\"model\">" + cube_mesh() + "</object>", "");
      auto out = convert_project(root, kSettings,
                                 u1c::Json{{"printable_area", {"0x0", "350x0", "350x320", "0x320"}}},
                                 {{"3D/Objects/a.model", sub}});
      check(out.has_value(), "10.1 legacy item layout converts", out ? "" : out.error().message());
      if (out) {
        const u1c::Json geo = out.value().report["geometry"];
        check(geo.value("max_z", 0.0) == 10.0, "10.2 legacy item geometry is measured", geo.dump());
        u1c::ThreemfDoc doc = output_doc(out.value());
        check(contains(doc.get_text("3D/3dmodel.model"), "130.5 131 0"),
              "10.3 legacy item relocates onto the U1 bed", *doc.get_text("3D/3dmodel.model"));
      }
    }

    // Bambu slot 2 of 4 is virtual, mixing source filaments 1 and 3
    auto painted_model = [&](const char* code) {
      std::string mesh = cube_mesh();
      const std::string first = "<triangle v1=\"0\" v2=\"2\" v3=\"1\"";
      mesh.replace(mesh.find(first), first.size(), first + " paint_color=\"" + code + "\"");
      return wrap_model("<object id=\"1\" type=\"model\">" + mesh + "</object>",
                        "<item objectid=\"1\" transform=\"1 0 0 0 1 0 0 0 1 100 100 0\"/>");
    };
    const std::string kLayers =
        "<custom_gcodes_per_layer><plate><plate_info id=\"1\"/><layer top_z=\"5\" type=\"2\" extruder=\"2\" "
        "color=\"#FF0000\" extra=\"\" gcode=\"tool_change\"/><layer top_z=\"6\" type=\"2\" extruder=\"3\" "
        "color=\"#00FF00\" extra=\"\" gcode=\"tool_change\"/><mode value=\"MultiAsSingle\"/></plate>"
        "</custom_gcodes_per_layer>";
    const u1c::Json kFourSlots = {
        {"filament_type", {"PLA", "PLA", "PLA", "PLA"}},
        {"filament_colour", {"#111111", "#222222", "#333333", "#444444"}},
        {"filament_settings_id", {"Generic PLA", "Generic PLA", "Generic PLA", "Generic PLA"}},
        {"filament_is_mixed", {"0", "1", "0", "0"}},
        {"filament_mixed_components", {"", "1,3", "", ""}},
        {"filament_mixed_sublayer_ratios", {"", "0.7,0.3", "", ""}},
        {"filament_mixed_gradient", {"0", "0", "0", "0"}},
        {"flush_volumes_matrix", {"0", "1", "2", "3", "4", "0", "6", "7", "8", "9", "0", "11", "12", "13", "14", "0"}},
    };
    {
      using namespace u1c::conv;
      const std::string child_path = "3D/Objects/painted.model";
      const std::string root =
          "<model unit=\"millimeter\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" "
          "xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\">"
          "<metadata name=\"Application\">BambuStudio-02.00.00.00</metadata><resources/><build>"
          "<item objectid=\"1\" p:path=\"/3D/Objects/painted.model\" transform=\"1 0 0 0 1 0 0 0 1 300 280 0\"/>"
          "</build></model>";
      const std::string child = painted_model("841");
      auto fixture = u1c::ThreemfDoc::load(file_output);
      check(fixture.has_value(), "memory entry fixture opens");
      if (fixture) {
        auto& archive = fixture.value();
        auto cfg = archive.get_json(u1c::PROJECT_SETTINGS).value();
        cfg.update(kFourSlots);
        cfg["printer_model"] = "Bambu Lab P1S";
        cfg["printable_area"] = {"0x0", "350x0", "350x320", "0x320"};
        cfg["wipe_tower_x"] = {"100"};
        cfg["wipe_tower_y"] = {"900"};
        const std::string settings_bytes = cfg.dump();
        const std::string header = "<model><metadata name=\"Application\">BambuStudio-02.00.00.00</metadata></model>";
        auto pending = prepare_entry_conversion({settings_bytes, kSettings, {u1c::MODEL, header}});
        check(pending.has_value(), "entry preparation accepts metadata without model geometry");
        auto plan = [&]() -> u1c::Result<EntryConversionPlan> {
          if (!pending) {
            return u1c::fail(pending.error());
          }
          auto early = convert_project_settings_with_process(settings_bytes, pending.value());
          check(!early && early.error().code() == u1c::ErrorCode::InvalidSession,
                "streaming settings require geometry completion");
          auto app = entry_application(pending.value());
          check(app && app.value() == "BambuStudio-02.00.00.00", "streaming preserves recognized producer version");
          std::vector<InstanceBounds> bounds{{"1", std::array<double, 5>{300, 280, 310, 290, 10}}};
          auto placed = finish_entry_geometry(bounds, pending.value());
          check(placed && placed.value().offsets.size() == 1, "streaming accepts exact host instance bounds");
          check(placed && placed.value().filament_remap == std::vector<unsigned int>({0, 1, 4, 2, 3}),
                "streaming exposes changed numbering for native paint and metadata remapping");
          if (!placed) {
            return u1c::fail(placed.error());
          }
          if (placed.value().offsets.size() == 1) {
            check(std::abs(placed.value().offsets[0][0] + 169.5) < 1e-9 &&
                      std::abs(placed.value().offsets[0][1] + 149.0) < 1e-9,
                  "host bounds preserve expected root item displacement");
          }
          auto still_pending = convert_project_settings_with_process(settings_bytes, pending.value());
          check(!still_pending, "geometry completion does not mutate the shared input plan");
          bounds[0].bounds->at(0) = std::numeric_limits<double>::infinity();
          auto invalid_bounds = finish_entry_geometry(bounds, pending.value());
          check(!invalid_bounds && invalid_bounds.error().code() == u1c::ErrorCode::InvalidGeometry,
                "streamed placement rejects non-finite bounds");
          return placed.value().plan;
        }();
        if (plan) {
          const std::string untouched_settings =
              "<config><!-- keep bytes --><object id='1'><metadata key='extruder' value='01'/></object>"
              "<plate><metadata key='filament_maps' value='4 2 1 3'/></plate></config>";
          auto kept = convert_model_settings(untouched_settings, plan.value());
          check(kept && kept.value().operation == EntryOperation::Keep && kept.value().warnings.empty(),
                "entry settings stay original when no referenced number changes");
          auto model_settings = convert_model_settings(kSettings, plan.value());
          auto project = convert_project_settings_with_process(settings_bytes, plan.value());
          check(model_settings && model_settings.value().operation == EntryOperation::Replace &&
                    contains(&model_settings.value().bytes, "key=\"extruder\" value=\"4\""),
                "memory model settings use the shared filament mapping");

          archive.set_text(u1c::PROJECT_SETTINGS, settings_bytes);
          archive.set_text(u1c::MODEL_SETTINGS, kSettings);
          archive.set_text(u1c::MODEL, root);
          archive.set_text(child_path, child);
          archive.set_text("_rels/.rels", kRels);
          auto packed = threemf_to_3mf_buffer({archive.pack().value(), u1c::Json::object()});
          check(packed.has_value(), "full conversion of the memory fixture succeeds");
          if (packed) {
            const auto expected = output_doc(packed.value());
            check(project && project.value().edit.operation == EntryOperation::Replace &&
                      project.value().edit.bytes == *expected.get_text(u1c::PROJECT_SETTINGS),
                  "memory project settings match full conversion, including wipe tower coordinates");
          }
          auto wrong_project = convert_project_settings_with_process("{}", plan.value());
          check(!wrong_project && wrong_project.error().code() == u1c::ErrorCode::ConflictingOptions,
                "memory project settings reject bytes from a different plan");
        }

        {
          const std::string multi_settings =
              "<config><plate><metadata key=\"plater_id\" value=\"1\"/>"
              "<model_instance><metadata key=\"object_id\" value=\"1\"/><metadata key=\"instance_id\" "
              "value=\"0\"/></model_instance>"
              "</plate><plate><metadata key=\"plater_id\" value=\"2\"/>"
              "<model_instance><metadata key=\"object_id\" value=\"1\"/><metadata key=\"instance_id\" "
              "value=\"1\"/></model_instance>"
              "</plate></config>";
          std::string multi = wrap_model("<object id=\"1\" type=\"model\">" + cube_mesh() + "</object>",
                                         "<item objectid=\"1\" transform=\"0 1 0 -1 0 0 0 0 1 300 280 0\"/>"
                                         "<item objectid=\"1\" transform=\"1 0 0 0.5 1 0 0 0 1 750 280 0\"/>");
          multi.insert(multi.find('>') + 1, "<metadata name=\"Application\">BambuStudio-02.00.00.00</metadata>");
          auto streamed = prepare_entry_conversion({settings_bytes, multi_settings, {u1c::MODEL, header}});
          check(streamed.has_value(), "multi-instance placement plan prepares");
          if (streamed) {
            const std::vector<InstanceBounds> bounds{{"1", std::array<double, 5>{290, 280, 300, 290, 10}},
                                                     {"1", std::array<double, 5>{750, 280, 765, 290, 10}}};
            auto finished = finish_entry_geometry(bounds, streamed.value());
            check(finished && finished.value().offsets.size() == 2,
                  "rotated and sheared instances receive ordered offsets");
            archive.set_text(u1c::MODEL, multi);
            archive.set_text(u1c::MODEL_SETTINGS, multi_settings);
            auto full = threemf_to_3mf_buffer({archive.pack().value(), u1c::Json::object()});
            check(full.has_value(), "full multi-instance conversion succeeds");
            if (finished && full && finished.value().offsets.size() == 2) {
              const auto expected = output_doc(full.value());
              auto converted = convert_project_settings_with_process(settings_bytes, finished.value().plan);
              const auto* expected_settings = expected.get_text(u1c::PROJECT_SETTINGS);
              check(converted && expected_settings && converted.value().edit.bytes == *expected_settings,
                    "host bounds preserve multi-plate wipe towers");
              const auto* expected_model = expected.get_text(u1c::MODEL);
              pugi::xml_document doc;
              const bool parsed = expected_model && doc.load_string(expected_model->c_str());
              check(parsed, "full multi-instance output contains model XML");
              if (parsed) {
                size_t index = 0;
                for (auto item : doc.document_element().child("build").children("item")) {
                  std::istringstream values(item.attribute("transform").value());
                  std::array<double, 12> matrix{};
                  bool valid = true;
                  for (auto& value : matrix) {
                    valid = static_cast<bool>(values >> value) && valid;
                  }
                  const double source_x = index == 0 ? 300.0 : 750.0;
                  check(valid && index < 2 &&
                            std::abs(matrix[9] - source_x - finished.value().offsets[index][0]) < 1e-6 &&
                            std::abs(matrix[10] - 280.0 - finished.value().offsets[index][1]) < 1e-6,
                        "host offsets match full rotated/sheared multi-plate placement");
                  ++index;
                }
                check(index == 2, "full multi-instance output retains both instances");
              }
            }
          }
        }

        cfg["wipe_tower_x"] = {"invalid"};
        const std::string bad_tower = cfg.dump();
        const std::string custom_root = "Models/root.model";
        auto lazy = prepare_entry_conversion({bad_tower, std::nullopt, {custom_root, header}});
        check(lazy.has_value(), "memory preparation does not convert project settings");
        if (lazy) {
          auto placed = finish_entry_geometry({{"1", std::array<double, 5>{300, 280, 310, 290, 10}}}, lazy.value());
          check(placed.has_value(), "placement succeeds independently of project settings output");
          if (placed) {
            auto project = convert_project_settings_with_process(bad_tower, placed.value().plan);
            check(!project && project.error().code() == u1c::ErrorCode::InvalidTransform,
                  "memory project settings report a conversion error only when requested");
          }
        }
      }
    }
    {
      // Split node with leaves: source 1 stays, source 2 becomes virtual number 4
      const std::string ranges =
          "<objects><object id=\"1\"><range min_z=\"0\" max_z=\"5\">"
          "<option opt_key=\"extruder\">2</option><option opt_key=\"wall_filament\">2</option>"
          "<option opt_key=\"sparse_infill_filament\">3</option>"
          "<option opt_key=\"solid_infill_filament\">4</option>"
          "<option opt_key=\"support_filament\">0</option>"
          "<option opt_key=\"support_interface_filament\">2</option>"
          "</range></object></objects>";
      auto out = convert_project(
          painted_model("841"), kSettings, kFourSlots,
          {{"Metadata/custom_gcode_per_layer.xml", kLayers}, {"Metadata/layer_config_ranges.xml", ranges}});
      check(out.has_value(), "10.4 Bambu mixed slot converts", out ? "" : out.error().message());
      if (out) {
        const u1c::Json cfg = output_cfg(out.value());
        check(cfg["filament_colour"] == u1c::Json({"#111111", "#333333", "#444444"}),
              "10.5 virtual slot leaves the physical list", cfg["filament_colour"].dump());
        check(cfg["mixed_filament_definitions"] == "1,2,1,1,30,0,g,w,m2,z0,xa0,xb0,d0,o0,u1",
              "10.6 slot becomes a canonical row", cfg["mixed_filament_definitions"].dump());
        check(warned(out.value().report, "sublayers"), "10.7 sublayer difference warns");
        check(!warned(out.value().report, "face painting references"), "10.8 virtual number is in range");
        check(cfg["flush_volumes_matrix"] == u1c::Json({"0", "2", "3", "8", "0", "11", "12", "14", "0"}),
              "10.9 flush matrix keeps physical rows and columns", cfg["flush_volumes_matrix"].dump());
        u1c::ThreemfDoc doc = output_doc(out.value());
        check(contains(doc.get_text("3D/3dmodel.model"), "paint_color=\"1C41\""),
              "10.10 split tree kept, virtual leaf renumbered", *doc.get_text("3D/3dmodel.model"));
        const std::string* settings = doc.get_text("Metadata/model_settings.config");
        check(contains(settings, "key=\"extruder\" value=\"4\""), "10.11 object on the virtual slot follows",
              settings ? *settings : "");
        check(contains(settings, "key=\"extruder\" value=\"2\""), "10.12 part on source 3 follows");
        const std::string* layers = doc.get_text("Metadata/custom_gcode_per_layer.xml");
        check(contains(layers, "top_z=\"5\" type=\"2\" extruder=\"4\"") &&
                  contains(layers, "top_z=\"6\" type=\"2\" extruder=\"2\""),
              "10.13 layer G-code extruders follow", layers ? *layers : "");
        const std::string* range_entry = doc.get_text("Metadata/layer_config_ranges.xml");
        check(contains(range_entry, "opt_key=\"extruder\">4</option>") &&
                  contains(range_entry, "opt_key=\"wall_filament\">4</option>") &&
                  contains(range_entry, "opt_key=\"sparse_infill_filament\">2</option>") &&
                  contains(range_entry, "opt_key=\"solid_infill_filament\">3</option>") &&
                  contains(range_entry, "opt_key=\"support_filament\">0</option>") &&
                  contains(range_entry, "opt_key=\"support_interface_filament\">4</option>"),
              "height ranges remap virtual and shifted physical slots and preserve inherited selectors",
              range_entry ? *range_entry : "");
      }
      for (const std::string assignment : {"=\"", "='", " \t= \""}) {
        const char quote = assignment.back();
        std::string model = painted_model("8");
        const std::string paint = "paint_color=\"8\"";
        model.replace(model.find(paint), paint.size(),
                      "paint_color" + assignment + "8" + quote + " preview_paint_color=\"8\"");
        const std::string object = "<object id=";
        model.replace(model.find(object), object.size(), "<object paint_color=\"8\" id=");

        std::string layer_input = kLayers;
        const std::string extruder = "extruder=\"2\"";
        layer_input.replace(layer_input.find(extruder), extruder.size(),
                            "extruder" + assignment + "2" + quote + " preview_extruder=\"2\"");
        const std::string plate = "<plate>";
        layer_input.replace(layer_input.find(plate), plate.size(), "<plate extruder=\"2\">");
        auto remapped =
            convert_project(model, kSettings, kFourSlots, {{"Metadata/custom_gcode_per_layer.xml", layer_input}});
        check(remapped.has_value(), "mixed project with alternate XML attribute syntax converts",
              remapped ? assignment : remapped.error().message());
        if (remapped) {
          const u1c::ThreemfDoc converted = output_doc(remapped.value());
          const auto* model_text = converted.get_text(u1c::MODEL);
          pugi::xml_document model_xml;
          const bool model_ok = model_text && model_xml.load_buffer(model_text->data(), model_text->size());
          const auto obj = model_xml.document_element().child("resources").child("object");
          const auto triangle = obj.child("mesh").child("triangles").child("triangle");
          check(model_ok && std::string_view(triangle.attribute("paint_color").value()) == "1C" &&
                    std::string_view(triangle.attribute("preview_paint_color").value()) == "8" &&
                    std::string_view(obj.attribute("paint_color").value()) == "8",
                "only the triangle paint attribute remaps for each XML syntax", assignment);

          const auto* layer_text = converted.get_text("Metadata/custom_gcode_per_layer.xml");
          pugi::xml_document layer_xml;
          const bool layers_ok = layer_text && layer_xml.load_buffer(layer_text->data(), layer_text->size());
          const auto output_plate = layer_xml.document_element().child("plate");
          const auto first_layer = output_plate.child("layer");
          check(layers_ok && first_layer.attribute("extruder").as_int(-1) == 4 &&
                    first_layer.attribute("preview_extruder").as_int(-1) == 2 &&
                    output_plate.attribute("extruder").as_int(-1) == 2,
                "only the layer extruder attribute remaps for each XML syntax", assignment);
        }
      }
      u1c::Json gradient = kFourSlots;
      gradient["filament_mixed_gradient"] = {"0", "1", "0", "0"};
      gradient["filament_mixed_gradient_range"] = {"", "0.9,0.1", "", ""};
      gradient["filament_mixed_gradient_curve"] = {"", "0,0.9;0.5,0.1;1,0.8", "", ""};
      gradient["filament_mixed_gradient_per_part"] = {"0", "1", "0", "0"};
      auto verify_ratio = [&](const u1c::Json& source, const std::string& expected, const char* label) {
        auto converted = convert_project(painted_model("841"), kSettings, source,
                                         {{"Metadata/custom_gcode_per_layer.xml", kLayers}});
        check(converted.has_value(), label, converted ? "" : converted.error().message());
        if (!converted) {
          return;
        }
        const auto cfg = output_cfg(converted.value());
        check(cfg["mixed_filament_definitions"] == expected, label, cfg["mixed_filament_definitions"].dump());
        check(warned(converted.value().report, "gradient converted to fixed-ratio"), "gradient ratio conversion warns");
        const auto doc = output_doc(converted.value());
        check(contains(doc.get_text("3D/3dmodel.model"), "paint_color=\"1C41\"") &&
                  contains(doc.get_text("Metadata/model_settings.config"), "key=\"extruder\" value=\"4\"") &&
                  contains(doc.get_text("Metadata/custom_gcode_per_layer.xml"), "extruder=\"4\""),
              "gradient ratio conversion preserves virtual references");
      };
      verify_ratio(gradient, "1,2,1,1,30,0,g,w,m2,z0,xa0,xb0,d0,o0,u1,cm0",
                   "Bambu gradient uses source 70/30 shares, ignoring curve and per-part mode");
      gradient["filament_mixed_gradient_range"][1] = "0.51,0.49";
      gradient["filament_mixed_gradient_curve"][1] = "unreadable";
      verify_ratio(gradient, "1,2,1,1,30,0,g,w,m2,z0,xa0,xb0,d0,o0,u1,cm0",
                   "Bambu narrow or unreadable gradient cannot change fixed shares");
      gradient.erase("filament_mixed_sublayer_ratios");
      verify_ratio(gradient, "1,2,1,1,50,0,g,w,m2,z0,xa0,xb0,d0,o0,u1,cm0",
                   "Bambu gradient without shares uses equal proportions");
      gradient["filament_mixed_components"][1] = "1,3,4";
      gradient["filament_mixed_sublayer_ratios"] = {"", "0.2,0.3,0.5", "", ""};
      verify_ratio(gradient, "1,2,1,1,30,0,g123,w20/30/50,m0,z0,xa0,xb0,d0,o0,u1,cm0",
                   "Bambu three-component gradient preserves all fixed weights");

      auto moved = convert_project(painted_model("0C"), kSettings, kFourSlots);
      check(moved && contains(output_doc(moved.value()).get_text("3D/3dmodel.model"), "paint_color=\"8\""),
            "10.14 physical paint after a removed slot moves down");

      u1c::Json broken = kFourSlots;
      broken["filament_mixed_components"] = {"", "1,9", "", ""};
      auto fallback = convert_project(painted_model("8"), kSettings, broken);
      check(fallback && warned(fallback.value().report, "are not usable"), "10.15 unusable components warn");
      if (fallback) {
        u1c::ThreemfDoc doc = output_doc(fallback.value());
        check(contains(doc.get_text("3D/3dmodel.model"), "paint_color=\"4\"") &&
                  output_cfg(fallback.value())["mixed_filament_definitions"] == "",
              "10.16 unusable slot falls back to its surviving component");
      }

      // Feature filament options follow the numbers; 0 and unknown numbers stay
      const std::string kFeatureSettings =
          "<config><object id=\"1\"><metadata key=\"extruder\" value=\"1\"/>"
          "<metadata key=\"support_filament\" value=\"3\"/><metadata key=\"wall_filament\" value=\"2\"/>"
          "<metadata key=\"sparse_infill_filament\" value=\"0\"/><metadata key=\"solid_infill_filament\" value=\"9\"/>"
          "<metadata key=\"wall_loops\" value=\"3\"/>"
          "<part id=\"1\" subtype=\"normal_part\"><metadata key=\"support_interface_filament\" value=\"4\"/></part>"
          "</object><plate><metadata key=\"plater_id\" value=\"1\"/><model_instance>"
          "<metadata key=\"object_id\" value=\"1\"/><metadata key=\"instance_id\" value=\"0\"/></model_instance>"
          "</plate></config>";
      auto features = convert_project(painted_model("4"), kFeatureSettings, kFourSlots);
      check(features.has_value(), "10.17 feature filament options convert", features ? "" : features.error().message());
      if (features) {
        u1c::ThreemfDoc doc = output_doc(features.value());
        const std::string* settings = doc.get_text("Metadata/model_settings.config");
        check(contains(settings, "key=\"support_filament\" value=\"2\""), "10.18 physical number moves down");
        check(contains(settings, "key=\"wall_filament\" value=\"4\""), "10.19 virtual number moves after physical");
        check(contains(settings, "key=\"support_interface_filament\" value=\"3\""), "10.20 part-level option follows");
        check(contains(settings, "key=\"sparse_infill_filament\" value=\"0\""), "10.21 default stays 0");
        check(contains(settings, "key=\"solid_infill_filament\" value=\"9\""), "10.22 number past the table is kept");
        check(contains(settings, "key=\"wall_loops\" value=\"3\""), "10.23 non-filament option untouched");
      }
      auto plain = convert_project(painted_model("4"), kFeatureSettings, u1c::Json::object());
      check(plain && contains(output_doc(plain.value()).get_text("Metadata/model_settings.config"),
                              "key=\"support_filament\" value=\"3\""),
            "10.24 without mixing feature options are untouched");
    }

    // Creality rows: an incomplete row keeps a number, so the next row moves up
    {
      const u1c::Json slots2 = {{"filament_type", {"PLA", "PLA"}},
                                {"filament_colour", {"#111111", "#222222"}},
                                {"filament_settings_id", {"Generic PLA", "Generic PLA"}}};
      u1c::Json creality = slots2;
      creality["mixed_filament_definitions"] =
          "0,2,1,1,50,0,g,w,m2,d0,o0,u1,c,p0,e0,i0;1,2,1,1,30,0,g,w,m2,d0,o0,u2,c,p0,e0,i0";
      auto out = convert_project(painted_model("0C"),
                                 "<config><object id=\"1\"><metadata key=\"extruder\" value=\"4\"/></object></config>",
                                 creality);
      check(out.has_value(), "10.25 Creality rows convert", out ? "" : out.error().message());
      if (out) {
        const u1c::Json cfg = output_cfg(out.value());
        check(cfg["mixed_filament_definitions"] == "1,2,1,1,30,0,g,w,m2,z0,xa0,xb0,d0,o0,u1",
              "10.26 Creality tokens are not copied", cfg["mixed_filament_definitions"].dump());
        check(warned(out.value().report, "not available"), "10.27 incomplete row warns");
        check(!warned(out.value().report, "face painting references"), "10.28 no false range warning");
        u1c::ThreemfDoc doc = output_doc(out.value());
        check(contains(doc.get_text("Metadata/model_settings.config"), "key=\"extruder\" value=\"3\""),
              "10.29 number after the incomplete row moves up");
        check(contains(doc.get_text("3D/3dmodel.model"), "paint_color=\"0\""),
              "10.30 paint on the incomplete row resets to NONE", *doc.get_text("3D/3dmodel.model"));
      }

      u1c::Json creality_gradient = slots2;
      creality_gradient["mixed_filament_definitions"] = "1,2,1,1,35,0,g,w,m0,d0,o0,u1,c0<0.9~1<0.1,p1,e1,i1";
      auto fixed = convert_project(painted_model("0C"), kSettings, creality_gradient);
      check(fixed &&
                output_cfg(fixed.value())["mixed_filament_definitions"] ==
                    "1,2,1,1,35,0,g,w,m2,z0,xa0,xb0,d0,o0,u1,cm0" &&
                warned(fixed.value().report, "gradient converted to fixed-ratio"),
            "Creality gradient preserves mix instead of averaging curve endpoints");

      u1c::Json snapmaker = slots2;
      const std::string row = "1,2,1,1,30,0,g,w,m0,z2,xa0.5,xb-0.25,d0,o0,u1,cm3,r1/0.9/0.1";
      snapmaker["mixed_filament_definitions"] = row;
      snapmaker["mixed_filament_height_upper_bound"] = "0.12";
      auto same = convert_project(painted_model("4"), kSettings, snapmaker);
      check(same.has_value(), "10.31 Snapmaker rows convert", same ? "" : same.error().message());
      if (same) {
        const u1c::Json cfg = output_cfg(same.value());
        check(cfg["mixed_filament_definitions"] == "1,2,1,1,30,0,g,w,m2,z2,xa0.5,xb-0.25,d0,o0,u1,cm0",
              "10.32 Snapmaker gradient becomes fixed ratio with original mix",
              cfg["mixed_filament_definitions"].dump());
        check(cfg["mixed_filament_height_upper_bound"] == "0.12", "10.33 tuning options are carried");
        u1c::ThreemfDoc doc = output_doc(same.value());
        check(contains(doc.get_text("Metadata/model_settings.config"), "key=\"extruder\" value=\"3\""),
              "10.34 virtual extruder number is not clamped");
      }
    }

    // ---- 15. noise and leftovers from real projects ------------------------------------
    {
      const std::string kLayerEntry = "Metadata/custom_gcode_per_layer.xml";
      auto plate_block = [](int id, int top_z) {
        return "<plate>\n<plate_info id=\"" + std::to_string(id) + "\"/>\n<layer top_z=\"" + std::to_string(top_z) +
               "\" type=\"2\" extruder=\"1\" color=\"#FFFFFF\" extra=\"\" gcode=\"tool_change\"/>\n"
               "<mode value=\"MultiAsSingle\"/>\n</plate>\n";
      };
      auto gcode_file = [](const std::string& body) {
        return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<custom_gcodes_per_layer>\n" + body +
               "</custom_gcodes_per_layer>\n";
      };
      auto layer_text = [&](const u1c::conv::ThreemfBuffer& out) {
        u1c::ThreemfDoc doc = output_doc(out);
        const std::string* text = doc.get_text(kLayerEntry);
        return text ? *text : std::string();
      };
      const std::string kModel = painted_model("4");

      const std::string live = gcode_file(plate_block(1, 5));
      auto kept = convert_project(kModel, kSettings, u1c::Json::object(), {{kLayerEntry, live}});
      check(kept && layer_text(kept.value()) == live && !warned(kept.value().report, "no longer has"),
            "15.1 entries on existing plates stay byte-identical");

      auto mixed_plates = convert_project(kModel, kSettings, u1c::Json::object(),
                                          {{kLayerEntry, gcode_file(plate_block(10, 2) + plate_block(1, 5) + plate_block(23, 3))}});
      check(mixed_plates && layer_text(mixed_plates.value()) == live,
            "15.2 stale plates are cut, the rest stays byte-identical",
            mixed_plates ? layer_text(mixed_plates.value()) : mixed_plates.error().message());
      check(mixed_plates && warned(mixed_plates.value().report, "2 per-layer entries on plates"),
            "15.3 dropped entries are counted in a warning");

      auto all_stale = convert_project(kModel, kSettings, u1c::Json::object(), {{kLayerEntry, gcode_file(plate_block(10, 2))}});
      check(all_stale && !output_doc(all_stale.value()).has(kLayerEntry) &&
                warned(all_stale.value().report, "1 per-layer entries on plates"),
            "15.4 a file with only stale plates is not carried");

      auto empty = convert_project(kModel, kSettings, u1c::Json::object(), {{kLayerEntry, gcode_file("")}});
      check(empty && !output_doc(empty.value()).has(kLayerEntry) && !warned(empty.value().report, "per-layer"),
            "15.5 an empty file is dropped silently");

      const std::string kNoPlates =
          "<config><object id=\"1\"><metadata key=\"extruder\" value=\"1\"/></object></config>";
      const std::string other_plate = gcode_file(plate_block(10, 2));
      auto no_table = convert_project(kModel, kNoPlates, u1c::Json::object(), {{kLayerEntry, other_plate}});
      check(no_table && layer_text(no_table.value()) == other_plate,
            "15.6 without a plate table nothing is treated as stale");

      // Wipe tower: Y lands past the bed edge, so the clamp always fires
      const u1c::Json kFarTower = {{"wipe_tower_x", {"100"}}, {"wipe_tower_y", {"900"}}};
      auto tower = [&](const char* source_flag, const u1c::Json& options) {
        u1c::Json patch = kFarTower;
        patch["enable_prime_tower"] = source_flag;
        return convert_project(kModel, kSettings, patch, {}, options);
      };
      auto clamped_warning = [&](const auto& out) { return out && warned(out.value().report, "wipe towers"); };
      check(clamped_warning(tower("1", u1c::Json::object())), "15.7 tower on: clamping warns");
      auto off = tower("0", u1c::Json::object());
      check(off && !clamped_warning(off), "15.8 source tower off: no warning");
      if (off) {
        const u1c::Json cfg = output_cfg(off.value());
        check(cfg["wipe_tower_y"][0] != "900", "15.9 coordinates are still clamped when the warning is skipped",
              cfg["wipe_tower_y"].dump());
      }
      check(!clamped_warning(tower("1", u1c::Json{{"enable_prime_tower", "0"}})), "15.10 output tower off: no warning");
    }

    // ---- 14. filament flow variants ---------------------------------------------------
    {
      // Slots listed by preset; each output option must rebuild the preset's own values
      auto slots_project = [&](size_t count) {
        u1c::Json types = u1c::Json::array(), colours = u1c::Json::array(), names = u1c::Json::array();
        for (size_t i = 0; i < count; ++i) {
          types.push_back("PLA");
          colours.push_back("#112233");
          names.push_back("Generic PLA");
        }
        return u1c::Json{{"filament_type", types}, {"filament_colour", colours}, {"filament_settings_id", names}};
      };
      auto verify = [&](const char* label, const std::vector<std::string>& preset_ids) {
        auto out = convert_project(painted_model("4"), kSettings, slots_project(preset_ids.size()), {},
                                   u1c::Json{{"filament_presets", preset_ids}});
        const std::string prefix = label;
        check(out.has_value(), (prefix + ": converts").c_str(), out ? "" : out.error().message());
        if (!out) return;
        const u1c::Json cfg = output_cfg(out.value());
        std::vector<int> expected_steps;
        size_t total = 0;
        for (const std::string& id : preset_ids) {
          auto preset_result = u1c::presets::find_fil_preset(id);
          check(preset_result && preset_result.value(), "flow preset loads");
          if (!preset_result || !preset_result.value()) {
            return;
          }
          const auto* preset = preset_result.value();
          auto support = preset->config.find("filament_flow_support");
          const int steps = support != preset->config.end() && support->is_array() && !support->empty()
                                ? static_cast<int>(support->size())
                                : 1;
          expected_steps.push_back(steps);
          total += static_cast<size_t>(steps);
        }
        bool steps_ok = cfg["filament_flow_step_size"].size() == preset_ids.size();
        for (size_t i = 0; steps_ok && i < preset_ids.size(); ++i)
          steps_ok = cfg["filament_flow_step_size"][i] == std::to_string(expected_steps[i]);
        check(steps_ok, (prefix + ": step table matches the presets").c_str(), cfg["filament_flow_step_size"].dump());
        check(cfg["filament_flow_support"].size() == total, (prefix + ": flow support is segmented").c_str(),
              cfg["filament_flow_support"].dump());

        bool values_ok = true;
        std::string mismatch;
        for (const char* key : {"nozzle_temperature", "filament_max_volumetric_speed", "filament_flow_ratio"}) {
          const u1c::Json& values = cfg[key];
          values_ok = values_ok && values.size() == total;
          size_t start = 0;
          for (size_t i = 0; values_ok && i < preset_ids.size(); ++i) {
            auto preset = u1c::presets::find_fil_preset(preset_ids[i]);
            check(preset && preset.value(), "flow comparison preset loads");
            if (!preset || !preset.value()) {
              return;
            }
            const u1c::Json& own = preset.value()->config[key];
            for (int step = 0; step < expected_steps[i]; ++step) {
              const size_t index = own.is_array() && static_cast<size_t>(step) < own.size() ? static_cast<size_t>(step) : 0;
              if (values[start + static_cast<size_t>(step)] != own[index]) {
                values_ok = false;
                mismatch = std::string(key) + " slot " + std::to_string(i);
              }
            }
            start += static_cast<size_t>(expected_steps[i]);
          }
        }
        check(values_ok, (prefix + ": segments rebuild preset values").c_str(), mismatch);

        bool colour_ok = cfg["filament_colour"].size() == preset_ids.size() &&
                         cfg["filament_settings_id"].size() == preset_ids.size();
        check(colour_ok, (prefix + ": non-variant options stay per filament").c_str());

        bool clean = true;
        if (cfg.contains("different_settings_to_system"))
          for (const auto& entry : cfg["different_settings_to_system"])
            clean = clean && entry.get<std::string>().find("nozzle_temperature") == std::string::npos;
        check(clean, (prefix + ": segmented values are not reported as differences").c_str(),
              cfg.value("different_settings_to_system", u1c::Json()).dump());
      };

      const std::string kDual = "Snapmaker PLA Matte @U1";
      const std::string kSingle = "Generic PLA";
      auto dual = u1c::presets::find_fil_preset(kDual);
      check(dual && dual.value() && dual.value()->config["filament_flow_support"].size() == 2,
            "14.1 fixture preset declares two flow variants");
      verify("14.2 single dual-variant slot", {kDual});
      verify("14.3 dual then single", {kDual, kSingle});
      verify("14.4 single then dual", {kSingle, kDual, kSingle, kDual});
      verify("14.5 eight slots match the template's table length",
             {kSingle, kSingle, kSingle, kSingle, kSingle, kSingle, kSingle, kSingle});
      verify("14.6 eight slots with dual variants", {kDual, kSingle, kDual, kSingle, kDual, kSingle, kDual, kSingle});
    }

    {
      const u1c::Json materials = {
          {"filament_type", {"ABS-XXX", "PETG", "Mystery"}},
          {"filament_colour", {"#112233", "#445566", "#778899"}},
          {"filament_settings_id", {"Bambu ABS-XXX @BBL", "Bambu PETG @BBL", "Bambu Mystery @BBL"}}};
      auto converted = convert_project(painted_model("4"), kSettings, materials);
      check(converted.has_value(), "mapping integration converts all fallback tiers",
            converted ? "" : converted.error().message());
      if (converted) {
        const auto cfg = output_cfg(converted.value());
        check(cfg["filament_settings_id"] ==
                  u1c::Json::array({"Snapmaker ABS @U1 0.4 nozzle", "Generic PETG", "Generic PLA"}),
              "mapping integration selects only base families", cfg["filament_settings_id"].dump());
        check(cfg["filament_colour"] == materials["filament_colour"], "mapping integration preserves source colors");
        const auto& report_slots = converted.value().report["filament_slots"];
        for (size_t i = 0; i < report_slots.size(); ++i) {
          check(report_slots[i]["source_name"] == materials["filament_settings_id"][i],
                "mapping report preserves original preset names");
        }
        check(report_slots[0]["mapping_tier"] == 2 && report_slots[1]["mapping_tier"] == 3 &&
                  report_slots[2]["mapping_tier"] == 4 && report_slots[0]["selection"] == "automatic",
              "mapping integration reports per-slot selection tiers");
        check(warned(converted.value().report, "tier 2") && warned(converted.value().report, "tier 3") &&
                  warned(converted.value().report, "tier 4"),
              "mapping integration reports each fallback");
      }
    }

    // ---- 13. filament material fidelity -----------------------------------------------
    {
      const u1c::Json kMaterials = {
          {"filament_type", {"PETG-CF", "PPS", "PLA-Silk", "PLA+", "PC-CF", "PA", "PLA"}},
          {"filament_colour", {"#111111", "#222222", "#333333", "#444444", "#555555", "#666666", "#777777"}},
          {"filament_settings_id",
           {"Bambu PETG-CF @BBL", "Generic PPS @BBL", "Bambu PLA Silk @BBL", "Generic PLA+", "Bambu PC-CF @BBL",
            "Bambu Support For PA/PET @BBL", "Bambu Support For PLA @BBL"}}};
      const std::string kModel = painted_model("4");
      auto out = convert_project(kModel, kSettings, kMaterials);
      check(out.has_value(), "13.1 mixed materials convert", out ? "" : out.error().message());
      if (out) {
        const u1c::Json cfg = output_cfg(out.value());
        check(cfg["filament_type"][0] == "PETG-CF", "13.2 filament_type follows the preset", cfg["filament_type"].dump());
        bool listed = false;
        if (cfg.contains("different_settings_to_system"))
          for (const auto& entry : cfg["different_settings_to_system"])
            listed = listed || entry.get<std::string>().find("filament_type") != std::string::npos;
        check(!listed, "13.3 filament_type is no longer a difference from the preset");
        const u1c::Json& report = out.value().report;
        check(!warned(report, "filament 1 "), "13.4 same composite does not warn");
        check(warned(report, "filament 2 (PPS) has no matching preset"), "13.5 different base warns");
        check(!warned(report, "filament 3 "), "13.6 finish variant does not warn");
        check(!warned(report, "filament 4 "), "13.7 plus grade does not warn");
        check(warned(report, "filament 5 (PC-CF) has no matching preset"), "13.8 lost reinforcement warns");
        check(warned(report, "filament 6 (Bambu Support For PA/PET @BBL) has no matching support preset"),
              "13.9 lost support role warns");
        check(!warned(report, "filament 7 "), "13.10 kept support role does not warn");
      }
      auto chosen = convert_project(kModel, kSettings, kMaterials, {}, u1c::Json{{"filament_overrides", {{"1", "PLA"}}}});
      check(chosen && !warned(chosen.value().report, "filament 2 ") && warned(chosen.value().report, "filament 5 "),
            "13.11 user-selected category does not warn, other slots still do");
      const std::vector<std::string> presets(7, "Generic PLA");
      auto picked = convert_project(kModel, kSettings, kMaterials, {}, u1c::Json{{"filament_presets", presets}});
      check(picked && !warned(picked.value().report, "has no matching"), "13.12 user-selected presets do not warn");
    }

    {
      const u1c::Json materials = {{"filament_type", {"PLA"}},
                                   {"filament_colour", {"#123456"}},
                                   {"filament_settings_id", {"Generic PLA @Source Printer"}}};
      auto converted = convert_project(painted_model("4"), kSettings, materials);
      check(converted.has_value(), "same-name mapping converts Generic PLA project",
            converted ? "" : converted.error().message());
      if (converted) {
        const auto cfg = output_cfg(converted.value());
        check(cfg["filament_settings_id"] == u1c::Json::array({"Generic PLA"}),
              "same-name mapping preserves Generic PLA instead of Snapmaker Basic");
        check(cfg["filament_colour"] == materials["filament_colour"], "same-name mapping preserves source color");
        check(converted.value().report["filament_slots"][0]["mapping_tier"] == 1 &&
                  !warned(converted.value().report, "fallback tier"),
              "same-name mapping reports exact selection without fallback warning");
      }
    }

    {
      const u1c::Json materials = {
          {"filament_type", {"ABS-FR", "ABS", "PA", "ABS"}},
          {"filament_settings_id", {"Custom ABS", "Generic ABS-FR @Creality", "Custom PA", "Generic ABS @FR"}},
          {"filament_is_support", {"0", "0", "1", "0"}}};
      auto converted = convert_project(painted_model("4"), kSettings, materials);
      check(converted.has_value(), "special-grade fallback fixture converts",
            converted ? "" : converted.error().message());
      if (converted) {
        const auto& report = converted.value().report;
        check(warned(report, "filament 1 (Custom ABS)") && warned(report, "filament 2 (Generic ABS-FR @Creality)") &&
                  warned(report, "does not specify the source flame-retardant (FR) grade"),
              "FR loss is reported from either source type or preset grade");
        check(warned(report, "filament 3 (Custom PA) has no matching support preset"),
              "a custom support preset keeps its role warning through the source flag");
        check(!warned(report, "filament 4 ("), "printer qualifiers do not declare an FR grade");
      }
    }

    // ---- 12. Application identity -----------------------------------------------------
    {
      const std::string kItem = "<item objectid=\"1\" transform=\"1 0 0 0 1 0 0 0 1 100 100 0\"/>";
      const std::string kResources = "<resources><object id=\"1\" type=\"model\">" + cube_mesh() + "</object></resources>";
      const std::string kHead =
          "<model unit=\"millimeter\" xml:lang=\"en-US\" "
          "xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\">";
      auto model_with = [&](const std::string& metadata) {
        return kHead + metadata + kResources + "<build>" + kItem + "</build></model>";
      };
      auto metadata_of = [](const std::string& value) {
        return "<metadata name=\"Application\">" + value + "</metadata>";
      };
      auto application_event = [](const u1c::Json& report) -> const u1c::Json* {
        for (const auto& event : report["events"])
          if (event.value("stage", std::string()) == "application") return &event;
        return nullptr;
      };
      const std::string kTitle = "<metadata name=\"Title\">Keep me</metadata>";
      const std::string kTarget = metadata_of("Snapmaker_Orca-2.4.0");

      auto creality = convert_project(model_with(metadata_of("CrealityPrint-6.0.0") + kTitle), kSettings, u1c::Json::object());
      check(creality.has_value(), "12.1 Creality project converts", creality ? "" : creality.error().message());
      if (creality) {
        u1c::ThreemfDoc doc = output_doc(creality.value());
        const std::string* model = doc.get_text("3D/3dmodel.model");
        check(contains(model, kTarget) && !contains(model, "CrealityPrint"),
              "12.2 unrecognised Application takes the template's", *model);
        check(contains(model, kTitle), "12.3 other metadata is kept");
        check(contains(model, "1 0 0 0 1 0 0 0 1 130.5 131 0"), "12.4 geometry still relocates", *model);
        const u1c::Json* event = application_event(creality.value().report);
        check(event && event->value("from", std::string()) == "CrealityPrint-6.0.0" &&
                  event->value("to", std::string()) == "Snapmaker_Orca-2.4.0",
              "12.5 report events record the change");
      }

      for (const char* kept : {"BambuStudio-01.04.00.00", "BambuStudio-02.07.01.62", "Snapmaker_Orca-2.3.0"}) {
        auto out = convert_project(model_with(metadata_of(kept)), kSettings, u1c::Json::object());
        check(out && contains(output_doc(out.value()).get_text("3D/3dmodel.model"), metadata_of(kept)) &&
                  !application_event(out.value().report),
              (std::string("12.6 recognised value kept: ") + kept).c_str());
      }

      const std::vector<std::pair<const char*, std::string>> replaced = {
          {"12.7 missing Application is added", ""},
          {"12.8 self-closing Application is replaced", "<metadata name=\"Application\"/>"},
          {"12.9 empty Application is replaced", metadata_of("")},
          {"12.10 leading whitespace is not recognised", metadata_of(" BambuStudio-02.07.01.62")},
          {"12.11 single-quoted name is found", "<metadata name='Application'>Other</metadata>"},
          {"12.12 commented Application is ignored",
           "<!-- <metadata name=\"Application\">BambuStudio-1</metadata> -->"},
      };
      for (const auto& [label, metadata] : replaced) {
        auto out = convert_project(model_with(metadata), kSettings, u1c::Json::object());
        bool once = false;
        if (out) {
          u1c::ThreemfDoc doc = output_doc(out.value());
          const std::string* model = doc.get_text("3D/3dmodel.model");
          size_t first = model->find(kTarget);
          once = first != std::string::npos && first < model->find("<resources>") &&
                 model->find("name=\"Application\"", first + kTarget.size()) == std::string::npos &&
                 model->find("name='Application'") == std::string::npos;
          if (std::string(label).find("commented") != std::string::npos) {
            first = model->find("<!-- <metadata");
            once = model->find(kTarget) != std::string::npos && first != std::string::npos;
          }
        }
        check(once, label);
      }

      const std::string kResourceOnly = kHead + kResources + "<build>" + kItem + "</build></model>";
      auto repeat = convert_project(kResourceOnly, kSettings, u1c::Json::object());
      if (repeat) {
        const std::vector<uint8_t>& bytes = repeat.value().data;
        u1c::conv::ThreemfRequest again;
        again.source_bytes = bytes;
        auto second = u1c::conv::threemf_to_3mf_buffer(again);
        check(second && !application_event(second.value().report), "12.13 own output is not rewritten again");
      } else {
        check(false, "12.13 own output is not rewritten again", repeat.error().message());
      }

      // Numbering still follows the source application, read before the rewrite
      u1c::Json rows = {{"filament_type", {"PLA", "PLA"}},
                        {"filament_colour", {"#111111", "#222222"}},
                        {"filament_settings_id", {"Generic PLA", "Generic PLA"}},
                        {"mixed_filament_definitions", "0,2,1,1,50;1,2,1,1,30"}};
      const std::string kFourthExtruder =
          "<config><object id=\"1\"><metadata key=\"extruder\" value=\"4\"/></object></config>";
      auto numbered = convert_project(model_with(metadata_of("Creality_Print V7")), kFourthExtruder, rows);
      check(numbered && contains(output_doc(numbered.value()).get_text("Metadata/model_settings.config"),
                                 "key=\"extruder\" value=\"3\""),
            "12.14 Creality numbering uses the source Application");
      rows["mixed_filament_definitions"] = "0,2,1,1,50,0,p0;1,2,1,1,30";
      rows["printer_model"] = "Snapmaker U1";
      rows["filament_colour_mode"] = u1c::Json::array({"single", "single"});
      const std::string kThirdExtruder =
          "<config><object id=\"1\"><metadata key=\"extruder\" value=\"3\"/></object></config>";
      for (const char* application : {"Snapmaker_Orca-2.4.0", "BambuStudio-2.3.6", "OrcaSlicer-2.4.2"}) {
        auto consistent = convert_project(model_with(metadata_of(application)), kThirdExtruder, rows);
        check(consistent &&
                  contains(output_doc(consistent.value()).get_text("Metadata/model_settings.config"),
                           "key=\"extruder\" value=\"3\"") &&
                  warned(consistent.value().report, "tokens conflict with source slicer"),
              "known source numbering overrides foreign tokens", application);
      }
      auto unknown = convert_project(model_with(""), kFourthExtruder, rows);
      check(unknown &&
                contains(output_doc(unknown.value()).get_text("Metadata/model_settings.config"),
                         "key=\"extruder\" value=\"3\"") &&
                warned(unknown.value().report, "numbering inferred from row tokens"),
            "unknown source retains token-based numbering fallback");
      auto upstream = convert_project(
          model_with(metadata_of("BambuStudio-02.06.00.51") + "<metadata name=\"OrcaSlicer\">2.4.2</metadata>"),
          kThirdExtruder, rows);
      check(upstream &&
                contains(output_doc(upstream.value()).get_text("Metadata/model_settings.config"),
                         "key=\"extruder\" value=\"3\"") &&
                warned(upstream.value().report, "tokens conflict with source slicer"),
            "upstream Orca on U1 uses shared classification during migration");
    }

    // ---- 11. per-object layer and brim files ------------------------------------------
    {
      const std::string kProfileEntry = "Metadata/layer_heights_profile.txt";
      const std::string kRangesEntry = "Metadata/layer_config_ranges.xml";
      const std::string kBrimEntry = "Metadata/brim_ear_points.txt";
      const std::string kCutEntry = "Metadata/cut_information.xml";
      const std::string kProfile =
          "layer_heights_profile_format_version=2\nobject_id=1|0;0.2;5;0.16;8;0.16;10;0.2\n";
      const std::string kBrim = "brim_points_format_version=0\nobject_id=1|1 2 0 3 4 5 0 3\n";
      auto ranges_with = [](const std::string& options) {
        return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<objects><object id=\"1\">"
               "<range min_z=\"0\" max_z=\"5\">" + options + "</range></object></objects>\n";
      };
      auto option = [](const std::string& key, const std::string& value) {
        return "<option opt_key=\"" + key + "\">" + value + "</option>";
      };
      auto entry_of = [&](const u1c::conv::ThreemfBuffer& out, const std::string& name) {
        u1c::ThreemfDoc doc = output_doc(out);
        const std::string* text = doc.get_text(name);
        return text ? std::optional<std::string>(*text) : std::nullopt;
      };
      const std::string kModel = painted_model("4");

      auto absent = convert_project(kModel, kSettings, u1c::Json::object());
      check(absent && !entry_of(absent.value(), kProfileEntry) && !entry_of(absent.value(), kRangesEntry) &&
                !entry_of(absent.value(), kBrimEntry),
            "11.1 absent files stay absent");

      auto valid = convert_project(kModel, kSettings, u1c::Json::object(),
                                   {{kProfileEntry, kProfile},
                                    {kBrimEntry, kBrim},
                                    {kRangesEntry, ranges_with(option("layer_height", "0.1") + option("wall_loops", "5"))}});
      check(valid.has_value(), "11.2 valid files convert", valid ? "" : valid.error().message());
      if (valid) {
        check(entry_of(valid.value(), kProfileEntry) == kProfile, "11.3 layer height profile carried verbatim");
        check(entry_of(valid.value(), kBrimEntry) == kBrim, "11.4 brim ears carried verbatim");
        check(entry_of(valid.value(), kRangesEntry) ==
                  ranges_with(option("layer_height", "0.1") + option("wall_loops", "5")),
              "11.5 clean height ranges carried verbatim");
        check(!warned(valid.value().report, "layer heights") && !warned(valid.value().report, "dropped"),
              "11.6 valid files do not warn");
      }

      const std::string kCut =
          "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<objects><object id=\"1\">"
          "<cut_id id=\"7\" check_sum=\"1\" connectors_cnt=\"1\"/><connectors>"
          "<connector volume_id=\"0\" type=\"1\" r_tolerance=\"0.1\" h_tolerance=\"0.2\"/></connectors>"
          "</object></objects>\n";
      auto cut = convert_project(kModel, kSettings, u1c::Json::object(), {{kCutEntry, kCut}});
      check(cut && entry_of(cut.value(), kCutEntry) == kCut && !warned(cut.value().report, "malformed"),
            "11.31 cut information carried verbatim");

      const std::string tall = "object_id=1|0;0.5;5;0.5;10;0.2";
      auto limits = convert_project(kModel, kSettings, u1c::Json::object(),
                                    {{kProfileEntry, tall},
                                     {kRangesEntry, ranges_with(option("layer_height", "0.01"))}});
      check(limits && warned(limits.value().report, "2 layer heights in the variable layer height profile"),
            "11.7 profile heights outside the printer's limits warn");
      check(limits && warned(limits.value().report, "1 layer heights in height range modifiers"),
            "11.8 range height outside the printer's limits warns");
      check(limits && entry_of(limits.value(), kProfileEntry) == tall, "11.9 out-of-limit profile is still carried");

      auto dropped = convert_project(
          kModel, kSettings, kFourSlots,
          {{kRangesEntry,
            ranges_with(option("extruder", "2") + option("bbl_only_key", "1") + option("nozzle", "0.4") +
                        option("sparse_infill_anchor", "400%") + option("wall_generator", "bogus") +
                        option("ensure_vertical_shell_thickness", "enabled") + option("wall_loops", "5"))}});
      check(dropped.has_value(), "11.10 filtered ranges convert", dropped ? "" : dropped.error().message());
      if (dropped) {
        const std::string text = entry_of(dropped.value(), kRangesEntry).value_or("");
        check(text.find(option("extruder", "4")) != std::string::npos, "11.11 range extruder follows mixing", text);
        check(text.find("bbl_only_key") == std::string::npos && text.find("\"nozzle\"") == std::string::npos,
              "11.12 unknown and slot keys are removed", text);
        check(text.find(option("infill_anchor", "400%")) != std::string::npos, "11.13 aliased key is renamed", text);
        check(text.find("wall_generator") == std::string::npos, "11.14 illegal enum value is removed", text);
        check(text.find(option("ensure_vertical_shell_thickness", "ensure_all")) != std::string::npos,
              "11.15 enum value is translated", text);
        check(text.find(option("wall_loops", "5")) != std::string::npos, "11.16 supported option is kept", text);
        check(warned(dropped.value().report, "bbl_only_key, nozzle, wall_generator"),
              "11.17 dropped keys are named in a warning");
      }

      const std::vector<std::pair<const char*, std::vector<std::pair<std::string, std::string>>>> malformed = {
          {"11.18 odd profile value count is dropped", {{kProfileEntry, "object_id=1|0;0.2;5;0.2;10"}}},
          {"11.19 short profile is dropped", {{kProfileEntry, "object_id=1|0;0.2;5;0.2"}}},
          {"11.20 zero object id is dropped", {{kProfileEntry, "object_id=0|0;0.2;5;0.2;10;0.2"}}},
          {"11.21 repeated object id is dropped",
           {{kProfileEntry, "object_id=1|0;0.2;5;0.2;10;0.2\nobject_id=1|0;0.2;5;0.2;10;0.2"}}},
          {"11.22 non-finite profile value is dropped", {{kProfileEntry, "object_id=1|0;nan;5;0.2;10;0.2"}}},
          {"11.23 partial brim point is dropped", {{kBrimEntry, "object_id=1|1 2 0"}}},
          {"11.24 broken range XML is dropped", {{kRangesEntry, "<objects><object"}}},
          {"11.25 range without max_z is dropped", {{kRangesEntry, "<objects><object id=\"1\"><range min_z=\"0\"/></object></objects>"}}},
          {"11.26 broken cut XML is dropped", {{kCutEntry, "<objects><object"}}},
          {"11.27 cut_id without check_sum is dropped",
           {{kCutEntry, "<objects><object id=\"1\"><cut_id id=\"0\" connectors_cnt=\"0\"/></object></objects>"}}},
          {"11.28 negative cut_id is dropped",
           {{kCutEntry, "<objects><object id=\"1\"><cut_id id=\"-1\" check_sum=\"1\" connectors_cnt=\"0\"/></object></objects>"}}},
          {"11.29 repeated cut object is dropped",
           {{kCutEntry, "<objects><object id=\"1\"/><object id=\"1\"/></objects>"}}},
          {"11.30 connector without tolerance is dropped",
           {{kCutEntry,
             "<objects><object id=\"1\"><connectors><connector volume_id=\"0\" type=\"0\" r_tolerance=\"0.1\"/>"
             "</connectors></object></objects>"}}},
      };
      for (const auto& [label, files] : malformed) {
        auto out = convert_project(kModel, kSettings, u1c::Json::object(), files);
        check(out && !entry_of(out.value(), files[0].first) && warned(out.value().report, "malformed"), label);
      }
    }
  }

  if (g_failed) {
    std::printf("\n%d FAILED\n", g_failed);
    return 2;
  }
  std::printf("\nall passed\n");
  return 0;
}
