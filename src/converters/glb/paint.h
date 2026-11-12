// GLB face-paint computation leaves: texture sampling (bilinear, linear
// space) and the palette quantization feeding AssetEntry.tri_paint (distinct
// colors pass through up to the cap, greedy ΔE merge above it; refined
// textures rank colors by surface area first). The color
// space is shared with the filament clustering (CIE76 ΔE over the same
// sRGB->linear->Lab chain), so quantized paint colors and mesh material
// colors land in one slot planning pass.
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
 * Two-regime palette quantization: at or below cap every distinct color
 * passes through unmerged; above cap the first-seen greedy merge applies (a
 * color within max_de of an entry joins the first such entry, new entries
 * open until cap, past cap the nearest entry wins).
 * @param tri_colors per-triangle #RRGGBB representatives
 * @param cap        palette size cap (>=1)
 * @param palette    out: first-seen palette colors (size <= cap)
 * @param mapping    out: tri_colors index -> palette index
 */
void quantize_palette(const std::vector<std::string>& tri_colors, size_t cap, double max_de,
                      std::vector<std::string>& palette, std::vector<uint8_t>& mapping);

/** @brief Rank texture colors by surface area before quantization so boundary blends cannot displace primary colors. */
void quantize_texture_palette(const std::vector<std::string>& colors, const std::vector<double>& areas,
                              size_t cap, double max_de, std::vector<std::string>& palette,
                              std::vector<uint8_t>& mapping);

}  // namespace u1c::conv::detail
