// 内存网格入口（mesh_to_3mf / mesh_to_3mf_buffer，公开声明见
// include/u1c/converters.hpp）：宿主进程内已持有索引网格时免 STL 临时文件
// 一跳，直送组装核心（assemble.h 的 Scene 场景树）。请求是场景图：meshes
// 几何资源表 + nodes 层级（glTF node 风格，SceneNode.resource 下标引用；
// 树形合成器 scene_from_nodes 在 assemble.h，与 STL 字节版前端共用）。
// 两条出口共用预检与几何源，只差交付形态（output 路径落盘 / ThreemfBuffer
// 内存返回），output 互斥语义各自先行校验。错误面独立于 manifest 协议
//（文案指 meshes[i] / nodes[...] / 顶层字段）；options 的四键校验复用
// manifest 路径（reject_unknown/parse_settings，文案逐字一致）。
#include <cmath>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "converters/mesh/assemble.h"

#include "u1c/converters.hpp"
#include "u1c/error.hpp"

namespace u1c::conv {
namespace {

using namespace u1c::conv::detail;

// 共用主体：预检（output 语义由两条出口各自先行）+ 合成 Scene 场景树 →
// assemble（与 stl_to_3mf 共用步骤 3-9）。
Result<Json> run_mesh(const MeshRequest& req, const std::string& out,
                      std::vector<uint8_t>* out_buf) {
  if (req.meshes.empty())
    return fail(ErrKind::InvalidArgument, "meshes: 必须是非空数组");
  if (!known_unit(req.unit))
    return fail(ErrKind::InvalidArgument, "unit: 未知单位: " + req.unit);
  if (!req.options.is_object())
    return fail(ErrKind::InvalidArgument, "options: 必须是对象");
  Settings st;
  if (!req.options.empty()) {
    // 键域全由表裁决（槽位键 + 直写工艺键任意平铺，见 parse_settings）
    Result<Settings> st_r = parse_settings(req.options);
    if (!st_r) return fail(st_r.error());
    st = std::move(st_r.value());
  }

  // 逐网格预检：名字默认化 → 合法性/唯一性 → 颜色 → 数组形状/有限值/索引域
  // → 退化计数（语义对齐 parse_stl 的 finish_triangle；全退化为空网格报错）
  Scene sc;
  sc.unit = req.unit;
  sc.settings = st;
  sc.assets.reserve(req.meshes.size());
  for (size_t i = 0; i < req.meshes.size(); ++i) {
    const MeshData& d = req.meshes[i];
    std::string name = d.name.empty() ? "mesh_" + std::to_string(i + 1) : d.name;
    std::string where = "meshes[" + std::to_string(i) + "]";
    if (!valid_object_name(name))
      return fail(ErrKind::InvalidArgument,
                  where + ".name: 名字为空或含非法字符"
                          "（控制字符与 \\ / : * ? \" < > |）: " + name);
    for (const AssetEntry& e : sc.assets)
      if (e.name == name)
        return fail(ErrKind::InvalidArgument, "meshes: 模型名重复: " + name);
    std::string color = d.color.empty() ? "#808080" : d.color;
    if (!is_hex6_color(color))
      return fail(ErrKind::InvalidArgument, where + ".color: 颜色必须形如 #RRGGBB");
    if (d.pos.size() % 3 != 0)
      return fail(ErrKind::InvalidArgument,
                  where + ".positions: 顶点坐标数必须是 3 的倍数");
    if (d.idx.size() % 3 != 0)
      return fail(ErrKind::InvalidArgument,
                  where + ".indices: 三角形索引数必须是 3 的倍数");
    for (float v : d.pos)
      if (!std::isfinite(v))
        return fail(ErrKind::InvalidArgument,
                    where + ".positions: 坐标非有限值（NaN/Inf）");
    const size_t nv = d.pos.size() / 3;
    size_t kept = 0;
    for (size_t t = 0; t + 2 < d.idx.size(); t += 3) {
      uint32_t a = d.idx[t], b = d.idx[t + 1], c = d.idx[t + 2];
      if (a >= nv || b >= nv || c >= nv)
        return fail(ErrKind::InvalidArgument,
                    where + ".indices: 索引越界（顶点数 " + std::to_string(nv) + "）");
      if (a != b && b != c && a != c) ++kept;  // 3MF MUST：v1/v2/v3 互异
    }
    if (kept == 0)
      return fail(ErrKind::InvalidArgument, where + ": 无有效三角形（空网格或全部退化）");
    sc.assets.push_back(AssetEntry{std::move(name), std::move(color)});
  }

  // nodes 场景图 → Scene.nodes 顶层森林（共用树形合成器，与 STL 字节版前端
  // 同一实现；语义/文案见 assemble.h 注释）
  if (Result<void> ok =
          scene_from_nodes(sc, req.nodes, req.meshes.size(), "meshes");
      !ok)
    return fail(ok.error());

  // 几何源：预检过的网格一次拷贝 + 退化三元组过滤（下标转存，无焊接）
  auto load_mesh = [&](size_t i) -> Result<ParsedStl> {
    const MeshData& d = req.meshes[i];
    ParsedStl p;
    p.mesh.pos = d.pos;
    p.mesh.idx.reserve(d.idx.size());
    for (size_t t = 0; t + 2 < d.idx.size(); t += 3) {
      if (d.idx[t] == d.idx[t + 1] || d.idx[t + 1] == d.idx[t + 2] ||
          d.idx[t] == d.idx[t + 2]) {
        ++p.dropped_degenerate;
        continue;
      }
      p.mesh.idx.push_back(d.idx[t]);
      p.mesh.idx.push_back(d.idx[t + 1]);
      p.mesh.idx.push_back(d.idx[t + 2]);
    }
    return p;
  };
  return assemble(sc, out, load_mesh, std::string(), out_buf);
}

// 落盘版出口：output 必填（无清单目录可默认）
Result<Json> mesh_to_3mf_impl(const MeshRequest& req) {
  if (req.output.empty())
    return fail(ErrKind::InvalidArgument, "output: 必须非空（内存网格输入无清单目录默认）");
  return run_mesh(req, req.output, nullptr);
}

// 内存输出版出口：output 必空（产物在返回值 data，落盘意图走 mesh_to_3mf）
Result<ThreemfBuffer> mesh_to_3mf_buffer_impl(const MeshRequest& req) {
  if (!req.output.empty())
    return fail(ErrKind::InvalidArgument, "output: 必须为空（内存输出版不落盘，产物在返回值 data）");
  std::vector<uint8_t> data;
  Result<Json> rep = run_mesh(req, std::string(), &data);
  if (!rep) return fail(rep.error());
  return ThreemfBuffer{std::move(rep.value()), std::move(data)};
}
}  // namespace

Result<Json> mesh_to_3mf(const MeshRequest& req) {
  return guarded([&]() -> Result<Json> { return mesh_to_3mf_impl(req); });
}

Result<ThreemfBuffer> mesh_to_3mf_buffer(const MeshRequest& req) {
  return guarded([&]() -> Result<ThreemfBuffer> { return mesh_to_3mf_buffer_impl(req); });
}

}  // namespace u1c::conv
