// 通用 3MF（纯模型）→ U1 工程 3MF 的解析前端：任意来源 3MF 的 3MF Core
// 场景（object mesh / components 组件树 / build item 变换 / 多实例 / p:path
// 跨文件引用 / unit 单位换算）解析并直建组装核心 Scene 场景树（assets +
// nodes），直送 conv::detail::assemble（与 stl/mesh 前端共用步骤 3-9，输出
// 结构/默认参数/板心重定位/p:UUID 确定性全同）。分发见 single_shot.cpp（源
// zip 无 Metadata/project_settings.config 时启用）；公开探测面 probe_3mf 亦
// 在此。源缩略图（Core 规范 thumbnail part，rels 声明优先、惯用名回退）字节
// 直迁为 Metadata/plate_1.png——模板只出配置基线，缩略图一律从源。
//
// 解析约定（对齐本目录 geometry.cpp 的只读解析器）：
//  - pugixml 前序遍历 + local-name 匹配（容忍 "p:object" 等前缀形态）；
//  - transform 12 浮点行主序 4×3，p'=p·M；组件链复合 next = own·ancestors
//    （与 expand_scene/xform_mul 同向），组装侧经 Xf::raw 仿射直通；
//  - 单位归一：顶点 × 文件因子、该文件内所有 transform 平移分量 × 同因子
//    （线性部不动）——物理点逐边正确，包内单位不一致也成立；输出恒 mm；
//  - v1/v2/v3 缺失/非整数/越界 → Parse 硬错；退化三元组在 Layout 构建期
//    过滤并计数（语义对齐 mesh.cpp / parse_stl 的 dropped_degenerate）。
//
// 报告 = assemble 内存模式形态 + 尾插 "mode":"generic"、"source" 两键
//（宿主以 mode 键判别；迁移路径报告形状不动——golden 回放把门）。
#include "converters/threemf/generic.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pugixml.hpp"
#include "converters/mesh/assemble.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/presets.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/text.h"  // is_py_ws/py_split：空白谓词与 geometry 侧统一（ASCII，免 locale）

