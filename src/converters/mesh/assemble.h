// 组装核心内头（conv::detail）：「零件集合 → Orca 工程 3MF」组装管线的数据
// 模型与入口。上游前端共用——stl/stl.cpp（manifest 清单文件版 + 内存字节版
// stl_to_3mf_buffer）、mesh/mesh.cpp（内存索引网格）、glb/glb.cpp 与
// threemf/generic.cpp（直建场景树）；再后续格式转换器（obj 等）同样在此层
// 之上只做解析（文件面，或 SceneNode 内存面）。协议公开面见
// include/u1c/converters.hpp。
//
// Scene（assets 资源表 + nodes 顶层森林）是组装请求模型——assemble 直接
// 消费场景树；公开 SceneNode 层级经本头 scene_from_nodes 校验转入。assemble
// 与几何源解耦：load_mesh(i) 产第 i 个资源的网格，文件 IO 收敛在各上游入口。
//
// 共用校验叶（bad/ends_with/is_hex6_color/known_unit/reject_unknown/
// parse_settings）的错误文案是 API 面（manifest 路径与内存网格路径逐字一致，
// e2e 逐字断言）——搬迁/改写须保持字节不变。
#pragma once

#include <cmath>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "u1c/converters.hpp"
#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::conv::detail {

// ---- 错误便捷（结构/语义违规 → InvalidArgument，文案带 JSON 路径）----------
// bad() 是 Fail 工厂：调用点写 `if (violation) return bad(path, msg);`

[[nodiscard]] inline Fail bad(const std::string& path, const std::string& msg) {
  return fail(ErrKind::InvalidArgument, "manifest " + path + ": " + msg);
}

inline bool ends_with(const std::string& s, const char* suffix) {
  size_t n = std::strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

inline bool is_hex6_color(const std::string& c) {
  if (c.size() != 7 || c[0] != '#') return false;
  for (size_t i = 1; i < 7; ++i) {
    char h = c[i];
    bool ok = (h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F');
    if (!ok) return false;
  }
  return true;
}

// 对象名（非文件路径）合法性：拒绝控制字符、路径分隔符与 Windows 保留字符
//（对象文件 3D/Objects/<stem>.model 须可落盘；UTF-8 多字节名放行）。内存输入
// 前端（mesh/stl 字节版）共用的名字门——文案经各自入口的报错点透出。
inline bool valid_object_name(const std::string& s) {
  if (s.empty()) return false;
  for (char ch : s) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' ||
        ch == '\\' || ch == '|' || ch == '?' || ch == '*')
      return false;
  }
  return true;
}

// 3MF unit 白名单（manifest 与内存网格路径同表）
inline bool known_unit(const std::string& s) {
  return s == "micron" || s == "millimeter" || s == "centimeter" ||
         s == "inch" || s == "foot" || s == "meter";
}

[[nodiscard]] inline Result<void> reject_unknown(const Json& obj,
                                                 std::initializer_list<const char*> allowed,
                                                 const std::string& path) {
  for (auto it = obj.begin(); it != obj.end(); ++it) {
    bool known = false;
    for (const char* k : allowed)
      if (it.key() == k) known = true;
    if (!known) return bad(path, "未知字段 " + it.key());
  }
  return {};
}

// ---- 组装请求模型 --------------------------------------------------------------

constexpr double kPi = 3.14159265358979323846;

