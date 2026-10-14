// 几何重定位实现。保真要点：
//  - 矩阵复合/顶点变换逐项累加（从 0.0 起、固定求和序），bbox 极值位级确定
//  - 聚类/居中/盘外重排固定语句序（含 order 稳定排序、首见序）
//  - transform 手术按 4 个正则的语义（<item\b 扫描、[^>]*>? 边界、
//    transform="..." 首个匹配、值串首次出现替换），数值走 fmt::g
//  - round 语义（round3 / 附近整数取偶），语料锁定
#include "converters/threemf/geometry.h"

#include <algorithm>
#include <cctype>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <sstream>

#include "pugixml.hpp"
#include "components/preset_reader/presets.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/text.h"

namespace u1c::geo {

namespace {

constexpr double kPlateGapRatio = 0.2;  // Bambu/Orca 虚拟盘间距系数（1/5）
constexpr double kOutsideTol = 10.0;    // 盘外对象放置间距（mm）

const double kInf = std::numeric_limits<double>::infinity();

using text::is_py_ws;  // 原本地副本收敛至 util（与 generic 侧统一，免 locale）

bool is_word_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

std::string lstrip_slash(const std::string& s) {
  size_t i = 0;
  while (i < s.size() && s[i] == '/') ++i;
  return s.substr(i);
}

std::string rstrip_ws(const std::string& s) {
  size_t e = s.size();
  while (e > 0 && is_py_ws(s[e - 1])) --e;
  return s.substr(0, e);
}

std::vector<std::string> ws_split(const std::string& s) { return text::py_split(s); }

// len(str) 按码点计（plate_ids 排序键用；串本身是 ASCII 盘号）
size_t cp_len(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s)
    if ((c & 0xC0) != 0x80) ++n;
  return n;
}

bool all_ascii_digits(const std::string& s) {
  if (s.empty()) return false;
  for (char c : s)
    if (c < '0' || c > '9') return false;
  return true;
}

// round(x)（无 ndigits）：最近整数、半值取偶 → FE_TONEAREST 的 nearbyint
long long py_round_int(double x) {
  return static_cast<long long>(std::nearbyint(x));
}

// 纯数字串 → int（盘号仅作对照展示，超 LLONG_MAX 钳到
// LLONG_MAX——替代 std::stoll，消灭超长数字串的 out_of_range 逃逸）
long long digits_to_ll(const std::string& s) {
  constexpr long long kMax = std::numeric_limits<long long>::max();
  long long v = 0;
  for (char c : s) {
    int d = c - '0';
    if (v > (kMax - d) / 10) return kMax;
    v = v * 10 + d;
  }
  return v;
}

// ── 3mf 变换：12 浮点行主序 4x3，p' = p·R + t（3MF core spec 行向量约定）──

struct Xform {
  double r[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  double t[3] = {0, 0, 0};
};

// p·a·b 的复合（行向量）；固定求和序（0 起步、固定迭代序）
Xform xform_mul(const Xform& a, const Xform& b) {
  Xform out;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      double s = 0.0;
      for (int k = 0; k < 3; ++k) s += a.r[i][k] * b.r[k][j];
      out.r[i][j] = s;
    }
  for (int j = 0; j < 3; ++j) {
    double s = 0.0;
    for (int i = 0; i < 3; ++i) s += a.t[i] * b.r[i][j];
    out.t[j] = s + b.t[j];
  }
  return out;
}

std::array<double, 3> xform_apply(const Xform& xf, const std::array<double, 3>& p) {
  // sum(p[i]*R[i][j] for i) + t[j]：乘积从 0 起累加，t 最后加（结合序一致）
  std::array<double, 3> out;
  for (int j = 0; j < 3; ++j) {
    double s = 0.0;
    for (int i = 0; i < 3; ++i) s += p[i] * xf.r[i][j];
    out[j] = s + xf.t[j];
  }
  return out;
}

std::optional<Xform> parse_xform(const std::optional<std::string>& attr) {
  if (!attr) return std::nullopt;
  auto f = ws_split(*attr);
  if (f.size() != 12) return std::nullopt;
  double v[12];
  for (size_t i = 0; i < 12; ++i) {
    auto x = presets::py_float(f[i]);
    if (!x) return std::nullopt;
    v[i] = *x;
  }
  Xform out;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) out.r[i][j] = v[i * 3 + j];
  out.t[0] = v[9];
  out.t[1] = v[10];
  out.t[2] = v[11];
  return out;
}

// ── pugixml 遍历（对齐 ElementTree 语义）───────────────────────────────────

// 前序（含自身）；local-name 匹配——ET 形如 "{uri}tag"，pugixml 形如 "p:tag"/"tag"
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

// 前序（含自身）；全名精确匹配——ET root.iter("plate") 不做命名空间剥离
void iter_exact(const pugi::xml_node& node, const char* name,
                const std::function<void(const pugi::xml_node&)>& fn) {
  if (node.type() == pugi::node_element) {
    const char* n = node.name();
    if (n && std::strcmp(n, name) == 0) fn(node);
  }
  for (pugi::xml_node c = node.first_child(); c; c = c.next_sibling()) iter_exact(c, name, fn);
}

