// File IO (internal) — all inputs are UTF-8; internally Windows goes through
// wide-character paths, while non-Windows (Emscripten/POSIX) narrow bytes are
// the native UTF-8 encoding (see the platform layer in fsio.cpp).
#pragma once

#include <cstdio>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace u1c::fsio {

bool exists(const std::string& utf8_path);
bool is_dir(const std::string& utf8_path);

/** @return A binary input stream owned by the caller, or nullptr on failure. */
std::FILE* open_read(const std::string& utf8_path);

// Reads the whole file as bytes; returns false on failure
bool read_file(const std::string& utf8_path, std::string& out);
// Same as above, reading directly into a vector (no temporary string intermediate)
bool read_file(const std::string& utf8_path, std::vector<uint8_t>& out);
// Writes the whole file (truncating); the parent directory must already exist
bool write_file(const std::string& utf8_path, std::string_view data);

// mkdir -p
bool make_dirs(const std::string& utf8_path);

// Returns the stems (filenames without extension) of *.json in a directory,
// in lexicographic order
std::vector<std::string> list_json_stems(const std::string& utf8_dir);

}  // namespace u1c::fsio