namespace u1c::conv::detail {
namespace {

using u1c::conv::Request;
using u1c::conv::SourceForm;

// ---- XML 遍历原语（对齐 geometry.cpp）-----------------------------------------

void iter_local(const pugi::xml_node& node, const char* name,
                const std::function<void(const pugi::xml_node&)>& fn) {
  if (node.type() == pugi::node_element) {
    const char* n = node.name();
    const char* colon = n ? std::strrchr(n, ':') : nullptr;
    const char* local = colon ? colon + 1 : n;
    if (local && std::strcmp(local, name) == 0) fn(node);
  }
  for (pugi::xml_node c = node.first_child(); c; c = c.next_sibling()) iter_local(c, name, fn);
}

std::optional<std::string> attr_str(const pugi::xml_node& n, const char* name) {
  pugi::xml_attribute a = n.attribute(name);
  if (a.empty()) return std::nullopt;
  return std::string(a.value());
}

// component 的 p:path 跨文件引用（无前缀 / p:path / }path 三形态）
std::optional<std::string> path_attr(const pugi::xml_node& el) {
  for (pugi::xml_attribute a : el.attributes()) {
    std::string k = a.name();
    if (k == "path" || (k.size() > 5 && (k.compare(k.size() - 5, 5, ":path") == 0 ||
                                         k.compare(k.size() - 5, 5, "}path") == 0)))
      return std::string(a.value());
  }
  return std::nullopt;
}

std::vector<std::string> ws_split(const std::string& s) { return text::py_split(s); }

std::string lstrip_slash(const std::string& s) {
  size_t i = 0;
  while (i < s.size() && s[i] == '/') ++i;
  return s.substr(i);
}

std::string strip_ws(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && text::is_py_ws(s[b])) ++b;
  while (e > b && text::is_py_ws(s[e - 1])) --e;
  return s.substr(b, e - b);
}

// 12 浮点 transform（缺省=单位阵；非 12 数/坏值/非有限 → nullopt）
std::optional<std::array<double, 12>> parse_tf12(const pugi::xml_node& el) {
  auto attr = attr_str(el, "transform");
  if (!attr) {
    static constexpr double kIdent[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    std::array<double, 12> out;
    std::copy(kIdent, kIdent + 12, out.begin());
    return out;
  }
  std::vector<std::string> f = ws_split(*attr);
  if (f.size() != 12) return std::nullopt;
  std::array<double, 12> out;
  for (size_t i = 0; i < 12; ++i) {
    auto x = presets::py_float(f[i]);
    if (!x || !std::isfinite(*x)) return std::nullopt;
    out[i] = *x;
  }
  return out;
}

// 三角形下标：非负整数（严格全数字，超 uint32 → nullopt）
std::optional<uint32_t> parse_index(const std::string& s) {
  if (s.empty()) return std::nullopt;
  uint64_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return std::nullopt;
    v = v * 10 + static_cast<uint64_t>(c - '0');
    if (v > 0xFFFFFFFFULL) return std::nullopt;
  }
  return static_cast<uint32_t>(v);
}

// 3MF unit → 毫米因子（caller 已过 known_unit 白名单）
double unit_scale(const std::string& u) {
  if (u == "micron") return 0.001;
  if (u == "centimeter") return 10.0;
  if (u == "inch") return 25.4;
  if (u == "foot") return 304.8;
  if (u == "meter") return 1000.0;
  return 1.0;  // millimeter
}

// 路径切段（'/' 与 '\\' 均按分隔符；空段跳过）
std::vector<std::string> split_segs(const std::string& s) {
  std::vector<std::string> out;
  for (size_t b = 0, i = 0; i <= s.size(); ++i) {
    char ch = i < s.size() ? s[i] : '/';
    if (ch == '/' || ch == '\\') {
      if (i > b) out.push_back(s.substr(b, i - b));
      b = i + 1;
    }
  }
  return out;
}

bool has_dotdot_seg(const std::string& path) {
  for (const std::string& seg : split_segs(path))
    if (seg == "..") return true;
  return false;
}

// p:path → zip 条目名：前导 '/' = 包根相对；否则相对引用文件所在目录
//（3MF 规范路径相对引用方 model part；'.' 段跳过，'..' 由调用方先行拒绝）
std::string resolve_model_path(const std::string& from_entry, const std::string& rel) {
  std::vector<std::string> parts;
  if (rel.empty() || rel[0] != '/') {
    size_t slash = from_entry.rfind('/');
    std::string dir = slash == std::string::npos ? "" : from_entry.substr(0, slash);
    parts = split_segs(dir);
  }
  for (const std::string& seg : split_segs(rel))
    if (seg != ".") parts.push_back(seg);
  std::string out;
  for (const std::string& s : parts) out += (out.empty() ? "" : "/") + s;
  return out;
}

// OPC 部件名百分号解码（%XX，两位十六进制合法才替换，其余原样）——合规
// 导出器对空格/中文做 URI 编码，不解码则永不匹配 zip 条目名
std::string percent_decode(const std::string& s) {
  auto hexv = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int h = hexv(s[i + 1]), l = hexv(s[i + 2]);
      if (h >= 0 && l >= 0) {
        out += static_cast<char>(h * 16 + l);
        i += 2;
        continue;
      }
    }
    out += s[i];
  }
  return out;
}

// ---- 场景模型 ------------------------------------------------------------------

struct GMesh {
  std::vector<double> pos;    // 3N（已 ×文件单位因子）
  std::vector<uint32_t> idx;  // 3T（越界已拒；退化保留至 Layout 期过滤计数）
};

struct GComp {
  std::string objectid;
  double m[12];      // 已 ×该文件平移因子（线性部不动）
  std::string path;  // 跨文件引用（已解析为 zip 条目名；空 = 同文件）
};

struct GObject {
  std::string name;  // object@name / @partname（已剥空白；可为空）
  bool has_mesh = false;
  bool has_comps = false;
  GMesh mesh;
  std::vector<GComp> comps;
};

struct GItem {
  std::string objectid;
  double m[12];  // 已 ×根文件平移因子
  bool printable = true;
};

struct GFile {
  std::string unit;
  double scale = 1.0;
  std::map<std::string, GObject> objects;
  std::vector<GItem> items;  // 本文件 <build><item>（仅根文件的被消费）
};

// 源 3MF 解析场景（与组装核心的 Scene 场景树重名，故名 SrcScene）
struct SrcScene {
  std::string root;                    // 根模型 zip 条目名
  std::map<std::string, GFile> files;  // 按需解析缓存（含根）
};

// ---- 根模型发现（_rels/.rels → fallback 常规路径）-------------------------------

