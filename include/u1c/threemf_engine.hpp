// u1c C++ delivery interface for dynamic-loading hosts: one extern "C"
// factory (resolved via GetProcAddress) returns the ThreemfEngine vtable, so
// C++ hosts call the kernel with native std::string/Result instead of the
// cabi C ABI's JSON-in/char*-out marshaling. Compiled into 3mf_engine.dll
// beside the cabi shim; CONVERT one-shot surface only.
//
// ABI boundary: std::string/Result cross the DLL edge by value — host and
// DLL must share one toolset and CRT (both are built in one tree). Options
// and report stay serialized JSON strings, so no vendored-Json layout
// crosses the edge and hosts never need this repo's nlohmann.
// Document methods extend the vtable: rebuild and deploy the host and DLL together.
// The unchanged factory symbol alone does not detect an older interface.
#pragma once

#include <string>

#include "u1c/converters.hpp"
#include "u1c/result.hpp"

namespace u1c {

/** @brief Owned uncompressed entries and a serialized report for DLL hosts. */
struct ThreemfDocumentResult {
  std::string report_json;
  conv::ThreemfEntries entries;
};

/** @brief Vtable interface over the 3MF→3MF capability; the instance is DLL-owned static storage. */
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

  /** @return Owned uncompressed entries and serialized report; requires a DLL built with this interface. */
  virtual Result<ThreemfDocumentResult> threemf_to_document(const std::string& source_path,
                                                            const std::string& options_json = "") = 0;

 protected:
  ~ThreemfEngine() = default;  // DLL-owned instance; never deleted through this interface
};

}  // namespace u1c

// The one symbol a host resolves by name (LoadLibrary + GetProcAddress);
// every further call goes through the vtable.
extern "C"
#if defined(_WIN32) && defined(_3mf_engine_EXPORTS)
__declspec(dllexport)
#endif
u1c::ThreemfEngine* u1c_make_threemf_engine();
