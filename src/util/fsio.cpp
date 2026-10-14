#include "util/fsio.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <vector>

#ifdef _WIN32
#include "util/text.h"
#endif

namespace u1c::fsio {

namespace fs = std::filesystem;

namespace {

// ── 平台路径层：Windows 走宽字符（非 ASCII 路径正确），非 Windows
//（Emscripten/POSIX）窄字节即 UTF-8 原生编码，直用 ──────────────────────
#ifdef _WIN32

fs::path to_path(const std::string& u8) { return fs::path(text::utf8_to_wide(u8)); }

std::string path_name(const fs::path& p) {  // 文件名 → UTF-8
  return text::wide_to_utf8(p.filename().generic_wstring());
}

FILE* open_file(const std::string& u8, bool write) {
  const std::wstring w = text::utf8_to_wide(u8);
  return _wfopen(w.c_str(), write ? L"wb" : L"rb");
}

#else

fs::path to_path(const std::string& u8) { return fs::path(u8); }
std::string path_name(const fs::path& p) { return p.filename().string(); }
FILE* open_file(const std::string& u8, bool write) {
  return std::fopen(u8.c_str(), write ? "wb" : "rb");
}

#endif

}  // namespace

bool exists(const std::string& utf8_path) {
  std::error_code ec;
  return fs::exists(to_path(utf8_path), ec);
}

bool is_dir(const std::string& utf8_path) {
  std::error_code ec;
  return fs::is_directory(to_path(utf8_path), ec);
}

bool read_file(const std::string& utf8_path, std::string& out) {
  FILE* f = open_file(utf8_path, false);
  if (!f) return false;
  std::string data;
  char buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, n);
  bool ok = !std::ferror(f);
  std::fclose(f);
  if (!ok) return false;
  out = std::move(data);
  return true;
}

bool read_file(const std::string& utf8_path, std::vector<uint8_t>& out) {
  FILE* f = open_file(utf8_path, false);
  if (!f) return false;
  std::vector<uint8_t> data;
  // 先取文件大小一次性 resize（免 append 增长期的 realloc 峰值）
  if (std::fseek(f, 0, SEEK_END) == 0) {
    long size = std::ftell(f);
    if (size > 0) data.resize(static_cast<size_t>(size));
    std::rewind(f);
  }
  char buf[65536];
  size_t off = 0;
  size_t n;
  // 预定大小内直读；文件比预定短则截齐，超出（或未取到大小）走 buf 分块补
  while (off < data.size() &&
         (n = std::fread(data.data() + off, 1, data.size() - off, f)) > 0)
    off += n;
  if (off < data.size()) data.resize(off);
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
    data.insert(data.end(), buf, buf + n);
  bool ok = !std::ferror(f);
  std::fclose(f);
  if (!ok) return false;
  out = std::move(data);
  return true;
}

bool write_file(const std::string& utf8_path, std::string_view data) {
  FILE* f = open_file(utf8_path, true);
  if (!f) return false;
  bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
  ok = std::fflush(f) == 0 && ok;
  std::fclose(f);
  return ok;
}

bool make_dirs(const std::string& utf8_path) {
  std::error_code ec;
  fs::path p = to_path(utf8_path);
  if (fs::exists(p, ec)) return true;
  return fs::create_directories(p, ec) || (!ec && fs::exists(p));
}

std::vector<std::string> list_json_stems(const std::string& utf8_dir) {
  std::vector<std::string> names;  // 排序键用完整文件名
  std::error_code ec;
  fs::path dir = to_path(utf8_dir);
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    if (it->path().extension() != ".json") continue;  // ASCII 字面量，宽窄通吃
    names.push_back(path_name(it->path()));
  }
  // 按完整文件名排序（同目录前缀 → 即按 str(path) 序）；不能按 stem 排：
  // 「A」与「A copy」的文件名序（'.json' vs ' 前缀'）与 stem 序不同
  std::sort(names.begin(), names.end());
  std::vector<std::string> stems;
  stems.reserve(names.size());
  for (const auto& n : names) stems.push_back(n.substr(0, n.size() - 5));
  return stems;
}

}  // namespace u1c::fsio
