#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace u1c::conv::detail {

// One decoded texture ready for sampling. wrap_s/wrap_t are glTF constants
// (10497 REPEAT / 33648 MIRRORED_REPEAT / 33071 CLAMP_TO_EDGE).
struct TexSampler {
  int wrap_s = 10497;
  int wrap_t = 10497;
  int w = 0;
  int h = 0;
  const uint8_t* rgb = nullptr;      // 3*w*h (DecodedImage.rgb)
  const double* srgb_lut = nullptr;  // 256 entries, byte -> linear [0,1]
};

/** Shared 256-entry sRGB byte -> linear double table (filament srgb_lin formula). */
const double* paint_srgb_lut();

/**
 * Bilinear sample at (u,v) honoring the wrap modes.
 * @param out linear-space RGB (the sRGB lut is applied to every texel)
 */
void sample_uv(const TexSampler& s, double u, double v, double out[3]);

/**
 * @brief Retain the first distinct colors up to cap; map overflow to the nearest retained color.
 * @param cap Palette size cap, from 1 to 64.
 */
void select_palette(const std::vector<std::string>& tri_colors, size_t cap,
                    std::vector<std::string>& palette, std::vector<uint8_t>& mapping);

}  // namespace u1c::conv::detail
