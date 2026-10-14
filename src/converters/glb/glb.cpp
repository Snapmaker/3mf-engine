// GLB(glTF 2.0 二进制)→ Orca 工程 3MF 组装转换前端(第四功能单元 u1c_conv_glb)。
// 解析层 vendored cgltf v1.14(third_party/cgltf/cgltf.h,MIT);组装管线零改动——
// 解析完直调 converters/mesh/assemble.h(与 stl/mesh 同一管线)。协议公开面与
// 映射边界见 include/u1c/converters.hpp 头注释。
//
// ── 五个硬点(与 STL 前端的本质差异)──────────────────────────────────────
//  1. 单位×1000 + Y-up→Z-up:合成根装配 xf = {r=(90,0,0), s=(1000³)},顶点
//     保持 glTF 原值(米);p·diag(1000)·Rx(90°) 把 (x,y,z) 映为 (1000x,−1000z,
//     1000y)mm。Scene.unit 恒 millimeter。
//  2. 变换分解:glTF 列向量约定 → 本仓行向量(Xf::mat12)目标 = 列主序矩阵的
//     转置;四元数经矩阵路径提取欧拉(万向锁内分支可精确往返);matrix 节点
//     分解 TRS(剪切报错、零缩放报错、负 det 把镜像留在 s——绝不取 |s|)。
//  3. 负缩放(镜像)两遍法:Pass A DFS 普查每网格正/负符号实例(兼环检测与
//     深度上限);Pass B 注册变体——混用符号的网格镜像实例名加 "_mirrored",
//     几何 = 顶点原拷 + 索引逐三角形翻绕序 (a,c,b)。
//  4. 颜色线性→sRGB:baseColorFactor 是线性空间,3MF 十六进制是 sRGB;
//     0.5 → #BCBCBC(e2e 断言锚点)。纹理/半透明 → warning 后按 factor 纯色。
//  5. 三角化:TRIANGLE_STRIP 奇偶翻转 / TRIANGLE_FAN 扇面;点线模式跳过。
//  6. 参数面 v2:options = 四键 settings(与 manifest/mesh 同表同文案)+
//     color_overrides 逐部件覆盖材质色。部件名单 = glb_scan 预解析返回的
//     最终模型名(经名字池去重/多图元 _N/混符号 _mirrored 后缀,与转换期
//     register_variant 逐字一致——同一文件解析确定性保证两次名单不漂移);
//     未知部件名 → InvalidArgument(配置过期防静默丢弃)。
//
// cgltf 调用序列(次序固定):魔数 → cgltf_parse(GLB 自动切 chunk,BIN 零拷贝)
// → 版本/扩展/uri buffer 前置检查 → cgltf_load_buffers(nullptr)(接线
// buffers[0].data = 内嵌 bin)→ cgltf_validate(validate 的 sparse 索引
// 边界检查只在 buffer 数据接线后生效,load_buffers 必须先行)。几何读取:
// POSITION 走 cgltf_accessor_unpack_floats(内建 sparse 数据应用;values
// 读取按 accessor->stride 前进而 validate 只按元素尺寸校验,跨步口径由
// 主干补检),索引走 cgltf_accessor_read_index(uint8/16/32 通吃;索引
// accessor 若带 sparse 显式报错,不静默错数据)。
#define CGLTF_IMPLEMENTATION
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <cgltf/cgltf.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "converters/mesh/assemble.h"

#include "u1c/converters.hpp"
#include "u1c/error.hpp"
#include "u1c/result.hpp"
#include "util/fsio.h"
#include "util/text.h"

namespace u1c::conv {
namespace {

using namespace u1c::conv::detail;

// ---- 1. 命名工具 -----------------------------------------------------------

// 净化为可落盘对象名:控制字符与 Windows 保留字符(\ / : * ? " < > |)替换为
// '_',去首尾空格与点,截 120 字节(回退到 UTF-8 序列边界,不切半个字符)。
// 净化后为空由调用方决定占位名(mesh_N / assembly_N)。
std::string sanitize_name(const std::string& raw) {
  std::string s = raw;
  for (char& ch : s) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || ch == '\\' || ch == '/' || ch == ':' || ch == '*' ||
        ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|')
      ch = '_';
  }
  size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '.')) ++b;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '.')) --e;
  s = s.substr(b, e - b);
  if (s.size() > 120) {
    size_t cut = 120;
    while (cut > 0 &&
           (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80)  // 多字节尾字节
      --cut;
    s.resize(cut);
  }
  return s;
}

// 名字池:模型名与装配名共域、大小写不敏感去重(对象文件落 Windows 大小写
// 不敏感文件系统,而 assemble 的重名检查是大小写敏感的——此处统一兜住),
// 撞名取 _2/_3 后缀(生成名同步入池,后续字面同名的资产不再与生成名碰撞;
// 生成名已被占则续号)。调用方约定:入池前已净化且非空。
class NamePool {
 public:
  std::string operator()(const std::string& base) {
    auto [it, inserted] = used_.emplace(lower_key(base), 1);
    if (inserted) return base;
    for (;;) {
      std::string dedup = base + "_" + std::to_string(++it->second);
      if (used_.emplace(lower_key(dedup), 1).second) return dedup;
    }
  }

 private:
  // 池键:ASCII 小写化(Windows 大小写不敏感口径)
  static std::string lower_key(const std::string& base) {
    std::string key;
    key.reserve(base.size());
    for (char ch : base)
      key.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch);
    return key;
  }
  std::unordered_map<std::string, size_t> used_;
};

std::string node_desc(const cgltf_node* n) {
  return n->name && *n->name ? "节点「" + std::string(n->name) + "」" : "未命名节点";
}

// cgltf v1.14 无 result→文案助手(计划假设的 cgltf_error_string 不存在),
// 本地补一层——错误文案是 API 面,固定在此
const char* cgltf_reason(cgltf_result r) {
  switch (r) {
    case cgltf_result_success: return "成功";
    case cgltf_result_data_too_short: return "数据长度不足";
    case cgltf_result_unknown_format: return "未知容器格式";
    case cgltf_result_invalid_json: return "JSON chunk 非法";
    case cgltf_result_invalid_gltf: return "glTF 结构非法";
    case cgltf_result_invalid_options: return "解析选项非法";
    case cgltf_result_file_not_found: return "文件未找到";
    case cgltf_result_io_error: return "IO 错误";
    case cgltf_result_out_of_memory: return "内存不足";
    case cgltf_result_legacy_gltf: return "旧版 glTF(非 2.0)";
    default: return "未知错误";
  }
}

