// 组装核心（conv::detail）：Scene 场景树组装请求（assets 资源表 + nodes
// 顶层森林）→ Orca 工程 3MF（步骤 3-9：settings 解析 → 模板/规则装载 →
// project_settings 组装 → 逐资源对象文件 → 对象组展开/板心重定位/主文档 →
// 打包 → 报告）。上游入口：stl/stl.cpp（manifest 清单文件版 + 内存字节版）、
// mesh/mesh.cpp（内存索引网格）、glb/glb.cpp 与 threemf/generic.cpp（直建
// 场景树）；数据模型与共用校验叶见 assemble.h。
//
// 输出结构（对齐 Bambu/Orca 导出器 bbs_3mf.cpp 的多 part 对象格式）：
// - 每个根装配 → 板上一个对象：3dmodel.model 里一个容器 <object>（多
//   <component p:path> 指向各零件 mesh 文件，component transform = 装配链
//   累积摆放），build 一个 <item>；不属于任何装配的模型各自成单 part 对象。
//   零件 mesh 文件内 <object id> = 全局唯一 vid（component objectid 与
//   model_settings <part id> 与之对应——Orca 按此匹配 volume 元数据）；
// - 摆放：对象组世界包围盒中心 → printable_area 板中心（仅 XY 平移，语义
//   同 Orca 切机 center_plate / 迁移管道几何重定位），Z 原样保留；平移写进
//   item/assemble transform（mesh 顶点保持世界坐标，零件相对关系由
//   component transform 承载）。多盘（manifest plate 字段，1..K 连续）时
//   各盘组独立居中到 Orca 虚拟盘网格上的所在盘区域（列 +X、行 -Y、间距 =
//   床尺寸 × 1.2，同 geo::kPlateGapRatio），model_settings 逐盘写 <plate>
//   块（plater_id + model_instance 成员关系 = 盘归属权威）；全组在盘 1 =
//   未设 plate 时与单盘路径逐字节一致；
// - Metadata/model_settings.config：逐对象 name + extruder（1 基；Orca 0 =
//   默认会被回落），多 part 对象逐 part 写 extruder（Orca 语义：单 volume
//   对象的 part 级 extruder 加载时被擦除，多 part 才生效）+ matrix（4×4
//   列向量约定 = m12 转置映射）；逐节点属性 property 落同文件——对象级写
//   <object> 块、零件级写 <part> 块（<metadata key value>，全字符串稀疏，
//   键域 = 工艺白名单无 role 键，步骤 3.5 表级校验）+ plate/assemble 实例表；
// - Metadata/project_settings.config：模板 → 机型链 → 工艺链 → 层高默认写
//   → 工艺键平铺覆盖（全键表驱动，layer_height 亦是普通工艺键）→
//   耗材段（模型色去重 → 所选预设槽）→ different_settings_to_system，
//   与迁移管道 convert() 同序走同一批公开接口（mpres/ppres/fil/pipe）。
// - 输出包零模板 zip 条目直携：OPC 骨架（[Content_Types].xml / 根 .rels）为
//   生成常量，模板空板缩略图与 slice_info 空壳不携带（Orca 保存/切片时自行
//   再生成）；模板 3mf 只作为配置基线被读取。源 Core 缩略图（通用 3MF 路径
//   独有）字节直迁为 Metadata/plate_1.png + model_settings thumbnail_file 键。
// - 写侧分工：对象文件 mesh 体直接编码（批量顶点/三角形，性能关键面）；
//   主文档 / 对象 rels / model_settings 走 pugixml（逃逸与良构由库保证，
//   属性面 ' 与 > 不逃逸、控制字符写数字引用）。
//
// 3MF 硬约束落点：v1/v2/v3 MUST 互异 → 焊接后丢弃退化三角形并计数进报告；
// transform 行向量约定 p' = p·M，4×3 行主序，末行平移；component/item 恒带
// transform（对齐 Bambu 写出风格）。顶点 %.9g（float32 可精确往返，对齐
// Orca 坐标写出精度）。
//
// p:UUID 确定性：FNV-1a-128（清单派生 seed，版本 8/variant 位）——同清单在
// pyd/CLI/DLL 三通道输出逐字节一致（e2e 按解压字节对比的前提）。
//
// 资产前置：组装依赖模板/预设/规则，须先 u1c::init(仓库根)（否则
// ErrKind::Init）。内存：上游逐模型流水供网格，对象文件 XML 与 zip 压缩堆
// 整体驻留——数百 MB 级输入集峰值约输入总量的 2.5 倍。
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <intrin.h>  // _umul128（128 位乘法，见下 umul128）
#endif

#include "converters/mesh/assemble.h"

#include "components/config_modifier/config_modifier.h"
#include "components/config_modifier/filament.h"
#include "components/config_modifier/migrate.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/override_fields.h"
#include "components/preset_reader/presets.h"
#include "components/preset_reader/process_presets.h"
#include "components/preset_reader/rules.h"
#include "base/threemf.h"
#include "components/template_gen/template_gen.h"
#include "pugixml.hpp"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/scan.h"
#include "util/text.h"

namespace u1c::conv::detail {
namespace {

using fmt::jget;      // 原本地副本收敛至 util
using text::join;     // 同上

// 行向量 12 元素复合 mul12 见 assemble.h（generic 前端共用，自本匿名命名空间
// 提升为头文件 inline）。

// 12 个数空格连接（%g 6 位，与 Orca 导出口径一致）；组合后的浮点残渣
// （|v| < 1e-10）归零，单位阵保持 "1 0 0 0 1 0 0 0 1 0 0 0" 整洁形态。
std::string fmt12(const double m[12]) {
  std::string out;
  out.reserve(96);
  for (int i = 0; i < 12; ++i) {
    if (i) out += ' ';
    double v = m[i];
    if (std::fabs(v) < 1e-10) v = 0;
    out += fmt::g(v);
  }
  return out;
}

constexpr double kIdent12[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

// 顶点坐标 %.9g：float32 源值 9 位十进制有效数字可精确往返（Orca 同口径）
std::string fmt9g(float v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.9g", static_cast<double>(v));
  return buf;
}

// 行向量 m12（末行平移）→ model_settings part matrix 的 16 数（列向量 4×4
// 行主序串 = m12 转置映射，平移落第 3/7/11 位；Orca transform3d_from_string）
std::string fmt_mat16(const double m[12]) {
  const int ix[16] = {0, 3, 6, 9, 1, 4, 7, 10, 2, 5, 8, 11, -1, -1, -1, -1};
  std::string out;
  out.reserve(96);
  for (int i = 0; i < 16; ++i) {
    if (i) out += ' ';
    if (ix[i] < 0) {
      out += (i == 15 ? '1' : '0');
      continue;
    }
    double v = m[ix[i]];
    if (std::fabs(v) < 1e-10) v = 0;
    out += fmt::g(v);
  }
  return out;
}

// ---- 确定性 p:UUID（FNV-1a-128 + 版本 8/variant 位；只求稳定，无密码学）----

// 128 位乘法：MSVC _umul128 / 非 MSVC __int128（结果同为精确 128 位积，
// 跨平台逐位一致）
inline uint64_t umul128(uint64_t a, uint64_t b, uint64_t* hi) {
#ifdef _WIN32
  return _umul128(a, b, hi);
#else
  const unsigned __int128 r = static_cast<unsigned __int128>(a) * b;
  *hi = static_cast<uint64_t>(r >> 64);
  return static_cast<uint64_t>(r);
#endif
}

std::string uuid_of(const std::string& seed) {
  uint64_t h_hi = 0x6c62272e07bb0142ULL, h_lo = 0x62b821756295c58dULL;
  constexpr uint64_t p_hi = 0x0000000001000000ULL, p_lo = 0x000000000000013bULL;
  for (unsigned char c : seed) {
    h_lo ^= c;  // FNV-1a：先异或后乘
    uint64_t t_hi = 0, dummy = 0, cross = 0;
    uint64_t lo = umul128(h_lo, p_lo, &t_hi);
    cross += umul128(h_lo, p_hi, &dummy);  // 返回值 = 对高 64 位的贡献
    cross += umul128(h_hi, p_lo, &dummy);
    h_lo = lo;
    h_hi = t_hi + cross;  // 无符号回绕 = 丢弃 ≥2^128 进位
  }
  uint8_t b[16];
  std::memcpy(b, &h_hi, 8);
  std::memcpy(b + 8, &h_lo, 8);
  b[6] = static_cast<uint8_t>((b[6] & 0x0f) | 0x80);  // version 8（自造命名哈希）
  b[8] = static_cast<uint8_t>((b[8] & 0x3f) | 0x80);  // variant 10xx
  static const char* hex = "0123456789abcdef";
  std::string out;
  out.reserve(36);
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) out += '-';
    out += hex[b[i] >> 4];
    out += hex[b[i] & 0xf];
  }
  return out;
}

}  // namespace

