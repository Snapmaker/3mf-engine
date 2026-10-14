// glb_to_3mf_buffer 内存输出版对照 + 变换/几何/材质正确性（无框架 assert 式，
// 风格同 mesh_buffer_test）。GLB 字节由内置构造器现场合成（12B 头 + JSON chunk
// + BIN chunk，纯 stdlib 打包 ~90 行——e2e 的 make_demo_glbs.py 同思路）：
//   0. sparse accessor 最小用例（M2 第一件事：验证 cgltf_unpack_floats 应用
//      sparse——计划 R2 风险点）；
//   1. 单位×1000 + Y-up→Z-up 锚点：恒等节点 component transform 逐字
//      "1000 0 0 0 0 1000 0 -1000 0 0 0 0"（fmt12 %g 输出，e2e 同锚）；
//   2. 欧拉 round-trip：7 组四元数（含万向锁 Y±90 / 近锁 89.999）解析产物
//      transform 12 数 vs 期望 M_edge·M_root（测试独立实现矩阵代数，不复用
//      内核代码）；
//   3. matrix ≡ TRS 逐条目字节一致 + 剪切/零缩放报错；
//   4. 镜像：混用符号 "_mirrored" 变体 + 绕序翻转；纯负不加后缀同样翻绕序；
//   5. strip/fan 三角化、退化计数、材质色（0.5 线性 → #BCBCBC / 无材质
//      → #808080）；
//   6. buffer ≡ 文件版（条目级逐字节一致 + 报告除 output/source 外逐键一致）
//      + 确定性；
//   7. 错误面 12 条（分类 + 文案）；
//   8. options 参数面（settings 四键 + color_overrides）+ glb_scan；
//   9. max_colors 颜色上限（1-32，缺省 32）：40 色 ΔE 聚色（cluster）/
//      max_colors=16 强制合并（forced_merge）/ ≤N 直通（trim/direct）/
//      错误面 + 确定性（色表由 work/gen_maxcolors_table.py 离线生成，
//      期望值经同脚本完整模拟 align_count 验证；测试内嵌独立 ΔE 自检）。
// 用法：u1c_glb_tests，资产根默认取 exe/../..（= 仓库根）。
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "pugixml.hpp"

#include "base/threemf.h"
#include "u1c/converters.hpp"  // u1c::conv::glb_to_3mf(_buffer)
#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/u1c.hpp"  // u1c::init
#include "util/fsio.h"

