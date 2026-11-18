#include "base/threemf.h"

#include <cstring>
#include <unordered_map>

#include <miniz.h>

#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/fsio.h"
#include "util/text.h"

namespace u1c {

struct ThreemfZipReader::State {
  mz_zip_archive zip{};
  std::unique_ptr<std::FILE, decltype(&std::fclose)> file{nullptr, std::fclose};
  std::unordered_map<std::string, mz_uint> entries;
  std::string path;

  ~State() {
    if (zip.m_pState) {
      mz_zip_reader_end(&zip);
    }
  }
};

ThreemfZipReader::ThreemfZipReader(std::unique_ptr<State> state) : state_(std::move(state)) {}
ThreemfZipReader::ThreemfZipReader(ThreemfZipReader&&) noexcept = default;
ThreemfZipReader::~ThreemfZipReader() = default;

Result<ThreemfZipReader> ThreemfZipReader::open(const std::string& path) {
  const std::string label = text::py_path_str(path);
  if (!fsio::exists(path)) {
    return fail(ErrorCode::InputFileNotFound, "file not found: " + label);
  }
  auto state = std::make_unique<State>();
  state->path = label;
  state->file.reset(fsio::open_read(path));
  if (!state->file || fsio::is_dir(path)) {
    return fail(ErrorCode::InputReadFailed, "unable to read file: " + label);
  }
  if (!mz_zip_reader_init_cfile(&state->zip, state->file.get(), 0, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY)) {
    return fail(ErrorCode::Invalid3mfArchive, "not a valid 3mf/zip: " + label);
  }
  const mz_uint count = mz_zip_reader_get_num_files(&state->zip);
  for (mz_uint i = 0; i < count; ++i) {
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&state->zip, i, &stat)) {
      return fail(ErrorCode::Invalid3mfArchive, "not a valid 3mf/zip: " + label);
    }
    if (!stat.m_is_directory && !state->entries.emplace(stat.m_filename, i).second) {
      return fail(ErrorCode::Duplicate3mfEntry,
                  "duplicate zip entry: " + std::string(stat.m_filename) + " in " + label);
    }
  }
  return ThreemfZipReader(std::move(state));
}

bool ThreemfZipReader::has(const std::string& name) const { return state_->entries.count(name) != 0; }

Result<std::string> ThreemfZipReader::read(const std::string& name) const {
  const auto entry = state_->entries.find(name);
  if (entry == state_->entries.end()) {
    return fail(ErrorCode::Required3mfEntryMissing, "entry missing: " + name);
  }
  size_t size = 0;
  std::unique_ptr<void, decltype(&mz_free)> data{mz_zip_reader_extract_to_heap(&state_->zip, entry->second, &size, 0),
                                                 mz_free};
  if (!data) {
    return fail(ErrorCode::Invalid3mfArchive, "not a valid 3mf/zip: " + state_->path);
  }
  return std::string(static_cast<const char*>(data.get()), size);
}

bool ThreemfDoc::has(const std::string& name) const {
  for (const auto& e : entries)
    if (e.first == name) return true;
  return false;
}

const std::string* ThreemfDoc::get_text(const std::string& name) const {
  for (const auto& e : entries)
    if (e.first == name) return &e.second;
  return nullptr;
}

void ThreemfDoc::set_text(std::string name, std::string data) {
  for (auto& e : entries) {
    if (e.first == name) {  // dict semantics: same name overwrites the value in place, position unchanged
      e.second = std::move(data);
      return;
    }
  }
  entries.emplace_back(std::move(name), std::move(data));
}

void ThreemfDoc::set_json(std::string name, const Json& value) {
  set_text(std::move(name), fmt::json_dump_py(value));
}

void ThreemfDoc::remove(const std::string& name) {
  for (auto it = entries.begin(); it != entries.end(); ++it) {
    if (it->first == name) { entries.erase(it); return; }
  }
}

Result<Json> ThreemfDoc::get_json(const std::string& name) const {
  const std::string* text = get_text(name);
  if (!text) {
    return fail(u1c::ErrorCode::Required3mfEntryMissing, "entry missing: " + name);
  }
  try {
    return Json::parse(*text);
  } catch (const Json::exception&) {
    return fail(u1c::ErrorCode::MalformedInput, "entry " + name + " is not valid JSON");
  }
}