std::optional<std::string> attr_str(const pugi::xml_node& n, const char* name) {
  pugi::xml_attribute a = n.attribute(name);
  if (a.empty()) return std::nullopt;
  return std::string(a.value());
}

// component 的 p:path 跨文件引用（Bambu 拆分几何到 3D/Objects/*.model）
std::optional<std::string> path_attr(const pugi::xml_node& el) {
  for (pugi::xml_attribute a : el.attributes()) {
    std::string k = a.name();
    if (k == "path" || (k.size() > 5 && (k.compare(k.size() - 5, 5, ":path") == 0 ||
                                         k.compare(k.size() - 5, 5, "}path") == 0)))
      return std::string(a.value());
  }
  return std::nullopt;
}

// ── 对象表与 build item 包围盒 ──────────────────────────────────────────────

struct ObjDef {
  std::vector<std::array<double, 3>> verts;
  struct Comp {
    std::string objectid;
    Xform xform;
    std::optional<std::string> path;
  };
  std::vector<Comp> comps;
};
using ObjMap = std::map<std::string, ObjDef>;

// vertex 坐标：缺属性 → 0；非法值 → nullopt（解析原语只给粗信号，
// 「vertex 坐标非法: <值>」的坏值细节在 parse_objects 处补齐）
std::optional<double> vert_coord(const pugi::xml_node& v, const char* name) {
  pugi::xml_attribute a = v.attribute(name);
  if (a.empty()) return 0.0;
  return presets::py_float(a.value());
}

Result<ObjMap> parse_objects(const pugi::xml_node& root) {
  ObjMap objs;
  std::optional<Fail> err;  // 前序遍历无短路：记首错（首个坏顶点的首个坏轴向），结束统一失败
  static const char* const kCoord[3] = {"x", "y", "z"};
  iter_local(root, "object", [&](const pugi::xml_node& obj) {
    auto oid = attr_str(obj, "id");
    if (!oid) return;
    ObjDef def;
    iter_local(obj, "vertex", [&](const pugi::xml_node& v) {
      std::array<std::optional<double>, 3> c{
          vert_coord(v, kCoord[0]), vert_coord(v, kCoord[1]), vert_coord(v, kCoord[2])};
      for (int i = 0; i < 3; ++i)
        if (!c[i]) {
          if (!err)
            err = fail(ErrKind::Parse,
                       std::string("vertex 坐标非法: ") + v.attribute(kCoord[i]).value());
          return;
        }
      def.verts.push_back({*c[0], *c[1], *c[2]});
    });
    if (err) return;
    iter_local(obj, "component", [&](const pugi::xml_node& c) {
      ObjDef::Comp comp;
      comp.objectid = attr_str(c, "objectid").value_or("");
      comp.xform = parse_xform(attr_str(c, "transform")).value_or(Xform{});
      comp.path = path_attr(c);
      def.comps.push_back(std::move(comp));
    });
    objs[*oid] = std::move(def);
  });
  if (err) return std::move(*err);
  return objs;
}

struct ItemInfo {
  std::string oid;
  std::optional<std::array<double, 5>> bbox;  // minx, miny, maxx, maxy, zmax
};