// ---- 2. 变换(glTF → 组装核心 Xf)--------------------------------------------
// glTF 列向量 p' = M_col·p;本仓行向量 p' = p·M ⇒ 目标 = M_colᵀ。欧拉提取走
// Xf::mat12 的 rot = mrx·mry·mrz 逐元素展开式(与组装核心同一约定,不引入
// 第二套代数)。

// 四元数(xyzw)→ 行向量旋转矩阵 T := R_col(q)ᵀ(q 内部归一化)
void quat_to_rowmat(const float q[4], double t[3][3]) {
  double x = q[0], y = q[1], z = q[2], w = q[3];
  double n = std::sqrt(x * x + y * y + z * z + w * w);
  x /= n; y /= n; z /= n; w /= n;
  t[0][0] = 1 - 2 * (y * y + z * z); t[0][1] = 2 * (x * y + w * z); t[0][2] = 2 * (x * z - y * w);
  t[1][0] = 2 * (x * y - w * z);     t[1][1] = 1 - 2 * (x * x + z * z); t[1][2] = 2 * (y * z + x * w);
  t[2][0] = 2 * (x * z + y * w);     t[2][1] = 2 * (y * z - x * w);     t[2][2] = 1 - 2 * (x * x + y * y);
}

// 行向量旋转矩阵 → 欧拉角(度)。正常区唯一解;|sy|≥1−1e-9 进万向锁分支
// (θz 取 0,锁内仍精确往返——测试把门)。
void rowmat_to_euler(const double t[3][3], double deg[3]) {
  double sy = -t[0][2];
  if (sy > 1) sy = 1;
  if (sy < -1) sy = -1;
  double rx, rz;
  if (std::fabs(sy) < 1 - 1e-9) {
    rx = std::atan2(t[1][2], t[2][2]);
    rz = std::atan2(t[0][1], t[0][0]);
  } else {
    rx = std::atan2(t[1][0] * sy, t[1][1]);
    rz = 0;
  }
  deg[0] = rx * 180.0 / kPi;
  deg[1] = std::asin(sy) * 180.0 / kPi;
  deg[2] = rz * 180.0 / kPi;
}

struct NodeXf {
  Xf xf;
  int sign = 1;  // 变换行列式符号(±1;镜像 = 负)
};

// TRS 节点:t/r/s 直取(四元数 → 欧拉);s 允许负分量(镜像走两遍法)。
Result<NodeXf> xf_from_trs(const cgltf_node* n, const std::string& where) {
  const float* arrs[3] = {n->translation, n->rotation, n->scale};
  for (const float* arr : arrs) {
    int cnt = arr == n->rotation ? 4 : 3;
    for (int i = 0; i < cnt; ++i)
      if (!std::isfinite(arr[i]))
        return fail(ErrKind::InvalidArgument, where + ": 变换值必须是有限值(NaN/Inf)");
  }
  NodeXf out;
  for (int i = 0; i < 3; ++i) {
    out.xf.t[i] = n->translation[i];
    out.xf.s[i] = n->scale[i];
  }
  if (std::sqrt(std::pow(n->rotation[0], 2) + std::pow(n->rotation[1], 2) +
                std::pow(n->rotation[2], 2) + std::pow(n->rotation[3], 2)) < 1e-12)
    return fail(ErrKind::InvalidArgument, where + ": 旋转四元数模长为零");
  double t[3][3];
  quat_to_rowmat(n->rotation, t);
  rowmat_to_euler(t, out.xf.r);
  double vol = out.xf.s[0] * out.xf.s[1] * out.xf.s[2];
  if (std::fabs(vol) < 1e-12)
    return fail(ErrKind::InvalidArgument, where + ": 零缩放(模型压扁为空)");
  out.sign = vol < 0 ? -1 : 1;
  return out;
}

// matrix 节点(列主序 m[16]):t=(m12,m13,m14);M_row[i][j]=m[4i+j];s[i]=‖行i‖;
// R 归一化后正交性偏差 >1e-6 ⇒ 剪切(非 TRS 可表达);σ=sign(det R)<0 ⇒ R 第 0
// 行与 s[0] 同取负(diag(s)·R 严格不变,R 归正 det,镜像留在 s 里)。
Result<NodeXf> xf_from_matrix(const float m[16], const std::string& where) {
  for (int i = 0; i < 16; ++i)
    if (!std::isfinite(m[i]))
      return fail(ErrKind::InvalidArgument, where + ": 变换值必须是有限值(NaN/Inf)");
  NodeXf out;
  for (int i = 0; i < 3; ++i) out.xf.t[i] = m[12 + i];
  double rows[3][3];
  double r[3][3];
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) rows[i][j] = m[4 * i + j];
    double norm = std::sqrt(rows[i][0] * rows[i][0] + rows[i][1] * rows[i][1] +
                            rows[i][2] * rows[i][2]);
    if (norm < 1e-12)
      return fail(ErrKind::InvalidArgument, where + ": 零缩放(模型压扁为空)");
    out.xf.s[i] = norm;
    for (int j = 0; j < 3; ++j) r[i][j] = rows[i][j] / norm;
  }
  double dev = 0;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      double dot = 0;
      for (int k = 0; k < 3; ++k) dot += r[i][k] * r[j][k];
      double d = std::fabs(dot - (i == j ? 1.0 : 0.0));
      if (d > dev) dev = d;
    }
  if (dev > 1e-6)
    return fail(ErrKind::InvalidArgument, where + ": 含剪切(非 TRS 可表达),不支持");
  double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
               r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
               r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
  if (det < 0) {  // 镜像:R 第 0 行 + s[0] 同取负
    for (int j = 0; j < 3; ++j) r[0][j] = -r[0][j];
    out.xf.s[0] = -out.xf.s[0];
  }
  rowmat_to_euler(r, out.xf.r);
  out.sign = det < 0 ? -1 : 1;
  return out;
}