Result<std::string> find_root_model(const ThreemfDoc& doc) {
  if (const std::string* rels = doc.get_text("_rels/.rels")) {
    pugi::xml_document d;
    if (d.load_string(rels->c_str())) {
      std::optional<std::string> target;
      iter_local(d, "Relationship", [&](const pugi::xml_node& r) {
        if (target) return;
        std::string type = r.attribute("Type").value();
        if (type.size() >= 8 && type.compare(type.size() - 8, 8, "/3dmodel") == 0)
          target = std::string(r.attribute("Target").value());
      });
      if (target && !target->empty()) {
        std::string raw = lstrip_slash(*target);
        if (doc.has(raw)) return raw;
        std::string dec = percent_decode(raw);
        if (dec != raw && doc.has(dec)) return dec;
        return raw;  // 均不在包内：保留原名，后续「条目缺失」同文报错
      }
    }
  }
  if (doc.has(MODEL)) return std::string(MODEL);
  return fail(ErrKind::Parse,
              "缺少 3D 模型（无 3dmodel relationship 且无 3D/3dmodel.model）");
}

// ---- 源缩略图（3MF Core 规范 thumbnail part；字节直迁，不重编码）----------------
// _rels/.rels 的 thumbnail relationship（Type 后缀 /thumbnail）指向的条目；
// 条目缺失时宽松回退 Metadata/thumbnail.png 惯用名。rels 相对包根（源为
// _rels/.rels），前导 '/' 剥去即 zip 条目名。无 → nullopt（输出零缩略图，
// Orca 保存/切片自行再生成）。
std::optional<std::string> find_thumbnail(const ThreemfDoc& doc) {
  if (const std::string* rels = doc.get_text("_rels/.rels")) {
    pugi::xml_document d;
    if (d.load_string(rels->c_str())) {
      std::optional<std::string> target;
      iter_local(d, "Relationship", [&](const pugi::xml_node& r) {
        if (target) return;
        std::string type = r.attribute("Type").value();
        if (type.size() >= 10 && type.compare(type.size() - 10, 10, "/thumbnail") == 0)
          target = std::string(r.attribute("Target").value());
      });
      if (target && !target->empty()) {
        std::string raw = lstrip_slash(*target);
        if (const std::string* data = doc.get_text(raw)) return *data;
        if (const std::string* data = doc.get_text(percent_decode(raw))) return *data;
      }
    }
  }
  if (const std::string* data = doc.get_text("Metadata/thumbnail.png")) return *data;
  return std::nullopt;
}

// ---- 单模型文件解析（顶点/三角形/组件/build item，全量单位归一）------------------

