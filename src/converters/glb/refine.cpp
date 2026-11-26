#include "converters/glb/refine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>

namespace u1c::conv::detail {
namespace {

using Point = std::array<float, 3>;
using Edge = std::pair<Point, Point>;
constexpr int kBlock = 8;
constexpr int kColorTolerance = 12;
constexpr double kTexelSpan = 1.0;

Point point(const Mesh& mesh, uint32_t i) {
  return {mesh.pos[3 * i], mesh.pos[3 * i + 1], mesh.pos[3 * i + 2]};
}

Edge edge(const Mesh& mesh, uint32_t a, uint32_t b) {
  Point p = point(mesh, a), q = point(mesh, b);
  return p < q ? Edge{p, q} : Edge{q, p};
}

struct Range {
  std::array<uint8_t, 3> lo{255, 255, 255}, hi{0, 0, 0};
  void add(const uint8_t* rgb) {
    for (int c = 0; c < 3; ++c) {
      lo[c] = std::min(lo[c], rgb[c]);
      hi[c] = std::max(hi[c], rgb[c]);
    }
  }
  void add(const Range& r) {
    for (int c = 0; c < 3; ++c) {
      lo[c] = std::min(lo[c], r.lo[c]);
      hi[c] = std::max(hi[c], r.hi[c]);
    }
  }
  bool varying() const {
    for (int c = 0; c < 3; ++c)
      if (hi[c] - lo[c] > kColorTolerance) return true;
    return false;
  }
};

/** @brief Conservatively bound the bilinear footprint, including wrap boundaries without integer overflow. */
std::pair<int, int> texel_bounds(double a, double b, int n, int mode) {
  if (mode == 33071) {
    a = std::clamp(a, 0.0, 1.0);
    b = std::clamp(b, 0.0, 1.0);
  } else {
    if (std::floor(a) != std::floor(b)) return {0, n - 1};
    if (mode == 33648) {
      auto fold = [](double t) {
        double m = std::fabs(std::fmod(t, 2.0));
        return m > 1 ? 2 - m : m;
      };
      a = fold(a);
      b = fold(b);
      if (a > b) std::swap(a, b);
    } else {
      a -= std::floor(a);
      b -= std::floor(b);
    }
  }
  int lo = static_cast<int>(std::floor(a * n - 0.5));
  int hi = static_cast<int>(std::floor(b * n - 0.5)) + 1;
  if (mode != 33071 && mode != 33648 && (lo < 0 || hi >= n)) return {0, n - 1};
  return {std::max(0, lo), std::min(n - 1, hi)};
}

struct TextureRanges {
  const TexSampler& s;
  int columns;
  std::vector<Range> blocks;
  Range all;

  explicit TextureRanges(const TexSampler& texture) : s(texture), columns((s.w + kBlock - 1) / kBlock) {
    blocks.resize(static_cast<size_t>(columns) * ((s.h + kBlock - 1) / kBlock));
    for (int y = 0; y < s.h; ++y)
      for (int x = 0; x < s.w; ++x)
        blocks[static_cast<size_t>(y / kBlock) * columns + x / kBlock].add(
            s.rgb + (static_cast<size_t>(y) * s.w + x) * 3);
    for (const Range& r : blocks) all.add(r);
  }