Result<NodeXf> node_xf(const cgltf_node* n, const std::string& where) {
  if (n->has_matrix) return xf_from_matrix(n->matrix, where);  // matrix 与 TRS 并存时 matrix 优先
  return xf_from_trs(n, where);
}

// ---- 3. 材质(baseColorFactor 线性 → sRGB 十六进制)--------------------------

// f(c) = c≤0.0031308 ? 12.92c : 1.055·c^(1/2.4)−0.055;c 先 clamp[0,1];
// 0.5 → 188 → #BCBCBC(e2e 断言锚点)
unsigned char linear_to_srgb_byte(double c) {
  if (c < 0) c = 0;
  if (c > 1) c = 1;
  double f = c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
  double b = std::round(255 * f);
  if (b < 0) b = 0;
  if (b > 255) b = 255;
  return static_cast<unsigned char>(b);
}

// ---- 4. 几何解码 ------------------------------------------------------------

struct DecodedPrim {
  std::string color;  // #RRGGBB
  Mesh mesh;          // 已过滤退化三角形
  size_t dropped = 0;
};

struct DecodedMesh {
  std::string base_name;  // 净化后的 mesh 名(空名占位 mesh_N)
  std::vector<DecodedPrim> prims;  // 仅有效图元(点线/全退化已跳过并记 warning)
};

const char* primitive_mode_name(cgltf_primitive_type t) {
  switch (t) {
    case cgltf_primitive_type_points: return "点(points)";
    case cgltf_primitive_type_lines: return "线段(lines)";
    case cgltf_primitive_type_line_loop: return "线环(line loop)";
    case cgltf_primitive_type_line_strip: return "线带(line strip)";
    default: return "三角形";
  }
}

// 返回 nullopt = 图元被跳过(点线模式/无有效三角形;warning 已入列)
Result<std::optional<DecodedPrim>> decode_primitive(
    const cgltf_primitive* p, std::vector<std::string>& warns,
    const std::string& mesh_label) {
  if (p->type != cgltf_primitive_type_triangles &&
      p->type != cgltf_primitive_type_triangle_strip &&
      p->type != cgltf_primitive_type_triangle_fan) {
    warns.push_back(mesh_label + ": 图元模式为" + primitive_mode_name(p->type) +
                    ",不支持(仅三角形),已跳过");
    return std::optional<DecodedPrim>{};
  }
  // POSITION:glTF 三角形图元必备,且本仓仅支持 VEC3/FLOAT
  const cgltf_accessor* pos_acc = nullptr;
  for (size_t i = 0; i < p->attributes_count; ++i)
    if (p->attributes[i].type == cgltf_attribute_type_position) {
      pos_acc = p->attributes[i].data;
      break;
    }
  if (!pos_acc)
    return fail(ErrKind::InvalidArgument, mesh_label + ": 缺少 POSITION 属性");
  if (pos_acc->type != cgltf_type_vec3 ||
      pos_acc->component_type != cgltf_component_type_r_32f)
    return fail(ErrKind::InvalidArgument,
                mesh_label + ": POSITION 必须是 VEC3/FLOAT(5126),不支持其他形态");
  const size_t nv = pos_acc->count;

  // 顶点:unpack_floats 内建 sparse 应用与浮点转换
  DecodedPrim out;
  out.mesh.pos.resize(3 * nv);
  if (cgltf_accessor_unpack_floats(pos_acc, out.mesh.pos.data(),
                                   out.mesh.pos.size()) != out.mesh.pos.size())
    return fail(ErrKind::Parse, mesh_label + ": POSITION 数据装载失败(容器数据不足)");
  for (float v : out.mesh.pos)
    if (!std::isfinite(v))
      return fail(ErrKind::Parse, mesh_label + ": 顶点坐标非有限值(NaN/Inf)");

  // 索引:无 indices ⇒ 合成 0..n-1;uint8/16/32 经 read_index 通吃;
  // 索引 accessor 带 sparse ⇒ 显式报错(不静默错数据)
  std::vector<uint32_t> vi;
  if (p->indices) {
    if (p->indices->is_sparse)
      return fail(ErrKind::Parse, mesh_label + ": 索引 accessor 不支持 sparse");
    const size_t ic = p->indices->count;
    vi.resize(ic);
    for (size_t i = 0; i < ic; ++i) {
      size_t ix = cgltf_accessor_read_index(p->indices, i);
      if (ix >= nv)
        return fail(ErrKind::Parse,
                    mesh_label + ": 索引越界(顶点数 " + std::to_string(nv) + ")");
      vi[i] = static_cast<uint32_t>(ix);
    }
  } else {
    vi.resize(nv);
    for (size_t i = 0; i < nv; ++i) vi[i] = static_cast<uint32_t>(i);
  }

  // 三角化 + 退化过滤(3MF MUST:三顶点互异)
  auto emit_tri = [&](uint32_t a, uint32_t b, uint32_t c) {
    if (a == b || b == c || a == c) {
      ++out.dropped;
      return;
    }
    out.mesh.idx.push_back(a);
    out.mesh.idx.push_back(b);
    out.mesh.idx.push_back(c);
  };
  const size_t ic = vi.size();
  if (p->type == cgltf_primitive_type_triangles) {
    if (ic % 3 != 0)
      return fail(ErrKind::Parse, mesh_label + ": TRIANGLES 索引数不是 3 的倍数");
    for (size_t t = 0; t + 2 < ic; t += 3) emit_tri(vi[t], vi[t + 1], vi[t + 2]);
  } else if (p->type == cgltf_primitive_type_triangle_strip) {
    for (size_t k = 0; k + 2 < ic; ++k)
      if (k % 2 == 0) emit_tri(vi[k], vi[k + 1], vi[k + 2]);
      else emit_tri(vi[k], vi[k + 2], vi[k + 1]);  // 奇数位翻转保绕序
  } else {  // fan
    for (size_t k = 1; k + 1 < ic; ++k) emit_tri(vi[0], vi[k], vi[k + 1]);
  }
  if (out.mesh.idx.empty()) {
    warns.push_back(mesh_label + ": 无有效三角形(全部退化或索引不足),已跳过");
    return std::optional<DecodedPrim>{};
  }

  // 材质 → 颜色(纹理/半透明 warning 由调用方按材质去重后入列)
  if (!p->material || !p->material->has_pbr_metallic_roughness) {
    out.color = "#808080";
  } else {
    const cgltf_float* f = p->material->pbr_metallic_roughness.base_color_factor;
    char hex[8];
    std::snprintf(hex, sizeof hex, "#%02X%02X%02X", linear_to_srgb_byte(f[0]),
                  linear_to_srgb_byte(f[1]), linear_to_srgb_byte(f[2]));
    out.color = hex;
  }
  return std::optional<DecodedPrim>{std::move(out)};
}