// transform（manifest 的 translation/rotation/scale → 3MF 12 元素）
struct Xf {
  double t[3] = {0, 0, 0};  // 平移（mm）
  double r[3] = {0, 0, 0};  // 欧拉角（度，绕固定轴 X→Y→Z 依次应用）
  double s[3] = {1, 1, 1};  // 缩放
  // 任意 3MF 仿射直通（行主序 4×3，行向量 p'=p·M）。raw=true 时 t/r/s 失效
  // ——3MF 源 transform 可含剪切/复合旋转缩放，欧拉三元组无法无损表达。
  // 仅由通用 3MF 前端（threemf/generic.cpp）设置；manifest JSON 协议不暴露
  // 此形态，stl/mesh 前端恒 false（行为零影响）。
  bool raw = false;
  double rm[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

  // 3MF 行主序 4×3（行向量约定 p' = p·M；「先 A 后 B」= p·A·B）。
  // manifest 语义「先缩放 → 绕固定轴 X→Y→Z 旋转 → 平移」⇒ M3×3 = S·Rx·Ry·Rz
  // （各旋转矩阵取行向量型 = 教科书列向量型的转置），末行为平移。
  void mat12(double out[12]) const {
    if (raw) {
      std::memcpy(out, rm, sizeof rm);
      return;
    }
    double rx = rad(r[0]), ry = rad(r[1]), rz = rad(r[2]);
    double cx = std::cos(rx), sx = std::sin(rx);
    double cy = std::cos(ry), sy = std::sin(ry);
    double cz = std::cos(rz), sz = std::sin(rz);
    const double mrx[3][3] = {{1, 0, 0}, {0, cx, sx}, {0, -sx, cx}};
    const double mry[3][3] = {{cy, 0, -sy}, {0, 1, 0}, {sy, 0, cy}};
    const double mrz[3][3] = {{cz, sz, 0}, {-sz, cz, 0}, {0, 0, 1}};
    double rot[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (int step = 0; step < 3; ++step) {  // rot = rot · (mrx|mry|mrz)
      const double (&mm)[3][3] = step == 0 ? mrx : (step == 1 ? mry : mrz);
      double nxt[3][3];
      for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
          double v = 0;
          for (int k = 0; k < 3; ++k) v += rot[i][k] * mm[k][j];
          nxt[i][j] = v;
        }
      std::memcpy(rot, nxt, sizeof rot);
    }
    for (int i = 0; i < 3; ++i) {  // 行 i 再左乘对角 S（行缩放）
      for (int j = 0; j < 3; ++j) out[i * 3 + j] = rot[i][j] * s[i];
      out[9 + i] = t[i];
    }
  }

 private:
  static double rad(double deg) { return deg * kPi / 180.0; }
};

// 行向量 12 元素复合：out = a·b（先 a 后 b；p'=p·M 约定，p·(a·b)=(p·a)·b）。
// 允许 out 与 a/b 别名。组件树展开的累计变换用（generic 前端），assemble.cpp
// 的 expand_scene 同用此实现。
inline void mul12(const double a[12], const double b[12], double out[12]) {
  double r[12];
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      double v = 0;
      for (int k = 0; k < 3; ++k) v += a[i * 3 + k] * b[k * 3 + j];
      r[i * 3 + j] = v;
    }
  for (int j = 0; j < 3; ++j) {
    double tv = b[9 + j];
    for (int k = 0; k < 3; ++k) tv += a[9 + k] * b[k * 3 + j];
    r[9 + j] = tv;
  }
  std::memcpy(out, r, sizeof r);
}

struct Settings {
  std::string nozzle = "0.4";                  // 喷嘴直径档位（机型变体）
  std::string filament_preset = "Generic PLA"; // 耗材预设（快照档案名）
  std::string process_preset;                  // 空 → 0.20mm Standard → 机型默认档案
  // 平铺捕获的白名单工艺键（settings/options 里表内无 role 的任意键，
  // layer_height 亦是——键域/校验由 parse_settings_field 按表裁决，与槽位
  // 键同级同源）。值 = 用户原样（只检不归一：string 或 array-of-string）。
  // 空 = 无（旧请求零影响）。
  std::map<std::string, Json> overrides;
  // 平台溯源块（settings.space_info：project_id/export_id/extendInfo，非工艺
  // 键）：parse_settings 特例捕获整块透传（不进 overrides）。给定（含空
  // 对象）→ 组装落包 Metadata/space_info.json；缺省 nullopt 不写。
  std::optional<Json> space_info;
};

// ---- 场景树（组装核心直接消费面）----------------------------------------------

// 内部场景树节点：层级与几何资源解耦（glTF node 风格）。公开 SceneNode 经
// 下方 scene_from_nodes 校验转入；GLB/通用 3MF 前端直建（通用 3MF 的
// xf.raw 仿射直通在此承载）。name 为已解析组名（空名 → 上游合成层赋
// assembly_<先序>）。
struct TreeNode {
  std::string name;                // 组名；叶节点须空
  std::optional<size_t> resource;  // Scene.assets 下标；与 children 可并存
  Xf xf;                           // 相对父节点；顶层叶 = 独立模型自身变换
  int plate = 0;                   // 1 基；0 = 未设 = 盘 1；仅顶层生效
  Json property = Json::object();   // 逐节点属性（顶层叶/组 = 对象级、组内叶 =
                                   // 零件级；嵌套组告警忽略；表级校验在
                                   // assemble 步骤 3.5，GLB/通用 3MF 恒空）
  std::vector<TreeNode> children;  // 值嵌套 → 结构性无环
};