namespace {

/** @return Whether the entry passes the existing output archive path filter. */
bool output_entry_allowed(const std::string& name) {
  if (!name.empty() && name[0] == '/') {
    return false;
  }
  size_t seg = 0;
  for (size_t i = 0; i <= name.size(); ++i) {
    const char c = i < name.size() ? name[i] : '/';
    if (c == '/' || c == '\\') {
      if (i - seg == 2 && name.compare(seg, 2, "..") == 0) {
        return false;
      }
      seg = i + 1;
    }
  }
  return true;
}

// Shared body of load_raw's two overloads; non-empty label = the source path,
// carried by failure messages (empty = in-memory source, no path context)
Result<ThreemfDoc> extract_zip(const char* bytes, size_t size, const std::string& label) {
  const std::string at = label.empty() ? std::string() : ": " + text::py_path_str(label);
  mz_zip_archive zip{};
  ThreemfDoc doc;
  if (!mz_zip_reader_init_mem(&zip, bytes, size, 0)) {
    return fail(u1c::ErrorCode::Invalid3mfArchive, "not a valid 3mf/zip" + at);
  }
  mz_uint count = mz_zip_reader_get_num_files(&zip);
  for (mz_uint i = 0; i < count; ++i) {
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&zip, i, &stat)) {
      mz_zip_reader_end(&zip);
      return fail(u1c::ErrorCode::Invalid3mfArchive, "not a valid 3mf/zip" + at);
    }
    if (stat.m_is_directory) continue;
    size_t esize = 0;
    void* data = mz_zip_reader_extract_to_heap(&zip, i, &esize, 0);
    if (!data) {
      mz_zip_reader_end(&zip);
      return fail(u1c::ErrorCode::Invalid3mfArchive, "not a valid 3mf/zip" + at);
    }
    std::string name(stat.m_filename);
    if (doc.has(name)) {  // duplicate entries are not silently shadowed — a round trip would alter file content with no diagnostic
      mz_zip_reader_end(&zip);
      mz_free(data);
      return fail(u1c::ErrorCode::Duplicate3mfEntry,
                  "duplicate zip entry: " + name + (label.empty() ? std::string() : " in " + text::py_path_str(label)));
    }
    doc.set_text(std::move(name), std::string(static_cast<const char*>(data), esize));
    mz_free(data);
  }
  mz_zip_reader_end(&zip);
  return doc;
}

}  // namespace

Result<ThreemfDoc> ThreemfDoc::load_raw(const std::string& path) {
  if (!fsio::exists(path)) {
    return fail(u1c::ErrorCode::InputFileNotFound, "file not found: " + text::py_path_str(path));
  }
  std::string bytes;
  if (!fsio::read_file(path, bytes)) {
    return fail(u1c::ErrorCode::InputReadFailed, "unable to read file: " + text::py_path_str(path));
  }
  return extract_zip(bytes.data(), bytes.size(), path);
}

Result<ThreemfDoc> ThreemfDoc::load_raw(const uint8_t* data, size_t size) {
  return extract_zip(reinterpret_cast<const char*>(data), size, std::string());
}

Result<ThreemfDoc> ThreemfDoc::load(const std::string& path) {
  Result<ThreemfDoc> doc = load_raw(path);
  if (!doc) return fail(doc.error());
  if (!doc.value().has(PROJECT_SETTINGS)) {
    return fail(u1c::ErrorCode::Required3mfEntryMissing,
                std::string(PROJECT_SETTINGS) + " missing — not an editable project 3mf");
  }
  return doc;
}

// In-memory pack: the zip-assembly step ahead of save (same entry order /
// same compression level; the on-disk version is this artifact written to a
// file). pack failure messages no longer carry a path (no path context;
// save-side write failures still carry the full path).
Result<std::vector<uint8_t>> ThreemfDoc::pack() const {
  mz_zip_archive zip{};
  if (!mz_zip_writer_init_heap(&zip, 0, 0)) {
    return fail(u1c::ErrorCode::ArchiveCreationFailed, "zip writer init failed");
  }
  bool ok = true;
  for (const auto& [name, data] : entries) {
    if (!output_entry_allowed(name)) {
      continue;
    }
    if (!mz_zip_writer_add_mem(&zip, name.c_str(), data.data(), data.size(),
                               static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION))) {
      ok = false;
      break;
    }
  }
  size_t out_size = 0;
  void* out = nullptr;
  bool finalized = ok && mz_zip_writer_finalize_heap_archive(&zip, &out, &out_size) != 0;
  mz_zip_writer_end(&zip);
  if (!finalized || !out) {
    return fail(u1c::ErrorCode::ArchiveCreationFailed, "zip pack failed");
  }
  std::vector<uint8_t> bytes(out_size);
  std::memcpy(bytes.data(), out, out_size);
  mz_free(out);
  return bytes;
}

Result<void> ThreemfDoc::save(const std::string& path) const {
  // mkdir parents (failures ignored; reported uniformly at write time)
  auto slash = path.find_last_of("/\\");
  if (slash != std::string::npos && slash > 0) fsio::make_dirs(path.substr(0, slash));
  Result<std::vector<uint8_t>> packed = pack();
  if (!packed) return fail(packed.error());
  bool written = fsio::write_file(
      path, std::string_view(reinterpret_cast<const char*>(packed.value().data()),
                             packed.value().size()));
  if (!written) {
    return fail(u1c::ErrorCode::OutputWriteFailed, "unable to write file: " + text::py_path_str(path));
  }
  return {};
}

conv::ThreemfEntries ThreemfDoc::release_entries() && {
  conv::ThreemfEntries result;
  result.reserve(entries.size());
  for (auto& [name, data] : entries) {
    if (output_entry_allowed(name)) {
      result.push_back({std::move(name), std::move(data)});
    }
  }
  return result;
}

std::string ThreemfOutput::label() const {
  const auto* path = std::get_if<std::string>(&target_);
  return path ? *path : "<memory>";
}

Result<void> ThreemfOutput::write(ThreemfDoc&& doc) const {
  if (const auto* path = std::get_if<std::string>(&target_)) {
    return doc.save(*path);
  }
  if (const auto* entries = std::get_if<conv::ThreemfEntries*>(&target_)) {
    **entries = std::move(doc).release_entries();
    return {};
  }
  auto packed = doc.pack();
  if (!packed) {
    return fail(packed.error());
  }
  *std::get<std::vector<uint8_t>*>(target_) = std::move(packed.value());
  return {};
}

}  // namespace u1c
