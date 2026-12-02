// 3mf(zip) full extraction → in-memory entry table → full repack.
#pragma once

#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"
#include "u1c/threemf_document.hpp"

namespace u1c {

// Entry name constants
inline constexpr const char* PROJECT_SETTINGS = "Metadata/project_settings.config";
inline constexpr const char* MODEL_SETTINGS = "Metadata/model_settings.config";
inline constexpr const char* SLICE_INFO = "Metadata/slice_info.config";
inline constexpr const char* SPACE_INFO = "Metadata/space_info.json";
inline constexpr const char* MODEL = "3D/3dmodel.model";

/** @brief File-backed 3MF reader that decompresses entries on demand. */
class ThreemfZipReader {
 public:
  /** @return An open reader with a validated ZIP directory and unique entry names. */
  static Result<ThreemfZipReader> open(const std::string& path);
  ThreemfZipReader(ThreemfZipReader&&) noexcept;
  ~ThreemfZipReader();

  bool has(const std::string& name) const;
  /** @return The decompressed payload of one indexed entry. */
  Result<std::string> read(const std::string& name) const;

 private:
  struct State;
  explicit ThreemfZipReader(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

class ThreemfDoc {
 public:
  // Ordered entry table with dictionary semantics (insertion order = zip entry order)
  std::vector<std::pair<std::string, std::string>> entries;

  // Fully unpacks and reads, without validating project_settings (entry point
  // for generic 3MF/model-only packages; failure messages come from the same
  // source as load). load = load_raw + editable-project gate.
  static Result<ThreemfDoc> load_raw(const std::string& path);
  // In-memory variant; failure messages carry no path (no path context).
  static Result<ThreemfDoc> load_raw(const uint8_t* data, size_t size);
  static Result<ThreemfDoc> load(const std::string& path);  // failure → err (Threemf/Io)
  // In-memory pack: the 3mf archive byte stream (the data of the public
  // delivery form conv::ThreemfBuffer is exactly this)
  Result<std::vector<uint8_t>> pack() const;  // failure → err (Io)
  Result<void> save(const std::string& path) const;  // pack + mkdir parents + write file; failure → err (Io)

  /** @return Owned entries in packing order, using the same path filter as pack(). */
  conv::ThreemfEntries release_entries() &&;

  bool has(const std::string& name) const;
  const std::string* get_text(const std::string& name) const;  // absent → nullptr
  void set_text(std::string name, std::string data);
  void set_json(std::string name, const Json& value);          // json.dumps(indent=2)
  void remove(const std::string& name);

  Result<Json> get_json(const std::string& name) const;  // failure → err (Threemf): missing / not valid JSON
};

/** @brief Synchronous output destination; referenced buffers must outlive write(). */
class ThreemfOutput {
 public:
  explicit ThreemfOutput(std::string path) : target_(std::move(path)) {}
  explicit ThreemfOutput(std::vector<uint8_t>& bytes) : target_(&bytes) {}
  explicit ThreemfOutput(conv::ThreemfEntries& entries) : target_(&entries) {}

  /** @return Report output label without creating an output file. */
  std::string label() const;
  /** @return Delivery status; document output transfers payloads without ZIP packing. */
  Result<void> write(ThreemfDoc&& doc) const;

 private:
  std::variant<std::string, std::vector<uint8_t>*, conv::ThreemfEntries*> target_;
};

}  // namespace u1c