Result<GFile> parse_model_file(const ThreemfDoc& doc, const std::string& entry,
                               std::vector<std::string>& warnings) {
  const std::string* text = doc.get_text(entry);
  if (!text) {
    // OPC 百分号编码部件名（comp 跨文件 p:path）：未命中再试解码形式
    std::string dec = percent_decode(entry);
    if (dec != entry) text = doc.get_text(dec);
  }
  if (!text) return fail(ErrKind::Parse, "3MF 条目缺失: " + entry);
  pugi::xml_document d;
  if (!d.load_string(text->c_str()))
    return fail(ErrKind::Parse, "模型 XML 解析失败: " + entry);
  pugi::xml_node root = d.document_element();
  if (root.empty()) return fail(ErrKind::Parse, "模型 XML 无根元素: " + entry);

  GFile f;
  f.unit = attr_str(root, "unit").value_or("millimeter");
  if (!known_unit(f.unit))
    return fail(ErrKind::Parse, "未知 unit: " + f.unit + "（" + entry + "）");
  f.scale = unit_scale(f.unit);
  if (f.scale != 1.0)
    warnings.push_back("模型文件 " + entry + " unit=" + f.unit + "，已按因子 " +
                       fmt::g(f.scale) + " 归一到毫米");

  std::optional<Fail> err;  // 前序无短路：记首错统一失败
  static const char* const kCoord[3] = {"x", "y", "z"};
  static const char* const kIdx[3] = {"v1", "v2", "v3"};
  iter_local(root, "object", [&](const pugi::xml_node& obj) {
    if (err) return;
    auto oid = attr_str(obj, "id");
    if (!oid) return;  // 无 id 不可被引用，容忍跳过
    GObject def;
    def.name = strip_ws(attr_str(obj, "name").value_or(""));
    if (def.name.empty()) def.name = strip_ws(attr_str(obj, "partname").value_or(""));

    iter_local(obj, "vertex", [&](const pugi::xml_node& v) {
      if (err) return;
      double c[3] = {0, 0, 0};
      for (int i = 0; i < 3; ++i) {
        pugi::xml_attribute a = v.attribute(kCoord[i]);
        if (a.empty()) continue;  // 缺属性 → 0（spec 默认）
        auto x = presets::py_float(a.value());
        // 有限性在缩放后再查（× 因子可放大为 Inf）
        if (!x || !std::isfinite(*x * f.scale)) {
          err = fail(ErrKind::Parse, "顶点坐标非法: " + std::string(a.value()) + "（" + entry +
                                         " 对象 " + *oid + "）");
          return;
        }
        c[i] = *x;
      }
      def.mesh.pos.push_back(c[0] * f.scale);
      def.mesh.pos.push_back(c[1] * f.scale);
      def.mesh.pos.push_back(c[2] * f.scale);
    });
    if (err) return;
    const size_t nv = def.mesh.pos.size() / 3;

    iter_local(obj, "triangle", [&](const pugi::xml_node& t) {
      if (err) return;
      uint32_t tri[3];
      for (int i = 0; i < 3; ++i) {
        pugi::xml_attribute a = t.attribute(kIdx[i]);
        if (a.empty()) {
          err = fail(ErrKind::Parse, "三角形缺少 " + std::string(kIdx[i]) + "（" + entry +
                                         " 对象 " + *oid + "）");
          return;
        }
        auto x = parse_index(a.value());
        if (!x) {
          err = fail(ErrKind::Parse, "三角形 " + std::string(kIdx[i]) + " 非法: " + a.value() +
                                         "（" + entry + " 对象 " + *oid + "）");
          return;
        }
        if (static_cast<size_t>(*x) >= nv) {
          err = fail(ErrKind::Parse,
                     "三角形索引越界: " + std::string(kIdx[i]) + "=" + a.value() + "（顶点数 " +
                         std::to_string(nv) + "，" + entry + " 对象 " + *oid + "）");
          return;
        }
        tri[i] = *x;
      }
      def.mesh.idx.push_back(tri[0]);
      def.mesh.idx.push_back(tri[1]);
      def.mesh.idx.push_back(tri[2]);
    });
    if (err) return;

    iter_local(obj, "mesh", [&](const pugi::xml_node&) { def.has_mesh = true; });
    def.has_mesh = def.has_mesh || !def.mesh.pos.empty() || !def.mesh.idx.empty();

    iter_local(obj, "component", [&](const pugi::xml_node& c) {
      if (err) return;
      GComp comp;
      auto cid = attr_str(c, "objectid");
      if (!cid || cid->empty()) {
        err = fail(ErrKind::Parse,
                   "component 缺少 objectid（" + entry + " 对象 " + *oid + "）");
        return;
      }
      comp.objectid = *cid;
      auto tf = parse_tf12(c);
      if (!tf) {
        err = fail(ErrKind::Parse,
                   "transform 非法（须 12 个有限数）（" + entry + " 对象 " + *oid + "）");
        return;
      }
      std::copy(tf->begin(), tf->end(), comp.m);
      for (int i = 9; i < 12; ++i) comp.m[i] *= f.scale;  // 单位归一只动平移
      if (auto p = path_attr(c)) {
        if (has_dotdot_seg(*p)) {
          err = fail(ErrKind::Parse, "非法组件引用路径: " + *p);
          return;
        }
        comp.path = resolve_model_path(entry, *p);
      }
      def.comps.push_back(std::move(comp));
    });
    def.has_comps = !def.comps.empty();
    if (def.has_mesh && def.has_comps)
      warnings.push_back("对象 " + *oid + "（" + entry +
                         "）同时含 mesh 与 components（规格违例），取 mesh");
    f.objects[*oid] = std::move(def);
  });
  if (err) return std::move(*err);

  // build item（仅根文件的被消费；引用文件的 build 按规格忽略）
  iter_local(root, "build", [&](const pugi::xml_node& build) {
    if (err) return;
    for (pugi::xml_node it = build.first_child(); it; it = it.next_sibling()) {
      const char* n = it.name();
      const char* colon = n ? std::strrchr(n, ':') : nullptr;
      const char* local = colon ? colon + 1 : n;
      if (!local || std::strcmp(local, "item") != 0) continue;
      auto oid = attr_str(it, "objectid");
      if (!oid || oid->empty()) {
        err = fail(ErrKind::Parse, "build item 缺少 objectid（" + entry + "）");
        return;
      }
      GItem gi;
      gi.objectid = *oid;
      auto tf = parse_tf12(it);
      if (!tf) {
        err = fail(ErrKind::Parse, "build item transform 非法（须 12 个有限数）（" +
                                       entry + " 对象 " + *oid + "）");
        return;
      }
      std::copy(tf->begin(), tf->end(), gi.m);
      for (int i = 9; i < 12; ++i) gi.m[i] *= f.scale;
      gi.printable = attr_str(it, "printable").value_or("1") != "0";
      f.items.push_back(std::move(gi));
    }
  });
  if (err) return std::move(*err);
  return f;
}

