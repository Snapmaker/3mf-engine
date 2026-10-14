// u1c 转换器层公开接口（u1c::conv）。布局：类型在前，函数声明在后。
//
// 四条转换能力，组装管线（模板/settings/聚色耗材槽/板心重定位）同一实现：
//  · STL 零件 → Orca 工程 3MF：stl_to_3mf（manifest 文件版，v2 树形协议
//    {assets[] 资源表, nodes[] 场景树}——权威定义见 examples/convert-stl/ 的
//    schema 与 README）/ stl_to_3mf_buffer（内存字节版）
//  · 内存索引网格 → 3MF：mesh_to_3mf（落盘）/ mesh_to_3mf_buffer（内存）
//  · GLB（glTF 2.0 二进制）→ 3MF：glb_to_3mf / glb_to_3mf_buffer + glb_scan
//  · 3MF → 3MF：convert_3mf_to_3mf（工程迁移 / 通用模型双模式）+ probe_3mf
//  · 统一分发 convert(Kind, Request)
//
// 资产前置：先 u1c::init(资产根)，未 init → err(Init)。错误一律 Result 显式
// 返回：结构/语义违规 → InvalidArgument；内容损坏 → Parse；引用目标不存在
// → NotFound；IO 失败 → Io。入参字符串一律 UTF-8。p:UUID 由请求内容确定性
// 派生——同请求跨调用输出逐字节一致；init 后可并发调用。各能力映射边界与
// 报告细则见 README 对应章节。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::conv {

// ---- 类型 ----------------------------------------------------------------------

// 转换器种类（convert 分发键；新增格式在此登记）
enum class Kind {
  Threemf,  // 3MF→3MF 工程迁移（u1-convert）
  Stl,      // STL 零件→3MF 工程组装
  Glb,      // GLB（glTF 2.0 二进制）→3MF 工程组装
};

// 3MF 源形态（convert_3mf_to_3mf 的分发规则）
enum class SourceForm {
  Project,       // 工程 3MF（Bambu/Orca，含 project_settings.config）→ 迁移
  GenericModel,  // 纯模型 3MF（仅 3MF Core 几何）→ 组装
};

// convert / convert_3mf_to_3mf 的请求
struct Request {
  std::string source;  // Threemf: 源 3mf；Stl: manifest 路径；Glb: GLB 路径
  std::string output;  // 空 = 各转换的缺省输出语义
  std::string template_path;  // 空 = 内置默认模板（仅 Threemf）
  std::string rules_path;     // 空 = 默认规则资产（仅 Threemf）
  // 可选改选（不设 = 自动建议；应用顺序 机型→工艺→耗材大类→耗材预设，后者
  // 校验依赖前者的连带重算）
  std::optional<std::string> machine_id;
  std::optional<std::string> process_preset;
  std::optional<Json> filament_overrides;  // {"源槽号": 大类}（键经 int() 规范化）
  std::optional<Json> filament_presets;    // 逐输出槽耗材预设 id 数组
  // 工艺键透传覆盖（{键: 值}）：键域 = rules/orca_override_fields.json 全键
  // 表（与 settings 同表同函数）；无 role 的直写键两路同义。空/缺省 = 无覆盖。
  std::optional<Json> overrides;
};

// 节点相对父节点的变换（语义同 manifest transform：先缩放 → 绕固定轴
// X→Y→Z 旋转（度）→ 平移；行向量约定 p' = p·S·Rx·Ry·Rz + t）
struct MeshTransform {
  double translation[3] = {0, 0, 0};
  double rotation[3] = {0, 0, 0};
  double scale[3] = {1, 1, 1};
};

using PlateId = uint32_t;  // 盘号（1 基）

// 通用场景图节点（glTF node 风格，内存前端共用协议）：层级与几何资源解耦
//——resource 下标引用所在 Request 的资源表（meshes[] / assets[]）；resource
// 与 children 可并存（自带几何的组）；两者皆无非法
struct SceneNode {
  std::string name;  // 组名；空 → "assembly_<组序(1 基，先序)>"；叶节点须空
  std::optional<size_t> resource;  // 资源表下标；nullopt = 纯组节点
  MeshTransform transform;         // 相对父节点；顶层叶 = 独立模型自身变换
  std::optional<PlateId> plate;  // 盘号（1 基；nullopt/0 = 盘 1，超 int 域拦
                                 //「必须 ≥1」）；仅顶层生效，组内设了告警忽略
  Json property = Json::object();  // 逐节点属性 {工艺键: "落盘形态字符串"}——键域
                                   // 同请求级 options 的直写工艺键（表驱动校验）；
                                   // 顶层叶/组 = 对象级、组内叶 = 零件级（写
                                   // model_settings 的 <object>/<part> 块）；嵌套组
                                   // 不独立成组，设了告警忽略
  std::vector<SceneNode> children;
};

// 单个内存网格（索引网格，SoA 平铺；不做焊接——顶点按传入序写出）
struct MeshData {
  std::string name;   // 对象名；空 → "mesh_<i+1>"（i = meshes 下标）
  std::string color;  // 模型色 #RRGGBB；空 → "#808080"（灰，单耗材）
  std::vector<float> pos;     // 3N：顶点 xyz 平铺
  std::vector<uint32_t> idx;  // 3T：三角形顶点下标
};

struct MeshRequest {
  std::vector<MeshData> meshes;  // ≥ 1：几何资源表（nodes 按下标引用）
  std::string output;  // 必填：输出 3mf 路径（内存输入无清单目录可默认）
  std::string unit = "millimeter";
  Json options = Json::object();  // 可选：与 manifest settings 同形（全键表
                                  // 驱动）；空对象 = 全默认
  std::vector<SceneNode> nodes;   // 层级结构；空 = 平铺（每 mesh 独立模型，
                                  // 组装结果与旧形态逐字节一致）
};

