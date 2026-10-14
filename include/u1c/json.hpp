// u1c 公开 JSON 类型 —— 全内核统一 ordered_json（插入序保键）。
//
// 依赖 vendored 的 nlohmann/json.hpp（单头、header-only），随公开头一并分发；
// 使用方需将 native/third_party/nlohmann 加入 include path（见 native/BUILD.md）。
#pragma once

#include <nlohmann/json.hpp>

namespace u1c {

using Json = nlohmann::ordered_json;

}  // namespace u1c