// ---- build item → 叶零件列表（DFS，组件链累积世界变换）--------------------------

struct PartRef {
  std::string file;  // zip 条目名
  std::string oid;
  double world[12];  // 叶对象局部 → 世界（行向量，已含全部单位归一）
};

struct FlatItem {
  std::string root_name;  // item 根对象显示名（装配命名用；空 = object_<oid>）
  std::vector<PartRef> parts;
};

Result<std::vector<FlatItem>> flatten_items(const ThreemfDoc& doc, SrcScene& scene,
                                            std::vector<std::string>& warnings,
                                            std::set<std::pair<std::string, std::string>>& visited) {
  auto load_file = [&](const std::string& entry) -> Result<GFile*> {
    auto it = scene.files.find(entry);
    if (it != scene.files.end()) return &it->second;
    Result<GFile> f = parse_model_file(doc, entry, warnings);
    if (!f) return fail(f.error());
    return &scene.files.emplace(entry, std::move(f.value())).first->second;
  };
  Result<GFile*> root_f = load_file(scene.root);
  if (!root_f) return fail(root_f.error());
  const GFile& rf = *root_f.value();

  std::vector<FlatItem> flat;
  // DAG 共享子件按引用重复展开——实例数可指数膨胀（内存/CPU 双杀），总访问
  // 封顶 10 万，超限按结构损坏拒绝
  constexpr size_t kMaxVisits = 100000;
  size_t visits = 0;
  std::function<Result<void>(const std::string&, const std::string&, const double*, int,
                             std::set<std::pair<std::string, std::string>>&, FlatItem&)>
      walk = [&](const std::string& file, const std::string& oid, const double world[12],
                 int depth, std::set<std::pair<std::string, std::string>>& stack,
                 FlatItem& fi) -> Result<void> {
        if (depth > 64) return fail(ErrKind::Parse, "组件层级过深（> 64）");
        if (++visits > kMaxVisits)
          return fail(ErrKind::Parse, "组件展开实例数超上限（100000）——引用图过大");
        Result<GFile*> fr = load_file(file);
        if (!fr) return fail(fr.error());
        auto oit = fr.value()->objects.find(oid);
        visited.insert({file, oid});  // 途经即引用（容器算可达——未引用统计口径）
        if (oit == fr.value()->objects.end())
          return fail(ErrKind::Parse, "引用了未定义的对象 id=" + oid + "（" + file + "）");
        const GObject& obj = oit->second;
        if (obj.has_mesh) {  // mesh 优先（含 mesh+components 违例的裁决）
          if (obj.mesh.idx.empty())
            return fail(ErrKind::Parse, "对象 id=" + oid + "（" + file + "）无三角形");
          PartRef p;
          p.file = file;
          p.oid = oid;
          std::memcpy(p.world, world, sizeof p.world);
          fi.parts.push_back(std::move(p));
          return {};
        }
        if (obj.comps.empty())
          return fail(ErrKind::Parse,
                      "对象 id=" + oid + "（" + file + "）既无 mesh 也无 components");
        for (const GComp& c : obj.comps) {
          std::string nf = c.path.empty() ? file : c.path;  // c.path 已解析为 zip 条目名
          if (stack.count({nf, c.objectid}))
            return fail(ErrKind::Parse,
                        "组件循环引用: 对象 id=" + c.objectid + "（" + nf + "）");
          double next[12];
          mul12(c.m, world, next);  // 本层 own · ancestors（行向量）
          stack.insert({nf, c.objectid});
          Result<void> ok = walk(nf, c.objectid, next, depth + 1, stack, fi);
          stack.erase({nf, c.objectid});
          if (!ok) return fail(ok.error());
        }
        return {};
      };

  for (const GItem& it : rf.items) {
    if (!it.printable) {
      warnings.push_back("build item 对象 " + it.objectid + " 标记 printable=0，已跳过");
      continue;
    }
    FlatItem fi;
    auto rit = rf.objects.find(it.objectid);
    fi.root_name = rit != rf.objects.end() ? rit->second.name : std::string();
    std::set<std::pair<std::string, std::string>> stack{{scene.root, it.objectid}};
    Result<void> ok = walk(scene.root, it.objectid, it.m, 0, stack, fi);
    if (!ok) return fail(ok.error());
    if (!fi.parts.empty()) flat.push_back(std::move(fi));
  }
  if (flat.empty())
    return fail(ErrKind::Parse, "3MF build 无 item（无可转换对象）");
  return flat;
}