// <build> 内每个 item 应用变换后的世界 XY 包围盒（+ 尾部 zmax）。
// 根文件对象表由调用方先行解析传入（坏顶点 → 真错误在调用方传播）；
// 引用文件坏坐标/坏结构 → 该文件按空对象表处理；
// 组件环引用/超深链剪枝（几何无定义，按解析不到降级）；
// 单个 item 解析不到几何时该元素为 nullopt。
std::vector<ItemInfo> item_bboxes(const pugi::xml_node& root, const Loader& loader,
                                  ObjMap root_objs) {
  std::map<std::string, ObjMap> cache{{"", std::move(root_objs)}};

  auto objs_for = [&](const std::optional<std::string>& path) -> const ObjMap& {
    std::string key = lstrip_slash(path.value_or(""));
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    std::optional<std::string> text;
    if (path && *path != "" && loader) text = loader(key);
    ObjMap objs;
    if (text && !text->empty()) {
      pugi::xml_document sub;
      if (sub.load_string(text->c_str())) {
        Result<ObjMap> ro = parse_objects(sub.document_element());
        if (ro) objs = std::move(ro.value());
        // else 坏坐标/坏结构 → 该文件按空对象表处理
      }
    }
    return cache.emplace(key, std::move(objs)).first->second;
  };

  // 顶点累计器：lo/hi/zmax 逐点 min/max
  struct Acc {
    std::optional<std::array<double, 2>> lo, hi;
    std::optional<double> zmax;
    void operator()(const std::array<double, 3>& w) {
      if (!lo) {
        lo = {w[0], w[1]};
        hi = {w[0], w[1]};
        zmax = w[2];
      } else {
        (*lo)[0] = std::min((*lo)[0], w[0]);
        (*lo)[1] = std::min((*lo)[1], w[1]);
        (*hi)[0] = std::max((*hi)[0], w[0]);
        (*hi)[1] = std::max((*hi)[1], w[1]);
        *zmax = std::max(*zmax, w[2]);
      }
    }
  };

  // 环/超深防护：途经 (path, oid) 集 + 深度 64 封顶，命中即剪枝该边
  std::function<void(const std::string&, const Xform&, const std::optional<std::string>&,
                     std::set<std::pair<std::string, std::string>>&, int, Acc&)>
      walk = [&](const std::string& oid2, const Xform& xf,
                 const std::optional<std::string>& pth,
                 std::set<std::pair<std::string, std::string>>& on_path, int depth,
                 Acc& acc) {
        if (depth > 64) return;
        const ObjMap& objs = objs_for(pth);
        auto it = objs.find(oid2);
        if (it == objs.end()) return;
        for (const auto& p : it->second.verts) acc(xform_apply(xf, p));
        for (const auto& c : it->second.comps) {
          std::optional<std::string> next = c.path ? c.path : pth;
          std::string nid = c.objectid.empty() ? "" : c.objectid;
          std::pair<std::string, std::string> edge{lstrip_slash(next.value_or("")), nid};
          if (on_path.count(edge)) continue;
          on_path.insert(edge);
          walk(nid, xform_mul(c.xform, xf), next, on_path, depth + 1, acc);
          on_path.erase(edge);
        }
      };

  std::vector<ItemInfo> out;
  iter_local(root, "build", [&](const pugi::xml_node& build) {
    iter_local(build, "item", [&](const pugi::xml_node& item) {
      ItemInfo info;
      info.oid = attr_str(item, "objectid").value_or("");
      Xform xf = parse_xform(attr_str(item, "transform")).value_or(Xform{});
      Acc acc;
      std::set<std::pair<std::string, std::string>> on_path{{"", info.oid}};
      walk(info.oid, xf, std::nullopt, on_path, 0, acc);
      if (acc.lo)
        info.bbox = {{(*acc.lo)[0], (*acc.lo)[1], (*acc.hi)[0], (*acc.hi)[1], *acc.zmax}};
      out.push_back(std::move(info));
    });
  });
  return out;
}

// ── 聚类（无权威盘表时的退化路径）─────────────────────────────────────────

std::pair<std::vector<std::optional<int>>, std::vector<std::array<double, 4>>> cluster_plates(
    const std::vector<std::optional<std::array<double, 5>>>& bboxes, const Bed& bed,
    double tol = 5.0) {
  double bed_w = bed[2] - bed[0], bed_h = bed[3] - bed[1];
  std::vector<std::array<double, 4>> groups;
  std::vector<std::optional<int>> tag_of(bboxes.size());
  // order = sorted(key: None 在前)；循环跳过 None —— 即按原序遍历有几何的项
  for (size_t i = 0; i < bboxes.size(); ++i) {
    const auto& bb = bboxes[i];
    if (!bb) continue;
    bool placed = false;
    for (size_t gi = 0; gi < groups.size(); ++gi) {
      auto& g = groups[gi];
      if (std::max(g[2], (*bb)[2]) - std::min(g[0], (*bb)[0]) <= bed_w + tol &&
          std::max(g[3], (*bb)[3]) - std::min(g[1], (*bb)[1]) <= bed_h + tol) {
        g[0] = std::min(g[0], (*bb)[0]);
        g[1] = std::min(g[1], (*bb)[1]);
        g[2] = std::max(g[2], (*bb)[2]);
        g[3] = std::max(g[3], (*bb)[3]);
        tag_of[i] = static_cast<int>(gi);
        placed = true;
        break;
      }
    }
    if (!placed) {
      groups.push_back({(*bb)[0], (*bb)[1], (*bb)[2], (*bb)[3]});
      tag_of[i] = static_cast<int>(groups.size() - 1);
    }
  }
  return {std::move(tag_of), std::move(groups)};
}

// 平移量使 [u_lo,u_hi] 居中于 [b_lo,b_hi]；装不下（区间更宽）时报溢出
std::pair<double, bool> axis_delta(double u_lo, double u_hi, double b_lo, double b_hi) {
  return {((b_lo + b_hi) - (u_lo + u_hi)) / 2, u_hi - u_lo > b_hi - b_lo};
}

// ── transform 字符串手术（4 个正则的手写等价）────────────────────────────