// 场景资源条目：核心只消费名字（UUID seed/显示/报告）与颜色（聚色）；几何经
// load_mesh(i) 回调按下标注入——文件路径/变体出处等前端附加数据不进核心。
struct AssetEntry {
  std::string name;
  std::string color;
};

// 组装请求（树形）：assets 资源表 + nodes 顶层森林。nodes 空 = 平铺（全部
// 资源为恒等变换的独立模型）。
struct Scene {
  std::string unit = "millimeter";
  std::string output;               // 空 → 默认 output.3mf（仅 STL 文件版用）
  std::vector<AssetEntry> assets;   // ≥1；下标即 load_mesh(i) 的 i
  std::vector<TreeNode> nodes;      // 顶层森林
  Settings settings;
  int max_colors = 0;               // 仅 GLB 前端设置（0 = 模板槽数）
  std::string plate_thumbnail_png;  // 仅通用 3MF 前端设置
  // 资源被多组引用时按「首声明 parent 胜」语义由 check_scene 补发 v1 一致性
  // 告警（「以 children 为准」族）。现行前端（nodes 面 / GLB / 通用 3MF）
  // 全部置 true——v1 扁平面告警行为的输出保真；平铺/单组引用零告警不触发。
  bool emit_parent_warnings = false;
};

// ---- 几何载体 ------------------------------------------------------------------

struct Mesh {
  std::vector<float> pos;    // 3N，顶点按首次出现序
  std::vector<uint32_t> idx;  // 3T，T 为保留（非退化）三角形数
};

struct ParsedStl {
  Mesh mesh;
  bool binary = true;
  size_t bytes = 0;
  size_t dropped_degenerate = 0;
};

// ---- 校验叶（定义在 assemble.cpp）----------------------------------------------

// settings 解析（manifest settings 与内存网格/glb options 共用）：**全键表
// 驱动**——键域/槽位/类型/enum 全由资产表 rules/orca_override_fields.json
// 裁决（表内 role 标槽位键 nozzle/filament_preset/process_preset，无 role =
// 直写工艺键——layer_height 亦是），代码零键名硬编码，改表即改面；失败 →
// err（InvalidArgument；表缺失/损坏 → Io——传任意 settings 键即触表）
Result<Settings> parse_settings(const Json& sj);

// 表驱动单键解析（parse_settings 的叶，3mf 两条路径复用同一函数同表同文案）：
// 查表 → role 分派，**只检不归一**（内核要求输入已是落盘形态——Orca 预设
// 文件 JSON 面全字符串，数字/布尔由调用方转换后传入）。返回 {role, value}
// ——role 空 = 直写工艺键（value = 用户原样：string；向量型亦可 array-of-
// string，逐元素按元素型校验）；role 非空 = 槽位键（value = 非空 string，
// 预设档案名）。规则：coBool 须 "0"/"1"、coEnum 须命中 enum_values、数值型
// 须可解析（百分比 "80%" 原形合法）、coString/未知 type 任意串。
// 不在表 → 「未知字段」（与 reject_unknown 同文案）。
struct SettingsField {
  std::string role;  // 空 = 直写工艺键
  Json value;        // 用户原样（校验通过的预设形态；槽位键恒 string）
};
Result<SettingsField> parse_settings_field(const std::string& key, const Json& v);

// 节点属性单键校验（TreeNode.property 的表级叶，assemble 步骤 3.5 调）：键域 =
// 上表无 role 的直写工艺键——槽位键（工程全局量）与保留键 extruder（挤出机由
// 模型颜色派生）显式拒绝；值仅标量 string（向量键数组形态不支持）；标量规则
// 同 validate_scalar（只检不归一）。path 为节点路径（如
// "nodes[0].children[1].property.<key>"）。
Result<void> parse_node_property(const std::string& key, const Json& v,
                               const std::string& path);