namespace {  //（续）

// ---- settings 解析（复用内核预设表；访问资产 → 需 u1c::init）----------------

// 链默认层高基线（组装产物契约：工艺链后恒写 0.08，e2e/golden 断言面——
// 用户层高 = 普通工艺键，在后续覆盖段直写顶掉基线；层高不再有 Settings 槽位）
constexpr const char* kChainLayerHeight = "0.08";

struct ResolvedSettings {
  mpres::MachinePreset machine;
  const ppres::ProcessPreset* process = nullptr;
  std::string filament_id;
};

Result<ResolvedSettings> resolve_settings(const Settings& s,
                                          std::vector<std::string>& warnings) {
  ResolvedSettings out;

  // 喷嘴直径档位 → 机型变体（先校验再精确匹配，不带「就近回退」路径）
  std::string nozzle = mpres::norm_nozzle(s.nozzle);
  std::vector<std::string> nozzles = mpres::variant_nozzles();
  if (nozzle.empty() ||
      std::find(nozzles.begin(), nozzles.end(), nozzle) == nozzles.end())
    return fail(ErrKind::InvalidArgument, "manifest settings.nozzle: 未知喷嘴直径 " +
                                              s.nozzle + "（可选: " + join("/", nozzles) + "）");
  out.machine = mpres::variant_for_nozzle(nozzle);

  // 工艺预设：显式指定严格查该机型梯队；缺省先试 "0.20mm Standard@机型"
  // （仅 0.4 变体存在），缺则回退机型 default_print_profile 并告警
  if (!s.process_preset.empty()) {
    out.process = ppres::lookup(s.process_preset, out.machine.id);
    if (!out.process)
      return fail(ErrKind::InvalidArgument,
                  "manifest settings.process_preset: 未知或不兼容工艺预设: " +
                      s.process_preset + "（机型 " + out.machine.id + "）");
  } else {
    out.process = ppres::lookup("0.20mm Standard @" + out.machine.id, out.machine.id);
    if (!out.process) {
      out.process = ppres::lookup(out.machine.default_print_profile, out.machine.id);
      if (out.process)
        warnings.push_back("机型 " + out.machine.id + " 无 '0.20mm Standard' 档案，回退默认档案 " +
                           out.machine.default_print_profile);
    }
  }
  if (!out.process)
    return fail(ErrKind::InvalidArgument, "manifest settings.process_preset: 机型 " +
                                              out.machine.id + " 无可用工艺预设（预设快照异常）");

  // 耗材预设：不兼容机型时回退链镜像 fil::preset_for 步骤②③——② 同系喷嘴版
  // （去喷嘴后缀规范名相同、或再加机型限定前缀：基础名 "Generic PLA" 的喷嘴
  // 版叫 "Generic PLA @U1 0.6 nozzle"，规范名多 "@U1"），③ 同大类兼容预设
  // （剔 Support/Breakaway/Benchy 专项，Snapmaker 品牌优先）；仍无则沿用原
  // 预设参数（步骤④同语义）
  const presets::FilamentPreset* fp = presets::find_fil_preset(s.filament_preset);
  if (!fp)
    return fail(ErrKind::InvalidArgument, "manifest settings.filament_preset: 未知耗材预设: " +
                                              s.filament_preset);
  out.filament_id = fp->id;
  auto compat_with = [&](const presets::FilamentPreset& p) {
    return std::find(p.compatible_printers.begin(), p.compatible_printers.end(),
                     out.machine.id) != p.compatible_printers.end();
  };
  if (!compat_with(*fp)) {
    // ② 同系喷嘴版（与 3mf 路径共享解析，家族语义见 presets::resolve_compatible）
    if (std::optional<std::string> sib =
            presets::resolve_compatible(fp->id, out.machine.id)) {
      out.filament_id = *sib;
      warnings.push_back("预设 " + fp->id + " 不兼容 " + out.machine.id +
                         "，改选同系喷嘴版 " + *sib);
    } else {
      // ③ 同大类兼容预设（剔 Support/Breakaway/Benchy 专项，Snapmaker 品牌优先）
      std::vector<std::string> cands;
      for (const auto& p : presets::fil_presets())
        if (p.category == fp->category && compat_with(p) &&
            !scan::contains_any(p.id, {"Support", "Breakaway", "Benchy"}))
          cands.push_back(p.id);
      std::sort(cands.begin(), cands.end());
      if (!cands.empty()) {
        std::vector<std::string> branded;
        for (const std::string& c : cands)
          if (c.rfind("Snapmaker", 0) == 0) branded.push_back(c);
        out.filament_id = branded.empty() ? cands[0] : branded[0];
        warnings.push_back("预设 " + fp->id + " 不兼容 " + out.machine.id +
                           "，改选同类兼容预设 " + out.filament_id);
      }
    }
  }

  return out;
}

// ---- XML 生成 ----------------------------------------------------------------
// 写侧分工：mesh 体（对象文件的顶点/三角形批量数据）保持直接编码——DOM 节点
// 开销与树+字符串双驻留不可行；配置面 XML（主文档/rels/model_settings）走
// pugixml，逃逸与良构由库保证。逃逸差异（属性面 ' 与 > 不逃逸、控制字符写
// 数字引用）为语义等价的新基线。

// 手写路径专用逃逸（对象文件信封的 unit——白名单枚举，逃逸纯防御；配置面
// 已由 pugixml 逃逸覆盖）
std::string xml_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&apos;"; break;
      default: out += c;
    }
  }
  return out;
}

struct XmlStringWriter : pugi::xml_writer {
  std::string result;
  void write(const void* data, size_t size) override {
    result.append(static_cast<const char*>(data), size);
  }
};

// 声明节点（必建：无声明时 save 会自动补无 encoding 的缺省声明）
void append_declaration(pugi::xml_document& doc) {
  pugi::xml_node decl = doc.append_child(pugi::node_declaration);
  decl.set_name("xml");
  decl.append_attribute("version") = "1.0";
  decl.append_attribute("encoding") = "UTF-8";
}

/**
 * 序列化 + 两点形态归一。
 * @param doc         已建好的文档（须含声明节点）
 * @param indent      每层缩进串（主文档 " "、rels/ms "  "，对齐既有手写形态）
 * @param trailing_nl 根闭标签后留/剥换行（rels 对齐模板无尾随换行）
 * @return XML 文本（UTF-8）
 * 归一①：自闭合 " />"→"/>——只动属性表收尾（前一字符为 '"'）：pugixml
 * 属性值内 '>' 不逃逸（chartypex 只把 '>' 归入 pcdata 逃逸集），值内字面
 * " />" 全局替换会腐蚀设置值；归一②：format_indent 恒在根闭标签后补 \n，
 * 无尾随换行形态由本处剥除。
 */
std::string to_xml(const pugi::xml_document& doc, const char* indent, bool trailing_nl) {
  XmlStringWriter w;
  doc.save(w, indent, pugi::format_default, pugi::encoding_utf8);
  std::string& s = w.result;
  for (size_t p = s.find("\" />"); p != std::string::npos; p = s.find("\" />", p))
    s.replace(p + 1, 3, "/>");
  if (!trailing_nl && !s.empty() && s.back() == '\n') s.pop_back();
  return std::move(s);
}

// 属性挂载便捷（值按 UTF-8 拷入，属性序 = 挂载序）
inline void set_attr(pugi::xml_node n, const char* name, const std::string& value) {
  n.append_attribute(name).set_value(value.c_str());
}

void append_vertex(std::string& xml, float x, float y, float z) {
  xml += "     <vertex x=\"";
  xml += fmt9g(x);
  xml += "\" y=\"";
  xml += fmt9g(y);
  xml += "\" z=\"";
  xml += fmt9g(z);
  xml += "\"/>\n";
}

// 对象文件的 <model> 根开标签（core+p，对齐模板；配置面主文档
// 的同形开标签由 build_main_xml 属性挂载产出）
const char* kModelOpenFmt =
    "<model unit=\"{UNIT}\" xml:lang=\"en-US\""
    " xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\""
    " xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\""
    " requiredextensions=\"p\">\n";

std::string model_open(const std::string& unit) {
  std::string s = kModelOpenFmt;
  size_t pos = s.find("{UNIT}");
  if (pos != std::string::npos) s.replace(pos, 6, xml_escape(unit));
  return s;
}

// 对象显示名（Orca 对象列表用）：清单 name 去 .stl 后缀（与 Orca 导入 STL
// 一致）；内存网格路径 name 即显示名（无后缀约定）
std::string display_name_of(const std::string& name) {
  return ends_with(name, ".stl") ? name.substr(0, name.size() - 4) : name;
}

// 对象文件 stem：显示名净化（路径分隔符 → _，name 可含 / 的相对路径形态），
// 冲突按 _2/_3 消解（仅路径形名称可能碰撞）
std::string stem_of(const std::string& display, std::map<std::string, int>& used) {
  std::string stem;
  stem.reserve(display.size());
  for (char c : display)
    stem += (c == '/' || c == '\\' || c == ':') ? '_' : c;
  auto it = used.find(stem);
  if (it == used.end()) {
    used.emplace(stem, 1);
    return stem;
  }
  // 生成名入池：后续字面同名资产不再与生成名撞车（撞则同对象路径互覆网格）
  for (;;) {
    std::string cand = stem + "_" + std::to_string(++it->second);
    if (used.find(cand) == used.end()) {
      used.emplace(cand, 1);
      return cand;
    }
  }
}

// ---- 场景树语义（盘号生效面）+ 顶层对象组展开 ----------------------------------