// r"<build\b.*?</build>"（DOTALL、非贪婪）：首个 <build 词边界起点 + 其后首个 </build>
std::optional<std::pair<size_t, size_t>> find_build_region(const std::string& xml) {
  size_t pos = 0;
  while (true) {
    size_t p = xml.find("<build", pos);
    if (p == std::string::npos) return std::nullopt;
    size_t after = p + 6;
    bool word = after < xml.size() && is_word_char(xml[after]);
    if (!word) {
      // 首个起点之后没有 </build> ⇒ 其后任何起点也不会有 ⇒ 整体不匹配
      size_t close = xml.find("</build>", after);
      if (close == std::string::npos) return std::nullopt;
      return std::make_pair(p, close + 8);
    }
    pos = p + 1;
  }
}

}  // namespace

std::optional<Bed> parse_printable_bbox(const Json& cfg) {
  auto it = cfg.find("printable_area");
  if (it == cfg.end() || !it->is_array() || it->empty()) return std::nullopt;
  std::vector<std::array<double, 2>> pts;
  // ^\s*(-?\d+(?:\.\d+)?)x(-?\d+(?:\.\d+)?)\s*$（\s 空白集 + 全串匹配）
  auto num = [](const std::string& s, size_t& i, double& out) {
    size_t j = i;
    if (j < s.size() && s[j] == '-') ++j;
    size_t d0 = j;
    while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
    if (j == d0) return false;
    if (j < s.size() && s[j] == '.') {
      size_t f0 = ++j;
      while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
      if (j == f0) return false;
    }
    out = *presets::py_float(s.substr(i, j - i));
    i = j;
    return true;
  };
  for (const auto& tok : *it) {
    std::string s = fmt::py_str(tok);
    size_t i = 0;
    while (i < s.size() && is_py_ws(s[i])) ++i;
    double x = 0, y = 0;
    if (num(s, i, x) && i < s.size() && s[i] == 'x') {
      ++i;
      if (num(s, i, y)) {
        while (i < s.size() && is_py_ws(s[i])) ++i;
        if (i == s.size()) pts.push_back({x, y});
      }
    }
  }
  if (pts.empty()) return std::nullopt;
  Bed bed{kInf, kInf, -kInf, -kInf};
  for (const auto& p : pts) {
    bed[0] = std::min(bed[0], p[0]);
    bed[1] = std::min(bed[1], p[1]);
    bed[2] = std::max(bed[2], p[0]);
    bed[3] = std::max(bed[3], p[1]);
  }
  return bed;
}

std::optional<double> parse_printable_height(const Json& cfg) {
  auto it = cfg.find("printable_height");
  if (it == cfg.end()) return std::nullopt;
  const Json& v = *it;
  if (v.is_null() || v.is_array() || v.is_object()) return std::nullopt;
  if (v.is_number()) return v.get<double>();
  if (v.is_boolean()) return v.get<bool>() ? 1.0 : 0.0;
  if (v.is_string()) {
    // float(str) 允许两端空白
    std::string s = v.get_ref<const std::string&>();
    size_t b = 0, e = s.size();
    while (b < e && is_py_ws(s[b])) ++b;
    while (e > b && is_py_ws(s[e - 1])) --e;
    return presets::py_float(std::string_view(s).substr(b, e - b));
  }
  return std::nullopt;
}

Result<std::optional<Memberships>> plate_memberships(const std::optional<std::string>& xml) {
  if (!xml) return std::optional<Memberships>{};
  pugi::xml_document doc;
  if (!doc.load_string(xml->c_str())) return std::optional<Memberships>{};
  pugi::xml_node root = doc.document_element();
  if (root.empty()) return std::optional<Memberships>{};

  Memberships out;
  std::optional<Fail> err;  // 前序遍历无短路：记首错，结束统一失败
  iter_exact(root, "plate", [&](const pugi::xml_node& plate) {
    std::optional<std::string> pid;
    // plate.iter("metadata") 扫全部后代，最后一个 plater_id 生效
    iter_exact(plate, "metadata", [&](const pugi::xml_node& m) {
      if (attr_str(m, "key") == std::optional<std::string>("plater_id"))
        pid = attr_str(m, "value");
    });
    if (!pid) return;
    if (std::find(out.plate_ids.begin(), out.plate_ids.end(), *pid) == out.plate_ids.end())
      out.plate_ids.push_back(*pid);
    iter_exact(plate, "model_instance", [&](const pugi::xml_node& mi) {
      std::optional<std::string> oid, inst;
      iter_exact(mi, "metadata", [&](const pugi::xml_node& m) {
        auto k = attr_str(m, "key");
        if (k == std::optional<std::string>("object_id")) oid = attr_str(m, "value");
        else if (k == std::optional<std::string>("instance_id")) inst = attr_str(m, "value");
      });
      if (!oid || !inst) return;
      // int(str)：容忍空白与符号；坏值 → Parse 失败
      std::string s = *inst;
      size_t b = 0, e = s.size();
      while (b < e && is_py_ws(s[b])) ++b;
      while (e > b && is_py_ws(s[e - 1])) --e;
      std::string core = s.substr(b, e - b);
      if (!core.empty() && core[0] == '+') core = core.substr(1);
      if (core.empty() || !all_ascii_digits(core)) {
        if (!err) err = fail(ErrKind::Parse, "instance_id 非整数: " + s);
        return;
      }
      long long iv = 0;
      for (char c : core) {
        iv = iv * 10 + (c - '0');
        if (iv > std::numeric_limits<int>::max()) iv = std::numeric_limits<int>::max();  // 钳位防溢出
      }
      out.members[{*oid, static_cast<int>(iv)}] = *pid;
    });
  });
  if (err) return std::move(*err);
  if (out.plate_ids.empty()) return std::optional<Memberships>{};
  return std::optional<Memberships>{std::move(out)};
}