// ---- 命名（对象名 → 唯一模型/装配名）--------------------------------------------

// 非法字符→'_'、截 180（退到 UTF-8 码点边界）、剥首尾空白；空 → fallback
std::string sanitize_name(const std::string& raw, const std::string& fallback) {
  std::string s;
  s.reserve(raw.size());
  for (char ch : raw) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' ||
        ch == '\\' || ch == '|' || ch == '?' || ch == '*')
      s += '_';
    else
      s += ch;
  }
  if (s.size() > 180) {
    size_t n = 180;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    s.resize(n);
  }
  s = strip_ws(s);
  if (s.empty()) s = fallback;
  return s;
}

std::string unique_name(const std::string& base, std::set<std::string>& used) {
  if (used.insert(base).second) return base;
  for (int k = 2;; ++k) {
    std::string c = base + "_" + std::to_string(k);
    if (used.insert(c).second) return c;
  }
}

// ---- Request 改选 → 组装 Settings 映射 ------------------------------------------

Result<Settings> map_settings(const Request& req) {
  Settings st;  // 默认：nozzle 0.4 / Generic PLA / 0.20mm Standard 随机型
  if (req.machine_id) {
    const mpres::MachinePreset* p = mpres::lookup(*req.machine_id);
    if (!p) {
      std::string nozzles;
      for (const std::string& n : mpres::variant_nozzles())
        nozzles += (nozzles.empty() ? "" : " / ") + n;
      return fail(ErrKind::InvalidArgument, "未知机型: " + *req.machine_id + "（可选: " +
                                                nozzles + "）");
    }
    st.nozzle = p->nozzle;
  }
  if (req.process_preset) st.process_preset = *req.process_preset;
  if (req.filament_overrides)
    return fail(ErrKind::InvalidArgument, "通用 3MF 无源工程耗材槽，filament_overrides 不可用");
  if (req.filament_presets) {
    const Json& a = *req.filament_presets;
    if (!a.is_array() || a.size() != 1 || !a[0].is_string() ||
        a[0].get_ref<const std::string&>().empty())
      return fail(ErrKind::InvalidArgument,
                  "通用 3MF 路径 filament_presets 仅接受单个耗材预设（输出槽由几何统一取预设）");
    st.filament_preset = a[0].get_ref<const std::string&>();
  }
  // 全键表驱动透传覆盖：与 settings 平铺键同表同函数同文案（键域/槽位/校验
  // 全由表裁决）。直写工艺键（layer_height 亦是）进 overrides 随组装链直写；
  // 槽位键折进对应 Settings 槽——与同名请求字段同槽，重复指定 err（同槽两面
  // 只许给一面）。空/缺省 = 无覆盖（不触表）
  if (req.overrides && !req.overrides->empty()) {
    for (auto it = req.overrides->begin(); it != req.overrides->end(); ++it) {
      Result<SettingsField> f = parse_settings_field(it.key(), *it);
      if (!f) return fail(f.error());
      if (f.value().role.empty()) {  // 直写工艺键
        st.overrides[it.key()] = std::move(f.value().value);
        continue;
      }
      const std::string& val = f.value().value.get_ref<const std::string&>();
      const std::string& r = f.value().role;
      if (r == "nozzle") {
        if (req.machine_id)
          return fail(ErrKind::InvalidArgument,
                      "manifest settings.nozzle: 与请求字段 machine_id 重复指定");
        st.nozzle = val;
      } else if (r == "process_preset") {
        if (req.process_preset)
          return fail(ErrKind::InvalidArgument,
                      "manifest settings.process_preset: 与请求字段 process_preset 重复指定");
        st.process_preset = val;
      } else if (r == "filament_preset") {
        if (req.filament_presets)
          return fail(ErrKind::InvalidArgument,
                      "manifest settings.filament_preset: 与请求字段 filament_presets 重复指定");
        st.filament_preset = val;
      } else {  // 表与代码版本错配（parse_settings 同文案）
        return fail(ErrKind::InvalidArgument,
                    "manifest settings." + it.key() + ": 未知槽位 " + r);
      }
    }
  }
  return st;
}

