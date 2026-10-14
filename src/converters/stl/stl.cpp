// manifest 驱动的 STL → Orca 工程 3MF 组装转换前端（v2 树形协议见
// examples/convert-stl/ 的 assembly.schema.json / README：{version:"2.0",
// unit, output, settings, assets[], nodes[]}，v1 扁平面拒收）。stl_to_3mf
// 是 stl_to_3mf_buffer 的文件面适配：manifest JSON 解析 → 输出路径解析 →
// assets 字节现场读 → 直接调 stl_to_3mf_buffer_impl（manifest 模式报告：
// source 键 + models 行 binary/bytes）→ 输出生成（pack 字节落盘 + 报告
// output 键改实际路径）。
// stl_to_3mf_buffer 主体亦在本文件：预检（列表/元数据，镜像 mesh 入口文案
// 面）+ 合成 Scene 场景树（assets 资源表 + nodes 经树形合成器 scene_from_
// nodes（assemble.h），与 mesh 前端共用）→ parse_stl（binary/ASCII 探测、
// 顶点位精确焊接、退化三角形过滤——读完即释放）→ assemble 内存输出版
//（wasm 等无文件系统宿主的面；文件版输入经 StlRequest 整体驻留，同内存版
// 形态）。组装管线（settings/模板/聚色耗材槽/板心重定位/打包）在下沉的组
// 装核心 converters/mesh/（assemble.h），与内存网格入口 mesh_to_3mf 共用。
//
// STL 解析要点：探测顺序不可换——尺寸公式优先（正确识别 80B 头以 "solid"
// 开头的 binary），否则要求 ASCII "solid" 前缀；ASCII 逐行扫 vertex 记号
//（大小写不敏感，其余记号宽松忽略）。顶点按 3×float32 位模式焊接（去重约
// 6×，NaN/±0 无陷阱）；读完即焊接、随即释放原始字节（流式内存控制）。
// 协议公开面与报告结构见 include/u1c/converters.hpp。
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "converters/mesh/assemble.h"

#include "u1c/converters.hpp"
#include "u1c/error.hpp"
#include "util/fsio.h"
#include "util/text.h"

