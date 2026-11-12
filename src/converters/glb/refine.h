#pragma once

#include "converters/glb/paint.h"
#include "converters/mesh/assemble.h"

namespace u1c::conv::detail {

struct TextureMesh {
  Mesh* mesh;
  std::vector<float>* uv;
  std::vector<float>* colors;
  const TexSampler* texture;  // null primitives still participate in edge conformity
};

struct RefinementResult {
  size_t added = 0;
  bool limited = false;
};

/**
 * @brief Split varying texture regions to texel scale, sharing geometric edges across UV/material seams.
 * @param triangle_budget Maximum additional triangles across all primitives in this mesh.
 */
RefinementResult refine_texture_meshes(const std::vector<TextureMesh>& meshes,
                                      size_t triangle_budget = 500000);

}  // namespace u1c::conv::detail