// ---- SceneNode → Scene 树形合成（内存前端共用）---------------------------------

// MeshTransform → 组装核心 Xf（t/r/s 三元组直拷，语义同构）
inline Xf to_xf(const MeshTransform& t) {
  Xf xf;
  for (int i = 0; i < 3; ++i) {
    xf.t[i] = t.translation[i];
    xf.r[i] = t.rotation[i];
    xf.s[i] = t.scale[i];
  }
  return xf;
}

// Xf → MeshTransform（逆向伴随，三元组直拷——stl 文件版 manifest → nodes
// 合成用；与 to_xf 往返无损（raw 仿射形态 stl/mesh 前端恒 false））
inline MeshTransform to_mesh_transform(const Xf& xf) {
  MeshTransform t;
  for (int i = 0; i < 3; ++i) {
    t.translation[i] = xf.t[i];
    t.rotation[i] = xf.r[i];
    t.scale[i] = xf.s[i];
  }
  return t;
}

// transform 9 值有限性（叶与组同查；NaN/Inf 会静默产出畸形矩阵）
inline Result<void> check_finite_tf(const MeshTransform& t, const std::string& where) {
  const double* arrs[3] = {t.translation, t.rotation, t.scale};
  for (const double* arr : arrs)
    for (int i = 0; i < 3; ++i)
      if (!std::isfinite(arr[i]))
        return fail(ErrKind::InvalidArgument,
                    where + ".transform: 变换值必须是有限值（NaN/Inf）");
  return {};
}

/**
 * SceneNode 层级树 → Scene.nodes 顶层森林（校验 + 拷入）。
 * @param sc        目标场景（assets 等已由前端建好；本函数只追加 nodes）
 * @param nodes     公开场景节点（顶层森林）
 * @param res_count 资源表长度（resource 下标域）
 * @param res_label 资源表名（"meshes"/"assets"，进错误文案）
 * @return 空 = 成功；失败 = InvalidArgument（文案路径锚 nodes[...]）
 *
 * 校验面：深度 ≤32、resource 越界、叶不带 name、resource/children 二选一、
 * 变换有限值、组名合法且与资源名/先见组名不重、顶层重复引用与组+顶层混用
 * （独立资源只有一个 xf 槽）。空 nodes = 平铺（零介入）。
 */