// ---- Layout：场景 → Scene 场景树 + 就绪网格 ---------------------------------------

struct Layout {
  Scene sc;                      // assets 资源表 + nodes 顶层森林（顶层叶与
                                 // 根组按 item 序交错——展开期叶按资源序居
                                 // 所有根组后，序不变）
  std::vector<Mesh> meshes;      // 与 sc.assets 平行（退化已过滤，float 就绪）
  std::vector<size_t> dropped;   // 退化三角形计数（进报告与 mesh_stat）
};

Result<Layout> build_layout(const SrcScene& scene, const std::vector<FlatItem>& items,
                            const Request& req) {
  using Key = std::pair<std::string, std::string>;  // (file, oid)

  // 逐 item 的叶 key 序（决定模型注册序 = 命名/UUID 派生序）
  std::vector<std::vector<Key>> item_keys;
  item_keys.reserve(items.size());
  std::map<Key, size_t> model_ix;
  std::vector<Key> keys;
  for (const FlatItem& fi : items) {
    std::vector<Key> ks;
    ks.reserve(fi.parts.size());
    for (const PartRef& p : fi.parts) {
      Key k{p.file, p.oid};
      if (!model_ix.count(k)) {
        model_ix[k] = keys.size();
        keys.push_back(k);
      }
      ks.push_back(k);
    }
    item_keys.push_back(std::move(ks));
  }
  // 逐 key 全局实例数（独立模型 vs 装配的裁决依据）
  std::vector<size_t> inst(keys.size(), 0);
  for (const auto& ks : item_keys)
    for (const Key& k : ks) ++inst[model_ix.at(k)];

  Layout lay;
  lay.sc.unit = "millimeter";  // 解析期已归一
  lay.meshes.resize(keys.size());
  lay.dropped.assign(keys.size(), 0);
  std::set<std::string> used_names;
  auto model_base_name = [&](const Key& k) {
    const GObject& obj = scene.files.at(k.first).objects.at(k.second);
    return sanitize_name(obj.name, "object_" + k.second);
  };
  for (size_t i = 0; i < keys.size(); ++i) {
    AssetEntry e;
    e.name = unique_name(model_base_name(keys[i]), used_names);
    e.color = "#808080";  // v1 固定灰（材质扩展颜色映射为后续项）
    lay.sc.assets.push_back(std::move(e));

    // 几何就绪：double→float + 退化三元组过滤（语义对齐 mesh.cpp）
    const GMesh& gm = scene.files.at(keys[i].first).objects.at(keys[i].second).mesh;
    Mesh& mm = lay.meshes[i];
    mm.pos.reserve(gm.pos.size());
    for (double v : gm.pos) {
      float f = static_cast<float>(v);
      if (!std::isfinite(f))
        return fail(ErrKind::Parse, "顶点坐标超出 float 范围: " + fmt::g(v) + "（" +
                                        keys[i].first + " 对象 " + keys[i].second + "）");
      mm.pos.push_back(f);
    }
    mm.idx.reserve(gm.idx.size());
    size_t kept = 0;
    for (size_t t = 0; t + 2 < gm.idx.size(); t += 3) {
      uint32_t a = gm.idx[t], b = gm.idx[t + 1], c = gm.idx[t + 2];
      if (a != b && b != c && a != c) {  // 3MF MUST：v1/v2/v3 互异
        mm.idx.push_back(a);
        mm.idx.push_back(b);
        mm.idx.push_back(c);
        ++kept;
      } else {
        ++lay.dropped[i];  // 进报告（models[].dropped_degenerate），无需顶点数
      }
    }
    if (kept == 0)
      return fail(ErrKind::Parse, "对象 id=" + keys[i].second + "（" + keys[i].first +
                                      "）无有效三角形（全部退化）");
  }

  // 逐 item 落位：单 part 且全局单实例 → 顶层叶（独立模型，世界变换 xf.raw
  // 直取）；否则恒等容器组（成员全带 xf.raw 世界变换——层级折叠为成员累计
  // 变换，容器自身恒单位）。跨 item 共享的资源 → 核心按「首声明 parent 胜」
  // 语义补发 v1 一致性告警
  lay.sc.emit_parent_warnings = true;
  for (size_t i = 0; i < items.size(); ++i) {
    const std::vector<Key>& ks = item_keys[i];
    if (ks.empty()) continue;
    bool single = ks.size() == 1 && inst[model_ix.at(ks[0])] == 1;
    if (single) {
      TreeNode leaf;
      leaf.resource = model_ix.at(ks[0]);
      leaf.xf.raw = true;
      std::copy(items[i].parts[0].world, items[i].parts[0].world + 12, leaf.xf.rm);
      lay.sc.nodes.push_back(std::move(leaf));
      continue;
    }
    TreeNode grp;
    grp.name = unique_name(
        sanitize_name(items[i].root_name, "object_" + items[i].parts[0].oid), used_names);
    grp.children.resize(ks.size());
    for (size_t j = 0; j < ks.size(); ++j) {
      grp.children[j].resource = model_ix.at(ks[j]);
      grp.children[j].xf.raw = true;
      std::copy(items[i].parts[j].world, items[i].parts[j].world + 12,
                grp.children[j].xf.rm);
    }
    lay.sc.nodes.push_back(std::move(grp));
  }

  Result<Settings> st = map_settings(req);
  if (!st) return fail(st.error());
  lay.sc.settings = std::move(st.value());
  return lay;
}

}  // namespace

