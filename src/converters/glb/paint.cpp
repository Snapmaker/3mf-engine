#include "converters/glb/paint.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <map>

#include "components/config_modifier/filament.h"

namespace u1c::conv::detail {

const double* paint_srgb_lut() {
  static const std::array<double, 256> lut = [] {
    std::array<double, 256> a{};
    for (int i = 0; i < 256; ++i) {
      double u = i / 255.0;
      a[i] = u <= 0.04045 ? u / 12.92 : std::pow((u + 0.055) / 1.055, 2.4);
    }
    return a;
  }();
  return lut.data();
}

namespace {

// Coordinate fold to [0,1): REPEAT wraps (glTF default, also for mode 0),
// MIRRORED_REPEAT reflects around integer boundaries, CLAMP_TO_EDGE pins.
double wrap_coord(int mode, double t) {
  switch (mode) {
    case 33071:
      return t < 0 ? 0.0 : t > 1 ? 1.0 : t;
    case 33648: {
      double m = std::fabs(std::fmod(t, 2.0));
      return m > 1.0 ? 2.0 - m : m;
    }
    default:
      return t - std::floor(t);
  }
}

// Integer lattice wrap. After the coordinate fold the bilinear footprint only
// ever reaches one texel outside [0,n): REPEAT wraps around, mirror/clamp
// reflect/pin back to the edge texel.
int wrap_ix(int mode, int ix, int n) {
  if (ix < 0) return mode == 10497 ? n - 1 : 0;
  if (ix >= n) return mode == 10497 ? 0 : n - 1;
  return ix;
}

}  // namespace

void sample_uv(const TexSampler& s, double u, double v, double out[3]) {
  if (s.w <= 0 || s.h <= 0 || !s.rgb || !s.srgb_lut) {
    out[0] = out[1] = out[2] = 0;
    return;
  }
  double uu = wrap_coord(s.wrap_s, u), vv = wrap_coord(s.wrap_t, v);
  // texel centers at (i+0.5)/n: u*n-0.5 lands in [-0.5, n-0.5)
  double x = uu * s.w - 0.5, y = vv * s.h - 0.5;
  double fx = x - std::floor(x), fy = y - std::floor(y);
  int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
  int x1 = wrap_ix(s.wrap_s, x0 + 1, s.w), y1 = wrap_ix(s.wrap_t, y0 + 1, s.h);
  x0 = wrap_ix(s.wrap_s, x0, s.w);
  y0 = wrap_ix(s.wrap_t, y0, s.h);
  const uint8_t* t00 = s.rgb + (static_cast<size_t>(y0) * s.w + x0) * 3;
  const uint8_t* t10 = s.rgb + (static_cast<size_t>(y0) * s.w + x1) * 3;
  const uint8_t* t01 = s.rgb + (static_cast<size_t>(y1) * s.w + x0) * 3;
  const uint8_t* t11 = s.rgb + (static_cast<size_t>(y1) * s.w + x1) * 3;
  for (int c = 0; c < 3; ++c) {
    double top = s.srgb_lut[t00[c]] * (1 - fx) + s.srgb_lut[t10[c]] * fx;
    double bot = s.srgb_lut[t01[c]] * (1 - fx) + s.srgb_lut[t11[c]] * fx;
    out[c] = top * (1 - fy) + bot * fy;
  }
}

void quantize_palette(const std::vector<std::string>& tri_colors, size_t cap, double max_de,
                      std::vector<std::string>& palette, std::vector<uint8_t>& mapping) {
  palette.clear();
  mapping.clear();
  mapping.reserve(tri_colors.size());
  // At or below the cap every distinct color passes through as its own entry
  // (no merging); dedup in first-seen order decides which regime applies.
  {
    std::vector<std::string> uniq;
    std::map<std::string, size_t> index;
    for (const std::string& c : tri_colors)
      if (index.emplace(c, uniq.size()).second) uniq.push_back(c);
    if (uniq.size() <= cap) {
      palette = std::move(uniq);
      for (const std::string& c : tri_colors) mapping.push_back(static_cast<uint8_t>(index[c]));
      return;
    }
  }
  for (const std::string& c : tri_colors) {
    long hit = -1;            // first palette entry within max_de
    size_t near_k = 0;        // nearest entry otherwise (cap reached)
    double nearest = -1;
    for (size_t k = 0; k < palette.size(); ++k) {
      double d = fil::delta_e(c, palette[k]);
      if (d <= max_de) {
        hit = static_cast<long>(k);
        break;
      }
      if (nearest < 0 || d < nearest) {
        nearest = d;
        near_k = k;
      }
    }
    if (hit >= 0)
      mapping.push_back(static_cast<uint8_t>(hit));
    else if (palette.empty() || palette.size() < cap) {
      mapping.push_back(static_cast<uint8_t>(palette.size()));
      palette.push_back(c);
    } else
      mapping.push_back(static_cast<uint8_t>(near_k));
  }
}

void quantize_texture_palette(const std::vector<std::string>& colors, const std::vector<double>& areas,
                              size_t cap, double max_de, std::vector<std::string>& palette,
                              std::vector<uint8_t>& mapping) {
  std::map<std::string, double> weights;
  for (size_t i = 0; i < colors.size(); ++i) weights[colors[i]] += areas[i];
  std::vector<std::pair<std::string, double>> ranked(weights.begin(), weights.end());
  std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
    return a.second > b.second;
  });
  std::vector<std::string> ordered;
  for (const auto& entry : ranked) ordered.push_back(entry.first);
  std::vector<uint8_t> indices;
  quantize_palette(ordered, cap, max_de, palette, indices);
  std::map<std::string, uint8_t> lookup;
  for (size_t i = 0; i < ordered.size(); ++i) lookup.emplace(ordered[i], indices[i]);
  mapping.clear();
  mapping.reserve(colors.size());
  for (const auto& color : colors) mapping.push_back(lookup.at(color));
}

}  // namespace u1c::conv::detail