// ---- 5. 场景 → Scene 场景树(两遍走)------------------------------------------

struct MeshSigns {
  bool has_pos = false;  // 存在 Σ=+1 的实例
  bool has_neg = false;  // 存在 Σ=−1 的实例(镜像)
};

struct GlbScene {  // run_glb 的解码产物(两遍共享)
  const cgltf_data* d = nullptr;
  std::vector<DecodedMesh> decoded;
  std::vector<MeshSigns> signs;  // per mesh
  Scene sc;  // 直建场景树:assets 资源表(变体注册)+ nodes 根装配
  NamePool pool;
  size_t group_seq = 0;  // 未名组先序计数器(与未名根装配共享)
  // 两遍共享的节点访问计数:多父 DAG 按路径展开(深度/环防护拦不住指数
  // 扇出),超限即拒
  size_t node_visits = 0;
  // 变体注册表:(mesh, 有效图元序) → [正实例资源下标, 负实例资源下标]
  std::map<std::pair<size_t, size_t>, std::pair<size_t, size_t>> registry;
  std::vector<std::pair<size_t, size_t>> geom_src;  // 资源 → (mesh, 图元)
  std::vector<bool> geom_flip;                       // 资源 → 镜像(索引翻绕序)
};

// Pass A:符号普查(逐实例累积 Σ=Σ_parent·σ_node)+ 环检测 + 深度/访问量
// 上限。「有效网格」= 解码后仍有图元(空叶/失效网格节点静默跳过,与 Pass B
// 一致)。
constexpr size_t kMaxNodeVisits = 1000000;  // census+emit 两遍共享上限

Result<void> census(const cgltf_node* n, int parent_sign, int depth,
                    GlbScene& s, std::unordered_set<const cgltf_node*>& on_path) {
  if (depth > 32)
    return fail(ErrKind::InvalidArgument, node_desc(n) + ": 层级过深(> 32)");
  if (on_path.count(n))
    return fail(ErrKind::InvalidArgument, node_desc(n) + ": 节点循环引用");
  if (++s.node_visits > kMaxNodeVisits)
    return fail(ErrKind::InvalidArgument,
                node_desc(n) + ": 节点实例数超上限(" +
                    std::to_string(kMaxNodeVisits) + ")");
  Result<NodeXf> nx = node_xf(n, node_desc(n));
  if (!nx) return fail(nx.error());
  const int sign = parent_sign * nx.value().sign;
  bool has_mesh = n->mesh && !s.decoded[n->mesh - s.d->meshes].prims.empty();
  bool has_children = n->children_count > 0;
  if (!has_mesh && !has_children) return {};  // 空叶/失效网格节点
  if (has_mesh) {
    MeshSigns& ms = s.signs[n->mesh - s.d->meshes];
    if (sign > 0) ms.has_pos = true;
    else ms.has_neg = true;
  }
  if (has_children) {
    on_path.insert(n);
    for (size_t i = 0; i < n->children_count; ++i) {
      if (Result<void> ok = census(n->children[i], sign, depth + 1, s, on_path); !ok)
        return fail(ok.error());
    }
    on_path.erase(n);
  }
  return {};
}

// 变体注册:(mesh, 图元, 符号) → assets 资源下标。Σ=−1 且该网格正负混用 ⇒
// 镜像变体名加 "_mirrored";纯负直接用基名。镜像几何在 load_mesh 处翻绕序。
size_t register_variant(GlbScene& s, size_t mi, size_t pi, int sign) {
  auto key = std::make_pair(mi, pi);
  auto [it, inserted] = s.registry.emplace(key, std::make_pair(SIZE_MAX, SIZE_MAX));
  size_t& slot = sign > 0 ? it->second.first : it->second.second;
  if (slot != SIZE_MAX) return slot;
  const DecodedMesh& dm = s.decoded[mi];
  std::string base = dm.base_name;
  if (dm.prims.size() > 1) base += "_" + std::to_string(pi + 1);
  if (sign < 0 && s.signs[mi].has_pos && s.signs[mi].has_neg) base += "_mirrored";
  AssetEntry e;
  e.name = s.pool(base);
  e.color = dm.prims[pi].color;
  s.sc.assets.push_back(std::move(e));
  slot = s.sc.assets.size() - 1;
  s.geom_src.push_back(key);
  s.geom_flip.push_back(sign < 0);
  return slot;
}