  bool varying(const float* uv, const uint32_t* ix) const {
    if (!all.varying()) return false;
    double lo[2] = {uv[2 * ix[0]], uv[2 * ix[0] + 1]}, hi[2] = {lo[0], lo[1]};
    for (int i = 1; i < 3; ++i)
      for (int c = 0; c < 2; ++c) {
        lo[c] = std::min(lo[c], double(uv[2 * ix[i] + c]));
        hi[c] = std::max(hi[c], double(uv[2 * ix[i] + c]));
      }
    auto [x0, x1] = texel_bounds(lo[0], hi[0], s.w, s.wrap_s);
    auto [y0, y1] = texel_bounds(lo[1], hi[1], s.h, s.wrap_t);
    Range r;
    for (int by = y0 / kBlock; by <= y1 / kBlock; ++by)
      for (int bx = x0 / kBlock; bx <= x1 / kBlock; ++bx) {
        int left = std::max(x0, bx * kBlock), right = std::min(x1, (bx + 1) * kBlock - 1);
        int top = std::max(y0, by * kBlock), bottom = std::min(y1, (by + 1) * kBlock - 1);
        if (left == bx * kBlock && right == (bx + 1) * kBlock - 1 &&
            top == by * kBlock && bottom == (by + 1) * kBlock - 1)
          r.add(blocks[static_cast<size_t>(by) * columns + bx]);
        else
          for (int y = top; y <= bottom; ++y)
            for (int x = left; x <= right; ++x)
              r.add(s.rgb + (static_cast<size_t>(y) * s.w + x) * 3);
        if (r.varying()) return true;
      }
    return false;
  }
};

/** @brief Split marked edges with conforming one-, two-, or three-edge templates, retaining winding. */
void split(TextureMesh input, const std::set<Edge>& marked) {
  Mesh& m = *input.mesh;
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> midpoints;
  auto midpoint = [&](uint32_t a, uint32_t b) {
    std::pair<uint32_t, uint32_t> key = std::minmax(a, b);
    auto it = midpoints.find(key);
    if (it != midpoints.end()) return it->second;
    uint32_t v = static_cast<uint32_t>(m.pos.size() / 3);
    auto append = [&](std::vector<float>& values, int stride) {
      if (values.empty()) return;
      for (int c = 0; c < stride; ++c)
        values.push_back(static_cast<float>((double(values[stride * a + c]) +
                                             values[stride * b + c]) * 0.5));
    };
    append(m.pos, 3);
    append(*input.uv, 2);
    append(*input.colors, 3);
    midpoints.emplace(key, v);
    return v;
  };
  std::vector<uint32_t> out;
  out.reserve(m.idx.size());
  auto emit = [&](uint32_t a, uint32_t b, uint32_t c) { out.insert(out.end(), {a, b, c}); };
  for (size_t t = 0; t < m.idx.size(); t += 3) {
    uint32_t v[3] = {m.idx[t], m.idx[t + 1], m.idx[t + 2]}, mid[3] = {};
    bool cut[3];
    int count = 0;
    for (int e = 0; e < 3; ++e) {
      cut[e] = marked.count(edge(m, v[e], v[(e + 1) % 3])) != 0;
      if (cut[e]) { mid[e] = midpoint(v[e], v[(e + 1) % 3]); ++count; }
    }
    if (!count) emit(v[0], v[1], v[2]);
    else if (count == 3) {
      emit(v[0], mid[0], mid[2]); emit(mid[0], v[1], mid[1]);
      emit(mid[2], mid[1], v[2]); emit(mid[0], mid[1], mid[2]);
    } else {
      int e = 0;
      while (cut[e] != (count == 1)) ++e;
      int a = e, b = (e + 1) % 3, c = (e + 2) % 3;
      if (count == 1) {
        emit(v[a], mid[a], v[c]); emit(mid[a], v[b], v[c]);
      } else {
        emit(v[c], mid[c], mid[b]); emit(v[a], v[b], mid[b]); emit(v[a], mid[b], mid[c]);
      }
    }
  }
  m.idx = std::move(out);
}

}  // namespace

RefinementResult refine_texture_meshes(const std::vector<TextureMesh>& meshes, size_t triangle_budget) {
  RefinementResult result;
  std::map<const TexSampler*, TextureRanges> ranges;
  for (const auto& input : meshes)
    if (input.texture) ranges.try_emplace(input.texture, *input.texture);
  if (ranges.empty()) return result;
  for (int pass = 0; pass <= 16; ++pass) {
    std::set<Edge> marked;
    for (const auto& input : meshes) {
      if (!input.texture) continue;
      const Mesh& m = *input.mesh;
      const float* uv = input.uv->data();
      const auto& range = ranges.at(input.texture);
      for (size_t t = 0; t < m.idx.size(); t += 3) {
        const uint32_t* ix = &m.idx[t];
        bool long_edge[3];
        bool any = false;
        for (int e = 0; e < 3; ++e) {
          uint32_t a = ix[e], b = ix[(e + 1) % 3];
          long_edge[e] = std::max(std::fabs(double(uv[2 * a]) - uv[2 * b]) * range.s.w,
                                 std::fabs(double(uv[2 * a + 1]) - uv[2 * b + 1]) * range.s.h) > kTexelSpan;
          any = any || long_edge[e];
        }
        if (!any || !range.varying(uv, ix)) continue;
        for (int e = 0; e < 3; ++e)
          if (long_edge[e]) {
            Edge key = edge(m, ix[e], ix[(e + 1) % 3]);
            Point mid;
            for (int c = 0; c < 3; ++c) mid[c] = static_cast<float>((double(key.first[c]) + key.second[c]) * 0.5);
            if (mid != key.first && mid != key.second) marked.insert(key);
            else result.limited = true;
          }
      }
    }
    if (marked.empty()) return result;
    size_t added = 0;
    for (const auto& input : meshes) {
      const Mesh& m = *input.mesh;
      for (size_t t = 0; t < m.idx.size(); t += 3)
        for (int e = 0; e < 3; ++e)
          added += marked.count(edge(m, m.idx[t + e], m.idx[t + (e + 1) % 3]));
    }
    if (pass == 16 || added > triangle_budget - result.added) {
      result.limited = true;
      return result;
    }
    for (const auto& input : meshes) split(input, marked);
    result.added += added;
  }
  return result;
}

}  // namespace u1c::conv::detail