// check_scene 的先序走查产物：组槽表（先序 = 容器对象 id/UUID/报告序）与
// 资源引用面。名字唯一性/引用域/深度等结构校验在上游合成层（scene_from_
// nodes 或前端直建期），此处只承载核心消费面。
struct TreeInfo {
  struct GroupSlot {
    std::string name;
    int plate = 0;
    bool top = false;  // 顶层组（根装配）；false = 嵌套（plate 不生效面）
    bool has_property = false;  // 节点属性非空（嵌套位 = property 不生效面）
  };
  std::vector<GroupSlot> groups;  // 全部组节点（含嵌套），先序
  std::vector<bool> in_group;     // 资源是否被组引用（含组自带）
  std::vector<int> member_plate;  // 资源 ← 末次引用叶的 plate（单槽末写胜）
  std::vector<int> top_plate;     // 资源 ← 顶层叶 plate（独立模型生效位）
  // v1 declare_parent 面（emit_parent_warnings 时消费）：成员引用序（组槽 →
  // 资源下标，组自带居首、余按子序）+ 资源的首个引用组槽（先序首见胜）
  std::vector<std::vector<size_t>> member_refs;
  std::vector<size_t> first_group;
};

// 盘号生效面（仅顶层叶/组）与 1..K 连续性 + 「不生效」告警——文案/序与
// v1 check_semantics 逐字一致（parent 一致性族先槽序子序、member 族后资源
// 序、nested 族再槽序，连续性错误经 bad() 带 manifest 前缀 = 各前端共用
// 锚点）。
Result<TreeInfo> check_scene(const Scene& sc, std::vector<std::string>& warnings) {
  constexpr size_t kNoGroup = static_cast<size_t>(-1);
  TreeInfo info;
  info.in_group.assign(sc.assets.size(), false);
  info.member_plate.assign(sc.assets.size(), 0);
  info.top_plate.assign(sc.assets.size(), 0);
  info.first_group.assign(sc.assets.size(), kNoGroup);
  std::function<void(const TreeNode&, bool, size_t)> walk =
      [&](const TreeNode& n, bool top, size_t slot) {
    if (n.children.empty()) {  // 叶：顶层位 = 独立模型生效位；组内 = 成员引用
      if (!n.resource) return;  // 防御：空叶上游合成层已拒
      if (top) {
        info.top_plate[*n.resource] = n.plate;
      } else {
        info.in_group[*n.resource] = true;
        info.member_plate[*n.resource] = n.plate;
        info.member_refs[slot].push_back(*n.resource);
        if (info.first_group[*n.resource] == kNoGroup)
          info.first_group[*n.resource] = slot;  // 首声明胜（v1 declare_parent）
      }
      return;
    }
    size_t own = info.groups.size();
    info.groups.push_back(TreeInfo::GroupSlot{n.name, n.plate, top, !n.property.empty()});
    info.member_refs.emplace_back();
    if (n.resource) {  // 组自带 = 成员引用（v1 首子位：恒等 part 居 children 首）
      info.in_group[*n.resource] = true;
      info.member_refs[own].push_back(*n.resource);
      if (info.first_group[*n.resource] == kNoGroup)
        info.first_group[*n.resource] = own;
    }
    for (const TreeNode& c : n.children) walk(c, false, own);
  };
  for (const TreeNode& n : sc.nodes) walk(n, true, kNoGroup);
  // parent 一致性告警（v1 check_semantics 同款文案/序：槽序 × 子序，首声明
  // 组之外的引用逐个告警）——emit_parent_warnings 门控（v1 输出保真面）
  if (sc.emit_parent_warnings)
    for (size_t g = 0; g < info.groups.size(); ++g)
      for (size_t r : info.member_refs[g])
        if (info.first_group[r] != g)
          warnings.push_back("模型 " + sc.assets[r].name + " 出现在装配 '" +
                             info.groups[g].name +
                             "' 的 children 中但未声明对应 parent，以 children 为准");
  for (size_t i = 0; i < sc.assets.size(); ++i)
    if (info.in_group[i] && info.member_plate[i] > 0)
      warnings.push_back("models[" + std::to_string(i) + "] (" + sc.assets[i].name +
                         ") 是装配成员，plate 不生效（盘归属由根装配决定）");
  for (size_t i = 0; i < info.groups.size(); ++i)
    if (!info.groups[i].top && info.groups[i].plate > 0)
      warnings.push_back("assemblies[" + std::to_string(i) + "] (" + info.groups[i].name +
                         ") 是嵌套装配，plate 不生效（盘归属由根装配决定）");
  for (size_t i = 0; i < info.groups.size(); ++i)
    if (!info.groups[i].top && info.groups[i].has_property)
      warnings.push_back("assemblies[" + std::to_string(i) + "] (" + info.groups[i].name +
                         ") 是嵌套装配，property 不生效（属性级设置挂根装配/组内叶）");
  {  // 连续性：有效盘 = 顶层叶/组的 plate（未设 = 1），>1 盘时须恰为 1..K
    std::vector<int> plates;
    bool any_set = false;
    for (size_t i = 0; i < sc.assets.size(); ++i) {
      if (info.top_plate[i] <= 0) continue;
      any_set = true;
      plates.push_back(info.top_plate[i]);  // 顶层叶与组引用互斥（合成层已拒）
    }
    for (const TreeInfo::GroupSlot& g : info.groups) {
      if (g.plate <= 0) continue;
      any_set = true;
      if (g.top) plates.push_back(g.plate);  // 嵌套位已告警，不进有效盘集合
    }
    if (any_set) {  // 未设 plate 的独立组按隐式盘 1 一并计入
      for (size_t i = 0; i < sc.assets.size(); ++i)
        if (info.top_plate[i] <= 0 && !info.in_group[i]) plates.push_back(1);
      for (const TreeInfo::GroupSlot& g : info.groups)
        if (g.plate <= 0 && g.top) plates.push_back(1);
      std::sort(plates.begin(), plates.end());
      plates.erase(std::unique(plates.begin(), plates.end()), plates.end());
      if (static_cast<int>(plates.size()) != plates.back()) {
        std::string list;
        for (int p : plates) {
          if (!list.empty()) list += ',';
          list += std::to_string(p);
        }
        return bad("plate", "盘号必须从 1 连续（当前: " + list + "）");
      }
    }
  }
  return info;
}

struct PartPlace {
  size_t model_ix;
  int instance_id;   // 同资源第几个实例（0 基，跨组递增；报告/UUID 用）
  double m[12];      // 世界摆放（装配链累积，行向量）
  Json property = Json::object();  // 零件级属性（来自组内叶节点；组自带资源的
                                  // 恒等首 part 恒空——组 property 走对象级）
};

struct ObjectGroup {
  bool is_assembly = false;
  size_t asm_ix = static_cast<size_t>(-1);    // is_assembly：组槽下标（先序）
  size_t model_ix = static_cast<size_t>(-1);  // 独立资源：assets 下标
  Json property = Json::object();  // 对象级属性（根组/顶层叶节点携带）
  std::vector<PartPlace> parts;
};

// 叶模型世界变换 = p·X(叶)·X(父组)·…·X(顶层组)（行向量，先叶后父——树边
// 语义：嵌套组的 xf 即入边变换，组自身不再叠加）。不属于任何组的资源各自
// 成单 part 对象（资源序，恒在所有根组之后；无节点引用的资源 = 恒等变换，
// v1 平铺语义）。被多个组引用的资源在各容器内各产生一个 part 实例；组自带
// 资源 = 恒等变换的首 part（恒等阵也照乘祖先链）。组槽号 = 先序（与
// check_scene 压槽同序，报告回显/容器 id/UUID 派生用）。
std::vector<ObjectGroup> expand_scene(const Scene& sc, const TreeInfo& info) {
  std::vector<ObjectGroup> groups;
  std::map<size_t, int> instance_counter;  // 资源下标 → 已用实例数
  auto take_instance = [&](size_t ix) { return instance_counter[ix]++; };
  size_t slot = 0;  // 组槽游标（进组即占，先序）
  std::vector<const TreeNode*> top_node(sc.assets.size(), nullptr);
  std::function<void(const TreeNode&, const double*, ObjectGroup&)> emit_group;
  std::function<void(const TreeNode&, const double*, ObjectGroup&)> emit_child =
      [&](const TreeNode& n, const double* suffix, ObjectGroup& g) {
        double own[12], next[12];
        n.xf.mat12(own);
        mul12(own, suffix, next);  // 本层：own · ancestors
        if (n.children.empty()) {
          if (!n.resource) return;  // 无资源叶不落件（check_scene 同口径）
          PartPlace p{*n.resource, take_instance(*n.resource), {}, n.property};
          std::memcpy(p.m, next, sizeof p.m);
          g.parts.push_back(p);
          return;
        }
        ++slot;  // 嵌套组进组占槽
        emit_group(n, next, g);
      };
  emit_group = [&](const TreeNode& n, const double* suffix, ObjectGroup& g) {
    if (n.resource) {  // 自带资源的组：恒等变换首 part（恒等阵也照乘祖先链）
      double ident[12], pm[12];
      Xf{}.mat12(ident);
      mul12(ident, suffix, pm);
      PartPlace p{*n.resource, take_instance(*n.resource), {}};
      std::memcpy(p.m, pm, sizeof p.m);
      g.parts.push_back(p);
    }
    for (const TreeNode& c : n.children) emit_child(c, suffix, g);
  };
  for (const TreeNode& n : sc.nodes) {
    if (n.children.empty()) {  // 顶层叶：独立资源变换（资源序统一收口，见下）
      if (n.resource) top_node[*n.resource] = &n;
      continue;
    }
    ObjectGroup g;
    g.is_assembly = true;
    g.asm_ix = slot++;  // 根组槽位先占，子树递归续占（先序）
    g.property = n.property;  // 根组节点属性 = 对象级
    double ax[12];
    n.xf.mat12(ax);  // 根组自身 xf 直取（不乘恒等，位级对齐 v1）
    emit_group(n, ax, g);
    if (!g.parts.empty()) groups.push_back(std::move(g));
  }
  for (size_t i = 0; i < sc.assets.size(); ++i) {  // 不属于任何组的资源直放
    if (info.in_group[i]) continue;
    ObjectGroup g;
    g.model_ix = i;
    if (top_node[i]) g.property = top_node[i]->property;  // 顶层叶属性 = 对象级
    double mx[12];
    if (top_node[i])
      top_node[i]->xf.mat12(mx);  // 顶层叶 = 独立模型自身变换
    else
      std::memcpy(mx, kIdent12, sizeof mx);  // 无节点引用 = 恒等（平铺语义）
    PartPlace p{i, take_instance(i), {}};
    std::memcpy(p.m, mx, sizeof p.m);
    g.parts.push_back(p);
    groups.push_back(std::move(g));
  }
  return groups;
}