// Pass B:先序展开(多父复用按出现次数展开,名字经池去重)。子节点变换写进
// 子 TreeNode.xf(父侧边上生效,镜像 mesh.cpp walk——组自身 xf 恒等,根装配
// xf 是唯一自变换生效位);mesh+children 并存 ⇒ 组升级(自身图元作恒等 part,
// 居 children 首)。
Result<std::vector<TreeNode>> emit(const cgltf_node* n, int sign, int depth, GlbScene& s) {
  if (++s.node_visits > kMaxNodeVisits)
    return fail(ErrKind::InvalidArgument,
                node_desc(n) + ": 节点实例数超上限(" +
                    std::to_string(kMaxNodeVisits) + ")");
  bool has_mesh = n->mesh && !s.decoded[n->mesh - s.d->meshes].prims.empty();
  bool has_children = n->children_count > 0;
  if (!has_mesh && !has_children) return std::vector<TreeNode>{};
  if (!has_children) {  // 叶:逐有效图元一个资源引用(多 primitive = 多材质)
    std::vector<TreeNode> leaves;
    leaves.reserve(s.decoded[n->mesh - s.d->meshes].prims.size());
    for (size_t pi = 0; pi < s.decoded[n->mesh - s.d->meshes].prims.size(); ++pi) {
      size_t ix = register_variant(s, n->mesh - s.d->meshes, pi, sign);
      TreeNode leaf;  // xf 由父侧边写(恒等缺省)
      leaf.resource = ix;
      leaves.push_back(std::move(leaf));
    }
    return leaves;
  }
  // 组节点:先序槽位(先注册自身图元再递归子树——资源注册序 = 先序 emit 序)
  TreeNode g;
  g.name = n->name && *n->name
               ? s.pool(sanitize_name(n->name))
               : s.pool("assembly_" + std::to_string(++s.group_seq));
  if (has_mesh) {  // 自带网格的组:自身图元作恒等变换 part
    for (size_t pi = 0; pi < s.decoded[n->mesh - s.d->meshes].prims.size(); ++pi) {
      size_t ix = register_variant(s, n->mesh - s.d->meshes, pi, sign);
      TreeNode leaf;
      leaf.resource = ix;
      g.children.push_back(std::move(leaf));
    }
  }
  for (size_t i = 0; i < n->children_count; ++i) {
    const cgltf_node* c = n->children[i];
    Result<NodeXf> cnx = node_xf(c, node_desc(c));
    if (!cnx) return fail(cnx.error());
    Result<std::vector<TreeNode>> subs = emit(c, sign * cnx.value().sign, depth + 1, s);
    if (!subs) return fail(subs.error());
    for (TreeNode& sub : subs.value()) {
      sub.xf = cnx.value().xf;  // 边变换由父侧写
      g.children.push_back(std::move(sub));
    }
  }
  return std::vector<TreeNode>{std::move(g)};
}

// ---- 6. 主干 ----------------------------------------------------------------

// RAII:cgltf_data 生命周期收口(多个 early fail 出口不泄漏)
struct GltfFile {
  cgltf_data* data = nullptr;
  GltfFile() = default;
  GltfFile(const GltfFile&) = delete;
  GltfFile& operator=(const GltfFile&) = delete;
  ~GltfFile() {
    if (data) cgltf_free(data);
  }
};

// 不支持的扩展(几何压缩/纹理压缩——解压超出本仓范围;required ⇒ 失败,
// used ⇒ warning 后按因子纯色/跳过)
bool is_unsupported_extension(const char* name) {
  return std::strcmp(name, "KHR_draco_mesh_compression") == 0 ||
         std::strcmp(name, "EXT_meshopt_compression") == 0 ||
         std::strcmp(name, "KHR_texture_basisu") == 0;
}

uint32_t load_le32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;  // GLB 字节序为 LE;x86/ARM/wasm 宿主均为 LE
}