// 单个 STL 零件（内存字节形态）
struct StlAsset {
  std::vector<uint8_t> bytes;  // STL binary 或 ASCII 字节
  std::string name;   // 对象名；空 → "stl_<i+1>"（i = assets 下标）
  std::string color;  // 模型色 #RRGGBB；空 → "#808080"（灰，单耗材）
};

struct StlRequest {
  std::vector<StlAsset> assets;  // ≥ 1：STL 资源表（nodes 按下标引用）
  std::vector<SceneNode> nodes;  // 层级结构；空 = 平铺（每 asset 独立模型）
  std::string unit = "millimeter";
  Json options = Json::object();  // 可选：与 manifest settings 同形；空 = 全默认
};

// 3mf 产物的内存交付形态：报告 dict + 3mf 工程文件二进制（完整 zip 归档
// 字节流；save 落盘 = 同一 pack 写文件）。条目内容跨调用逐字节稳定，zip
// 元数据时间戳为秒级墙钟。
struct ThreemfBuffer {
  Json report;                // 报告 dict（生产者各异）
  std::vector<uint8_t> data;  // 3mf 工程文件二进制
};

// ---- 函数 ----------------------------------------------------------------------

// manifest 清单（v2 树形协议）+ 一组 STL 零件 → Orca/BambuStudio 可直接打开
// 的工程 3MF。out_path 空 = 用 manifest 的 output 字段（默认 output.3mf，相对
// manifest 目录）。报告 dict（各内存前端报告的基准形态）：
//   {source, output, unit, settings{...}, models[{...}], assemblies[],
//    objects[{object_id, kind, name, parts[{model, part_id, instance_id,
//    extruder}]}], placement{...}, filament_slots[{...}], count_align{...},
//    total_triangles, diff_to_system, events[], warnings[]}
// （assemblies 键存在组才发，平铺请求不发）
Result<Json> stl_to_3mf(const std::string& manifest_path, const std::string& out_path = "");

// stl_to_3mf 的内存字节版：STL 零件从内存进（wasm 等无文件系统宿主）。
// 文件版 stl_to_3mf 内部直接调用本函数（v2 清单 → StlRequest 解析 +
// 产物字节落盘；文件版报告多 source 键与 models 行 binary/bytes）。报告 =
// mesh_to_3mf_buffer 报告形态；元数据
// 校验 → InvalidArgument（错误路径指 assets[i]；空名默认 stl_<i+1>、空色
// #808080），STL 字节损坏 → Parse。
Result<ThreemfBuffer> stl_to_3mf_buffer(const StlRequest& request);

// 内存索引网格 → 3MF（组装管线同 stl_to_3mf）。报告 = stl_to_3mf 报告去掉
// source 键、models 行去 binary/bytes（STL 文件专属事实）；nodes 含组时
// 发 assemblies 键（平铺不发）。校验违规 → InvalidArgument（错误路径指
// meshes[i] / nodes[...]；nodes 侧语义见 SceneNode 注释）。
Result<Json> mesh_to_3mf(const MeshRequest& req);

// mesh_to_3mf 的内存输出版：不落盘，产物以 ThreemfBuffer 返回（report 与
// mesh_to_3mf 逐键一致，唯 output = "<memory>"）。req.output 必须为空（非空
// → InvalidArgument——落盘意图走 mesh_to_3mf）。
Result<ThreemfBuffer> mesh_to_3mf_buffer(const MeshRequest& req);

// GLB → 3MF：场景图保结构映射（恒挂合成根装配承载 glTF 米制 +Y-up → 3MF
// 毫米 +Z-up 换算）；材质只取 baseColorFactor，v1 映射边界见 README GLB 段。
// out_path 空 = 输入同目录 <stem>.3mf。options：settings 键（同 manifest）
// + color_overrides{部件名: #RRGGBB} + max_colors（1-32，缺省 32）。
// 报告 = mesh 报告形态 + source 键（= glb_path）。
Result<Json> glb_to_3mf(const std::string& glb_path, const std::string& out_path = "",
                        const Json& options = Json::object());

// glb_to_3mf 的内存输出版（report 同 glb_to_3mf，唯无 source 键、
// output = "<memory>"；req 校验一致）。
Result<ThreemfBuffer> glb_to_3mf_buffer(const std::vector<uint8_t>& glb_bytes,
                                        const Json& options = Json::object());

// GLB 预解析（不组装不出 3mf）：{models: [{name, color}], warnings: [...]}
// ——最终模型名单（含去重/多图元/镜像后缀）即 color_overrides 的键域；
// 同文件与转换期名单不漂移。
Result<Json> glb_scan(const std::string& glb_path);

// 3MF→3MF 单发迁移（无会话）：报告同 engine::convert。源 zip 含
// Metadata/project_settings.config → 工程迁移路径（open_project + 依序
// set_* + convert）；否则通用模型路径（3MF Core 几何 → 组装管线，报告附
// "mode":"generic" 与 "source"；Request 改选在此路径的语义见 README）。
Result<Json> convert_3mf_to_3mf(const Request& req);

// 3MF 源形态探测（convert_3mf_to_3mf 的分发规则公开面；CLI 路由与 web-ui
// 上传分流共用）。
Result<SourceForm> probe_3mf(const std::string& path);

// 统一分发（集中 switch 注册表）：Kind::Threemf → convert_3mf_to_3mf；
// Kind::Stl → stl_to_3mf(source, output)；Kind::Glb → glb_to_3mf(source,
// output)。被功能裁掉的 Kind → InvalidArgument "未知转换类型"。
Result<Json> convert(Kind kind, const Request& req);

}  // namespace u1c::conv