// ---- 对象文件生成（mesh 体直接编码）--------------------------------------------

/**
 * 对象文件 3D/Objects/<stem>.model：单资源 mesh 体。
 * @param vid 零件对象 id（全局唯一；component objectid / model_settings part id
 *            与之对应——Orca 按此匹配 volume 元数据）
 * @return XML 文本（手写形态：缩进 1 空格/层，顶点 %.9g，尾随换行）
 */
std::string build_object_xml(const AssetEntry& mo, const ParsedStl& ps,
                             const std::string& unit, size_t vid) {
  const Mesh& mesh = ps.mesh;
  size_t nt = mesh.idx.size() / 3;
  std::string xml;
  xml.reserve(512 + mesh.pos.size() / 3 * 64 + nt * 40);
  xml += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
  xml += model_open(unit);
  xml += " <metadata name=\"Snapmaker_Orca:3mfVersion\">1</metadata>\n";
  xml += " <resources>\n  <object id=\"" + std::to_string(vid) + "\" p:UUID=\"";
  xml += uuid_of("u1c/stl/1/mesh/" + mo.name);
  xml += "\" type=\"model\">\n   <mesh>\n    <vertices>\n";
  const float* p = mesh.pos.data();
  size_t nv = mesh.pos.size() / 3;
  for (size_t v = 0; v < nv; ++v, p += 3) append_vertex(xml, p[0], p[1], p[2]);
  xml += "    </vertices>\n    <triangles>\n";
  const uint32_t* t = mesh.idx.data();
  for (size_t k = 0; k < nt; ++k, t += 3) {
    xml += "     <triangle v1=\"" + std::to_string(t[0]) + "\" v2=\"" + std::to_string(t[1]) +
           "\" v3=\"" + std::to_string(t[2]) + "\"/>\n";
  }
  xml += "    </triangles>\n   </mesh>\n  </object>\n </resources>\n <build/>\n</model>\n";
  return xml;
}

// ---- 配置面 XML 生成（pugixml）--------------------------------------------------

/**
 * 主文档 3D/3dmodel.model：容器对象（components 指针零件文件）+ build items，
 * 纯结构无批量几何。
 * @param item_tf 逐组 build/assemble item 的板心平移 transform 串
 * @return XML 文本（缩进 1 空格/层，尾随换行）
 */
std::string build_main_xml(const Scene& sc, const std::vector<ObjectGroup>& groups,
                          const TreeInfo& info, const std::vector<std::string>& stems,
                          const std::vector<std::string>& displays,
                          const std::vector<std::string>& item_tf, size_t n) {
  pugi::xml_document doc;
  append_declaration(doc);
  pugi::xml_node model = doc.append_child("model");
  model.append_attribute("unit") = sc.unit.c_str();
  model.append_attribute("xml:lang") = "en-US";
  model.append_attribute("xmlns") = "http://schemas.microsoft.com/3dmanufacturing/core/2015/02";
  model.append_attribute("xmlns:p") = "http://schemas.microsoft.com/3dmanufacturing/production/2015/06";
  model.append_attribute("requiredextensions") = "p";
  // Application/Snapmaker_Orca:3mfVersion 带值，其余 7 键空文本（挂空 pcdata
  // 保持开闭形态；键集合对齐模板，无 CreationDate/DesignerUserId/ModificationDate）
  auto add_meta = [&](const char* name, const char* value) {
    pugi::xml_node m = model.append_child("metadata");
    m.append_attribute("name") = name;
    m.append_child(pugi::node_pcdata).set_value(value);
  };
  add_meta("Application", "Snapmaker_Orca-2.4.0");
  add_meta("Snapmaker_Orca:3mfVersion", "1");
  for (const char* k : {"Copyright", "Description", "Designer", "DesignerCover",
                        "License", "Origin", "Title"})
    add_meta(k, "");
  pugi::xml_node resources = model.append_child("resources");
  // 种子去重：显示名可折叠（"cube.stl" 与 "cube" 都得 "cube"），撞名时附资产
  // 下标——UUID 唯一性（production 扩展）不再被同显示名串味；不撞名保持原
  // 种子（golden 字节不变）
  std::map<std::string, int> seed_use;
  for (const std::string& d : displays) ++seed_use[d];
  auto obj_seed = [&](size_t model_ix) {
    std::string s = displays[model_ix];
    if (seed_use[s] > 1) s += "#" + std::to_string(model_ix);
    return s;
  };
  for (size_t g = 0; g < groups.size(); ++g) {  // 容器 id 在 mesh vid（2..2+n-1）后：2+n+g
    const ObjectGroup& grp = groups[g];
    std::string seed = grp.is_assembly ? "asm/" + info.groups[grp.asm_ix].name
                                        : obj_seed(grp.model_ix);
    pugi::xml_node obj = resources.append_child("object");
    set_attr(obj, "id", std::to_string(2 + n + g));
    set_attr(obj, "p:UUID", uuid_of("u1c/stl/1/object/" + seed));
    obj.append_attribute("type") = "model";
    pugi::xml_node comps = obj.append_child("components");
    for (const PartPlace& p : grp.parts) {
      pugi::xml_node c = comps.append_child("component");
      set_attr(c, "p:path", "/3D/Objects/" + stems[p.model_ix] + ".model");
      set_attr(c, "objectid", std::to_string(2 + p.model_ix));
      set_attr(c, "p:UUID", uuid_of("u1c/stl/1/component/" + seed + "/" +
                                    sc.assets[p.model_ix].name + "/" +
                                    std::to_string(p.instance_id)));
      set_attr(c, "transform", fmt12(p.m));
    }
  }
  pugi::xml_node build = model.append_child("build");
  set_attr(build, "p:UUID", uuid_of("u1c/stl/1/build"));
  for (size_t g = 0; g < groups.size(); ++g) {
    const ObjectGroup& grp = groups[g];
    std::string seed = grp.is_assembly ? "asm/" + info.groups[grp.asm_ix].name
                                        : obj_seed(grp.model_ix);
    pugi::xml_node item = build.append_child("item");
    set_attr(item, "objectid", std::to_string(2 + n + g));
    set_attr(item, "p:UUID", uuid_of("u1c/stl/1/item/" + seed));
    set_attr(item, "transform", item_tf[g]);
    item.append_attribute("printable") = "1";
  }
  return to_xml(doc, " ", true);
}

/**
 * 3D/_rels/3dmodel.model.rels：逐对象文件的 Relationship 表。
 * @return XML 文本（缩进 1 空格/层，无尾随换行——对齐模板）
 */
std::string build_rels_xml(const std::vector<std::string>& stems) {
  pugi::xml_document doc;
  append_declaration(doc);
  pugi::xml_node rels = doc.append_child("Relationships");
  rels.append_attribute("xmlns") =
      "http://schemas.openxmlformats.org/package/2006/relationships";
  for (size_t i = 0; i < stems.size(); ++i) {
    pugi::xml_node r = rels.append_child("Relationship");
    set_attr(r, "Target", "/3D/Objects/" + stems[i] + ".model");
    set_attr(r, "Id", "rel-" + std::to_string(i + 1));
    set_attr(r, "Type", "http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel");
  }
  return to_xml(doc, " ", false);
}

// build_model_settings_xml 的只读输入聚合（assemble 步骤 5-7 产物）
struct MsInputs {
  const std::vector<ObjectGroup>& groups;
  const TreeInfo& info;
  const std::vector<std::string>& displays;
  const std::vector<ParsedStl>& parsed;
  const std::vector<int>& src_to_out;       // 源色槽 → 输出槽
  const std::vector<int>& model_color_slot;  // 资源 → 源色槽
  const std::vector<std::string>& item_tf;   // 逐组板心平移 transform 串
  const std::vector<int>& group_plate;       // 逐组生效盘（1 基）
  std::string filament_maps;                 // 输出槽 → 工具头（1 基）轮转串
  int plate_count = 1;
  size_t n = 0;               // 资源数（part id = 2+i，对象 id = 2+n+g）
  bool has_thumbnail = false;  // 源 Core 缩略图直迁（仅主盘写 thumbnail_file）
};

/**
 * Metadata/model_settings.config：逐对象 name/extruder/property + 逐 part
 * name/matrix/extruder/property/mesh_stat + 逐盘 plate 块（model_instance
 * 成员关系 = 盘归属权威）+ assemble 实例表。
 * @return XML 文本（缩进 2 空格/层，尾随换行）
 */