inline Result<void> scene_from_nodes(Scene& sc, const std::vector<SceneNode>& nodes,
                                     size_t res_count, const std::string& res_label) {
  sc.emit_parent_warnings = true;  // nodes 面：多组引用 → 核心补发 v1 一致性告警
  std::vector<size_t> top_leaf;          // 顶层叶引用的资源（重复/混用判定）
  std::vector<size_t> group_refs;        // 组内引用过的资源（含组自带）
  std::vector<std::string> group_names;  // 先序组名（组间查重域）
  size_t group_seq = 0;
  std::function<Result<void>(const SceneNode&, const std::string&, int, TreeNode&)> walk =
      [&](const SceneNode& n, const std::string& where, int depth,
          TreeNode& out) -> Result<void> {
    if (depth > 32)
      return fail(ErrKind::InvalidArgument, where + ": 层级过深（> 32）");
    int plate = n.plate ? static_cast<int>(*n.plate) : 0;
    if (plate < 0)
      return fail(ErrKind::InvalidArgument,
                  where + ".plate: 必须 ≥1 的整数（0 = 未设 = 盘 1）");
    bool has_res = n.resource.has_value();
    bool has_children = !n.children.empty();
    if (!has_res && !has_children)
      return fail(ErrKind::InvalidArgument,
                  where + ": 节点必须引用 resource 或包含 children");
    if (has_res && *n.resource >= res_count)
      return fail(ErrKind::InvalidArgument,
                  where + ".resource: 索引越界（" + res_label + " 数 " +
                      std::to_string(res_count) + "）");
    if (has_res && !has_children && !n.name.empty())
      return fail(ErrKind::InvalidArgument,
                  where + ".name: 叶节点不带 name（对象名取 " + res_label +
                      "[resource].name）");
    if (Result<void> ok = check_finite_tf(n.transform, where); !ok)
      return fail(ok.error());
    out.xf = to_xf(n.transform);
    out.plate = plate;  // 顶层位 = 生效位；成员/嵌套位照传 → 核心告警面
    out.property = n.property;
    if (!has_children) {  // 叶：顶层位 = 独立模型自身变换
      out.resource = n.resource;
      if (depth == 0) top_leaf.push_back(*n.resource);
      else group_refs.push_back(*n.resource);  // 组内引用（含多组实例，混用判定域）
      return {};
    }
    // 组节点：名字解析（空名 → assembly_<先序 1 基，跨森林连续）+ 共享唯一域
    out.name = n.name.empty() ? "assembly_" + std::to_string(++group_seq) : n.name;
    if (!valid_object_name(out.name))
      return fail(ErrKind::InvalidArgument,
                  where + ".name: 名字为空或含非法字符"
                          "（控制字符与 \\ / : * ? \" < > |）: " + out.name);
    for (const AssetEntry& e : sc.assets)
      if (e.name == out.name)
        return fail(ErrKind::InvalidArgument, res_label + ": 模型名重复: " + out.name);
    for (const std::string& g : group_names)
      if (g == out.name)
        return fail(ErrKind::InvalidArgument, res_label + ": 模型名重复: " + out.name);
    group_names.push_back(out.name);
    if (has_res) {  // 自带资源的组：自身资源作恒等变换首 part（核心展开期）
      out.resource = n.resource;
      group_refs.push_back(*n.resource);
    }
    out.children.resize(n.children.size());
    for (size_t j = 0; j < n.children.size(); ++j) {
      Result<void> ok = walk(n.children[j],
                             where + ".children[" + std::to_string(j) + "]", depth + 1,
                             out.children[j]);
      if (!ok) return fail(ok.error());
    }
    return {};
  };
  sc.nodes.resize(nodes.size());
  for (size_t i = 0; i < nodes.size(); ++i) {
    Result<void> ok = walk(nodes[i], "nodes[" + std::to_string(i) + "]", 0, sc.nodes[i]);
    if (!ok) return fail(ok.error());
  }

  // 引用组合判定：独立资源只有一个 xf 槽——顶层重复 / 组与顶层混用都表达
  // 不了，显式报错（组内多处引用 = 合法实例，不在此列）
  for (size_t i = 0; i < top_leaf.size(); ++i)
    for (size_t j = i + 1; j < top_leaf.size(); ++j)
      if (top_leaf[i] == top_leaf[j])
        return fail(ErrKind::InvalidArgument,
                    res_label + "[" + std::to_string(top_leaf[i]) +
                        "]: 被多个顶层节点引用");
  for (size_t tl : top_leaf)
    for (size_t gr : group_refs)
      if (gr == tl)
        return fail(ErrKind::InvalidArgument,
                    res_label + "[" + std::to_string(tl) +
                        "]: 既被组节点引用又被顶层节点引用");
  return {};
}

// ---- 组装核心（步骤 3-9；定义在 assemble.cpp）----------------------------------
// source_path 非空 = manifest 模式（报告含 source 键、models 行含 binary/
// bytes——STL 文件专属事实）；空 = 内存网格模式。assemblies 键存在组即发
//（两模式同条件，平铺请求不发）。
// out_buf 非空 = 内存输出版：out 须为空，产物 pack 进 *out_buf 不落盘（公开
// 交付形态 conv::ThreemfBuffer 的 data），报告 output 键置 "<memory>"；
// 空 = 落盘版（doc.save(out)）。两维可并用（stl 文件版即 manifest 模式 +
// 内存产出——字节与 stl_to_3mf_buffer 同源，调用方自行落盘并改写 output 键）。
// template_path/rules_path：空 = 内置默认资产（模板 template_gen 默认路径 /
// 资产根 rules/u1_craft_migration.yaml，stl/mesh 前端即此形态）；非空透传
// tgen::load_template / load_rules（通用 3MF 路径携带 Request 的选择）。
// 失败 → err（校验/资产装载/几何源回调）；load_mesh 携带错误（Result 通道）。
Result<Json> assemble(const Scene& sc, const std::string& out,
                      const std::function<Result<ParsedStl>(size_t i)>& load_mesh,
                      const std::string& source_path,
                      std::vector<uint8_t>* out_buf = nullptr,
                      const std::string& template_path = "",
                      const std::string& rules_path = "");

}  // namespace u1c::conv::detail