namespace u1c::conv {
namespace {

using namespace u1c::conv::detail;

bool eq_ci(const char* a, const char* b, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    char ca = a[i], cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

// ---- manifest 解析（结构层，schema 语义手写）--------------------------------

Result<void> parse_vec3(const Json& arr, double out[3], const std::string& path,
                        const char* what) {
  if (!arr.is_array() || arr.size() != 3)
    return bad(path, std::string(what) + " 必须是恰含 3 个数的数组");
  for (int i = 0; i < 3; ++i) {
    if (!arr.at(i).is_number()) return bad(path, std::string(what) + " 必须是恰含 3 个数的数组");
    out[i] = arr.at(i).get<double>();
  }
  return {};
}

Result<Xf> parse_transform(const Json& j, const std::string& path) {
  if (!j.is_object()) return bad(path, "transform 必须是对象");
  if (Result<void> ok = reject_unknown(j, {"translation", "rotation", "scale"}, path); !ok)
    return fail(ok.error());
  Xf xf;
  if (j.contains("translation")) {
    if (Result<void> ok = parse_vec3(j.at("translation"), xf.t, path + ".translation", "translation");
        !ok)
      return fail(ok.error());
  }
  if (j.contains("rotation")) {
    if (Result<void> ok = parse_vec3(j.at("rotation"), xf.r, path + ".rotation", "rotation"); !ok)
      return fail(ok.error());
  }
  if (j.contains("scale")) {
    if (Result<void> ok = parse_vec3(j.at("scale"), xf.s, path + ".scale", "scale"); !ok)
      return fail(ok.error());
  }
  return xf;
}

// v2 清单解析产物：StlRequest 输入面（assets 字节由调用方现场读）+ 输出键
struct ParsedManifest {
  StlRequest req;      // unit/options/assets(name+color)/nodes 树
  std::string output;  // 空 = 默认 output.3mf
};

// 节点对象 → SceneNode（键名与公开 nodes 面（wasm parse_nodes / cabi）对齐：
// {name, resource, transform, plate, property, children}）。结构层类型检查在
// 此，语义校验（二选一/越界/叶带 name/组名域等）在 scene_from_nodes；深度
// >32 先拦防栈溢出（文案同内核）
Result<SceneNode> parse_node(const Json& j, const std::string& path, int depth) {
  if (depth > 32)
    return fail(ErrKind::InvalidArgument, path + ": 层级过深（> 32）");
  if (!j.is_object()) return bad(path, "必须是对象");
  if (Result<void> ok = reject_unknown(
          j, {"name", "resource", "transform", "plate", "property", "children"}, path); !ok)
    return fail(ok.error());
  SceneNode n;
  if (j.contains("name")) {
    const Json& nj = j.at("name");
    if (!nj.is_string()) return bad(path + ".name", "必须是字符串");
    n.name = nj.get_ref<const std::string&>();
  }
  if (j.contains("resource")) {
    const Json& rj = j.at("resource");
    if (!rj.is_number_unsigned() || rj.is_boolean())
      return bad(path + ".resource", "必须是非负整数（assets 下标）");
    n.resource = rj.get<size_t>();
  }
  if (j.contains("transform")) {
    Result<Xf> xf = parse_transform(j.at("transform"), path + ".transform");
    if (!xf) return fail(xf.error());
    n.transform = to_mesh_transform(xf.value());
  }
  if (j.contains("plate")) {
    const Json& pj = j.at("plate");
    if (!pj.is_number_integer() || pj.is_boolean() || pj.get<long long>() < 1 ||
        pj.get<long long>() > 0xFFFFFFFFLL)
      return bad(path + ".plate", "必须是 ≥1 的整数");
    n.plate = static_cast<PlateId>(pj.get<long long>());
  }
  if (j.contains("property")) {
    const Json& pp = j.at("property");
    if (!pp.is_object()) return bad(path + ".property", "必须是对象");
    n.property = pp;  // 键值内容（工艺键域/落盘形态）表级校验在内核步骤 3.5
  }
  if (j.contains("children")) {
    const Json& cj = j.at("children");
    if (!cj.is_array()) return bad(path + ".children", "必须是数组");
    n.children.reserve(cj.size());
    for (size_t c = 0; c < cj.size(); ++c) {
      Result<SceneNode> cn =
          parse_node(cj.at(c), path + ".children[" + std::to_string(c) + "]", depth + 1);
      if (!cn) return fail(cn.error());
      n.children.push_back(std::move(cn.value()));
    }
  }
  return n;
}

Result<ParsedManifest> parse_manifest(const Json& root) {
  if (!root.is_object()) return bad("<root>", "顶层必须是对象");
  // 版本门先于 reject_unknown：v1 清单（models/assemblies 键）要落到停用
  // 迁移文案，而非「未知字段 models」
  if (!root.contains("version")) return bad("<root>", "缺少必填字段 version");
  const Json& version = root.at("version");
  if (version.is_string() && version.get_ref<const std::string&>() == "1.0")
    return bad("version",
               "清单版本 1.0 已停用：请改用 2.0 树形协议（样例见 "
               "examples/convert-stl/demo/assembly.json）");
  if (!version.is_string() || version.get_ref<const std::string&>() != "2.0")
    return bad("version", "必须是 \"2.0\"");
  if (Result<void> ok =
          reject_unknown(root, {"version", "unit", "output", "settings", "assets", "nodes"},
                         "<root>");
      !ok)
    return fail(ok.error());

  ParsedManifest pm;
  if (root.contains("unit")) {
    const Json& u = root.at("unit");
    if (!u.is_string()) return bad("unit", "必须是字符串");
    std::string s = u.get<std::string>();
    if (!known_unit(s)) return bad("unit", "未知单位: " + s);
    pm.req.unit = std::move(s);
  }
  if (root.contains("output")) {
    const Json& o = root.at("output");
    if (!o.is_string() || !ends_with(o.get_ref<const std::string&>(), ".3mf"))
      return bad("output", "必须以 .3mf 结尾");
    pm.output = o.get<std::string>();
  }
  if (root.contains("settings")) {
    const Json& sj = root.at("settings");
    if (!sj.is_object()) return bad("settings", "必须是对象");
    // 键域全由表裁决（槽位键 + 直写工艺键任意平铺，见 parse_settings）
    Result<Settings> st = parse_settings(sj);
    if (!st) return fail(st.error());
    pm.req.options = sj;
  }

  if (!root.contains("assets")) return bad("assets", "缺少必填字段 assets");
  const Json& assets = root.at("assets");
  if (!assets.is_array() || assets.empty()) return bad("assets", "必须是非空数组");
  pm.req.assets.reserve(assets.size());
  for (size_t i = 0; i < assets.size(); ++i) {
    const Json& j = assets.at(i);
    std::string path = "assets[" + std::to_string(i) + "]";
    if (!j.is_object()) return bad(path, "必须是对象");
    if (Result<void> ok = reject_unknown(j, {"name", "color"}, path); !ok)
      return fail(ok.error());
    StlAsset e;
    if (!j.contains("name")) return bad(path, "缺少必填字段 name");
    const Json& namej = j.at("name");
    if (!namej.is_string()) return bad(path + ".name", "必须是字符串");
    e.name = namej.get_ref<const std::string&>();
    if (!ends_with(e.name, ".stl")) return bad(path + ".name", "必须以 .stl 结尾: " + e.name);
    if (!j.contains("color")) return bad(path, "缺少必填字段 color");
    const Json& color = j.at("color");
    if (!color.is_string() || !is_hex6_color(color.get_ref<const std::string&>()))
      return bad(path + ".color", "颜色必须形如 #RRGGBB");
    e.color = color.get<std::string>();
    pm.req.assets.push_back(std::move(e));
  }

  if (root.contains("nodes")) {  // 可缺/空 = 平铺（全部资源独立成模型）
    const Json& nodes = root.at("nodes");
    if (!nodes.is_array()) return bad("nodes", "必须是数组");
    pm.req.nodes.reserve(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
      Result<SceneNode> n = parse_node(nodes.at(i), "nodes[" + std::to_string(i) + "]", 0);
      if (!n) return fail(n.error());
      pm.req.nodes.push_back(std::move(n.value()));
    }
  }
  return pm;
}

// ---- STL 解析 + 顶点焊接 ----------------------------------------------------

struct VKey {  // 3×float32 位模式（memcmp 语义；不用 std::hash<float>——数值
  uint32_t b[3];  // 相等语义会折叠 ±0 且有 NaN 陷阱）
  bool operator==(const VKey& o) const {
    return b[0] == o.b[0] && b[1] == o.b[1] && b[2] == o.b[2];
  }
};

struct VKeyHash {  // splitmix64 风格终混，位均匀
  size_t operator()(const VKey& k) const {
    uint64_t h = 0x9E3779B97F4A7C15ULL;
    for (uint32_t x : k.b) {
      h ^= x;
      h *= 0xFF51AFD7ED558CCDULL;
      h ^= h >> 29;
    }
    return static_cast<size_t>(h);
  }
};

Result<ParsedStl> parse_stl(const std::string& path, const std::string& bytes) {
  ParsedStl out;
  out.bytes = bytes.size();
  Mesh& mesh = out.mesh;
  std::unordered_map<VKey, uint32_t, VKeyHash> weld;

  auto feed = [&](const float v[3]) -> uint32_t {
    VKey key;
    std::memcpy(key.b, v, sizeof key.b);
    auto it = weld.find(key);
    if (it != weld.end()) return it->second;
    uint32_t id = static_cast<uint32_t>(mesh.pos.size() / 3);
    mesh.pos.insert(mesh.pos.end(), v, v + 3);
    weld.emplace(key, id);
    return id;
  };
  auto finish_triangle = [&](uint32_t v0, uint32_t v1, uint32_t v2) {
    if (v0 == v1 || v1 == v2 || v0 == v2) {  // 3MF MUST：v1/v2/v3 互异
      ++out.dropped_degenerate;
      return;
    }
    mesh.idx.push_back(v0);
    mesh.idx.push_back(v1);
    mesh.idx.push_back(v2);
  };
  auto finite = [&](const float v[3]) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
  };

  // 探测（顺序不可换）：尺寸公式优先——正确识别 80B 头以 "solid" 开头的 binary。
  // 精确公式失配但面数据完整落界（n>0 且 84+50n ≤ size）也按 binary——尾部
  // 补齐字节变体不致误入 ASCII 分支；ASCII 文本 80..83 字节几乎必为大值
  //（可打印字符/换行组成），不会伪命中
  bool is_binary = false;
  if (bytes.size() >= 84) {
    uint32_t n = 0;
    std::memcpy(&n, bytes.data() + 80, 4);
    uint64_t need = 84 + 50ULL * n;
    if (need == bytes.size() || (n > 0 && need < bytes.size())) is_binary = true;
  }
  // UTF-8 BOM（文本编辑器重存）：solid 探测前剥除（正文扫描只认 vertex，不受影响）
  size_t bom = (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
                        static_cast<unsigned char>(bytes[1]) == 0xBB &&
                        static_cast<unsigned char>(bytes[2]) == 0xBF)
                   ? 3
                   : 0;
  if (!is_binary && !(bytes.size() >= bom + 5 && eq_ci(bytes.data() + bom, "solid", 5)))
    return fail(ErrKind::Parse, "无法识别的 STL 格式: " + text::py_path_str(path));
  out.binary = is_binary;

  if (is_binary) {
    uint32_t n = 0;
    std::memcpy(&n, bytes.data() + 80, 4);
    weld.reserve(n);
    const char* rec = bytes.data() + 84;
    for (uint32_t t = 0; t < n; ++t, rec += 50) {  // 12B 法向跳过 + 3×12B 顶点 + 2B attr 忽略
      uint32_t vi[3];
      for (int c = 0; c < 3; ++c) {
        float v[3];
        std::memcpy(v, rec + 12 + c * 12, sizeof v);
        if (!finite(v))
          return fail(ErrKind::Parse, "STL 坐标非有限值（NaN/Inf）: " + text::py_path_str(path));
        vi[c] = feed(v);
      }
      finish_triangle(vi[0], vi[1], vi[2]);
    }
  } else {
    // ASCII：逐行扫 vertex 记号（大小写不敏感），其余记号忽略（宽松）
    size_t line_no = 0, vcount = 0;
    uint32_t tri[3];
    const char* p = bytes.c_str();
    const char* end = p + bytes.size();
    while (p < end) {
      const char* nl = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
      const char* eol = nl ? nl : end;
      ++line_no;
      const char* q = p;
      while (q < eol && (*q == ' ' || *q == '\t' || *q == '\r')) ++q;
      if (eol - q >= 6 && eq_ci(q, "vertex", 6)) {
        const char* cursor = q + 6;
        float v[3];
        for (int c = 0; c < 3; ++c) {
          char* stop = nullptr;
          double d = std::strtod(cursor, &stop);
          if (stop == cursor)
            return fail(ErrKind::Parse, "STL 第 " + std::to_string(line_no) +
                                            " 行 vertex 坐标数不足: " + text::py_path_str(path));
          cursor = stop;
          v[c] = static_cast<float>(d);
        }
        if (!finite(v))
          return fail(ErrKind::Parse, "STL 坐标非有限值（NaN/Inf）: " + text::py_path_str(path));
        tri[vcount % 3] = feed(v);
        if (++vcount % 3 == 0) finish_triangle(tri[0], tri[1], tri[2]);
      }
      p = nl ? nl + 1 : end;
    }
    if (vcount == 0 || vcount % 3 != 0)
      return fail(ErrKind::Parse,
                  "STL 无有效三角形或顶点数非 3 的倍数: " + text::py_path_str(path));
  }
  if (mesh.idx.empty())
    return fail(ErrKind::Parse, "STL 无有效三角形（空文件或全部退化）: " + text::py_path_str(path));
  return out;
}

// ---- 路径工具 ----------------------------------------------------------------

using text::dirname_of;  // 原本地副本收敛至 util（与 glb 侧同款）

// name 相对 manifest 目录：'\'→'/'，拒绝绝对路径/盘符/.. 越界，折叠 ./
Result<std::string> resolve_rel(const std::string& dir, const std::string& name) {
  if (!name.empty() && (name[0] == '/' || name[0] == '\\'))
    return fail(ErrKind::InvalidArgument, "manifest: 路径不得为绝对路径: " + name);
  std::string norm;
  std::string seg;
  for (size_t i = 0; i <= name.size(); ++i) {
    char c = i < name.size() ? name[i] : '/';
    if (c == '/' || c == '\\') {
      if (seg == "..")
        return fail(ErrKind::InvalidArgument, "manifest: 路径不得包含 ..: " + name);
      if (!seg.empty() && seg != ".") {
        if (seg.back() == ':')
          return fail(ErrKind::InvalidArgument, "manifest: 路径不得为绝对路径: " + name);
        if (!norm.empty()) norm += '/';
        norm += seg;
      }
      seg.clear();
    } else {
      seg += c;
    }
  }
  if (norm.empty()) return fail(ErrKind::InvalidArgument, "manifest: 路径为空: " + name);
  return dir + "/" + norm;
}

// 内存字节版主体（定义在后；source_path 非空 = 文件版直调的 manifest 模式
// 报告面：source 键 + models 行 binary/bytes）
Result<ThreemfBuffer> stl_to_3mf_buffer_impl(const StlRequest& req,
                                             const std::string& source_path);

// manifest 驱动入口实现：读 + 解析清单（v2 树形）→ 输出路径解析 → assets
// 字节现场读 → 直接调 stl_to_3mf_buffer_impl → 输出生成。公共面 stl_to_3mf
// 仅隔一层 guarded 漏斗。
Result<Json> stl_to_3mf_impl(const std::string& manifest_path, const std::string& out_path) {
  // 1. 读 + 解析 manifest（结构层不触资产）
  if (!fsio::exists(manifest_path))
    return fail(ErrKind::NotFound, "file not found: " + text::py_path_str(manifest_path));
  if (fsio::is_dir(manifest_path))
    return fail(ErrKind::NotFound, "manifest 是目录而非文件: " + text::py_path_str(manifest_path));
  std::string manifest_bytes;
  if (!fsio::read_file(manifest_path, manifest_bytes))
    return fail(ErrKind::Io, "unable to read file: " + text::py_path_str(manifest_path));
  Json root;
  try {
    root = Json::parse(manifest_bytes);
  } catch (const Json::exception&) {
    return fail(ErrKind::Parse, "manifest 不是合法 JSON: " + text::py_path_str(manifest_path));
  }
  Result<ParsedManifest> pm_r = parse_manifest(root);
  if (!pm_r) return fail(pm_r.error());
  ParsedManifest pm = std::move(pm_r.value());

  // 2. 输出路径：显式参数 → manifest.output → manifest 同目录 output.3mf
  std::string dir = dirname_of(manifest_path);
  std::string out;
  if (!out_path.empty()) {
    out = out_path;
  } else {
    Result<std::string> o = resolve_rel(dir, pm.output.empty() ? "output.3mf" : pm.output);
    if (!o) return fail(o.error());
    out = std::move(o.value());
  }

  // 3. assets 字节现场读（name 相对 manifest 目录；resolve_rel 拒绝绝对
  //    路径/../盘符，文案原样；几何内容不在结构层拦——STL 解析错误是
  //    Parse 面，由 load_mesh 携带）
  for (StlAsset& a : pm.req.assets) {
    Result<std::string> full_r = resolve_rel(dir, a.name);
    if (!full_r) return fail(full_r.error());
    const std::string full = std::move(full_r.value());
    if (!fsio::exists(full))
      return fail(ErrKind::NotFound, "STL 文件不存在: " + text::py_path_str(full));
    if (fsio::is_dir(full))
      return fail(ErrKind::NotFound, "STL 路径是目录: " + text::py_path_str(full));
    if (!fsio::read_file(full, a.bytes))
      return fail(ErrKind::Io, "unable to read file: " + text::py_path_str(full));
  }

  // 4. 直接调 stl_to_3mf_buffer 主体（manifest_path 透传 = manifest 模式
  //    报告：source 键 + models 行 binary/bytes）
  Result<ThreemfBuffer> buf_r = stl_to_3mf_buffer_impl(pm.req, manifest_path);
  if (!buf_r) return fail(buf_r.error());
  ThreemfBuffer buf = std::move(buf_r.value());

  // 5. 输出生成：data 落盘（= ThreemfDoc::save 同尾：mkdir parents + 写
  //    pack 字节，Io 文案一致——字节与 stl_to_3mf_buffer 返回的 data 同源）；
  //    报告 output 键改实际路径
  const std::vector<uint8_t>& data = buf.data;
  size_t slash = out.find_last_of("/\\");
  if (slash != std::string::npos && slash > 0) fsio::make_dirs(out.substr(0, slash));
  if (!fsio::write_file(
          out, std::string_view(reinterpret_cast<const char*>(data.data()), data.size())))
    return fail(ErrKind::Io, "unable to write file: " + text::py_path_str(out));

  Json rep = std::move(buf.report);
  rep["output"] = out;  // assemble 内存输出版写 "<memory>"，落盘版改实际路径
  return rep;
}

// ---- 内存 STL 字节 → 3MF（stl_to_3mf_buffer）---------------------------------

// 内存字节版主体：预检（列表/元数据，镜像 mesh 入口文案面）+ 合成 Scene
// 场景树（assets 资源表 + nodes 树形合成器）→ parse_stl 几何源 → assemble
// 内存输出版。几何内容不在预检拦——STL 解析错误是 Parse 面，由 load_mesh
// 携带。source_path 非空 = stl 文件版直调（manifest 模式报告：source 键 +
// models 行 binary/bytes）；此形名字是文件路径，valid_object_name 门放行
//（核心 stem_of 落盘前净化）。
Result<ThreemfBuffer> stl_to_3mf_buffer_impl(const StlRequest& req,
                                             const std::string& source_path) {
  if (req.assets.empty())
    return fail(ErrKind::InvalidArgument, "assets: 必须是非空数组");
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

  // 逐件预检：名字默认化 → 合法性/唯一性 → 颜色（盘号在 nodes 侧）
  Scene sc;
  sc.unit = req.unit;
  sc.settings = st;
  sc.assets.reserve(req.assets.size());
  for (size_t i = 0; i < req.assets.size(); ++i) {
    const StlAsset& d = req.assets[i];
    std::string name = d.name.empty() ? "stl_" + std::to_string(i + 1) : d.name;
    std::string where = "assets[" + std::to_string(i) + "]";
    if (source_path.empty() && !valid_object_name(name))
      return fail(ErrKind::InvalidArgument,
                  where + ".name: 名字为空或含非法字符"
                          "（控制字符与 \\ / : * ? \" < > |）: " + name);
    for (const AssetEntry& e : sc.assets)
      if (e.name == name)
        return fail(ErrKind::InvalidArgument, "assets: 模型名重复: " + name);
    std::string color = d.color.empty() ? "#808080" : d.color;
    if (!is_hex6_color(color))
      return fail(ErrKind::InvalidArgument, where + ".color: 颜色必须形如 #RRGGBB");
    sc.assets.push_back(AssetEntry{std::move(name), std::move(color)});
  }

  // nodes 场景图 → Scene.nodes 顶层森林（共用树形合成器，语义/文案同 mesh
  // 前端；v2 文件版与内存版同为 nodes 面——parent 一致性告警核心同发）；
  // 空 = 平铺（walk 零介入，assets[].name/color 即全部事实）
  if (Result<void> ok =
          scene_from_nodes(sc, req.nodes, req.assets.size(), "assets");
      !ok)
    return fail(ok.error());

  // 几何源：字节拷入 parse_stl（错误文案锚点 = 对象名）；lambda 返回即释放
  auto load_mesh = [&](size_t i) -> Result<ParsedStl> {
    const StlAsset& d = req.assets[i];
    std::string bytes(reinterpret_cast<const char*>(d.bytes.data()), d.bytes.size());
    return parse_stl(sc.assets[i].name, bytes);
  };
  std::vector<uint8_t> data;
  Result<Json> rep = assemble(sc, std::string(), load_mesh, source_path, &data);
  if (!rep) return fail(rep.error());
  return ThreemfBuffer{std::move(rep.value()), std::move(data)};
}

}  // namespace

Result<Json> stl_to_3mf(const std::string& manifest_path, const std::string& out_path) {
  return guarded([&]() -> Result<Json> { return stl_to_3mf_impl(manifest_path, out_path); });
}

Result<ThreemfBuffer> stl_to_3mf_buffer(const StlRequest& req) {
  return guarded([&]() -> Result<ThreemfBuffer> {
    return stl_to_3mf_buffer_impl(req, std::string());
  });
}

}  // namespace u1c::conv