std::string build_model_settings_xml(const MsInputs& in) {
  pugi::xml_document doc;
  append_declaration(doc);
  pugi::xml_node config = doc.append_child("config");
  auto kv = [](pugi::xml_node parent, const std::string& key, const std::string& value) {
    pugi::xml_node m = parent.append_child("metadata");
    set_attr(m, "key", key);
    set_attr(m, "value", value);
  };
  for (size_t g = 0; g < in.groups.size(); ++g) {
    const ObjectGroup& grp = in.groups[g];
    std::string gname = grp.is_assembly ? in.info.groups[grp.asm_ix].name
                                         : in.displays[grp.model_ix];
    bool multi = grp.parts.size() > 1;
    int first_ext =
        in.src_to_out[static_cast<size_t>(in.model_color_slot[grp.parts[0].model_ix])] + 1;
    pugi::xml_node obj = config.append_child("object");
    set_attr(obj, "id", std::to_string(2 + in.n + g));
    kv(obj, "name", gname);
    kv(obj, "extruder", std::to_string(first_ext));
    for (auto it = grp.property.begin(); it != grp.property.end(); ++it)  // 对象级属性
      kv(obj, it.key(), it.value().get_ref<const std::string&>());
    for (const PartPlace& p : grp.parts) {
      size_t i = p.model_ix;
      int ext = in.src_to_out[static_cast<size_t>(in.model_color_slot[i])] + 1;  // 1 基（0=默认）
      pugi::xml_node part = obj.append_child("part");
      set_attr(part, "id", std::to_string(2 + i));
      part.append_attribute("subtype") = "normal_part";
      kv(part, "name", in.displays[i]);
      kv(part, "matrix", fmt_mat16(p.m));
      if (multi)  // 单 part 对象 part 级 extruder 加载时会被 Orca 擦除，不写
        kv(part, "extruder", std::to_string(ext));
      for (auto it = p.property.begin(); it != p.property.end(); ++it)  // 零件级属性
        kv(part, it.key(), it.value().get_ref<const std::string&>());
      pugi::xml_node stat = part.append_child("mesh_stat");
      stat.append_attribute("edges_fixed") = "0";
      set_attr(stat, "degenerate_facets", std::to_string(in.parsed[i].dropped_degenerate));
      stat.append_attribute("facets_removed") = "0";
      stat.append_attribute("facets_reversed") = "0";
      stat.append_attribute("backwards_edges") = "0";
    }
  }
  // 盘块逐盘写（plater_id 升序）；缩略图仅直迁源缩略图时写（模板空板预览
  // 不携带），多盘仅主盘（源图只有一张）
  for (int p = 1; p <= in.plate_count; ++p) {
    pugi::xml_node plate = config.append_child("plate");
    kv(plate, "plater_id", std::to_string(p));
    kv(plate, "plater_name", "");
    kv(plate, "locked", "false");
    kv(plate, "filament_map_mode", "Auto For Flush");
    kv(plate, "filament_maps", in.filament_maps);
    if (in.has_thumbnail && p == 1) kv(plate, "thumbnail_file", "Metadata/plate_1.png");
    for (size_t g = 0; g < in.groups.size(); ++g) {
      if (in.group_plate[g] != p) continue;
      pugi::xml_node mi = plate.append_child("model_instance");
      kv(mi, "object_id", std::to_string(2 + in.n + g));
      kv(mi, "instance_id", "0");
      kv(mi, "identify_id", std::to_string(g + 1));
    }
  }
  pugi::xml_node assemble = config.append_child("assemble");
  for (size_t g = 0; g < in.groups.size(); ++g) {
    pugi::xml_node it = assemble.append_child("assemble_item");
    set_attr(it, "object_id", std::to_string(2 + in.n + g));
    it.append_attribute("instance_id") = "0";
    set_attr(it, "transform", in.item_tf[g]);
    it.append_attribute("offset") = "0 0 0";
  }
  return to_xml(doc, "  ", true);
}

// ---- 包围盒与板心 -----------------------------------------------------------

struct BBox {
  double mn[3] = {0, 0, 0};
  double mx[3] = {0, 0, 0};
  bool empty = true;
  void extend(const double p[3]) {
    if (empty) {
      for (int k = 0; k < 3; ++k) mn[k] = mx[k] = p[k];
      empty = false;
      return;
    }
    for (int k = 0; k < 3; ++k) {
      if (p[k] < mn[k]) mn[k] = p[k];
      if (p[k] > mx[k]) mx[k] = p[k];
    }
  }
  void center(double out[3]) const {
    for (int k = 0; k < 3; ++k) out[k] = (mn[k] + mx[k]) / 2;
  }
};

// 模型局部包围盒（焊接后顶点）
BBox mesh_bbox(const Mesh& mesh) {
  BBox b;
  const float* p = mesh.pos.data();
  size_t nv = mesh.pos.size() / 3;
  for (size_t v = 0; v < nv; ++v, p += 3) {
    double d[3] = {p[0], p[1], p[2]};
    b.extend(d);
  }
  return b;
}

// 摆放后世界包围盒：局部包围盒 8 角点过 12 元素行向量变换
BBox placed_bbox(const BBox& local, const double m[12]) {
  BBox b;
  for (int c = 0; c < 8; ++c) {
    double p[3] = {c & 1 ? local.mx[0] : local.mn[0],
                   c & 2 ? local.mx[1] : local.mn[1],
                   c & 4 ? local.mx[2] : local.mn[2]};
    double w[3];
    for (int j = 0; j < 3; ++j) w[j] = p[0] * m[j] + p[1] * m[3 + j] + p[2] * m[6 + j] + m[9 + j];
    b.extend(w);
  }
  return b;
}

// printable_area（["0.5x1", ...] 或 "0.5x1|..." 形）→ 板包围盒 + 中心（多盘
// 虚拟盘网格间距取床尺寸）；解析失败置 ok=false（bb/center 不写
void plate_area_of(const Json& cfg, double bb[4], double center[2], bool& ok) {
  ok = false;
  const Json* pa = jget(cfg, "printable_area");
  if (!pa) return;
  std::vector<std::string> pts;
  if (pa->is_array()) {
    for (const Json& v : *pa)
      if (v.is_string()) pts.push_back(v.get_ref<const std::string&>());
  } else if (pa->is_string()) {
    std::string s = pa->get_ref<const std::string&>();
    size_t start = 0;
    while (start <= s.size()) {
      size_t bar = s.find('|', start);
      pts.push_back(s.substr(start, bar == std::string::npos ? bar : bar - start));
      if (bar == std::string::npos) break;
      start = bar + 1;
    }
  }
  BBox b;
  for (const std::string& pt : pts) {
    size_t sep = pt.find_first_of("xX,");
    if (sep == std::string::npos) continue;
    try {
      double p[2] = {std::stod(pt.substr(0, sep)), std::stod(pt.substr(sep + 1))};
      b.extend(p);
    } catch (const std::exception&) {
      return;  // 坏条目 → 整体视为不可解析
    }
  }
  if (b.empty) return;
  bb[0] = b.mn[0];
  bb[1] = b.mn[1];
  bb[2] = b.mx[0];
  bb[3] = b.mx[1];
  double c[3];
  b.center(c);
  center[0] = c[0];
  center[1] = c[1];
  ok = true;
}

}  // namespace

// ---- settings 解析（manifest settings 与内存网格/glb options 共用）------------

namespace {

// 白名单 type → 校验规则分派（Orca PrintConfig type 面；未知 type 走 coString
// 规则——任意字符串）
bool is_vector_type(const std::string& t) {
  return t == "coFloats" || t == "coInts" || t == "coStrings" || t == "coBools" ||
         t == "coPercents" || t == "coFloatsOrPercents" || t == "coEnums";
}

bool is_numeric_type(const std::string& t) {
  return t == "coFloat" || t == "coInt" || t == "coPercent" || t == "coFloatOrPercent";
}

// 单标量按 type 只检不归一（path = 错误文案路径，如 "settings.wall_loops"）：
// 内核要求输入已是落盘形态（Orca 预设文件 JSON 面——全字符串），数字/布尔
// 等 JSON 形态由调用方自行转换后再传入。向量型在此映射到元素标量型
//（coFloats→coFloat 数值校验、coBools→coBool 等）——数组逐元素与向量键的
// 标量直通共用同一规则面；coEnums 表内无 enum_values，按 coString 兜底。
Result<Json> validate_scalar(const Json& v, const OverrideField& f,
                             const std::string& path) {
  std::string t = f.type;
  if (t == "coFloats") t = "coFloat";
  else if (t == "coInts") t = "coInt";
  else if (t == "coPercents") t = "coPercent";
  else if (t == "coFloatsOrPercents") t = "coFloatOrPercent";
  else if (t == "coBools") t = "coBool";
  else if (t == "coEnums") t = "coString";
  if (!v.is_string()) return bad(path, "必须是字符串（内核只检不归一，须传落盘形态）");
  const std::string& s = v.get_ref<const std::string&>();
  if (t == "coBool") {
    if (s == "0" || s == "1") return v;
    return bad(path, "必须是 \"0\" 或 \"1\"");
  }
  if (t == "coEnum" && !f.enum_values.empty()) {
    if (std::find(f.enum_values.begin(), f.enum_values.end(), s) != f.enum_values.end())
      return v;
    return bad(path, "必须是以下值之一: " + join(", ", f.enum_values));
  }
  if (is_numeric_type(t)) {
    // 百分比原形 "80%" 合法（values_differ 剥 % 比数值，与链值同形），但须可
    // 解析（py_num_percent 剥尾 % 后 strtod，先例 presets.cpp）
    if (presets::py_num_percent(v).has_value()) return v;
    return bad(path, "不是合法数值: " + s);
  }
  return v;  // coString 及未知 type：任意字符串（含空串）
}

}  // namespace

