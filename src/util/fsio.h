// 文件 IO（internal）—— 入参一律 UTF-8；Windows 内部走宽字符路径，非
// Windows（Emscripten/POSIX）窄字节即 UTF-8 原生编码（见 fsio.cpp 平台层）。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace u1c::fsio {

bool exists(const std::string& utf8_path);
bool is_dir(const std::string& utf8_path);

// 读全文件字节；失败返回 false
bool read_file(const std::string& utf8_path, std::string& out);
// 同上，直读 vector（免 string 中转的临时拷贝）
bool read_file(const std::string& utf8_path, std::vector<uint8_t>& out);
// 写全文件字节（截断）；父目录需已存在
bool write_file(const std::string& utf8_path, std::string_view data);

// mkdir -p
bool make_dirs(const std::string& utf8_path);

// 目录下 *.json 的文件名（不含扩展名的 stem）按字典序返回
std::vector<std::string> list_json_stems(const std::string& utf8_dir);

}  // namespace u1c::fsio
