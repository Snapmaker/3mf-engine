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

}  // namespace

void sample_uv(const TexSampler& s, double u, double v, double out[3]) {
  if (s.w <= 0 || s.h <= 0 || !s.rgb || !s.srgb_lut) {
    out[0] = out[1] = out[2] = 0;
    return;
  }
  double uu = wrap_coord(s.wrap_s, u), vv = wrap_coord(s.wrap_t, v);
  // Select one texel; clamp folded endpoints to the last texel.
  const int x = std::min(static_cast<int>(std::floor(uu * s.w)), s.w - 1);
  const int y = std::min(static_cast<int>(std::floor(vv * s.h)), s.h - 1);
  const uint8_t* texel = s.rgb + (static_cast<size_t>(y) * s.w + x) * 3;
  for (int c = 0; c < 3; ++c) out[c] = s.srgb_lut[texel[c]];
}

void select_palette(const std::vector<std::string>& tri_colors, size_t cap,
                    std::vector<std::string>& palette, std::vector<uint8_t>& mapping) {
  std::map<std::string, size_t> index;
  std::vector<fil::SourceSlot> slots;
  for (const auto& color : tri_colors)
    if (index.emplace(color, slots.size()).second) {
      fil::SourceSlot slot;
      slot.index = static_cast<int>(slots.size());
      slot.color = color;
      slots.push_back(std::move(slot));
    }
  const auto plan = fil::select_count(slots, static_cast<int>(cap));
  palette.clear();
  for (const auto& slot : plan.slots) palette.push_back(slot.color);
  std::vector<uint8_t> lookup(slots.size());
  for (size_t k = 0; k < plan.groups.size(); ++k)
    for (int source : plan.groups[k]) lookup[static_cast<size_t>(source)] = static_cast<uint8_t>(k);
  mapping.clear();
  mapping.reserve(tri_colors.size());
  for (const auto& color : tri_colors) mapping.push_back(lookup[index.at(color)]);
}

}  // namespace u1c::conv::detail