// 解析主体(步骤 1-11):容器 → 场景图 → 直建 Scene 场景树(资源注册完毕——
// 命名与转换 / glb_scan 同源,逐部件配色按最终名单匹配)。gf 持 cgltf_data
// 生命周期(s.d 指入其中);warns 出参收集解析期 warning(忽略面 / 材质
// 近似 / 未引用网格)。glb_scan 到此为止,run_glb 续走组装。
Result<void> parse_glb_scene(const uint8_t* bytes, size_t size, GltfFile& gf,
                             GlbScene& s, std::vector<std::string>& warns) {
  // 1. 容器魔数("glTF" LE u32 = 0x46546C67)
  if (size < 12 || load_le32(bytes) != 0x46546C67u)
    return fail(ErrKind::Parse, "glb: 不是 GLB 文件(魔数不符)");

  // 2. 解析(GLB 自动切 chunk,BIN 零拷贝指向输入)
  cgltf_options opts{};  // type = invalid ⇒ 自动探测
  cgltf_result r = cgltf_parse(&opts, bytes, size, &gf.data);
  if (r != cgltf_result_success)
    return fail(ErrKind::Parse, std::string("GLB 解析失败: ") + cgltf_reason(r));
  cgltf_data* d = gf.data;

  // 3. 版本(仅 glTF 2.x)
  if (!d->asset.version || !*d->asset.version)
    return fail(ErrKind::Parse, "缺少 asset.version(glTF 资产声明)");
  char* end = nullptr;
  long major = std::strtol(d->asset.version, &end, 10);
  if (major != 2)
    return fail(ErrKind::Parse,
                std::string("仅支持 glTF 2.0(资产版本 ") + d->asset.version + ")");

  // 4. 扩展:required 含不支持项 ⇒ 失败;used 含 ⇒ warning
  for (size_t i = 0; i < d->extensions_required_count; ++i)
    if (is_unsupported_extension(d->extensions_required[i]))
      return fail(ErrKind::InvalidArgument,
                  std::string("不支持的必需扩展: ") + d->extensions_required[i] +
                      "(几何/纹理压缩超出转换范围)");
  for (size_t i = 0; i < d->extensions_used_count; ++i)
    if (is_unsupported_extension(d->extensions_used[i]))
      warns.push_back(std::string("未支持扩展 ") + d->extensions_used[i] +
                      ",相关数据被忽略");

  // 5. uri buffer(仅支持 GLB 内嵌 BIN chunk;base64/外链文件不在内存版面)
  for (size_t i = 0; i < d->buffers_count; ++i)
    if (d->buffers[i].uri)
      return fail(ErrKind::InvalidArgument,
                  "不支持 uri buffer(仅支持 GLB 内嵌 BIN chunk): " +
                      std::string(d->buffers[i].uri));

  // 6-7. 内嵌数据接线 + 结构校验(validate 的 sparse 索引边界检查只在
  // buffer 数据接线后生效,load_buffers 必须先行)
  if ((r = cgltf_load_buffers(&opts, d, nullptr)) != cgltf_result_success)
    return fail(ErrKind::Parse, std::string("GLB 数据装载失败: ") + cgltf_reason(r));
  if ((r = cgltf_validate(d)) != cgltf_result_success) {
    // 接线后 validate 对索引越界只给笼统的 data_too_short——先自检给出带
    // 顶点数的精确文案（与 decode_primitive 同口径；视图/缓冲边界自证后再读）
    if (r == cgltf_result_data_too_short) {
      for (size_t mi = 0; mi < d->meshes_count; ++mi) {
        const cgltf_mesh& m = d->meshes[mi];
        const std::string label =
            "网格 " + (m.name && *m.name ? std::string(m.name)
                                         : "mesh_" + std::to_string(mi));
        for (size_t pi = 0; pi < m.primitives_count; ++pi) {
          const cgltf_primitive& pr = m.primitives[pi];
          const cgltf_accessor* idx = pr.indices;
          if (!idx || idx->is_sparse || !idx->buffer_view) continue;
          const cgltf_buffer_view* v = idx->buffer_view;
          if (!v->buffer || !v->buffer->data) continue;
          cgltf_size need =
              idx->offset + cgltf_component_size(idx->component_type) * idx->count;
          if (v->size < need || v->buffer->size < v->offset + v->size)
            continue;  // 别的结构病，归 validate 的笼统文案
          const cgltf_accessor* pos = nullptr;
          for (size_t ai = 0; ai < pr.attributes_count; ++ai)
            if (pr.attributes[ai].type == cgltf_attribute_type_position)
              pos = pr.attributes[ai].data;
          if (!pos) continue;
          cgltf_size bound = cgltf_calc_index_bound(
              const_cast<cgltf_buffer_view*>(v), idx->offset, idx->component_type,
              idx->count);
          if (bound >= pos->count)
            return fail(ErrKind::Parse,
                        label + " 图元 " + std::to_string(pi) + ": 索引越界(顶点数 " +
                            std::to_string(pos->count) + ")");
        }
      }
    }
    return fail(ErrKind::Parse, std::string("GLB 结构校验失败: ") + cgltf_reason(r));
  }

  // 7.5 sparse values 跨步预检:unpack_floats 按 accessor->stride 前进读指针
  // (stride 取自基视图 byteStride,可大于元素尺寸),validate 只按
  // element_size*count 校验 values 视图——交错存取时补齐跨步口径,越界即拒
  for (size_t i = 0; i < d->accessors_count; ++i) {
    const cgltf_accessor* a = &d->accessors[i];
    if (!a->is_sparse) continue;
    cgltf_size elem = cgltf_calc_size(a->type, a->component_type);
    cgltf_size step = a->stride > elem ? a->stride : elem;
    if (!a->sparse.values_buffer_view ||
        a->sparse.values_buffer_view->size <
            a->sparse.values_byte_offset + step * a->sparse.count)
      return fail(ErrKind::Parse, "accessors[" + std::to_string(i) +
                                      "]: sparse values 数据不足(视图容不下跨步读取)");
  }

  // 8. 忽略面(逐类一条 warning)+ 场景检查
  if (d->animations_count)
    warns.push_back("包含 " + std::to_string(d->animations_count) + " 个动画,已忽略");
  if (d->skins_count)
    warns.push_back("包含 " + std::to_string(d->skins_count) +
                    " 个蒙皮(skin),按绑定姿态转换");
  bool has_morph = false;
  for (size_t i = 0; i < d->meshes_count && !has_morph; ++i)
    for (size_t k = 0; k < d->meshes[i].primitives_count && !has_morph; ++k)
      if (d->meshes[i].primitives[k].targets_count) has_morph = true;
  if (has_morph) warns.push_back("包含形变目标(morph targets),已忽略");
  if (d->scenes_count > 1)
    warns.push_back("共 " + std::to_string(d->scenes_count) + " 个场景,仅转换默认场景");
  if (!d->scene || d->scene->nodes_count == 0)
    return fail(ErrKind::InvalidArgument, "场景为空(无默认场景或无根节点)");

  // 9. 逐 mesh 逐图元预解码 + 材质(纹理/半透明 warning 按材质去重)
  s.d = d;
  s.decoded.resize(d->meshes_count);
  s.signs.assign(d->meshes_count, MeshSigns{});
  std::unordered_map<const cgltf_material*, std::string> mat_names;
  for (size_t i = 0; i < d->materials_count; ++i)
    mat_names[&d->materials[i]] = d->materials[i].name && *d->materials[i].name
                                      ? std::string(d->materials[i].name)
                                      : "materials[" + std::to_string(i) + "]";
  std::unordered_set<const cgltf_material*> mat_warned;
  for (size_t mi = 0; mi < d->meshes_count; ++mi) {
    const cgltf_mesh* mesh = &d->meshes[mi];
    s.decoded[mi].base_name = mesh->name && *mesh->name
                                  ? sanitize_name(mesh->name)
                                  : "mesh_" + std::to_string(mi + 1);
    if (s.decoded[mi].base_name.empty())
      s.decoded[mi].base_name = "mesh_" + std::to_string(mi + 1);
    const std::string label = "网格 " + s.decoded[mi].base_name;
    for (size_t pi = 0; pi < mesh->primitives_count; ++pi) {
      const cgltf_primitive* p = &mesh->primitives[pi];
      Result<std::optional<DecodedPrim>> pr =
          decode_primitive(p, warns, label + " 图元 " + std::to_string(pi));
      if (!pr) return fail(pr.error());
      if (!pr.value().has_value()) continue;
      // 材质近似 warning(每材质至多一条:纹理优先,其次非 opaque/半透明)
      if (p->material && mat_names.count(p->material) &&
          !mat_warned.count(p->material) &&
          p->material->has_pbr_metallic_roughness) {
        const auto& pbr = p->material->pbr_metallic_roughness;
        const std::string& mn = mat_names.at(p->material);
        if (pbr.base_color_texture.texture) {
          warns.push_back("材质 " + mn + " 使用 baseColorTexture 纹理,按 baseColorFactor 纯色近似");
          mat_warned.insert(p->material);
        } else if (p->material->alpha_mode != cgltf_alpha_mode_opaque ||
                   pbr.base_color_factor[3] < 1.0) {
          warns.push_back("材质 " + mn + " 含透明度,按不透明处理");
          mat_warned.insert(p->material);
        }
      }
      s.decoded[mi].prims.push_back(std::move(pr.value()).value());
    }
    if (s.decoded[mi].prims.empty())
      warns.push_back(label + ": 无有效图元,整件跳过");
  }

  // 10. Pass A:符号普查 + 环/深度检测
  {
    std::unordered_set<const cgltf_node*> on_path;
    for (size_t i = 0; i < d->scene->nodes_count; ++i)
      if (Result<void> ok = census(d->scene->nodes[i], 1, 0, s, on_path); !ok)
        return fail(ok.error());
  }
  for (size_t mi = 0; mi < d->meshes_count; ++mi)
    if (!s.decoded[mi].prims.empty() && !s.signs[mi].has_pos && !s.signs[mi].has_neg)
      warns.push_back("网格 " + s.decoded[mi].base_name + " 未被场景引用,未上板");

  // 11. Pass B:合成根装配(单位×1000 + Y-up→Z-up)+ 先序展开
  s.sc.unit = "millimeter";  // 顶点保持 glTF 原值(米),根装配完成 mm 换算
  // 多组引用的资源 → 核心按「首声明 parent 胜」语义补发 v1 一致性告警
  s.sc.emit_parent_warnings = true;
  std::string root_name = d->scene->name && *d->scene->name
                              ? s.pool(sanitize_name(d->scene->name))
                              : s.pool("assembly_" + std::to_string(++s.group_seq));
  Xf root_xf;  // (x,y,z)·diag(1000)·Rx(90°) = (1000x,−1000z,1000y) mm
  root_xf.r[0] = 90;
  root_xf.s[0] = root_xf.s[1] = root_xf.s[2] = 1000;
  TreeNode root;
  root.name = root_name;
  root.xf = root_xf;
  for (size_t i = 0; i < d->scene->nodes_count; ++i) {
    const cgltf_node* c = d->scene->nodes[i];
    Result<NodeXf> cnx = node_xf(c, node_desc(c));
    if (!cnx) return fail(cnx.error());
    Result<std::vector<TreeNode>> subs = emit(c, cnx.value().sign, 0, s);
    if (!subs) return fail(subs.error());
    for (TreeNode& sub : subs.value()) {
      sub.xf = cnx.value().xf;  // 边变换由父侧写
      root.children.push_back(std::move(sub));
    }
  }
  s.sc.nodes.push_back(std::move(root));
  if (s.sc.assets.empty())
    return fail(ErrKind::InvalidArgument,
                "场景为空(无有效几何:全部图元被跳过或未被引用)");
  return {};
}