// 表驱动单键解析：键在表 → 按表内 role/type 只检不归一分派；不在表 →
// 「未知字段」。settings（manifest/内存网格/glb options）与 3mf 两条路径
//（generic 组装/迁移）共用同一函数同表同文案——键域/槽位/规则全在表，
// 唯一代码特例键 = space_info（平台溯源块，见 parse_space_info）。
Result<SettingsField> parse_settings_field(const std::string& key, const Json& v) {
  const std::string path = "settings." + key;
  Result<std::optional<OverrideField>> field = override_field(key);
  if (!field) return fail(field.error());  // Io：白名单表缺失/损坏
  if (!field.value().has_value())
    return bad("settings", "未知字段 " + key);  // 与 reject_unknown 同文案
  const OverrideField& f = *field.value();
  if (!f.role.empty()) {  // 槽位键（表内 role 标去向：预设档案名槽）
    if (!v.is_string() || v.get_ref<const std::string&>().empty())
      return bad(path, "必须是非空字符串");
    return SettingsField{f.role, v};
  }
  if (is_vector_type(f.type) && v.is_array()) {
    if (v.empty()) return bad(path, "数组不能为空");
    for (size_t i = 0; i < v.size(); ++i) {  // 逐元素按元素型校验，原样透传
      Result<Json> e = validate_scalar(v[i], f, path + "[" + std::to_string(i) + "]");
      if (!e) return fail(e.error());
    }
    return SettingsField{std::string(), v};
  }
  // 向量型给标量 = 单值直通（预设同形态）；标量型按 type 校验——均原样透传
  Result<Json> s = validate_scalar(v, f, path);
  if (!s) return fail(s.error());
  return SettingsField{std::string(), v};
}

// 节点属性单键校验（TreeNode.property 的表级叶）：与 parse_settings_field
// 同表同规则，另拒三类——保留键 extruder（挤出机由模型颜色派生）、槽位键
// （工程全局量）、向量键数组形态（逐节点属性仅标量）。
Result<void> parse_node_property(const std::string& key, const Json& v,
                               const std::string& path) {
  if (key == "extruder")
    return bad(path, "extruder 由模型颜色派生（颜色去重→耗材槽→工具头），不支持逐节点设置");
  Result<std::optional<OverrideField>> field = override_field(key);
  if (!field) return fail(field.error());  // Io：白名单表缺失/损坏
  if (!field.value().has_value()) return bad(path, "未知字段 " + key);
  const OverrideField& f = *field.value();
  if (!f.role.empty())
    return bad(path, "槽位键 " + key + "（" + f.role + "）是工程全局量，不支持逐节点设置");
  if (v.is_array())
    return bad(path, "暂不支持向量键（数组形态）——逐节点属性仅标量字符串");
  if (!v.is_string()) return bad(path, "必须是字符串（内核只检不归一，须传落盘形态）");
  Result<Json> s = validate_scalar(v, f, path);
  if (!s) return fail(s.error());
  return {};
}

// space_info 溯源块解析（settings 唯一非工艺特例键）：三键结构校验后整块
// 透传（extendInfo 内容任意）——给定（含空对象）→ 组装落包
// Metadata/space_info.json。
Result<Json> parse_space_info(const Json& si) {
  if (!si.is_object()) return bad("settings.space_info", "必须是对象");
  if (Result<void> ok = reject_unknown(
          si, {"project_id", "export_id", "extendInfo"}, "settings.space_info");
      !ok)
    return fail(ok.error());
  if (si.contains("project_id") && !si.at("project_id").is_string())
    return bad("settings.space_info.project_id", "必须是字符串");
  if (si.contains("export_id") && !si.at("export_id").is_string())
    return bad("settings.space_info.export_id", "必须是字符串");
  if (si.contains("extendInfo") && !si.at("extendInfo").is_object())
    return bad("settings.space_info.extendInfo", "必须是对象");
  return si;
}

Result<Settings> parse_settings(const Json& sj) {
  Settings s;
  for (auto it = sj.begin(); it != sj.end(); ++it) {
    if (it.key() == "space_info") {  // 平台溯源块：非工艺键，解析后整块透传
      Result<Json> si = parse_space_info(*it);
      if (!si) return fail(si.error());
      s.space_info = std::move(si.value());
      continue;
    }
    Result<SettingsField> f = parse_settings_field(it.key(), *it);
    if (!f) return fail(f.error());
    const std::string& role = f.value().role;
    if (role.empty()) {  // 直写工艺键（见 assemble 覆盖段）
      s.overrides[it.key()] = std::move(f.value().value);
    } else if (role == "nozzle") {
      s.nozzle = f.value().value.get_ref<const std::string&>();
    } else if (role == "filament_preset") {
      s.filament_preset = f.value().value.get_ref<const std::string&>();
    } else if (role == "process_preset") {
      s.process_preset = f.value().value.get_ref<const std::string&>();
    } else {  // 表内出现了代码不识的槽位名 = 表与代码版本错配
      return bad("settings." + it.key(), "未知槽位 " + role);
    }
  }
  return s;
}

// OPC 骨架常量：[Content_Types].xml 字节同模板对应条目（Default 声明含未
// 携带的 png/gcode 亦无害——OPC 允许未引用的扩展声明，Orca 回存缩略图时
// 直接可用）；根 .rels 仅取 3dmodel 主关系，无尾随换行（对齐模板书写风格）。
constexpr const char* kContentTypesXml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
    " <Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package."
    "relationships+xml\"/>\n"
    " <Default Extension=\"model\" ContentType=\"application/vnd.ms-package."
    "3dmanufacturing-3dmodel+xml\"/>\n"
    " <Default Extension=\"png\" ContentType=\"image/png\"/>\n"
    " <Default Extension=\"gcode\" ContentType=\"text/x.gcode\"/>\n"
    "</Types>";
constexpr const char* kRootRelsXml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
    " <Relationship Target=\"/3D/3dmodel.model\" Id=\"rel-1\" Type=\"http://schemas."
    "microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n"
    "</Relationships>";

// ---- 组装核心（步骤 3-9，manifest 路径与内存网格路径共用）---------------------