namespace {

int g_failed = 0;

void check(bool ok, const char* what, const std::string& detail = "") {
  std::printf("%s %s%s%s\n", ok ? "OK  " : "FAIL", what,
              detail.empty() ? "" : " — ", detail.c_str());
  if (!ok) ++g_failed;
}

std::string exe_dir() {
  char buf[1024];
  DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
  std::string exe(buf, n);
  size_t pos = exe.find_last_of("\\/");
  return pos == std::string::npos ? std::string(".") : exe.substr(0, pos);
}

bool has_dir(const std::string& p) {
  DWORD a = GetFileAttributesA(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::string exe_asset_root() {
  // 两跳探测：bin/.. 有 rules/ = standalone 仓根；否则 bin/../u1c-kernel
  //（挂载方布局）；都落空返回第一跳，由 init 懒装载的错误文案兜底
  std::string up = exe_dir() + "/..";
  if (has_dir(up + "/rules")) return up;
  if (has_dir(up + "/u1c-kernel/rules")) return up + "/u1c-kernel";
  return up;
}

std::string exe_presets_dir() {
  // 预设快照消费方自备：挂载方布局在 bin/../presets/snapmaker；standalone
  // 外借副本走缺省 <资产根>/presets/snapmaker，返回空即用缺省
  std::string p = exe_dir() + "/../presets/snapmaker";
  return has_dir(p) ? p : "";
}

// ---- GLB 容器打包 ----------------------------------------------------------

std::vector<uint8_t> pack_glb(const std::string& json, const std::vector<uint8_t>& bin) {
  std::string j = json;
  while (j.size() % 4) j += ' ';  // JSON chunk 空格补齐
  std::vector<uint8_t> b = bin;
  while (b.size() % 4) b.push_back(0);  // BIN chunk 零补齐
  std::vector<uint8_t> out;
  auto u32 = [&out](uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  out.reserve(12 + 8 + j.size() + (b.empty() ? 0 : 8 + b.size()));
  u32(0x46546C67u);  // "glTF" LE
  u32(2);
  u32(static_cast<uint32_t>(12 + 8 + j.size() + (b.empty() ? 0 : 8 + b.size())));
  u32(static_cast<uint32_t>(j.size()));
  u32(0x4E4F534Au);  // "JSON"
  out.insert(out.end(), j.begin(), j.end());
  if (!b.empty()) {
    u32(static_cast<uint32_t>(b.size()));
    u32(0x004E4942u);  // "BIN\0"
    out.insert(out.end(), b.begin(), b.end());
  }
  return out;
}

std::string jnum(double v) {
  char b[64];
  std::snprintf(b, sizeof b, "%.10g", v);
  return b;
}

std::string jvec3(const double v[3]) {
  return "[" + jnum(v[0]) + "," + jnum(v[1]) + "," + jnum(v[2]) + "]";
}
std::string jvec3f(const float v[3]) {
  double d[3] = {v[0], v[1], v[2]};
  return jvec3(d);
}
std::string jquatf(const float v[4]) {
  return "[" + jnum(v[0]) + "," + jnum(v[1]) + "," + jnum(v[2]) + "," + jnum(v[3]) + "]";
}

// glTF 场景装配器：bufferView/accessor/material/mesh 逐段积累，build 组全文。
// accessor 恒 buffer 0 内嵌（GLB BIN chunk），4 字节对齐。
struct GlbBuilder {
  std::vector<uint8_t> bin;
  std::string views, accessors, materials, meshes;
  int nviews = 0, naccs = 0, nmats = 0, nmeshes = 0;

  int add_view(const void* p, size_t n) {
    while (bin.size() % 4) bin.push_back(0);
    int off = static_cast<int>(bin.size());
    const auto* b = static_cast<const uint8_t*>(p);
    bin.insert(bin.end(), b, b + n);
    if (nviews++) views += ",";
    views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(off) +
             ",\"byteLength\":" + std::to_string(n) + "}";
    return nviews - 1;
  }

  // VEC3/FLOAT；sparse 非空则原样拼接 "sparse":{...} 片段
  int pos_acc(const std::vector<float>& v, const std::string& sparse = "") {
    int bv = add_view(v.data(), v.size() * sizeof(float));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5126,\"count\":" + std::to_string(v.size() / 3) +
                 ",\"type\":\"VEC3\"" + (sparse.empty() ? "" : ",\"sparse\":" + sparse) + "}";
    return naccs - 1;
  }

  // VEC3/SHORT（5122）——POSITION 形态不支持的正例
  int pos_acc_short(const std::vector<int16_t>& v) {
    int bv = add_view(v.data(), v.size() * sizeof(int16_t));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5122,\"count\":" + std::to_string(v.size() / 3) +
                 ",\"type\":\"VEC3\"}";
    return naccs - 1;
  }

  int idx_acc(const std::vector<uint32_t>& v) {
    int bv = add_view(v.data(), v.size() * sizeof(uint32_t));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5125,\"count\":" + std::to_string(v.size()) +
                 ",\"type\":\"SCALAR\"}";
    return naccs - 1;
  }

  int idx_acc16(const std::vector<uint16_t>& v) {
    int bv = add_view(v.data(), v.size() * sizeof(uint16_t));
    if (naccs++) accessors += ",";
    accessors += "{\"bufferView\":" + std::to_string(bv) +
                 ",\"componentType\":5123,\"count\":" + std::to_string(v.size()) +
                 ",\"type\":\"SCALAR\"}";
    return naccs - 1;
  }

  int mat_factor(double r, double g, double b, double a) {
    if (nmats++) materials += ",";
    materials += "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[" + jnum(r) + "," +
                 jnum(g) + "," + jnum(b) + "," + jnum(a) + "]}}";
    return nmats - 1;
  }

  int add_mesh(const std::string& prims, const char* name = nullptr) {  // prims = "[{...}]"
    if (nmeshes++) meshes += ",";
    meshes += "{" + (name ? "\"name\":\"" + std::string(name) + "\"," : "") +
              "\"primitives\":" + prims + "}";
    return nmeshes - 1;
  }

  // nodes：完整数组 JSON，或单个节点对象（'{' 开头自动包一层 []——nodes 是
  // glTF 数组字段，漏包会退化成「数组位出现对象」→ cgltf 按 legacy glTF 报错）
  std::vector<uint8_t> build(const std::string& nodes_in, const std::string& roots,
                             const std::string& extra = "", bool buffer_uri = false) {
    std::string nodes = nodes_in;
    if (!nodes.empty() && nodes[0] == '{') nodes = "[" + nodes + "]";
    std::string json =
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":" + roots +
        "}],\"nodes\":" + nodes + ",\"meshes\":[" + meshes + "],\"materials\":[" + materials +
        "],\"accessors\":[" + accessors + "],\"bufferViews\":[" + views +
        "],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) +
        (buffer_uri ? ",\"uri\":\"x.bin\"" : "") + "}]" + extra + "}";
    return pack_glb(json, bin);
  }
};

// 常用节点形态
std::string node_leaf(int mesh) {  // 未命名叶
  return "{\"mesh\":" + std::to_string(mesh) + "}";
}
std::string node_trs(const char* name, int mesh, const float t[3], const float q[4],
                     const float s[3]) {
  std::string n = name ? "\"name\":\"" + std::string(name) + "\"," : "";
  return "{" + n + "\"mesh\":" + std::to_string(mesh) + ",\"translation\":" + jvec3f(t) +
         ",\"rotation\":" + jquatf(q) + ",\"scale\":" + jvec3f(s) + "}";
}
std::string node_matrix(const char* name, int mesh, const float m[16]) {
  std::string n = name ? "\"" + std::string(name) + "\"," : "";
  std::string vals;
  for (int i = 0; i < 16; ++i) vals += (i ? "," : "") + jnum(m[i]);
  return "{" + n + "\"mesh\":" + std::to_string(mesh) + ",\"matrix\":[" + vals + "]}";
}

// ---- 测试独立实现的矩阵代数（glTF 列向量 → 本仓行向量；不复用内核代码）-------

struct M3 {
  double a[3][3];
};
M3 diag3(double x, double y, double z) {
  return M3{{{x, 0, 0}, {0, y, 0}, {0, 0, z}}};
}
M3 transpose(const M3& x) {
  M3 o{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) o.a[i][j] = x.a[j][i];
  return o;
}
M3 mul3(const M3& A, const M3& B) {  // 矩阵积 A·B（行向量语义下先 A 后 B）
  M3 o{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      for (int k = 0; k < 3; ++k) o.a[i][j] += A.a[i][k] * B.a[k][j];
  return o;
}
// 四元数 (x,y,z,w) 的列向量旋转矩阵（标准右手主动式）
M3 quat_col(const double q[4]) {
  double x = q[0], y = q[1], z = q[2], w = q[3];
  double n = std::sqrt(x * x + y * y + z * z + w * w);
  x /= n; y /= n; z /= n; w /= n;
  return M3{{{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
             {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
             {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}}};
}
M3 rx_col(double rad) {
  double c = std::cos(rad), s = std::sin(rad);
  return M3{{{1, 0, 0}, {0, c, -s}, {0, s, c}}};
}

// 合成根装配线性行向量矩阵 = diag(1000)·Rx_col(90°)ᵀ（顶点米 → mm + Y-up→Z-up）
M3 root_linear() { return mul3(diag3(1000, 1000, 1000), transpose(rx_col(1.5707963267948966))); }

// 叶节点期望 component transform（12 数行主序：3×3 线性 + 平移）
// 线性 = (diag(s)·R_col(q)ᵀ)·root；平移 = t·root（根装配平移为 0）
std::array<double, 12> expected_leaf(const double q[4], const double s[3], const double t[3]) {
  M3 edge = mul3(diag3(s[0], s[1], s[2]), transpose(quat_col(q)));
  M3 root = root_linear();
  M3 w = mul3(edge, root);
  std::array<double, 12> out{};
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) out[i * 3 + j] = w.a[i][j];
    for (int j = 0; j < 3; ++j) out[9 + i] += t[j] * root.a[j][i];
  }
  return out;
}

// ---- 产物解析（pugixml）-----------------------------------------------------

std::vector<double> parse12(const char* s) {
  std::vector<double> out;
  const char* p = s;
  for (int i = 0; i < 12; ++i) {
    char* end = nullptr;
    out.push_back(std::strtod(p, &end));
    p = end;
  }
  return out;
}

// 3D/3dmodel.model 全部 component transform（容器序 × part 序）
std::vector<std::vector<double>> component_transforms(const u1c::ThreemfDoc& doc) {
  std::vector<std::vector<double>> out;
  const std::string* xml = doc.get_text("3D/3dmodel.model");
  if (!xml) return out;
  pugi::xml_document xd;
  if (!xd.load_string(xml->c_str())) return out;
  for (pugi::xml_node obj : xd.child("model").child("resources").children("object"))
    for (pugi::xml_node c : obj.child("components").children("component"))
      out.push_back(parse12(c.attribute("transform").as_string()));
  return out;
}

struct Tri {
  uint32_t v[3];
  bool operator==(const Tri& o) const {
    return v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2];
  }
};

// 对象几何文件（3D/Objects/<stem>.model）的三角形 / 顶点
std::vector<Tri> object_triangles(const u1c::ThreemfDoc& doc, const char* entry) {
  std::vector<Tri> out;
  const std::string* xml = doc.get_text(entry);
  if (!xml) return out;
  pugi::xml_document xd;
  if (!xd.load_string(xml->c_str())) return out;
  for (pugi::xml_node t : xd.child("model").child("resources").child("object")
                             .child("mesh").child("triangles").children("triangle"))
    out.push_back(Tri{{t.attribute("v1").as_uint(), t.attribute("v2").as_uint(),
                       t.attribute("v3").as_uint()}});
  return out;
}

std::vector<std::array<double, 3>> object_vertices(const u1c::ThreemfDoc& doc,
                                                   const char* entry) {
  std::vector<std::array<double, 3>> out;
  const std::string* xml = doc.get_text(entry);
  if (!xml) return out;
  pugi::xml_document xd;
  if (!xd.load_string(xml->c_str())) return out;
  for (pugi::xml_node v : xd.child("model").child("resources").child("object")
                             .child("mesh").child("vertices").children("vertex"))
    out.push_back({v.attribute("x").as_double(), v.attribute("y").as_double(),
                   v.attribute("z").as_double()});
  return out;
}

// 两档案条目级相等（名字序 + 每条字节；整文件比较会被 zip 秒级时间戳干扰）
bool same_entries(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first || a.entries[i].second != b.entries[i].second)
      return false;
  return true;
}

// buffer 产物写盘后装载
u1c::Result<u1c::ThreemfDoc> load_buffer(const std::string& path,
                                         const std::vector<uint8_t>& bytes) {
  if (!u1c::fsio::write_file(
          path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
    return u1c::fail(u1c::ErrKind::Io, "buffer 写盘失败: " + path);
  return u1c::ThreemfDoc::load(path);
}

// 错误断言：kind + 文案子串
template <typename T>
bool err_is(const u1c::Result<T>& r, u1c::ErrKind k, const char* needle) {
  return !r && r.error().kind == k && r.error().message.find(needle) != std::string::npos;
}

// 单三角形网格（非索引）的 GLB；q/s/t 装配叶节点（nullptr q = 恒等节点）
std::vector<uint8_t> tri_glb(const float q[4], const float s[3], const float t[3]) {
  GlbBuilder g;
  int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
  g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]");
  std::string nodes = q ? node_trs(nullptr, 0, t, q, s) : node_leaf(0);
  return g.build(nodes, "[0]");
}

}  // namespace

int main() {
  u1c::init(exe_asset_root(), exe_presets_dir());

  namespace fs = std::filesystem;
  std::string tmp = (fs::temp_directory_path() / "u1c_glb_buffer_test").string();
  u1c::fsio::make_dirs(tmp);

  const float kS45 = 0.7071067811865476f;

  // ---- 0. sparse accessor（M2 第一件事：unpack_floats 应用 sparse）-----------
  {
    GlbBuilder g;
    // 基础值顶点 1 = (9,9,9) 占位，sparse 替换为 (0.2,0,0)；顶点 0/2 原样
    int siv = g.add_view(std::vector<uint32_t>{1}.data(), 4);         // 稀疏下标 1
    int svv = g.add_view(std::vector<float>{0.2f, 0, 0}.data(), 12);  // 替换值
    std::string sparse = "{\"count\":1,\"indices\":{\"bufferView\":" + std::to_string(siv) +
                         ",\"componentType\":5125},\"values\":{\"bufferView\":" +
                         std::to_string(svv) + "}}";
    int spa = g.pos_acc({0, 0, 0, 9, 9, 9, 0, 0.1f, 0}, sparse);
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(spa) + "}}]");
    std::vector<uint8_t> glb = g.build(node_leaf(0), "[0]");
    u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::glb_to_3mf_buffer(glb);
    check(r.has_value(), "0.1 sparse POSITION 转换成功",
          r.has_value() ? "" : r.error().message);
    if (r) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/sparse.3mf", r.value().data);
      check(doc.has_value(), "0.1 sparse 产物可开", doc.has_value() ? "" : doc.error().message);
      if (doc) {
        std::vector<std::array<double, 3>> v = object_vertices(doc.value(), "3D/Objects/mesh_1.model");
        check(v.size() == 3 &&
                  std::fabs(v[0][0] - 0) < 1e-6 && std::fabs(v[0][1] - 0) < 1e-6 &&
                  std::fabs(v[1][0] - 0.2) < 1e-6 &&  // 被 sparse 替换的顶点
                  std::fabs(v[2][1] - 0.1) < 1e-6,
              "0.1 sparse 替换值生效（顶点 1 的占位值 9 被覆盖）");
      }
    }
  }

  // ---- 1. 单位×1000 + Y-up→Z-up 锚点（恒等节点）------------------------------
  {
    std::vector<uint8_t> glb = tri_glb(nullptr, nullptr, nullptr);
    u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::glb_to_3mf_buffer(glb);
    check(r.has_value(), "1.1 恒等节点转换成功",
          r.has_value() ? "" : r.error().message);
    if (r) {
      const u1c::Json& rep = r.value().report;
      check(rep.value("output", std::string()) == "<memory>", "1.1 报告 output = <memory>");
      check(rep.value("unit", std::string()) == "millimeter", "1.1 单位 millimeter");
      check(!rep.contains("source") && !rep.contains("manifest"),
            "1.1 内存版无 source/manifest 键");
      check(rep.contains("assemblies") && rep["assemblies"].size() == 1,
            "1.1 报告恒含合成根装配");
      check(rep["models"][0].value("triangles", -1) == 1 &&
                rep["models"][0].value("vertices", -1) == 3 &&
                rep["models"][0].value("dropped_degenerate", -1) == 0,
            "1.1 单三角形模型行");
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/ident.3mf", r.value().data);
      std::vector<std::vector<double>> tf = component_transforms(doc.value());
      // fmt12 %g 逐字锚点：(x,y,z)·diag(1000)·Rx(90°) = (1000x,−1000z,1000y)
      const char* anchor = "1000 0 0 0 0 1000 0 -1000 0 0 0 0";
      check(tf.size() == 1 && doc.value().get_text("3D/3dmodel.model")->find(anchor) !=
                                  std::string::npos,
            "1.2 根变换锚点逐字命中（单位×1000 + Y-up→Z-up）");
      std::vector<std::array<double, 3>> v = object_vertices(doc.value(), "3D/Objects/mesh_1.model");
      check(v.size() == 3 && std::fabs(v[1][0] - 0.1) < 1e-6 && std::fabs(v[2][1] - 0.1) < 1e-6,
            "1.3 顶点保持 glTF 原值（米，不预乘 1000）");
    }
  }

  // ---- 2. 欧拉 round-trip（四元数 → 欧拉 → mat12 vs 期望矩阵）----------------
  {
    struct Case {
      const char* name;
      double q[4];   // 可未归一（实现侧归一；期望侧同样归一）
      double s[3];
      double t[3];
    };
    const double kPi = 3.141592653589793;
    std::vector<Case> cases = {
        {"恒等", {0, 0, 0, 1}, {1, 1, 1}, {0, 0, 0}},
        {"Z+90", {0, 0, kS45, kS45}, {1, 1, 1}, {0, 0, 0}},
        {"Z+90+缩放+平移", {0, 0, kS45, kS45}, {2, 2, 2}, {0.5, -0.25, 0.75}},
        {"Y+90 万向锁", {0, kS45, 0, kS45}, {1, 1, 1}, {0, 0, 0}},
        {"Y+89.999 近锁", {0, std::sin(89.999 * kPi / 360), 0, std::cos(89.999 * kPi / 360)},
         {1, 1, 1}, {0, 0, 0}},
        {"X-90", {-kS45, 0, 0, kS45}, {1, 1, 1}, {0, 0, 0}},
        {"任意四元数", {0.3, -0.2, 0.5, 0.7}, {1, 1, 1}, {0.3, 0.2, 0.1}},
    };
    for (size_t ci = 0; ci < cases.size(); ++ci) {
      const Case& c = cases[ci];
      float qf[4] = {static_cast<float>(c.q[0]), static_cast<float>(c.q[1]),
                     static_cast<float>(c.q[2]), static_cast<float>(c.q[3])};
      float sf[3] = {static_cast<float>(c.s[0]), static_cast<float>(c.s[1]),
                     static_cast<float>(c.s[2])};
      float tf3[3] = {static_cast<float>(c.t[0]), static_cast<float>(c.t[1]),
                      static_cast<float>(c.t[2])};
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          u1c::conv::glb_to_3mf_buffer(tri_glb(qf, sf, tf3));
      check(r.has_value(), std::string("2.").append(std::to_string(ci + 1)).append(" ")
                    .append(c.name).append(" 转换成功").c_str(),
            r.has_value() ? "" : r.error().message);
      if (!r.has_value()) continue;
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/euler.3mf", r.value().data);
      std::vector<std::vector<double>> tfs = component_transforms(doc.value());
      std::array<double, 12> want = expected_leaf(c.q, c.s, c.t);
      bool ok = tfs.size() == 1 && tfs[0].size() == 12;
      double worst = 0;
      if (ok)
        for (int i = 0; i < 12; ++i)
          worst = std::max(worst, std::fabs(tfs[0][i] - want[i]));
      // %g 6 位有效数字在 ~2000 量级的舍入 ≈ 0.005；代数误差 ≪ 1e-9
      check(ok && worst < 1e-2,
            std::string("2.").append(std::to_string(ci + 1)).append(" ").append(c.name)
                .append(" transform = M_edge·M_root").c_str(),
            ok ? ("最大偏差 " + jnum(worst)).c_str() : "产物结构异常");
    }
  }

  // ---- 3. matrix ≡ TRS + 剪切/零缩放 -----------------------------------------
  {
    const float q[4] = {0, 0, kS45, kS45};       // Z+90°
    const float s[3] = {2, 2, 2};
    const float t[3] = {0.5f, -0.25f, 0.75f};
    // 期望边矩阵（列主序 m[16]：m[4i+j] = L[i][j]，m[12..14] = t）
    const double qd[4] = {0, 0, kS45, kS45};
    M3 edge = mul3(diag3(2, 2, 2), transpose(quat_col(qd)));
    float m[16] = {};
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 3; ++j) m[4 * i + j] = static_cast<float>(edge.a[i][j]);
    m[12] = t[0]; m[13] = t[1]; m[14] = t[2]; m[15] = 1;

    GlbBuilder gb;
    int pa = gb.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    gb.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) + "}}]");
    u1c::Result<u1c::conv::ThreemfBuffer> r_trs =
        u1c::conv::glb_to_3mf_buffer(gb.build(node_trs(nullptr, 0, t, q, s), "[0]"));
    u1c::Result<u1c::conv::ThreemfBuffer> r_mat =
        u1c::conv::glb_to_3mf_buffer(gb.build(node_matrix(nullptr, 0, m), "[0]"));
    check(r_trs.has_value() && r_mat.has_value(), "3.1 matrix/TRS 双路转换成功",
          r_trs.has_value() || r_mat.has_value() ? ""
                                                 : r_trs.error().message);
    if (r_trs && r_mat) {
      u1c::Result<u1c::ThreemfDoc> d1 =
          load_buffer(tmp + "/trs.3mf", r_trs.value().data);
      u1c::Result<u1c::ThreemfDoc> d2 =
          load_buffer(tmp + "/mat.3mf", r_mat.value().data);
      check(d1.has_value() && d2.has_value() && same_entries(d1.value(), d2.value()),
            "3.1 matrix 节点与等价 TRS 产物逐条目字节一致");
    }
    // 剪切（行向量 L = [[1,1,0],[0,1,0],[0,0,1]]：正交性破坏）
    {
      GlbBuilder g;
      int pa2 = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa2) + "}}]");
      float sh[16] = {};
      sh[0] = 1; sh[1] = 1; sh[5] = 1; sh[10] = 1; sh[15] = 1;
      u1c::Result<u1c::conv::ThreemfBuffer> e =
          u1c::conv::glb_to_3mf_buffer(g.build(node_matrix(nullptr, 0, sh), "[0]"));
      check(err_is(e, u1c::ErrKind::InvalidArgument, "剪切"),
            "3.2 剪切矩阵 → InvalidArgument", e.has_value() ? "" : e.error().message);
    }
    // 零缩放：全零 matrix / TRS scale(0,1,1)
    {
      GlbBuilder g;
      int pa3 = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa3) + "}}]");
      float zero[16] = {};
      u1c::Result<u1c::conv::ThreemfBuffer> e1 =
          u1c::conv::glb_to_3mf_buffer(g.build(node_matrix(nullptr, 0, zero), "[0]"));
      check(err_is(e1, u1c::ErrKind::InvalidArgument, "零缩放"),
            "3.3 全零 matrix → InvalidArgument", e1.has_value() ? "" : e1.error().message);
      float zs[3] = {0, 1, 1};
      u1c::Result<u1c::conv::ThreemfBuffer> e2 = u1c::conv::glb_to_3mf_buffer(
          g.build(node_trs(nullptr, 0, t, q, zs), "[0]"));
      check(err_is(e2, u1c::ErrKind::InvalidArgument, "零缩放"),
            "3.4 TRS 零缩放 → InvalidArgument", e2.has_value() ? "" : e2.error().message);
    }
  }

  // ---- 4. 镜像（负缩放两遍法）-------------------------------------------------
  {
    // 混用：同 mesh 两实例，scale (1,1,1) 与 (-1,1,1)
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int ia = g.idx_acc({0, 1, 2});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + "}]",
               "box");
    float sp[3] = {1, 1, 1}, sn[3] = {-1, 1, 1}, tz[3] = {0, 0, 0}, qi[4] = {0, 0, 0, 1};
    std::string nodes = "[" + node_trs("a", 0, tz, qi, sp) + "," +
                        node_trs("b", 0, tz, qi, sn) + "]";
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        u1c::conv::glb_to_3mf_buffer(g.build(nodes, "[0,1]"));
    check(r.has_value(), "4.1 镜像混用转换成功", r.has_value() ? "" : r.error().message);
    if (r) {
      const u1c::Json& rep = r.value().report;
      check(rep["models"].size() == 2 &&
                rep["models"][0].value("name", std::string()) == "box" &&
                rep["models"][1].value("name", std::string()) == "box_mirrored",
            "4.1 混用符号 → box / box_mirrored 两模型");
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/mirror.3mf", r.value().data);
      std::vector<Tri> t0 = object_triangles(doc.value(), "3D/Objects/box.model");
      std::vector<Tri> t1 = object_triangles(doc.value(), "3D/Objects/box_mirrored.model");
      std::vector<std::array<double, 3>> v0 = object_vertices(doc.value(), "3D/Objects/box.model");
      std::vector<std::array<double, 3>> v1 =
          object_vertices(doc.value(), "3D/Objects/box_mirrored.model");
      check(t0.size() == 1 && t1.size() == 1 && t0[0] == Tri{{0, 1, 2}} &&
                t1[0] == Tri{{0, 2, 1}},
            "4.2 镜像变体三角形逐组 (v1,v3,v2) 翻绕序");
      bool vsame = v0.size() == v1.size() && v0.size() == 3;
      for (size_t i = 0; vsame && i < v0.size(); ++i)
        vsame = v0[i] == v1[i];
      check(vsame, "4.3 镜像变体顶点与原件一致（不复制顶点，只翻索引）");
      const u1c::Json& objs = rep["objects"];
      check(objs.size() == 1 && objs[0].value("kind", std::string()) == "assembly" &&
                objs[0]["parts"].size() == 2,
            "4.4 单容器（根装配）双 part");
    }
    // 纯负：单实例 scale(-1,1,1) → 基名无后缀，绕序同样翻
    GlbBuilder g2;
    int pa2 = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int ia2 = g2.idx_acc({0, 1, 2});
    g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa2) +
                "},\"indices\":" + std::to_string(ia2) + "}]",
                "box");
    u1c::Result<u1c::conv::ThreemfBuffer> r2 = u1c::conv::glb_to_3mf_buffer(
        g2.build(node_trs(nullptr, 0, tz, qi, sn), "[0]"));
    check(r2.has_value() && r2.value().report["models"].size() == 1 &&
              r2.value().report["models"][0].value("name", std::string()) == "box",
          "4.5 纯负单模型不加 _mirrored 后缀",
          r2.has_value() ? "" : r2.error().message);
    if (r2) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/pureneg.3mf", r2.value().data);
      std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/box.model");
      check(t.size() == 1 && t[0] == Tri{{0, 2, 1}}, "4.6 纯负绕序已翻");
    }
  }

  // ---- 5. strip/fan/退化/材质色 ----------------------------------------------
  {
    // strip：4 顶点 u16 索引 [0,1,2,3] → (0,1,2),(1,3,2)
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0.1f, 0.1f, 0, 0, 0.1f, 0});
    int ia = g.idx_acc16({0, 1, 2, 3});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + ",\"mode\":5}]");
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        u1c::conv::glb_to_3mf_buffer(g.build(node_leaf(0), "[0]"));
    check(r.has_value(), "5.1 strip 转换成功", r.has_value() ? "" : r.error().message);
    if (r) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/strip.3mf", r.value().data);
      std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/mesh_1.model");
      check(t.size() == 2 && t[0] == Tri{{0, 1, 2}} && t[1] == Tri{{1, 3, 2}},
            "5.1 strip 三角化（奇数位翻转保绕序）");
    }
  }
  {
    // fan：[0,1,2,3] → (0,1,2),(0,2,3)
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0.1f, 0.1f, 0, 0, 0.1f, 0});
    int ia = g.idx_acc({0, 1, 2, 3});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + ",\"mode\":6}]");
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        u1c::conv::glb_to_3mf_buffer(g.build(node_leaf(0), "[0]"));
    check(r.has_value(), "5.2 fan 转换成功", r.has_value() ? "" : r.error().message);
    if (r) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/fan.3mf", r.value().data);
      std::vector<Tri> t = object_triangles(doc.value(), "3D/Objects/mesh_1.model");
      check(t.size() == 2 && t[0] == Tri{{0, 1, 2}} && t[1] == Tri{{0, 2, 3}},
            "5.2 fan 三角化");
    }
  }
  {
    // 退化：idx [0,1,2, 0,1,1] → 1 三角 + dropped_degenerate=1
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int ia = g.idx_acc({0, 1, 2, 0, 1, 1});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + "}]");
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        u1c::conv::glb_to_3mf_buffer(g.build(node_leaf(0), "[0]"));
    check(r.has_value() && r.value().report["models"][0].value("dropped_degenerate", -1) == 1 &&
              r.value().report["models"][0].value("triangles", -1) == 1,
          "5.3 退化三角形过滤 + 计数", r.has_value() ? "" : r.error().message);
  }
  {
    // 材质色：0.5 线性灰 → #BCBCBC；无材质 → #808080（filament 槽色）
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int pb = g.pos_acc({0.5f, 0, 0, 0.6f, 0, 0, 0.5f, 0.1f, 0});
    int mt = g.mat_factor(0.5, 0.5, 0.5, 1.0);
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"material\":" + std::to_string(mt) + "}]");
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) + "}}]");
    std::string nodes = "[{\"name\":\"gray\",\"mesh\":0},{\"name\":\"plain\",\"mesh\":1}]";
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        u1c::conv::glb_to_3mf_buffer(g.build(nodes, "[0,1]"));
    check(r.has_value(), "5.4 材质转换成功", r.has_value() ? "" : r.error().message);
    if (r) {
      auto has_color = [&](const char* hex) {
        for (const auto& s : r.value().report["filament_slots"])
          if (s.value("color", std::string()) == hex) return true;
        return false;
      };
      check(has_color("#BCBCBC"), "5.4 线性 0.5 → sRGB #BCBCBC（锚点）");
      check(has_color("#808080"), "5.4 无材质默认 #808080");
    }
  }

  // ---- 6. buffer ≡ 文件版 + 确定性 -------------------------------------------
  {
    GlbBuilder g;
    int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
    int ia = g.idx_acc({0, 1, 2});
    g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
               "},\"indices\":" + std::to_string(ia) + "}]");
    std::vector<uint8_t> glb = g.build(node_leaf(0), "[0]");
    std::string glb_path = tmp + "/case.glb";
    u1c::fsio::write_file(
        glb_path,
        std::string_view(reinterpret_cast<const char*>(glb.data()), glb.size()));
    std::string out_path = tmp + "/case_file.3mf";
    u1c::Result<u1c::Json> fr = u1c::conv::glb_to_3mf(glb_path, out_path);
    u1c::Result<u1c::conv::ThreemfBuffer> br = u1c::conv::glb_to_3mf_buffer(glb);
    check(fr.has_value() && br.has_value(), "6.1 文件/buffer 双路转换成功",
          fr.has_value() || br.has_value() ? "" : fr.error().message);
    if (fr && br) {
      u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(out_path);
      u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/case_buf.3mf", br.value().data);
      check(fd.has_value() && bd.has_value() && same_entries(fd.value(), bd.value()),
            "6.1 文件版与内存版产物条目级逐字节一致");
      u1c::Json frn = fr.value();
      frn["output"] = "<memory>";
      frn.erase("source");
      check(frn == br.value().report, "6.2 报告除 output/source 外逐键一致");
      // 确定性：同请求跨调用条目字节恒等
      u1c::Result<u1c::conv::ThreemfBuffer> again = u1c::conv::glb_to_3mf_buffer(glb);
      bool det = again.has_value();
      if (det) {
        u1c::Result<u1c::ThreemfDoc> d2 =
            load_buffer(tmp + "/case_buf2.3mf", again.value().data);
        det = d2.has_value() && bd.has_value() && same_entries(bd.value(), d2.value());
      }
      check(det, "6.3 同请求跨调用条目字节恒等（p:UUID 种子确定性）");
    }
  }

  // ---- 7. 错误面 --------------------------------------------------------------
  {
    std::vector<uint8_t> bad_magic(16, 'x');
    check(err_is(u1c::conv::glb_to_3mf_buffer(bad_magic), u1c::ErrKind::Parse, "魔数"),
          "7.1 坏魔数 → Parse", "");

    check(err_is(u1c::conv::glb_to_3mf_buffer(pack_glb("{not json", {})),
                  u1c::ErrKind::Parse, "GLB 解析失败"),
          "7.2 坏 JSON → Parse", "");

    {
      GlbBuilder g2;  // 结构健全的载体（空 meshes 会在 cgltf 指针修正期先失败）
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::glb_to_3mf_buffer(
          g2.build(node_leaf(0), "[0]",
                   ",\"extensionsRequired\":[\"KHR_draco_mesh_compression\"]"));
      check(err_is(e, u1c::ErrKind::InvalidArgument, "不支持的必需扩展"),
            "7.3 required draco → InvalidArgument", e.has_value() ? "" : e.error().message);
    }

    {
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      check(err_is(u1c::conv::glb_to_3mf_buffer(g2.build(node_leaf(0), "[0]", "", true)),
                    u1c::ErrKind::InvalidArgument, "uri buffer"),
            "7.4 uri buffer → InvalidArgument", "");
    }
    {
      GlbBuilder g2;
      int p = g2.pos_acc_short({0, 0, 0, 100, 0, 0, 0, 100, 0});
      int i = g2.idx_acc({0, 1, 2});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) +
                  "},\"indices\":" + std::to_string(i) + "}]");
      check(err_is(u1c::conv::glb_to_3mf_buffer(g2.build(node_leaf(0), "[0]")),
                    u1c::ErrKind::InvalidArgument, "POSITION 必须是"),
            "7.5 POSITION 5122 → InvalidArgument", "");
    }
    {
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, std::nanf("1"), 0, 0, 0, 0.1f, 0});
      int i = g2.idx_acc({0, 1, 2});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) +
                  "},\"indices\":" + std::to_string(i) + "}]");
      check(err_is(u1c::conv::glb_to_3mf_buffer(g2.build(node_leaf(0), "[0]")),
                    u1c::ErrKind::Parse, "非有限值"),
            "7.6 NaN 顶点 → Parse", "");
    }
    {
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int i = g2.idx_acc({0, 1, 5});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) +
                  "},\"indices\":" + std::to_string(i) + "}]");
      check(err_is(u1c::conv::glb_to_3mf_buffer(g2.build(node_leaf(0), "[0]")),
                    u1c::ErrKind::Parse, "索引越界"),
            "7.7 索引越界 → Parse", "");
    }
    {  // 环：nodes[0] → nodes[1] → nodes[0]。cgltf 在解析期即拒（多父/环结构
       // 非法）——更早于本仓 census 的 on_path 检查（后者是解析后的纵深防御）
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      std::string nodes = "[{\"mesh\":0,\"children\":[1]},{\"children\":[0]}]";
      u1c::Result<u1c::conv::ThreemfBuffer> e =
          u1c::conv::glb_to_3mf_buffer(g2.build(nodes, "[0]"));
      check(err_is(e, u1c::ErrKind::Parse, "GLB 解析失败"),
            "7.8 节点环 → 解析期拒绝（不悬挂不崩溃）", e.has_value() ? "" : e.error().message);
    }
    {  // 深度 34 链（根 = 深度 0，叶在深度 33）
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      std::string nodes = "[";
      for (int i = 0; i < 33; ++i)
        nodes += (i ? "," : "") + std::string("{\"children\":[") + std::to_string(i + 1) + "]}";
      nodes += ",{\"mesh\":0}]";
      check(err_is(u1c::conv::glb_to_3mf_buffer(g2.build(nodes, "[0]")),
                    u1c::ErrKind::InvalidArgument, "层级过深"),
            "7.9 层深 34 → InvalidArgument", "");
    }
    {
      GlbBuilder g2;
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "}}]");
      check(err_is(u1c::conv::glb_to_3mf_buffer(g2.build("[]", "[]")),
                    u1c::ErrKind::InvalidArgument, "场景为空"),
            "7.10 空场景 → InvalidArgument", "");
    }
    {
      GlbBuilder g2;  // 仅点图元 → 全跳过 → 场景为空（无有效几何）
      int p = g2.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      g2.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(p) + "},\"mode\":0}]");
      check(err_is(u1c::conv::glb_to_3mf_buffer(g2.build(node_leaf(0), "[0]")),
                    u1c::ErrKind::InvalidArgument, "无有效几何"),
            "7.11 仅点图元 → 无有效几何", "");
    }
    {
      check(err_is(u1c::conv::glb_to_3mf_buffer(std::vector<uint8_t>()),
                    u1c::ErrKind::Parse, "魔数"),
            "7.12 空字节 → Parse", "");
    }
  }

  // ---- 8. options 参数面（settings 四键 + color_overrides）+ glb_scan ----------
  {
    // 载体：两 mesh（gray 材质 0.5 线性灰 / plain 无材质），双顶层节点
    auto build_two = []() {
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int pb = g.pos_acc({0.5f, 0, 0, 0.6f, 0, 0, 0.5f, 0.1f, 0});
      int mt = g.mat_factor(0.5, 0.5, 0.5, 1.0);
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"material\":" + std::to_string(mt) + "}]", "gray");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pb) + "}}]", "plain");
      std::string nodes =
          "[{\"name\":\"gray\",\"mesh\":0},{\"name\":\"plain\",\"mesh\":1}]";
      return g.build(nodes, "[0,1]");
    };
    auto slot_of = [](const u1c::Json& rep, const char* hex) -> const u1c::Json* {
      for (const auto& s : rep["filament_slots"])
        if (s.value("color", std::string()) == hex) return &s;
      return nullptr;
    };

    // 8.1 settings 四键（nozzle 0.6 → resolved 回显 + 机型变体切换）
    {
      u1c::Json opt = u1c::Json{{"nozzle", "0.6"}};
      u1c::Result<u1c::conv::ThreemfBuffer> r =
          u1c::conv::glb_to_3mf_buffer(build_two(), opt);
      check(r.has_value(), "8.1 options settings 转换成功",
            r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& st = r.value().report["settings"];
        check(st.value("nozzle", std::string()) == "0.6" &&
                  st.value("machine_id", std::string()) == "Snapmaker U1 (0.6 nozzle)",
              "8.1 nozzle 0.6 → 机型变体 Snapmaker U1 (0.6 nozzle)");
      }
    }

    // 8.2 color_overrides 全覆盖同色 → 单槽；部分覆盖 → 材质色保留
    {
      u1c::Json both = u1c::Json{{"color_overrides",
                                  u1c::Json{{"gray", "#112233"}, {"plain", "#112233"}}}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::glb_to_3mf_buffer(build_two(), both);
      check(r.has_value(), "8.2 全覆盖转换成功", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& rep = r.value().report;
        check(rep["filament_slots"].size() == 1 &&
                  slot_of(rep, "#112233") != nullptr &&
                  (*slot_of(rep, "#112233"))["models"].size() == 2,
              "8.2 全覆盖同色 → 单耗材槽含双部件");
        check(slot_of(rep, "#BCBCBC") == nullptr && slot_of(rep, "#808080") == nullptr,
              "8.2 材质默认色不再分槽");
      }
      u1c::Json part = u1c::Json{{"color_overrides", u1c::Json{{"plain", "#445566"}}}};
      u1c::Result<u1c::conv::ThreemfBuffer> r2 = u1c::conv::glb_to_3mf_buffer(build_two(), part);
      check(r2.has_value(), "8.2 部分覆盖转换成功", r2.has_value() ? "" : r2.error().message);
      if (r2) {
        const u1c::Json& rep = r2.value().report;
        const u1c::Json* s1 = slot_of(rep, "#BCBCBC");
        const u1c::Json* s2 = slot_of(rep, "#445566");
        check(s1 && s2 && (*s1)["models"].size() == 1 &&
                  (*s1)["models"][0].get<std::string>() == "gray" &&
                  (*s2)["models"][0].get<std::string>() == "plain",
              "8.2 部分覆盖：gray 保持材质色 #BCBCBC、plain 换 #445566");
      }
    }

    // 8.3 options 参数面：全键表工艺键（正向落盘/回显）+ 错误面（非对象 /
    //     未知键 / 坏值 / 坏色 / 未知部件）
    {
      std::vector<uint8_t> glb = build_two();
      u1c::Json craft = u1c::Json{{"nozzle", "0.6"},
                                   {"layer_height", "0.12"},
                                   {"wall_loops", "3"},
                                   {"ironing_type", "top"},
                                   {"initial_layer_speed", "35"}};
      u1c::Result<u1c::conv::ThreemfBuffer> ok_r = u1c::conv::glb_to_3mf_buffer(glb, craft);
      check(ok_r.has_value(), "8.3 全键表工艺键转换成功",
            ok_r.has_value() ? "" : ok_r.error().message);
      if (ok_r) {
        const u1c::Json& st = ok_r.value().report["settings"];
        check(st["nozzle"] == "0.6" && st["layer_height"] == "0.12" &&
                  st["wall_loops"] == "3" && st["ironing_type"] == "top" &&
                  st["initial_layer_speed"] == "35",
              "8.3 settings 回显校验后原样（槽位键 + 直写工艺键）", st.dump());
        u1c::Result<u1c::ThreemfDoc> doc =
            load_buffer(tmp + "/craft.3mf", ok_r.value().data);
        bool land = false;
        if (doc) {
          u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
          if (ps) {
            const u1c::Json& cfg = ps.value();
            land = cfg["layer_height"] == "0.12" && cfg["wall_loops"] == "3" &&
                   cfg["ironing_type"] == "top" && cfg["initial_layer_speed"] == "35" &&
                   cfg["printer_settings_id"] == "Snapmaker U1 (0.6 nozzle)";
          }
        }
        check(land, "8.3 工艺键直写 project_settings（槽位键随机型链带入）",
              doc.has_value() ? "" : doc.error().message);
      }
      u1c::Json arr = u1c::Json::array();
      arr.push_back("nozzle");
      check(err_is(u1c::conv::glb_to_3mf_buffer(glb, arr), u1c::ErrKind::InvalidArgument,
                   "options: 必须是对象"),
            "8.3 options 非对象 → InvalidArgument", "");
      u1c::Json unk = u1c::Json{{"threads", "8"}};
      check(err_is(u1c::conv::glb_to_3mf_buffer(glb, unk), u1c::ErrKind::InvalidArgument,
                   "settings: 未知字段 threads"),
            "8.3 未知 settings 键 → InvalidArgument（与 manifest/mesh 同文案）", "");
      u1c::Json badnum = u1c::Json{{"wall_loops", 3}};
      check(err_is(u1c::conv::glb_to_3mf_buffer(glb, badnum), u1c::ErrKind::InvalidArgument,
                   "settings.wall_loops: 必须是字符串"),
            "8.3 数字值 → InvalidArgument（只检不归一）", "");
      u1c::Json badenum = u1c::Json{{"ironing_type", "zzz"}};
      check(err_is(u1c::conv::glb_to_3mf_buffer(glb, badenum), u1c::ErrKind::InvalidArgument,
                   "settings.ironing_type: 必须是以下值之一"),
            "8.3 坏枚举 → InvalidArgument（表内 enum_values 裁决）", "");
      u1c::Json badc = u1c::Json{{"color_overrides", u1c::Json{{"gray", "blue"}}}};
      check(err_is(u1c::conv::glb_to_3mf_buffer(glb, badc), u1c::ErrKind::InvalidArgument,
                   "#RRGGBB"),
            "8.3 坏色 → InvalidArgument", "");
      u1c::Json ghost = u1c::Json{{"color_overrides", u1c::Json{{"no_such_part", "#112233"}}}};
      check(err_is(u1c::conv::glb_to_3mf_buffer(glb, ghost), u1c::ErrKind::InvalidArgument,
                   "未知部件"),
            "8.3 未知部件名 → InvalidArgument（防 scan/convert 配置漂移）", "");
    }

    // 8.4 空对象 ≡ 无参（默认产物不变——v1 行为回归）
    {
      std::vector<uint8_t> glb = build_two();
      u1c::Result<u1c::conv::ThreemfBuffer> a = u1c::conv::glb_to_3mf_buffer(glb);
      u1c::Result<u1c::conv::ThreemfBuffer> b =
          u1c::conv::glb_to_3mf_buffer(glb, u1c::Json::object());
      u1c::Result<u1c::ThreemfDoc> da = a ? load_buffer(tmp + "/opt_a.3mf", a.value().data)
                                          : u1c::Result<u1c::ThreemfDoc>(u1c::fail(u1c::ErrKind::Internal, "转换失败"));
      u1c::Result<u1c::ThreemfDoc> db = b ? load_buffer(tmp + "/opt_b.3mf", b.value().data)
                                          : u1c::Result<u1c::ThreemfDoc>(u1c::fail(u1c::ErrKind::Internal, "转换失败"));
      check(a.has_value() && b.has_value() && da.has_value() && db.has_value() &&
                same_entries(da.value(), db.value()),
            "8.4 空对象与缺省参数产物逐条目一致");
    }

    // 8.5 glb_scan：名单（含 _mirrored）+ 默认色 + 未引用告警 + 与转换一致
    {
      // 混用符号 + 一个未引用 mesh（mesh 2 不入场景）
      GlbBuilder g;
      int pa = g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0});
      int ia = g.idx_acc({0, 1, 2});
      int pc = g.pos_acc({0.9f, 0, 0, 0.9f, 0.1f, 0, 0.9f, 0, 0.1f});
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pa) +
                 "},\"indices\":" + std::to_string(ia) + "}]", "box");
      g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pc) + "}}]", "unused");
      float sp[3] = {1, 1, 1}, sn[3] = {-1, 1, 1}, tz[3] = {0, 0, 0}, qi[4] = {0, 0, 0, 1};
      std::string nodes = "[" + node_trs("a", 0, tz, qi, sp) + "," +
                          node_trs("b", 0, tz, qi, sn) + "]";
      std::vector<uint8_t> glb = g.build(nodes, "[0,1]");
      std::string glb_path = tmp + "/scan_case.glb";
      u1c::fsio::write_file(
          glb_path,
          std::string_view(reinterpret_cast<const char*>(glb.data()), glb.size()));

      u1c::Result<u1c::Json> sc = u1c::conv::glb_scan(glb_path);
      check(sc.has_value(), "8.5 glb_scan 成功", sc.has_value() ? "" : sc.error().message);
      bool names_ok = false, colors_ok = false, warn_ok = false;
      if (sc) {
        const u1c::Json& ms = sc.value()["models"];
        names_ok = ms.size() == 2 &&
                   ms[0].value("name", std::string()) == "box" &&
                   ms[1].value("name", std::string()) == "box_mirrored";
        colors_ok = names_ok &&
                    ms[0].value("color", std::string()) == "#808080" &&
                    ms[1].value("color", std::string()) == "#808080";
        warn_ok = false;
        for (const auto& w : sc.value()["warnings"])
          if (w.get<std::string>().find("未被场景引用") != std::string::npos) warn_ok = true;
      }
      check(names_ok, "8.5 scan 名单含镜像变体后缀（box / box_mirrored）");
      check(colors_ok, "8.5 scan 默认色 = 材质推导（无材质 #808080）");
      check(warn_ok, "8.5 scan warnings 含未引用网格告警");

      // scan 名单 ≡ 转换报告名单（同一文件解析确定性）
      u1c::Result<u1c::conv::ThreemfBuffer> cv = u1c::conv::glb_to_3mf_buffer(glb);
      bool same = sc && cv;
      if (same) {
        const u1c::Json& rm = cv.value().report["models"];
        same = rm.size() == sc.value()["models"].size();
        for (size_t i = 0; same && i < rm.size(); ++i)
          same = rm[i].value("name", std::string()) ==
                 sc.value()["models"][i].value("name", std::string());
      }
      check(same, "8.5 scan 与 convert 模型名单逐字一致（color_overrides 键域）");

      // scan 错误面：文件缺失 → NotFound；坏魔数 → Parse
      check(err_is(u1c::conv::glb_scan(tmp + "/no_such.glb"), u1c::ErrKind::NotFound,
                   "file not found"),
            "8.5 scan 文件缺失 → NotFound", "");
      std::string bad = tmp + "/scan_bad.glb";
      u1c::fsio::write_file(bad, "not a glb container");
      check(err_is(u1c::conv::glb_scan(bad), u1c::ErrKind::Parse, "魔数"),
            "8.5 scan 坏魔数 → Parse", "");
    }
  }

  // ---- 9. max_colors 颜色上限（1-32 缺省 32；>N 聚色到 ≤N） ------------------
  {
    // 色表（work/gen_maxcolors_table.py 离线生成并验证）：21 远色头两两
    // ΔE(CIE76) ≥ 41 > 聚色阈值 40（贪心零并簇）+ 19 近重色（对头 ∈ [8,15]、
    // 对其余头 ≥ 41 → 贪心各归唯头簇）。factor = srgb_lin(byte/255)，9 位
    // 十进制经 float32（cgltf_float）→ linear_to_srgb_byte 逐字节还原。
    struct McColor { double f[3]; const char* hex; };
    const McColor far21[] = {
        {{0.00212468888, 0.0122864884, 0.0578054302}, "#071D44"},
        {{0.0051815167, 0.0437350293, 0.00856812562}, "#103B17"},
        {{0.00856812562, 0, 1}, "#1700FF"},
        {{0.0262412219, 0.37123768, 0.20863687}, "#2DA47E"},
        {{0.0273208916, 0.0975873471, 0.637596874}, "#2E58D1"},
        {{0.0437350293, 0.19806932, 0.00121410793}, "#3B7B04"},
        {{0.0886555863, 0.879622397, 0.000303526984}, "#54F101"},
        {{0.187820772, 0.102241733, 0.111932428}, "#785A5E"},
        {{0.205078736, 0.00334653576, 0.0129830323}, "#7D0B1E"},
        {{0.2195262, 0.12743768, 0.0116122452}, "#81641C"},
        {{0.242281122, 0.00212468888, 0.138431615}, "#870768"},
        {{0.270497791, 0.527115126, 0.79129794}, "#8EC0E6"},
        {{0.376262123, 0.955973353, 0.2195262}, "#A5FA81"},
        {{0.48514994, 0.00212468888, 0.783537792}, "#B907E5"},
        {{0.651405637, 0.768151147, 0.48514994}, "#D3E3B9"},
        {{0.737910409, 0.533276404, 0.0481718242}, "#DFC13E"},
        {{0.879622397, 0.109461711, 0.0382043716}, "#F15D37"},
        {{0.921581856, 0.00856812562, 0.138431615}, "#F61768"},
        {{0.938685728, 0.36130678, 0.814846572}, "#F8A2E9"},
        {{0.991102097, 0.0091340587, 0.48514994}, "#FE18B9"},
        {{1, 0.417885071, 0.332451536}, "#FFAD9C"},
    };
    const McColor dup19[] = {
        {{0, 0.00560539162, 0.0481718242}, "#00113E"},
        {{0, 0.0221738848, 0.00151763492}, "#002905"},
        {{0, 0.450785783, 0.254152094}, "#00B38A"},
        {{0.00972121732, 0.144128471, 0.814846572}, "#196AE9"},
        {{0.019382361, 0.2195262, 0}, "#268100"},
        {{0.049706566, 0.98225055, 0}, "#3FFD00"},
        {{0.230740049, 0.124771818, 0.171441101}, "#846373"},
        {{0.155926464, 0, 0.00273174285}, "#6E0009"},
        {{0.19806932, 0.0908417112, 0}, "#7B5500"},
        {{0.177888416, 0.000303526984, 0.138431615}, "#750168"},
        {{0.181164244, 0.527115126, 0.887923118}, "#76C0F2"},
        {{0.304987314, 1, 0.29177065}, "#96FF93"},
        {{0.637596874, 0.00402471702, 0.930110858}, "#D10DF7"},
        {{0.783537792, 0.964686248, 0.637596874}, "#E5FBD1"},
        {{0.930110858, 0.651405637, 0.0630100177}, "#F7D347"},
        {{0.879622397, 0.109461711, 0.0185002201}, "#F15D25"},
        {{1, 0.052860647, 0.19461783}, "#FF417A"},
        {{0.938685728, 0.391572478, 0.991102097}, "#F8A8FE"},
        {{1, 0.341914425, 0.318546778}, "#FF9E99"},
    };
    const int NFAR = 21, NDUP = 19, NTOTAL = 40;

    // 独立 ΔE 自检（镜像 filament.cpp 公式，不复用内核代码）：远色两两
    // ≥ 41、近重色对全体远色最近距 ∈ [8,15]（对头）——防色表誊抄漂移。
    {
      auto lin = [](double u) {
        return u <= 0.04045 ? u / 12.92 : std::pow((u + 0.055) / 1.055, 2.4);
      };
      auto hd = [](char ch) {
        return ch <= '9' ? ch - '0' : (ch | 32) - 'a' + 10;
      };
      auto lab_of = [&](const McColor& c) {
        double r = lin((hd(c.hex[1]) * 16 + hd(c.hex[2])) / 255.0);
        double g = lin((hd(c.hex[3]) * 16 + hd(c.hex[4])) / 255.0);
        double b = lin((hd(c.hex[5]) * 16 + hd(c.hex[6])) / 255.0);
        double x = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047;
        double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        double z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883;
        auto f = [](double t) {
          return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0;
        };
        double fx = f(x), fy = f(y), fz = f(z);
        return std::array<double, 3>{116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)};
      };
      auto de = [&](const McColor& a, const McColor& b) {
        auto la = lab_of(a), lb = lab_of(b);
        return std::sqrt(std::pow(la[0] - lb[0], 2) + std::pow(la[1] - lb[1], 2) +
                         std::pow(la[2] - lb[2], 2));
      };
      double min_far = 1e9, max_dup_head = 0, min_dup_other = 1e9;
      for (int i = 0; i < NFAR; ++i)
        for (int j = i + 1; j < NFAR; ++j) min_far = std::min(min_far, de(far21[i], far21[j]));
      for (const auto& d : dup19)
        for (int j = 0; j < NFAR; ++j) {
          double v = de(d, far21[j]);
          max_dup_head = std::max(max_dup_head, v < 20.0 ? v : 0);
          min_dup_other = std::min(min_dup_other, v < 20.0 ? 1e9 : v);
        }
      check(min_far >= 41.0, "9.0 色表自检：远色两两 ΔE ≥ 41（阈值 40 上方）",
            "min=" + jnum(min_far));
      check(max_dup_head >= 8.0 && max_dup_head <= 15.0,
            "9.0 色表自检：每近重色对某头 ΔE ∈ [8,15]（贪心必并簇）");
      check(min_dup_other >= 41.0, "9.0 色表自检：近重色对其余头 ΔE ≥ 41（不误并）");
    }

    // 载体：n 个远色（取前缀）+ 全部近重色 = 40 色平铺 GLB（每 mesh 一材质）
    auto build_n = [&](int nfar, bool with_dups) {
      GlbBuilder g;
      std::vector<int> pos = {g.pos_acc({0, 0, 0, 0.1f, 0, 0, 0, 0.1f, 0})};
      std::string nodes, roots;
      int nm = 0;
      auto push = [&](const McColor& c) {
        int m = g.mat_factor(c.f[0], c.f[1], c.f[2], 1.0);
        g.add_mesh("[{\"attributes\":{\"POSITION\":" + std::to_string(pos[0]) +
                   "},\"material\":" + std::to_string(m) + "}]");
        if (nm) nodes += ",";
        nodes += node_leaf(nm);
        if (nm) roots += ",";
        roots += std::to_string(nm);
        ++nm;
      };
      for (int i = 0; i < nfar; ++i) push(far21[i]);
      if (with_dups)
        for (int i = 0; i < NDUP; ++i) push(dup19[i]);
      return g.build(nodes, "[" + roots + "]");  // roots 须带括号（见 §1 用例）
    };

    // 9.1 默认（缺省 32）：40 色 → 贪心 21 簇 ≤ 32 → cluster，merges=19；
    //     槽色 = 远色头序（簇首），分组并集覆盖 0..39，跨调用确定性
    {
      std::vector<uint8_t> glb = build_n(NFAR, true);
      u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::glb_to_3mf_buffer(glb);
      check(r.has_value(), "9.1 40 色默认转换成功", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& ca = r.value().report["count_align"];
        check(ca.value("n_source", -1) == NTOTAL && ca.value("m_template", -1) == 32 &&
                  ca.value("k_out", -1) == NFAR &&
                  ca.value("status", std::string()) == "cluster" &&
                  ca.value("forced", true) == false &&
                  ca["merges"].size() == NDUP,
              "9.1 count_align = 40→21 cluster（贪心并 19，未触发强制合并）");
        const u1c::Json& slots = r.value().report["filament_slots"];
        check(slots.size() == NFAR, "9.1 输出 21 槽（≤ 32）");
        bool head_order = slots.size() == NFAR;
        for (int i = 0; head_order && i < NFAR; ++i)
          head_order = slots[i].value("color", std::string()) == far21[i].hex;
        check(head_order, "9.1 槽色 = 远色头序（代表色取组内首个）");
        std::vector<bool> hit(NTOTAL, false);
        int covered = 0;
        for (const auto& s : slots)
          for (int si : s["source_indices"]) {
            if (!hit[si]) { hit[si] = true; ++covered; }
          }
        check(covered == NTOTAL, "9.1 分组并集恰覆盖 0..39（防丢色）");
        u1c::Result<u1c::conv::ThreemfBuffer> r2 = u1c::conv::glb_to_3mf_buffer(glb);
        bool det = r2.has_value();
        if (det) {
          const u1c::Json& s2 = r2.value().report["filament_slots"];
          det = s2.size() == slots.size();
          for (size_t i = 0; det && i < slots.size(); ++i)
            det = s2[i].value("color", std::string()) ==
                  slots[i].value("color", std::string());
        }
        check(det, "9.1 同请求跨调用槽色序列恒等（确定性）");
      }
    }

    // 9.2 max_colors=16：21 簇 > 16 → 最近簇对强制合并到恰 16（forced_merge）
    {
      std::vector<uint8_t> glb = build_n(NFAR, true);
      u1c::Json opt = u1c::Json{{"max_colors", 16}};
      u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::glb_to_3mf_buffer(glb, opt);
      check(r.has_value(), "9.2 max_colors=16 转换成功", r.has_value() ? "" : r.error().message);
      if (r) {
        const u1c::Json& ca = r.value().report["count_align"];
        check(ca.value("n_source", -1) == NTOTAL && ca.value("m_template", -1) == 16 &&
                  ca.value("k_out", -1) == 16 &&
                  ca.value("status", std::string()) == "forced_merge" &&
                  ca.value("forced", false) == true && ca["merges"].size() == 14,
              "9.2 count_align = 40→16 forced_merge（强制合并 5 次 + 贪心 19）");
      }
    }

    // 9.3 ≤N 直通：12 色默认 → trim（k=12, m=32——旧模板 8 槽口径已放开）；
    //     3 色 max_colors=3 → direct（n == m 不聚色）
    {
      std::vector<uint8_t> glb12 = build_n(12, false);
      u1c::Result<u1c::conv::ThreemfBuffer> r12 = u1c::conv::glb_to_3mf_buffer(glb12);
      check(r12.has_value(), "9.3 12 色默认转换成功", r12.has_value() ? "" : r12.error().message);
      if (r12) {
        const u1c::Json& ca = r12.value().report["count_align"];
        const u1c::Json& slots = r12.value().report["filament_slots"];
        check(ca.value("n_source", -1) == 12 && ca.value("m_template", -1) == 32 &&
                  ca.value("k_out", -1) == 12 &&
                  ca.value("status", std::string()) == "trim" && slots.size() == 12,
              "9.3 12 色 ≤ 32 → trim 1:1 直通（不再受模板 8 槽约束）");
      }
      std::vector<uint8_t> glb3 = build_n(3, false);
      u1c::Json opt3 = u1c::Json{{"max_colors", 3}};
      u1c::Result<u1c::conv::ThreemfBuffer> r3 = u1c::conv::glb_to_3mf_buffer(glb3, opt3);
      check(r3.has_value(), "9.3 3 色 max_colors=3 转换成功", r3.has_value() ? "" : r3.error().message);
      if (r3) {
        const u1c::Json& ca = r3.value().report["count_align"];
        check(ca.value("k_out", -1) == 3 && ca.value("status", std::string()) == "direct",
              "9.3 n == m → direct（1:1 不聚色）");
      }
    }

    // 9.4 错误面：0 / -1 / 33 / 1.5 / "16" / true → InvalidArgument "1-32"
    {
      std::vector<uint8_t> glb = build_n(2, false);
      const std::pair<u1c::Json, const char*> bads[] = {
          {u1c::Json{{"max_colors", 0}}, "0"},
          {u1c::Json{{"max_colors", -1}}, "-1"},
          {u1c::Json{{"max_colors", 33}}, "33"},
          {u1c::Json{{"max_colors", 1.5}}, "1.5"},
          {u1c::Json{{"max_colors", "16"}}, "\"16\""},
          {u1c::Json{{"max_colors", true}}, "true"},
      };
      for (const auto& [opt, tag] : bads) {
        std::string what = std::string("9.4 max_colors=") + tag + " → InvalidArgument";
        check(err_is(u1c::conv::glb_to_3mf_buffer(glb, opt), u1c::ErrKind::InvalidArgument,
                     "1-32"),
              what.c_str(), "");
      }
    }
  }

  if (g_failed) {
    std::printf("\nFAILED: %d\n", g_failed);
    return 2;
  }
  std::printf("\n全部通过\n");
  return 0;
}