Result<Json> convert_generic(const Request& req, ThreemfDoc doc, const std::string& out_path) {
  std::vector<std::string> warnings;
  SrcScene scene;
  Result<std::string> root_r = find_root_model(doc);
  if (!root_r) return fail(root_r.error());
  scene.root = std::move(root_r.value());

  std::set<std::pair<std::string, std::string>> visited;
  Result<std::vector<FlatItem>> flat_r = flatten_items(doc, scene, warnings, visited);
  if (!flat_r) return fail(flat_r.error());
  std::vector<FlatItem> items = std::move(flat_r.value());

  // 未被 build 可达的对象（含引用文件里的死对象）汇总告警（途经的容器算可达）
  size_t unreachable = 0;
  for (const auto& [entry, f] : scene.files) {
    (void)entry;
    for (const auto& [oid, obj] : f.objects) {
      (void)obj;
      if (!visited.count({entry, oid})) ++unreachable;
    }
  }
  if (unreachable)
    warnings.push_back("有 " + std::to_string(unreachable) + " 个对象未被 build 引用，已忽略");

  Result<Layout> lay_r = build_layout(scene, items, req);
  if (!lay_r) return fail(lay_r.error());
  Layout lay = std::move(lay_r.value());
  // 源 Core 缩略图字节直迁（Metadata/plate_1.png；无 → 零缩略图输出）
  if (std::optional<std::string> thumb = find_thumbnail(doc))
    lay.sc.plate_thumbnail_png = std::move(*thumb);

  auto load_mesh = [&](size_t i) -> Result<ParsedStl> {
    ParsedStl p;
    p.binary = false;
    p.bytes = 0;  // 内存模式报告无此二键，仅为载体完整
    p.mesh = std::move(lay.meshes[i]);
    p.dropped_degenerate = lay.dropped[i];
    return p;
  };
  Result<Json> rep =
      assemble(lay.sc, out_path, load_mesh, std::string(), nullptr,
               req.template_path, req.rules_path);
  if (!rep) return fail(rep.error());
  // 尾插：解析告警并入 + 模式标记（宿主以 mode 键判别；迁移报告无此键；
  // parent 一致性族由 check_scene 在 rep 头部发，居解析告警之前——v1 顺序）
  for (const std::string& w : warnings) rep.value()["warnings"].push_back(w);
  rep.value()["mode"] = "generic";
  rep.value()["source"] = req.source;
  return rep;
}

}  // namespace u1c::conv::detail

namespace u1c::conv {

Result<SourceForm> probe_3mf(const std::string& path) {
  return guarded([&]() -> Result<SourceForm> {
    Result<ThreemfDoc> doc = ThreemfDoc::load_raw(path);
    if (!doc) return fail(doc.error());
    return doc.value().has(PROJECT_SETTINGS) ? SourceForm::Project : SourceForm::GenericModel;
  });
}

}  // namespace u1c::conv
