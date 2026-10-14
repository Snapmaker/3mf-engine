// u1c 版本查询。
#pragma once

#include <string>

namespace u1c {

// 返回语义化版本串，如 "0.1.0"（与 CMake project VERSION 同步）。
std::string version();

}  // namespace u1c
