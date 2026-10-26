// GLB texture image decoding: in-memory PNG/JPEG -> RGB8 via the vendored
// stb_image v2.30 (third_party/stb_image, public domain / MIT). Part of the
// u1c_conv_glb front end (texture face painting).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace u1c::conv::detail {

struct DecodedImage {
  int w = 0;
  int h = 0;
  std::vector<uint8_t> rgb;  // tightly packed 3*w*h
};

/**
 * Decode image bytes to RGB8. Header pre-check enforces the pixel cap before
 * the bulk decode allocates.
 * @param p,n image bytes (a GLB buffer view slice)
 * @param why optional failure reason (stb message / size-cap note)
 * @return DecodedImage; nullopt on undecodable input or over the cap
 */
std::optional<DecodedImage> decode_image_rgb(const uint8_t* p, size_t n, std::string* why);

}  // namespace u1c::conv::detail