// options:settings 面(与 manifest/mesh 同表同文案——全键表驱动,槽位键 +
// 直写工艺键任意平铺)+ GLB 专有 color_overrides(部件名 → #RRGGBB,键域 =
// glb_scan 名单——最终模型名)与 max_colors(聚色目标槽数上限,1-32,缺省 32)。
struct GlbOptions {
  Settings settings;
  std::map<std::string, std::string> color_overrides;
  std::optional<int> max_colors;
};

Result<GlbOptions> parse_glb_options(const Json& options) {
  if (!options.is_object())
    return fail(ErrKind::InvalidArgument, "options: 必须是对象");
  GlbOptions o;
  if (options.empty()) return o;
  // settings 面 = options 剔除 GLB 专有两键（工艺键白名单由 parse_settings 裁决）
  Json skeys = Json::object();
  for (auto it = options.begin(); it != options.end(); ++it)
    if (it.key() != "color_overrides" && it.key() != "max_colors")
      skeys[it.key()] = it.value();
  if (!skeys.empty()) {
    Result<Settings> st = parse_settings(skeys);
    if (!st) return fail(st.error());
    o.settings = std::move(st.value());
  }
  if (options.contains("color_overrides")) {
    const Json& co = options.at("color_overrides");
    if (!co.is_object())
      return fail(ErrKind::InvalidArgument,
                  "options.color_overrides: 必须是 {部件名: #RRGGBB} 对象");
    for (auto it = co.begin(); it != co.end(); ++it) {
      if (!it.value().is_string() || !is_hex6_color(it.value().get<std::string>()))
        return fail(ErrKind::InvalidArgument,
                    "options.color_overrides: 部件 " + it.key() +
                        " 的颜色必须形如 #RRGGBB");
      o.color_overrides[it.key()] = it.value().get<std::string>();
    }
  }
  if (options.contains("max_colors")) {
    const Json& v = options.at("max_colors");
    if (!v.is_number_integer() || v.is_boolean() ||
        v.get<long long>() < 1 || v.get<long long>() > 32)
      return fail(ErrKind::InvalidArgument, "options.max_colors: 必须是 1-32 的整数");
    o.max_colors = static_cast<int>(v.get<long long>());
  }
  return o;
}

// 共用主体:解析 → 解码 → 两遍走直建 Scene 场景树 → assemble(内存网格
// 模式,source_path 空)。source_key 非空 = 文件版(报告加 source 键)。options
// 见 parse_glb_options(空对象 = 全默认,与 v1 无参数面行为一致)。
Result<Json> run_glb(const uint8_t* bytes, size_t size, const std::string& out,
                     std::vector<uint8_t>* out_buf, const std::string& source_key,
                     const Json& options) {
  std::vector<std::string> warns;
  GltfFile gf;
  GlbScene s;
  if (Result<void> ok = parse_glb_scene(bytes, size, gf, s, warns); !ok)
    return fail(ok.error());
  Result<GlbOptions> optr = parse_glb_options(options);
  if (!optr) return fail(optr.error());
  GlbOptions opt = std::move(optr.value());

  // 11.5 options 落地:settings 进 Scene;color_overrides 按最终部件名
  // 覆盖材质色(未知名 = 配置漂移,InvalidArgument 防静默丢弃);max_colors
  // 聚色目标(缺省 32——>32 色才聚色,≤32 直通 1:1)
  s.sc.settings = opt.settings;
  s.sc.max_colors = opt.max_colors.value_or(32);
  if (!opt.color_overrides.empty()) {
    for (const auto& [name, color] : opt.color_overrides) {
      bool hit = false;
      for (const AssetEntry& e : s.sc.assets)
        if (e.name == name) {
          hit = true;
          break;
        }
      if (!hit)
        return fail(ErrKind::InvalidArgument,
                    "options.color_overrides: 未知部件: " + name);
    }
    for (AssetEntry& e : s.sc.assets) {
      auto it = opt.color_overrides.find(e.name);
      if (it != opt.color_overrides.end()) e.color = it->second;
    }
  }

  // 12. 几何源:变体几何 = 解码图元原拷(镜像变体翻绕序 (a,c,b);退化已在解码
  // 期过滤,翻绕序不改退化判定)
  std::vector<std::pair<size_t, size_t>> geom_src = std::move(s.geom_src);
  std::vector<bool> geom_flip = std::move(s.geom_flip);
  const std::vector<DecodedMesh>* decoded = &s.decoded;
  auto load_mesh = [&](size_t i) -> Result<ParsedStl> {
    const auto& [mi, pi] = geom_src[i];
    const DecodedPrim& p = (*decoded)[mi].prims[pi];
    ParsedStl out;
    out.mesh.pos = p.mesh.pos;
    out.mesh.idx.reserve(p.mesh.idx.size());
    if (!geom_flip[i])
      out.mesh.idx = p.mesh.idx;
    else
      for (size_t t = 0; t + 2 < p.mesh.idx.size(); t += 3) {
        out.mesh.idx.push_back(p.mesh.idx[t]);
        out.mesh.idx.push_back(p.mesh.idx[t + 2]);
        out.mesh.idx.push_back(p.mesh.idx[t + 1]);
      }
    out.dropped_degenerate = p.dropped;
    out.binary = true;
    out.bytes = 0;
    return out;
  };
  Result<Json> rep = assemble(s.sc, out, load_mesh, std::string(), out_buf);
  if (!rep) return fail(rep.error());

  // 13. 报告增补:GLB 解析期 warnings 前插(保持时间顺序;parent 一致性族
  // 由 check_scene 在 rep 头部发,合并后仍居解析告警之后——v1 顺序)+ 文件版
  // source 键
  Json merged = warns;
  if (rep.value().contains("warnings") && rep.value()["warnings"].is_array())
    merged.insert(merged.end(), rep.value()["warnings"].begin(),
                  rep.value()["warnings"].end());
  rep.value()["warnings"] = std::move(merged);
  if (!source_key.empty()) rep.value()["source"] = source_key;
  return rep;
}

