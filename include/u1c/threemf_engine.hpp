// Native shared-library interface: a C factory returns the ThreemfEngine vtable.
// Hosts resolve the factory with GetProcAddress or dlsym.
// Host and library must share the compiler, C++ standard-library ABI and runtime.
// Error carries a typed code and message; rebuild both sides after changing its layout.
// Rebuild and deploy host and library together.
#pragma once

#include <string>
#include <string_view>

#include "u1c/converters.hpp"
#include "u1c/export.hpp"
#include "u1c/result.hpp"

namespace u1c {

/** @brief Owned uncompressed entries and a serialized report for native hosts. */
struct ThreemfDocumentResult {
  std::string report_json;
  conv::ThreemfEntries entries;
};

/** @brief Vtable interface over the 3MF→3MF capability; the instance is library-owned static storage. */
struct ThreemfEngine {
  /** @brief Kernel semantic version, e.g. "0.1.0". */
  virtual std::string version() const = 0;

  /** @brief Same contract as u1c::init; empty asset_root fails with InvalidArgument. */
  virtual Result<void> init(const std::string& asset_root, const std::string& presets_dir = "") = 0;

  /** @brief Same as u1c::conv::probe_3mf; needs no init. */
  virtual Result<conv::ThreemfProbe> probe_3mf(const std::string& path) = 0;

  /** @brief Same as u1c::conv::threemf_to_3mf; options_json is serialized
   *  ThreemfRequest.options (empty = none), the success value is the
   *  serialized report (indent=2). */
  virtual Result<std::string> threemf_to_3mf(const std::string& source_path,
                                             const std::string& out_path = "",
                                             const std::string& options_json = "") = 0;

  /** @return Owned uncompressed entries and serialized report; requires a library built with this interface. */
  virtual Result<ThreemfDocumentResult> threemf_to_document(const std::string& source_path,
                                                            const std::string& options_json = "") = 0;

  /** @return Analyzed state for one project. Source views must outlive this call only. */
  virtual Result<conv::EntryConversionPlan> prepare_entry_conversion(const conv::ProjectInput& source,
                                                                     const std::string& options_json = "") = 0;

  /** @return Edit for the supplied model settings, when present in the source project. */
  virtual Result<conv::EntryEdit> convert_model_settings(std::string_view source,
                                                         const conv::EntryConversionPlan& plan) = 0;

  /** @return Source metadata from already-read project entries. Requires no init. */
  virtual Result<conv::ThreemfProbe> probe_project(std::string_view root_model, std::string_view project_settings) = 0;

  /** @return Edit for one layer, brim, or cut metadata entry. */
  virtual Result<conv::EntryEdit> convert_project_metadata(conv::EntryView source,
                                                           const conv::EntryConversionPlan& plan) = 0;

  /** @return Project settings edit with applied process keys and serialized conversion details. */
  virtual Result<conv::ProjectSettingsEdit> convert_project_settings_with_process(
      std::string_view source, const conv::EntryConversionPlan& plan) = 0;

  /** @return Recognized model Application metadata. */
  virtual Result<std::string> entry_application(const conv::EntryConversionPlan& plan) = 0;
  /** @return Completed plan and offsets from exact host geometry summaries. */
  virtual Result<conv::PlacedEntryPlan> finish_entry_geometry(const std::vector<conv::InstanceBounds>& instances,
                                                              const conv::EntryConversionPlan& plan) = 0;

 protected:
  ~ThreemfEngine() = default;  // Library-owned instance; never deleted through this interface
};

}  // namespace u1c

/** @return A library-owned engine; all subsequent calls use its vtable. */
extern "C" U1C_API u1c::ThreemfEngine* U1C_CALL u1c_make_threemf_engine();