Result<std::pair<std::string, Json>> relocate_plates(const std::string& model_xml,
                                                     const std::optional<Bed>& src_bed,
                                                     const Bed& dst_bed, const Loader& loader,
                                                     const std::optional<Memberships>& memberships) {
  Json info = Json::object();
  info["bed"] = Json::array({fmt::round3(dst_bed[0]), fmt::round3(dst_bed[1]),
                             fmt::round3(dst_bed[2]), fmt::round3(dst_bed[3])});
  info["plates"] = Json::array();
  info["overflow"] = false;
  info["outside"] = 0;

  // 根文件解析先行：XML 非法/无根 → 粗信号降级（note，坐标原样）；
  // 坏顶点 → Parse 失败传播（引用文件的同类失败在 item_bboxes 内降级为空表）
  pugi::xml_document doc;
  pugi::xml_node root;
  if (!doc.load_string(model_xml.c_str()) || (root = doc.document_element()).empty()) {
    info["note"] = "3dmodel.model 解析失败，坐标保持原样";
    return std::make_pair(model_xml, std::move(info));
  }
  Result<ObjMap> root_objs = parse_objects(root);
  if (!root_objs) return fail(root_objs.error());
  std::vector<ItemInfo> items = item_bboxes(root, loader, std::move(root_objs.value()));
  if (items.empty()) {
    info["note"] = "无 build item，坐标保持原样";
    return std::make_pair(model_xml, std::move(info));
  }
  std::vector<std::optional<std::array<double, 5>>> bboxes;
  bboxes.reserve(items.size());
  for (const auto& it : items) bboxes.push_back(it.bbox);
  {
    bool has_z = false;
    double mz = 0.0;
    for (const auto& bb : bboxes) {
      if (bb) {
        mz = has_z ? std::max(mz, (*bb)[4]) : (*bb)[4];
        has_z = true;
      }
    }
    if (has_z) info["max_z"] = fmt::round3(mz);
  }

  std::optional<Memberships> mem = memberships;
  if (mem && !mem->plate_ids.empty()) {
    // 一致性校验：build 内同 objectid 的 item 出现次序 = instance_id；
    // 校验失败整体退化为几何聚类，宁可粗也不静默错配盘归属
    std::map<std::string, int> counts;
    for (const auto& it : items) counts[it.oid] += 1;
    bool valid = true;
    for (const auto& [key, pid] : mem->members) {
      auto c = counts.find(key.first);
      if (c == counts.end() || key.second < 0 || key.second >= c->second) {
        valid = false;
        break;
      }
    }
    info["membership_valid"] = valid;
    if (!valid) mem.reset();
  } else {
    info["membership_valid"] = nullptr;
  }

  std::vector<std::optional<int>> item_group;
  std::vector<std::array<double, 4>> groups;
  std::vector<int> order;
  std::optional<std::vector<std::string>> plate_ids;
  std::vector<int> col, row;  // 聚类路径的源网格序（src_plate 推算用）

  if (mem && !mem->plate_ids.empty()) {
    std::set<std::string> uniq(mem->plate_ids.begin(), mem->plate_ids.end());
    for (const auto& [key, pid] : mem->members) uniq.insert(pid);
    std::vector<std::string> ids(uniq.begin(), uniq.end());
    std::sort(ids.begin(), ids.end(), [](const std::string& a, const std::string& b) {
      size_t la = cp_len(a), lb = cp_len(b);
      if (la != lb) return la < lb;
      return a < b;
    });
    plate_ids = ids;
    std::map<std::string, int> idx_of;
    for (size_t i = 0; i < ids.size(); ++i) idx_of[ids[i]] = static_cast<int>(i);
    std::map<std::string, int> occ;
    for (const auto& it : items) {
      int k = occ[it.oid]++;
      auto m = mem->members.find({it.oid, k});
      item_group.push_back(m != mem->members.end() && idx_of.count(m->second)
                               ? std::optional<int>(idx_of[m->second])
                               : std::nullopt);
    }
    // 只有完全位于源盘区域内的对象才随盘迁移；跨盘边界的与盘外未归属的一律进盘外汇总
    info["boundary"] = 0;
    if (src_bed) {
      size_t n = ids.size();
      long long scols =
          std::max(1LL, static_cast<long long>(std::ceil(std::sqrt(static_cast<double>(n)))));
      double sw = (*src_bed)[2] - (*src_bed)[0], sh = (*src_bed)[3] - (*src_bed)[1];
      std::array<double, 2> sp{sw * (1 + kPlateGapRatio), sh * (1 + kPlateGapRatio)};
      std::vector<std::array<double, 4>> regions;
      for (size_t s = 0; s < n; ++s) {
        double ox = (*src_bed)[0] + (s % scols) * sp[0];
        double oy = (*src_bed)[1] - (s / scols) * sp[1];
        regions.push_back({ox, oy, ox + sw, oy + sh});
      }
      for (size_t i = 0; i < item_group.size(); ++i) {
        if (!item_group[i] || !bboxes[i]) continue;
        const auto& bb = *bboxes[i];
        const auto& r = regions[*item_group[i]];
        if (!(bb[0] >= r[0] && bb[1] >= r[1] && bb[2] <= r[2] && bb[3] <= r[3])) {
          item_group[i] = std::nullopt;
          info["boundary"] = info["boundary"].get<int>() + 1;
        }
      }
    }
    groups.assign(ids.size(), {kInf, kInf, -kInf, -kInf});
    for (size_t i = 0; i < item_group.size(); ++i) {
      if (!item_group[i] || !bboxes[i]) continue;
      auto& u = groups[*item_group[i]];
      const auto& bb = *bboxes[i];
      u[0] = std::min(u[0], bb[0]);
      u[1] = std::min(u[1], bb[1]);
      u[2] = std::max(u[2], bb[2]);
      u[3] = std::max(u[3], bb[3]);
    }
    int outside = 0;
    for (const auto& t : item_group)
      if (!t) ++outside;
    info["outside"] = outside;
    order.resize(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) order[i] = static_cast<int>(i);
  } else {
    Bed bed_for_cluster = src_bed ? *src_bed : dst_bed;
    auto [tag_of, cgroups] = cluster_plates(bboxes, bed_for_cluster);
    item_group = std::move(tag_of);
    groups = std::move(cgroups);

    // 源相对位置 → 网格序：行优先（y 升序为行 0，同行 x 升序）
    std::vector<std::array<double, 2>> anchors;
    for (const auto& g : groups) anchors.push_back({(g[0] + g[2]) / 2, (g[1] + g[3]) / 2});
    if (src_bed) {
      std::array<double, 2> pitch{((*src_bed)[2] - (*src_bed)[0]) * (1 + kPlateGapRatio),
                                  ((*src_bed)[3] - (*src_bed)[1]) * (1 + kPlateGapRatio)};
      double min_x = kInf, max_y = -kInf;
      for (const auto& a : anchors) {
        min_x = std::min(min_x, a[0]);
        max_y = std::max(max_y, a[1]);
      }
      for (const auto& a : anchors) {
        col.push_back(static_cast<int>(py_round_int((a[0] - min_x) / pitch[0])));
        row.push_back(static_cast<int>(py_round_int((max_y - a[1]) / pitch[1])));  // 源盘行沿 -Y 向下
      }
    } else {
      col.assign(groups.size(), 0);
      row.resize(groups.size());
      for (size_t i = 0; i < groups.size(); ++i) row[i] = static_cast<int>(i);
    }
    order.resize(groups.size());
    for (size_t i = 0; i < groups.size(); ++i) order[i] = static_cast<int>(i);
    std::stable_sort(order.begin(), order.end(),
                     [&](int a, int b) { return std::make_pair(row[a], col[a]) < std::make_pair(row[b], col[b]); });
  }

  double dst_w = dst_bed[2] - dst_bed[0], dst_h = dst_bed[3] - dst_bed[1];
  std::array<double, 2> pitch_d{dst_w * (1 + kPlateGapRatio), dst_h * (1 + kPlateGapRatio)};
  size_t k = groups.size();
  long long cols = std::max(1LL, static_cast<long long>(std::ceil(std::sqrt(static_cast<double>(k)))));

  std::vector<std::pair<double, double>> deltas(k);
  for (size_t seq = 0; seq < order.size(); ++seq) {
    int gi = order[seq];
    const auto& u = groups[gi];
    long long tc = static_cast<long long>(seq) % cols, tr = static_cast<long long>(seq) / cols;
    // Orca 虚拟盘网格：行沿 -Y 方向排（origin.y = -row * d * 1.2，PartPlate.cpp:3319）
    std::array<double, 4> plate{dst_bed[0] + tc * pitch_d[0], dst_bed[1] - tr * pitch_d[1],
                                dst_bed[0] + tc * pitch_d[0] + dst_w,
                                dst_bed[1] - tr * pitch_d[1] + dst_h};
    double dx = 0.0, dy = 0.0;
    bool ox = false, oy = false;
    Json bbox = Json::array({0.0, 0.0, 0.0, 0.0});
    if (u[0] != kInf) {
      auto x = axis_delta(u[0], u[2], plate[0], plate[2]);
      auto y = axis_delta(u[1], u[3], plate[1], plate[3]);
      dx = x.first;
      dy = y.first;
      ox = x.second;
      oy = y.second;
      bbox = Json::array({fmt::round3(u[0]), fmt::round3(u[1]), fmt::round3(u[2]), fmt::round3(u[3])});
    }
    deltas[gi] = {dx, dy};
    // 源盘序（供擦料塔等按盘数组迁移）：权威路径直接取盘号；聚类路径靠源网格推算
    long long src_plate;
    if (plate_ids) {
      const std::string& pid = (*plate_ids)[gi];
      src_plate = all_ascii_digits(pid) ? digits_to_ll(pid) : static_cast<long long>(seq) + 1;
    } else if (src_bed) {
      src_plate = static_cast<long long>(row[gi]) * cols + col[gi] + 1;
    } else {
      src_plate = static_cast<long long>(seq) + 1;
    }
    int n_items = 0;
    for (const auto& t : item_group)
      if (t && *t == gi) ++n_items;
    Json p = Json::object();
    p["plate"] = static_cast<long long>(seq) + 1;
    p["items"] = n_items;
    p["src_plate"] = src_plate;
    p["bbox"] = bbox;
    p["delta"] = Json::array({fmt::round3(dx), fmt::round3(dy)});
    p["overflow"] = ox || oy;
    info["plates"].push_back(std::move(p));
    if (ox || oy) info["overflow"] = true;
  }

  // 盘外对象汇总重排：统一排到最后一盘正下方区域，按出现顺序流式布局
  std::map<int, std::pair<double, double>> outside_deltas;
  if (info["outside"].get<int>() > 0) {
    long long rows = (static_cast<long long>(k) - 1) / cols;
    double lx = dst_bed[0] + (static_cast<long long>(k) - 1) % cols * pitch_d[0];
    double top = dst_bed[1] - rows * pitch_d[1] - kOutsideTol;
    double right = lx + dst_w;
    double cursor = lx;
    std::array<double, 4> area{lx, top, lx, top};
    for (size_t i = 0; i < item_group.size(); ++i) {
      if (item_group[i] || !bboxes[i]) continue;
      const auto& bb = *bboxes[i];
      double w = bb[2] - bb[0];
      if (cursor > lx && cursor + w > right) {
        top = area[1] - kOutsideTol;  // 新排上沿 = 上一排 AABB 下沿 - 10
        cursor = lx;
      }
      outside_deltas[static_cast<int>(i)] = {cursor - bb[0], top - bb[3]};
      cursor += w + kOutsideTol;
      area = {std::min(area[0], lx), std::min(area[1], top - (bb[3] - bb[1])),
              std::max(area[2], cursor - kOutsideTol), std::max(area[3], top)};
    }
    info["outside_area"] = Json::array({fmt::round3(area[0]), fmt::round3(area[1]),
                                        fmt::round3(area[2]), fmt::round3(area[3])});
  }

  // transform 手术：只改 <build> 区间内的 item（组件/assemble 的 transform 不动）
  // item 增量：item_group 命中（盘内）或盘外重排表；nullopt = 不动
  auto delta_of = [&](size_t idx) -> std::optional<std::pair<double, double>> {
    if (idx < item_group.size() && item_group[idx]) {
      const auto& d = deltas[*item_group[idx]];
      return std::make_pair(d.first, d.second);
    }
    auto it = outside_deltas.find(static_cast<int>(idx));
    if (it != outside_deltas.end()) return it->second;
    return std::nullopt;
  };
  auto shift_tag = [&](const std::string& tag, size_t idx) -> std::string {
    auto d = delta_of(idx);
    if (!d) return tag;
    double dx = d->first, dy = d->second;
    // r'transform="([^"]*)"' 的首个匹配
    size_t t = tag.find("transform=\"");
    size_t v1 = std::string::npos;
    if (t != std::string::npos) v1 = tag.find('"', t + 11);
    if (t != std::string::npos && v1 != std::string::npos) {
      std::string val = tag.substr(t + 11, v1 - (t + 11));
      auto f = ws_split(val);
      if (f.size() != 12) return tag;
      auto f9 = presets::py_float(f[9]);
      auto f10 = presets::py_float(f[10]);
      if (!f9 || !f10) return tag;
      f[9] = fmt::g(*f9 + dx);
      f[10] = fmt::g(*f10 + dy);
      std::string joined;
      for (size_t i = 0; i < f.size(); ++i) {
        if (i) joined += ' ';
        joined += f[i];
      }
      size_t r = tag.find(val);  // 值串首次出现（str.replace count=1 语义）
      return tag.substr(0, r) + joined + tag.substr(r + val.size());
    }
    // 无 transform 属性的 item（隐式单位阵）也要平移：补写 transform
    std::string attr =
        "transform=\"1 0 0 0 1 0 0 0 1 " + fmt::g(dx) + " " + fmt::g(dy) + " 0\"";
    if (tag.size() >= 2 && tag.compare(tag.size() - 2, 2, "/>") == 0)
      return rstrip_ws(tag.substr(0, tag.size() - 2)) + " " + attr + "/>";
    return rstrip_ws(tag.substr(0, tag.size() - 1)) + " " + attr + ">";
  };

  std::string new_xml = model_xml;
  auto region = find_build_region(model_xml);
  if (region) {
    auto [rs, re] = *region;
    // 对齐哨兵：文本 "<item\b" 命中数须与 pugixml 元素数一致才走文本手术
    // （字节保真）——注释/CDATA 内的 "<item" 字面量会错位索引静默改错坐标；
    // 不一致时回退 DOM 重序列化 build 子树（丢 build 内排版空白，索引同源）
    pugi::xml_node first_build;
    iter_local(root, "build",
               [&](const pugi::xml_node& b) { if (!first_build) first_build = b; });
    size_t dom_items = 0;
    if (first_build)
      iter_local(first_build, "item", [&](const pugi::xml_node&) { ++dom_items; });
    size_t text_items = 0;
    for (size_t p = model_xml.find('<', rs); p != std::string::npos && p < re;
         p = model_xml.find('<', p + 1)) {
      if (p + 5 <= re && model_xml.compare(p, 5, "<item") == 0) {
        char after = (p + 5 < re) ? model_xml[p + 5] : '\0';
        if (after == '\0' || !is_word_char(after)) ++text_items;
      }
    }
    if (!first_build) {
      // DOM 无 build 元素（文本区域命中的是注释幻影）：坐标保持原样
    } else if (text_items != dom_items) {
      // DOM 回退：增量直接写属性（无 transform 则补写），子树序列化拼回区间
      size_t idx = 0;
      iter_local(first_build, "item", [&](const pugi::xml_node& item) {
        size_t i = idx++;
        auto d = delta_of(i);
        if (!d) return;
        double dx = d->first, dy = d->second;
        pugi::xml_attribute ta = item.attribute("transform");
        if (ta) {
          auto f = ws_split(ta.value());
          if (f.size() != 12) return;
          auto f9 = presets::py_float(f[9]);
          auto f10 = presets::py_float(f[10]);
          if (!f9 || !f10) return;
          f[9] = fmt::g(*f9 + dx);
          f[10] = fmt::g(*f10 + dy);
          std::string joined;
          for (size_t k2 = 0; k2 < f.size(); ++k2) {
            if (k2) joined += ' ';
            joined += f[k2];
          }
          ta.set_value(joined.c_str());
        } else {
          std::string val = "1 0 0 0 1 0 0 0 1 " + fmt::g(dx) + " " + fmt::g(dy) + " 0";
          pugi::xml_node n = item;
          n.append_attribute("transform").set_value(val.c_str());
        }
      });
      std::ostringstream ss;
      first_build.print(ss, "", pugi::format_raw);
      new_xml = model_xml.substr(0, rs) + ss.str() + model_xml.substr(re);
    } else {
    std::string shifted;
    size_t pos = rs;
    size_t idx = 0;
    while (pos < re) {
      size_t p = model_xml.find('<', pos);
      if (p == std::string::npos || p >= re) {
        shifted += model_xml.substr(pos, re - pos);
        break;
      }
      bool matched = false;
      if (p + 5 <= re && model_xml.compare(p, 5, "<item") == 0) {
        // <item\b：\b 要求其后非词字符（或串尾）
        char after = (p + 5 < re) ? model_xml[p + 5] : '\0';
        if (after == '\0' || !is_word_char(after)) {
          size_t e = p + 5;
          while (e < re && model_xml[e] != '>') ++e;  // [^>]*
          if (e < re) ++e;                             // >?
          shifted += model_xml.substr(pos, p - pos);
          shifted += shift_tag(model_xml.substr(p, e - p), idx++);
          pos = e;
          matched = true;
        }
      }
      if (!matched) {
        shifted += model_xml.substr(pos, p - pos + 1);
        pos = p + 1;
      }
    }
    new_xml = model_xml.substr(0, rs) + shifted + model_xml.substr(re);
    }
  }

  int moved = 0;
  for (const auto& p : info["plates"]) {
    const auto& d = p["delta"];
    if (!(d[0].get<double>() == 0.0 && d[1].get<double>() == 0.0)) ++moved;
  }
  std::string note = std::to_string(info["plates"].size()) + " 个盘组、" +
                     std::to_string(bboxes.size()) + " 个实例，" + std::to_string(moved) +
                     " 个盘平移钳入 U1 床";
  if (!outside_deltas.empty())
    note += "；" + std::to_string(outside_deltas.size()) + " 个盘外实例已集中排到最后一盘下方";
  if (info["overflow"].get<bool>())
    note += "；部分模型仍超出热床范围，请手动调整或缩放";
  info["note"] = note;
  return std::make_pair(std::move(new_xml), std::move(info));
}

}  // namespace u1c::geo