// ---- 7. 入口 ----------------------------------------------------------------

using text::dirname_of;  // 原本地副本收敛至 util（与 stl 侧同款）

bool ends_with_ci(const std::string& s, const char* suffix) {
  size_t n = std::strlen(suffix);
  if (s.size() < n) return false;
  for (size_t i = 0; i < n; ++i) {
    char a = s[s.size() - n + i];
    if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
    char b = suffix[i];
    if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
    if (a != b) return false;
  }
  return true;
}

// 文件面共用读入:存在性 / 目录误用 / 读盘(文案与 v1 逐字一致)
Result<std::string> read_glb_file(const std::string& glb_path) {
  if (!fsio::exists(glb_path))
    return fail(ErrKind::NotFound, "file not found: " + text::py_path_str(glb_path));
  if (fsio::is_dir(glb_path))
    return fail(ErrKind::NotFound, "GLB 路径是目录而非文件: " + text::py_path_str(glb_path));
  std::string bytes;
  if (!fsio::read_file(glb_path, bytes))
    return fail(ErrKind::Io, "unable to read file: " + text::py_path_str(glb_path));
  return bytes;
}

Result<Json> glb_to_3mf_impl(const std::string& glb_path, const std::string& out_path,
                             const Json& options) {
  Result<std::string> bytes = read_glb_file(glb_path);
  if (!bytes) return fail(bytes.error());
  // 输出:显式参数 → 输入同目录 <stem>.3mf(去 .glb 后缀)。无分隔符时
  // dirname_of 返回 "."(占位非前缀),名字取整个路径而非 substr(1) 吞首字符
  std::string out = out_path;
  if (out.empty()) {
    const std::string dir = dirname_of(glb_path);
    std::string name = dir == "." ? glb_path : glb_path.substr(dir.size());
    if (!name.empty() && (name[0] == '\\' || name[0] == '/')) name.erase(0, 1);
    if (ends_with_ci(name, ".glb")) name.resize(name.size() - 4);
    out = dir + "/" + name + ".3mf";
  }
  const auto* data = reinterpret_cast<const uint8_t*>(bytes.value().data());
  return run_glb(data, bytes.value().size(), out, nullptr, text::py_path_str(glb_path),
                 options);
}

Result<ThreemfBuffer> glb_to_3mf_buffer_impl(const std::vector<uint8_t>& glb_bytes,
                                             const Json& options) {
  std::vector<uint8_t> data;
  Result<Json> rep = run_glb(glb_bytes.data(), glb_bytes.size(), std::string(), &data,
                             std::string(), options);
  if (!rep) return fail(rep.error());
  return ThreemfBuffer{std::move(rep.value()), std::move(data)};
}

// 预解析:转换前取部件名单 + 材质默认色(逐部件配色的键域)。名单与转换期
// register_variant 同源——含名字池 _N / 多图元 _N / 混符号 _mirrored 后缀;
// warnings 为解析期告警(忽略面 / 材质近似 / 未引用),转换报告会再含一遍。
Result<Json> glb_scan_impl(const std::string& glb_path) {
  Result<std::string> bytes = read_glb_file(glb_path);
  if (!bytes) return fail(bytes.error());
  GltfFile gf;
  GlbScene s;
  std::vector<std::string> warns;
  const auto* data = reinterpret_cast<const uint8_t*>(bytes.value().data());
  if (Result<void> ok = parse_glb_scene(data, bytes.value().size(), gf, s, warns); !ok)
    return fail(ok.error());
  Json models = Json::array();
  for (const AssetEntry& e : s.sc.assets)
    models.push_back(Json{{"name", e.name}, {"color", e.color}});
  return Json{{"models", std::move(models)}, {"warnings", warns}};
}

}  // namespace

Result<Json> glb_to_3mf(const std::string& glb_path, const std::string& out_path,
                        const Json& options) {
  return guarded(
      [&]() -> Result<Json> { return glb_to_3mf_impl(glb_path, out_path, options); });
}

Result<ThreemfBuffer> glb_to_3mf_buffer(const std::vector<uint8_t>& glb_bytes,
                                        const Json& options) {
  return guarded(
      [&]() -> Result<ThreemfBuffer> { return glb_to_3mf_buffer_impl(glb_bytes, options); });
}

Result<Json> glb_scan(const std::string& glb_path) {
  return guarded([&]() -> Result<Json> { return glb_scan_impl(glb_path); });
}

}  // namespace u1c::conv