Result<Json> assemble(const Scene& sc, const std::string& out,
                      const std::function<Result<ParsedStl>(size_t i)>& load_mesh,
                      const std::string& source_path, std::vector<uint8_t>* out_buf,
                      const std::string& template_path, const std::string& rules_path) {
  std::vector<std::string> warnings;
  Result<TreeInfo> info_r = check_scene(sc, warnings);
  if (!info_r) return fail(info_r.error());
  TreeInfo info = std::move(info_r.value());

  // 3. settings 解析（喷嘴/工艺/耗材/层高；首次触资产，未 init → ErrKind::Init）
  Result<ResolvedSettings> res_r = resolve_settings(sc.settings, warnings);
  if (!res_r) return fail(res_r.error());
  ResolvedSettings res = std::move(res_r.value());

  // 3.5 逐节点属性校验（表级叶 parse_node_property；GLB/通用 3MF 恒空直过）
  std::function<Result<void>(const TreeNode&, const std::string&)> check_node =
      [&](const TreeNode& n, const std::string& where) -> Result<void> {
    for (auto it = n.property.begin(); it != n.property.end(); ++it) {
      Result<void> v = parse_node_property(it.key(), *it, where + ".property." + it.key());
      if (!v) return fail(v.error());
    }
    for (size_t j = 0; j < n.children.size(); ++j) {
      Result<void> v = check_node(n.children[j], where + ".children[" + std::to_string(j) + "]");
      if (!v) return fail(v.error());
    }
    return {};
  };
  for (size_t i = 0; i < sc.nodes.size(); ++i) {
    Result<void> v = check_node(sc.nodes[i], "nodes[" + std::to_string(i) + "]");
    if (!v) return fail(v.error());
  }

  // 4. 模板 + 规则装载（复用模板生成器/预设读取器的资产面；template_path/
  //    rules_path 空 = 内置默认——stl/mesh 前端产物不变，通用 3MF 路径透传）
  Result<tgen::LoadedTemplate> tmpl_r = tgen::load_template(
      template_path.empty() ? std::nullopt : std::optional<std::string>(template_path));
  if (!tmpl_r) return fail(tmpl_r.error());
  Json template_cfg = std::move(tmpl_r.value().cfg);  // 仅取配置基线，zip 条目零直携
  int template_m = 0;
  if (const Json* colors = jget(template_cfg, "filament_colour")) {
    if (colors->is_array()) template_m = static_cast<int>(colors->size());
    else template_m = 1;
  }
  Result<Rules> rules_r = load_rules(rules_path);
  if (!rules_r) return fail(rules_r.error());
  Rules rules = std::move(rules_r.value());

  // 5. project_settings 组装（顺序对齐迁移 convert()：模板 → 机型链 → 工艺链
  //    → 层高覆盖 → 工艺键平铺覆盖 → 耗材段 → different_settings_to_system 重建）
  Json out_cfg = template_cfg;
  mpres::apply_machine_overlay(out_cfg, res.machine);
  ppres::apply_process_overlay(out_cfg, *res.process);
  out_cfg["layer_height"] = kChainLayerHeight;  // 链默认基线，就地覆盖保持键位
  Json base_cfg = out_cfg;  // 基线快照 = 覆盖前（write_diff 的 override 分支比 out vs base，见 process_diff_keys）
  // 工艺键平铺覆盖（settings 里无 role 的键，layer_height 亦是）：逐键直写——不走
  // overlay_chain（那跳过模板 cfg 缺失键，白名单有键不在模板）；白名单 ∩ 耗材
  // 段键 = ∅，后段先清后写不吞覆盖键。map 键序确定 → 产物/报告可复现。
  std::vector<std::string> override_keys;
  Json events = Json::array();
  for (const auto& kv : sc.settings.overrides) {
    out_cfg[kv.first] = kv.second;
    override_keys.push_back(kv.first);
    events.push_back(Json{{"stage", "overrides"}, {"key", kv.first}, {"to", kv.second}});
  }

  // 耗材计划：模型色精确去重（首见序）→ align_count（>目标槽数时贪心聚色 +
  // 强制合并，阈值取规则表；N ≤ M 直通 1:1）。目标 = max_colors（GLB 前端的
  // 颜色上限，缺省 32）或模板槽数（其余前端——行为不变）
  std::vector<std::string> distinct_colors;                  // 首见序（大写 #RRGGBB）
  std::vector<int> model_color_slot(sc.assets.size(), 0);
  for (size_t i = 0; i < sc.assets.size(); ++i) {
    std::string color = fil::normalize_color(sc.assets[i].color);
    size_t slot = std::find(distinct_colors.begin(), distinct_colors.end(), color) -
                  distinct_colors.begin();
    if (slot == distinct_colors.size()) distinct_colors.push_back(color);
    model_color_slot[i] = static_cast<int>(slot);
  }
  std::vector<fil::SourceSlot> slots;
  slots.reserve(distinct_colors.size());
  for (size_t k = 0; k < distinct_colors.size(); ++k)
    slots.push_back(fil::SourceSlot{static_cast<int>(k), "PLA", "PLA", "PLA", distinct_colors[k]});
  const int target_m = sc.max_colors > 0 ? sc.max_colors : template_m;
  fil::FilamentPlan plan = fil::align_count(slots, target_m, rules.cluster_max_delta_e);
  std::vector<int> src_to_out(plan.slots.size() > 0 ? slots.size() : 0, 0);
  for (size_t o = 0; o < plan.groups.size(); ++o)
    for (int s : plan.groups[o]) src_to_out[static_cast<size_t>(s)] = static_cast<int>(o);

  std::vector<std::string> preset_ids(plan.out_count, res.filament_id);
  if (Result<void> applied = fil::apply_filaments(out_cfg, plan, &preset_ids, rules,
                                                  template_cfg, res.machine.id,
                                                  Json::object(), &warnings, events);
      !applied)
    return fail(applied.error());
  Json diff = cmod::write_diff_to_system(out_cfg, res.process->id, res.machine.id, preset_ids,
                                         base_cfg, CraftPlan{}, events, override_keys);

  // 6. 逐资源解析几何 → 对象文件 XML（逐文件释放缓冲与焊接表）
  const size_t n = sc.assets.size();
  std::map<std::string, int> stem_used;
  std::vector<std::string> stems(n), displays(n), obj_xml(n);
  std::vector<ParsedStl> parsed(n);
  Json models_rep = Json::array();
  long long total_triangles = 0;
  for (size_t i = 0; i < n; ++i) {
    const AssetEntry& mo = sc.assets[i];
    Result<ParsedStl> mesh_r = load_mesh(i);  // 几何源注入：STL 文件 / 内存网格
    if (!mesh_r) return fail(mesh_r.error());
    parsed[i] = std::move(mesh_r.value());

    displays[i] = display_name_of(mo.name);
    stems[i] = stem_of(displays[i], stem_used);
    obj_xml[i] = build_object_xml(mo, parsed[i], sc.unit, 2 + i);
    total_triangles += static_cast<long long>(parsed[i].mesh.idx.size() / 3);
  }

  // 7. 对象组展开 + 板心重定位 + 主文档 + rels + model_settings
  std::vector<ObjectGroup> groups = expand_scene(sc, info);

  // 摆放重定位：各盘组的世界包围盒中心 → 所在盘区域中心（仅 XY，语义同
  // Orca 切机 center_plate / 迁移管道几何重定位；Z 不动）。多盘 = Orca 虚拟
  // 盘网格（列 +X、行 -Y、间距 = 床尺寸 × 1.2，同 geo::kPlateGapRatio）；
  // 全组在盘 1（未设 plate）时退化为原全局单 shift —— 产物逐字节不变
  std::vector<int> group_plate(groups.size(), 1);
  int plate_count = 1;
  for (size_t g = 0; g < groups.size(); ++g) {
    int p = groups[g].is_assembly ? info.groups[groups[g].asm_ix].plate
                                  : info.top_plate[groups[g].model_ix];
    group_plate[g] = p > 0 ? p : 1;
    plate_count = std::max(plate_count, group_plate[g]);
  }
  BBox all;
  std::vector<BBox> plate_all(plate_count);  // 各盘组包围盒（与 all 同序累积）
  for (size_t g = 0; g < groups.size(); ++g) {
    BBox& u = plate_all[group_plate[g] - 1];
    for (const PartPlace& p : groups[g].parts) {
      BBox w = placed_bbox(mesh_bbox(parsed[p.model_ix].mesh), p.m);
      for (int c = 0; c < 8; ++c) {
        double pt[3] = {c & 1 ? w.mx[0] : w.mn[0], c & 2 ? w.mx[1] : w.mn[1],
                        c & 4 ? w.mx[2] : w.mn[2]};
        all.extend(pt);
        u.extend(pt);
      }
    }
  }
  double shift[3] = {0, 0, 0};
  bool plate_ok = false;
  double plate_c[2] = {0, 0};
  double bed_bb[4] = {0, 0, 0, 0};
  plate_area_of(out_cfg, bed_bb, plate_c, plate_ok);
  // 各盘区域中心相对主盘中心的偏移（虚拟盘网格，多盘才非零）
  std::vector<double> plate_dx(plate_count, 0.0), plate_dy(plate_count, 0.0);
  if (plate_ok && plate_count > 1) {
    long long cols = std::max(1LL, static_cast<long long>(std::ceil(
                                       std::sqrt(static_cast<double>(plate_count)))));
    double pitch_w = (bed_bb[2] - bed_bb[0]) * 1.2;  // 间距系数同 geo::kPlateGapRatio
    double pitch_h = (bed_bb[3] - bed_bb[1]) * 1.2;
    for (int p = 1; p <= plate_count; ++p) {
      plate_dx[p - 1] = ((p - 1) % cols) * pitch_w;
      plate_dy[p - 1] = -((p - 1) / cols) * pitch_h;  // 行沿 -Y（PartPlate 网格）
    }
  }
  std::vector<std::array<double, 3>> shift_of(plate_count, {0.0, 0.0, 0.0});
  if (!plate_ok) {
    warnings.push_back("project_settings.printable_area 缺失或不可解析，跳过板心重定位");
  } else {
    for (int p = 1; p <= plate_count; ++p) {
      if (plate_all[p - 1].empty) continue;
      double c[3];
      plate_all[p - 1].center(c);
      // 偏移为零不加（x + 0.0 会翻 -0.0 符号位，单盘须与旧算式逐位一致）
      double sx = plate_c[0] - c[0], sy = plate_c[1] - c[1];
      if (plate_dx[p - 1] != 0.0) sx += plate_dx[p - 1];
      if (plate_dy[p - 1] != 0.0) sy += plate_dy[p - 1];
      shift_of[p - 1] = {sx, sy, 0.0};
    }
  }
  shift[0] = shift_of[0][0];
  shift[1] = shift_of[0][1];
  shift[2] = shift_of[0][2];
  std::vector<std::string> item_tf(groups.size());
  for (size_t g = 0; g < groups.size(); ++g) {
    double item_m[12];
    std::memcpy(item_m, kIdent12, sizeof item_m);
    const std::array<double, 3>& sh = shift_of[group_plate[g] - 1];
    item_m[9] = sh[0];
    item_m[10] = sh[1];
    item_m[11] = sh[2];
    item_tf[g] = fmt12(item_m);
  }

  std::string main_xml = build_main_xml(sc, groups, info, stems, displays, item_tf, n);
  std::string rels_xml = build_rels_xml(stems);

  // 工具头数取机型链 nozzle_diameter 数组长（与 remap_model_settings 同源），
  // filament_maps = 输出槽 → 工具头（1 基）轮转
  int toolheads = 4;
  {
    const Json* nd = jget(res.machine.config, "nozzle_diameter");
    if (!(nd && nd->is_array() && !nd->empty())) nd = jget(template_cfg, "nozzle_diameter");
    if (nd && nd->is_array() && !nd->empty()) toolheads = static_cast<int>(nd->size());
  }
  std::string filament_maps;
  for (int i = 0; i < plan.out_count; ++i) {
    if (i) filament_maps += ' ';
    filament_maps += std::to_string((i % toolheads) + 1);
  }

  // 多盘：wipe_tower_x/y 为按盘数组（迁移管道同语义），模板单元素复制到盘数
  if (plate_count > 1) {
    for (const char* k : {"wipe_tower_x", "wipe_tower_y"}) {
      if (!out_cfg.contains(k)) continue;
      Json& wt = out_cfg.at(k);
      if (wt.is_array() && !wt.empty()) {
        Json first = wt.at(0);
        Json arr = Json::array();
        for (int p = 0; p < plate_count; ++p) arr.push_back(first);
        wt = std::move(arr);
      }
    }
  }
  std::string ms_xml = build_model_settings_xml(MsInputs{
      groups, info, displays, parsed, src_to_out, model_color_slot, item_tf, group_plate,
      std::move(filament_maps), plate_count, n, !sc.plate_thumbnail_png.empty()});

  // 8. 打包（固定条目序；OPC 骨架为生成常量，模板 zip 条目零直携）；
  //    out_buf 非空 = 内存输出版（pack 进 buffer，不落盘——wasm 等无文件系统宿主）
  ThreemfDoc doc;
  doc.set_text("[Content_Types].xml", kContentTypesXml);
  // 源缩略图直迁（通用 3MF 路径；stl/mesh 恒空不携带——Orca 保存/切片时
  // 自行再生成）；条目位对齐模板布局（骨架 → 缩略图 → 3D → 元数据）
  if (!sc.plate_thumbnail_png.empty())
    doc.set_text("Metadata/plate_1.png", sc.plate_thumbnail_png);
  doc.set_text(MODEL, std::move(main_xml));
  doc.set_text("3D/_rels/3dmodel.model.rels", std::move(rels_xml));
  for (size_t i = 0; i < n; ++i)
    doc.set_text("3D/Objects/" + stems[i] + ".model", std::move(obj_xml[i]));
  doc.set_json(PROJECT_SETTINGS, out_cfg);
  doc.set_text(MODEL_SETTINGS, std::move(ms_xml));
  // 平台溯源块：给定（含空对象）才携带，条目位对齐模板 Metadata 区段末
  if (sc.settings.space_info) doc.set_json(SPACE_INFO, *sc.settings.space_info);
  doc.set_text("_rels/.rels", kRootRelsXml);
  if (out_buf) {  // 内存输出版：与落盘同一 pack 产物（ThreemfDoc::save = pack + 写文件）
    Result<std::vector<uint8_t>> packed = doc.pack();
    if (!packed) return fail(packed.error());
    *out_buf = std::move(packed.value());
  } else if (Result<void> saved = doc.save(out); !saved) return fail(saved.error());

  // 9. 报告
  Json rep = Json::object();
  if (!source_path.empty()) rep["source"] = source_path;  // 源键名对齐 glb/generic
  rep["output"] = out_buf ? "<memory>" : out;
  rep["unit"] = sc.unit;
  {
    Json sj = Json::object();
    sj["nozzle"] = res.machine.nozzle;
    sj["machine_id"] = res.machine.id;
    sj["filament_preset"] = res.filament_id;
    sj["process_preset"] = res.process->id;
    sj["layer_height"] = kChainLayerHeight;  // 基线回显
    // 工艺键平铺回显（校验后原样；用户给了 layer_height 时在此覆盖基线值）
    for (const auto& kv : sc.settings.overrides) sj[kv.first] = kv.second;
    rep["settings"] = std::move(sj);
  }
  std::vector<int> instance_count(n, 0);
  for (const ObjectGroup& g : groups)
    for (const PartPlace& p : g.parts) ++instance_count[p.model_ix];
  for (size_t i = 0; i < n; ++i) {
    Json row = Json::object();
    row["name"] = sc.assets[i].name;
    if (!source_path.empty()) {  // STL 文件专属事实，内存网格路径无此二键
      row["binary"] = parsed[i].binary;
      row["bytes"] = parsed[i].bytes;
    }
    row["triangles"] = parsed[i].mesh.idx.size() / 3;
    row["vertices"] = parsed[i].mesh.pos.size() / 3;
    row["dropped_degenerate"] = parsed[i].dropped_degenerate;
    row["object_id"] = static_cast<int>(2 + i);
    row["object_name"] = displays[i];
    row["extruder"] = src_to_out[static_cast<size_t>(model_color_slot[i])];
    row["file"] = "3D/Objects/" + stems[i] + ".model";
    row["instances"] = instance_count[i];
    models_rep.push_back(std::move(row));
  }
  rep["models"] = std::move(models_rep);
  if (!info.groups.empty()) {
    // 存在组即发组名序（先序，含嵌套）；平铺请求不发（旧契约不变）
    Json asms = Json::array();
    for (const TreeInfo::GroupSlot& g : info.groups) asms.push_back(g.name);
    rep["assemblies"] = std::move(asms);
  }
  {  // 板上对象（容器/独立）与 part 归属；extruder 为 1 基（0=默认）
    Json objs = Json::array();
    for (size_t g = 0; g < groups.size(); ++g) {
      const ObjectGroup& grp = groups[g];
      Json row = Json::object();
      row["object_id"] = static_cast<int>(2 + n + g);
      row["kind"] = grp.is_assembly ? "assembly" : "model";
      row["name"] = grp.is_assembly ? info.groups[grp.asm_ix].name
                                    : displays[grp.model_ix];
      if (plate_count > 1) row["plate"] = group_plate[g];  // 多盘才回显（旧形状零变化）
      if (!grp.property.empty()) row["property"] = grp.property;  // 对象级属性（非空才发）
      Json parts = Json::array();
      for (const PartPlace& p : grp.parts) {
        Json pr = Json::object();
        pr["model"] = sc.assets[p.model_ix].name;
        pr["part_id"] = static_cast<int>(2 + p.model_ix);
        pr["instance_id"] = p.instance_id;
        pr["extruder"] =
            src_to_out[static_cast<size_t>(model_color_slot[p.model_ix])] + 1;
        if (!p.property.empty()) pr["property"] = p.property;  // 零件级属性（非空才发）
        parts.push_back(std::move(pr));
      }
      row["parts"] = std::move(parts);
      objs.push_back(std::move(row));
    }
    rep["objects"] = std::move(objs);
  }
  {  // 板心重定位（对象组包围盒中心 → printable_area 中心，仅 XY）
    Json pl = Json::object();
    if (plate_ok) {
      pl["plate_center"] = Json::array({plate_c[0], plate_c[1]});
    } else {
      pl["plate_center"] = nullptr;
    }
    if (!all.empty) {
      double c[3];
      all.center(c);
      pl["group_center"] = Json::array({c[0], c[1]});
    } else {
      pl["group_center"] = nullptr;
    }
    pl["shift"] = Json::array({shift[0], shift[1], shift[2]});
    if (plate_count > 1) {  // 各盘明细（既有三键沿旧语义 = 主盘/盘 1）
      Json plates_rep = Json::array();
      for (int p = 1; p <= plate_count; ++p) {
        Json prow = Json::object();
        prow["plate"] = p;
        if (plate_ok)
          prow["center"] =
              Json::array({plate_c[0] + plate_dx[p - 1], plate_c[1] + plate_dy[p - 1]});
        else
          prow["center"] = nullptr;
        const BBox& u = plate_all[p - 1];
        if (!u.empty) {
          double c[3];
          u.center(c);
          prow["group_center"] = Json::array({c[0], c[1]});
          prow["shift"] = Json::array(
              {shift_of[p - 1][0], shift_of[p - 1][1], shift_of[p - 1][2]});
        } else {
          prow["group_center"] = nullptr;
          prow["shift"] = Json::array({0.0, 0.0, 0.0});
        }
        Json pobjs = Json::array();
        for (size_t g = 0; g < groups.size(); ++g)
          if (group_plate[g] == p) pobjs.push_back(static_cast<int>(2 + n + g));
        prow["objects"] = std::move(pobjs);
        plates_rep.push_back(std::move(prow));
      }
      pl["plates"] = std::move(plates_rep);
    }
    rep["placement"] = std::move(pl);
  }
  {
    Json slots_rep = Json::array();
    for (size_t o = 0; o < plan.slots.size(); ++o) {
      Json srow = Json::object();
      srow["output_slot"] = static_cast<int>(o);
      srow["color"] = plan.slots[o].color;
      srow["preset"] = preset_ids[o];
      Json mids = Json::array();
      for (size_t i = 0; i < n; ++i)
        if (src_to_out[static_cast<size_t>(model_color_slot[i])] == static_cast<int>(o))
          mids.push_back(sc.assets[i].name);
      srow["models"] = std::move(mids);
      Json srcs = Json::array();
      for (int s : plan.groups[o]) srcs.push_back(s);
      srow["source_indices"] = std::move(srcs);
      slots_rep.push_back(std::move(srow));
    }
    rep["filament_slots"] = std::move(slots_rep);
  }
  {
    Json ca = Json::object();
    ca["n_source"] = static_cast<int>(distinct_colors.size());
    ca["m_template"] = target_m;  // 有效对齐目标（模板槽数；GLB = max_colors）
    ca["k_out"] = plan.out_count;
    ca["status"] = plan.status;
    ca["forced"] = plan.forced;
    ca["merges"] = plan.merges;
    rep["count_align"] = std::move(ca);
  }
  rep["total_triangles"] = total_triangles;
  rep["diff_to_system"] = std::move(diff);
  rep["events"] = std::move(events);
  Json warns = Json::array();
  for (const std::string& w : warnings) warns.push_back(w);
  rep["warnings"] = std::move(warns);
  return rep;
}

}  // namespace u1c::conv::detail
