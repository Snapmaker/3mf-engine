// u1c public JSON type — the whole kernel standardizes on ordered_json
// (insertion-ordered keys).
//
// Depends on the vendored nlohmann/json.hpp (single header, header-only), distributed
// together with the public headers; consumers must add native/third_party/nlohmann to
// their include path (see native/BUILD.md).
#pragma once

#include <nlohmann/json.hpp>

namespace u1c {

using Json = nlohmann::ordered_json;

}  // namespace u1c
