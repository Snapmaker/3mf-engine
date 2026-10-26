// stb_image implementation TU: only the PNG and JPEG decode paths are
// compiled in (STBI_ONLY_*); every other format is compiled out, and with
// STBI_NO_STDIO the FILE* face disappears too (memory input only).
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <stb_image/stb_image.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "converters/glb/image.h"

namespace u1c::conv::detail {

namespace {
// 64M pixels: bounds the transient decode (~3x w*h bytes) for hostile inputs
constexpr long long kMaxPixels = 64LL * 1024 * 1024;
}  // namespace

std::optional<DecodedImage> decode_image_rgb(const uint8_t* p, size_t n,
                                             std::string* why) {
  auto fail_out = [&why](const char* reason) {
    if (why) *why = reason;
    return std::optional<DecodedImage>{};
  };
  if (n == 0 || n > static_cast<size_t>(INT32_MAX)) return fail_out("empty or oversized image data");
  int w = 0, h = 0, comp = 0;
  if (stbi_info_from_memory(p, static_cast<int>(n), &w, &h, &comp) == 0)
    return fail_out("not a decodable PNG/JPEG image");
  if (static_cast<long long>(w) * h > kMaxPixels) return fail_out("image exceeds the 64M pixel cap");
  stbi_uc* data = stbi_load_from_memory(p, static_cast<int>(n), &w, &h, &comp, 3);
  if (!data) return fail_out(stbi_failure_reason() ? stbi_failure_reason() : "decode failed");
  DecodedImage out;
  out.w = w;
  out.h = h;
  out.rgb.assign(data, data + static_cast<size_t>(3) * w * h);
  stbi_image_free(data);
  return out;
}

}  // namespace u1c::conv::detail
