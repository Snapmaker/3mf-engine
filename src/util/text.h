// 文本与 Windows 路径编码工具（internal）。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace u1c::text {

// UTF-8 → UTF-16（Windows 文件 IO / Win32 API 用；非 Windows 编译期保留声明、
// 实现为空 stub——窄字节即 UTF-8 原生，无调用者）
std::wstring utf8_to_wide(std::string_view s);

// UTF-16 → UTF-8
std::string wide_to_utf8(std::wstring_view w);

// Windows 下 str(Path(p)) 的显示形态：'/'→'\'，空段与 '.' 段丢弃
// （仅消息格式化，不影响实际文件访问）
std::string py_path_str(std::string_view p);

// bytes.decode("utf-8", errors="replace") 语义：非法序列 → U+FFFD
std::string utf8_sanitize(std::string_view s);

// Python str.isspace 空白集（ASCII，与 locale 无关）
bool is_py_ws(char c);

// Python str.isspace() 的码点集（自 util/html 迁入；含 Unicode 空白）
bool py_isspace_cp(uint32_t cp);

// str.strip() 语义（码点级：两端剥 py_isspace_cp，NBSP 等亦剥）
std::string py_strip(std::string_view s);

// str.lower() 的 ASCII 域（预设/类型名均为 ASCII，高位字节不动）
std::string py_lower_ascii(std::string_view s);

// str.split()（无参：任意空白分段、丢空段）
std::vector<std::string> py_split(std::string_view s);

// 路径目录段：'/' 与 '\' 均认；无分隔符 → "."
std::string dirname_of(std::string_view path);

// 分隔符拼接
std::string join(const char* sep, const std::vector<std::string>& parts);

}  // namespace u1c::text
