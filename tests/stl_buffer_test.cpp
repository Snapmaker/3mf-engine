// stl_to_3mf_buffer 内存字节输出版对照（无框架 assert 式，风格同
// mesh_buffer_test）：
//   1. 单件 binary STL：buffer 合法（写盘后 ThreemfDoc::load 可开、关键条目
//      齐）+ 报告形态（output = "<memory>"、无 manifest 键、models 行无
//      binary/bytes——内存模式契约、平铺不发 assemblies 键）；
//   2. ASCII STL 同几何：与 binary 版产物条目级逐字节一致（探测两路都走
//      通、焊接结果相同）；
//   3. 确定性：同请求跨调用条目字节恒等（p:UUID 由请求内容派生）；
//   4. 多件多盘（nodes 顶层叶 plate，语义同 manifest）：objects[].plate、
//      placement.plates 明细（盘 2 中心 = 板心 + 床宽×1.2）、model_settings
//      两 <plate> 块；
//   5. 默认名/默认色（空 → stl_<i+1> / #808080）；
//   6. 退化三角形过滤计数（dropped_degenerate，语义同 STL 文件路径）；
//   7. 负例：assets 空 / 名字非法 / 重名 / 坏色 / 盘号连续性（单件 ≥2 与
//      1+3 跳号两形态，nodes plate）/ 坏 STL 字节（空、非 solid 头、无顶
//      点）→ Parse / options 非对象 / 未知键（与 manifest settings 同表同
//      文案）/ 未知单位；
//   8. nodes 装配面（语义同 mesh_to_3mf）：组/transform/盘号/实例复用 +
//      未引用 stl 独立上板 + 与文件版 stl_to_3mf 的等价 manifest 对拍；
//   9. nodes property（语义同 mesh_to_3mf）：组 = 对象级、组内叶 = 零件级、
//      顶层独立叶 = 对象级——报告回显 + model_settings <object>/<part> 块行 +
//      文件版清单对拍 + 嵌套组告警 + 错误面。
//   10. settings.space_info 溯源块（options 唯一非工艺特例键）：给定 →
//       Metadata/space_info.json 条目位与内容（extendInfo 整块透传）；未设
//       无条目；错误面（非对象/未知键/非串）。
//     （p:UUID 掩码后条目级一致——seed 名不带 .stl，口径同 stl_e2e §15）+
//      nodes 侧负例（空节点/索引越界/叶带名/组名撞名/重复顶层引用/负盘号）。
// 用法：u1c_stl_tests，资产根默认取 exe/../..（= 仓库根）。
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "base/threemf.h"
#include "u1c/converters.hpp"  // u1c::conv::stl_to_3mf_buffer/StlRequest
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

// 轴对齐立方体的三角形面（与 mesh_buffer_test 的 push_box 同拓扑；本测试以
// STL 面表达——每三角形 3 顶点独立写出，焊接后同为 8 顶点 12 三角形）
struct Tri {
  float v[3][3];
};

std::vector<Tri> box_tris(float size, float ox, float oy, float oz) {
  const float h = size / 2;
  const float c[8][3] = {{-h, -h, -h}, {+h, -h, -h}, {+h, +h, -h}, {-h, +h, -h},
                         {-h, -h, +h}, {+h, -h, +h}, {+h, +h, +h}, {-h, +h, +h}};
  const int t[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
                        {0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5},
                        {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};
  std::vector<Tri> out;
  for (const auto& f : t) {
    Tri tri;
    for (int k = 0; k < 3; ++k) {
      tri.v[k][0] = ox + c[f[k]][0];
      tri.v[k][1] = oy + c[f[k]][1];
      tri.v[k][2] = oz + c[f[k]][2];
    }
    out.push_back(tri);
  }
  return out;
}

// binary STL：80B 头（零填充）+ uint32 三角数 + 每三角形 50B（12B 法向零 +
// 3×12B float 顶点 + 2B attr）
std::vector<uint8_t> make_binary_stl(const std::vector<Tri>& tris) {
  std::vector<uint8_t> b(84 + 50 * tris.size());
  uint32_t n = static_cast<uint32_t>(tris.size());
  std::memcpy(b.data() + 80, &n, 4);
  uint8_t* rec = b.data() + 84;
  for (const Tri& t : tris) {
    for (int k = 0; k < 3; ++k) std::memcpy(rec + 12 + k * 12, t.v[k], 12);
    rec += 50;
  }
  return b;
}

// ASCII STL：solid/facet normal/outer loop/vertex×3/endloop/endfacet（顶点
// %.9g——float 可精确往返，与 binary 同几何焊接结果一致的前提）
std::vector<uint8_t> make_ascii_stl(const std::vector<Tri>& tris) {
  std::string s = "solid part\n";
  char line[128];
  for (const Tri& t : tris) {
    s += " facet normal 0 0 0\n  outer loop\n";
    for (int k = 0; k < 3; ++k) {
      std::snprintf(line, sizeof line, "   vertex %.9g %.9g %.9g\n", t.v[k][0], t.v[k][1],
                    t.v[k][2]);
      s += line;
    }
    s += "  endloop\n endfacet\n";
  }
  s += "endsolid part\n";
  return std::vector<uint8_t>(s.begin(), s.end());
}

// 两档案条目级相等（名字序 + 每条字节；整文件比较会被 zip 秒级时间戳干扰）
bool same_entries(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first || a.entries[i].second != b.entries[i].second)
      return false;
  return true;
}

// p:UUID 属性值掩码（nodes 前端 seed 名不带 .stl，与等价 manifest 产物仅
// p:UUID 属性值不同——对拍口径同 stl_e2e.py §15 的 mesh 对拍）
std::string mask_uuid(const std::string& s) {
  static const std::string key = "p:UUID=\"";
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    if (s.compare(i, key.size(), key) == 0) {
      out += key;
      out += "X\"";
      i += key.size();
      while (i < s.size() && s[i] != '"') ++i;
      if (i < s.size()) ++i;
    } else {
      out += s[i++];
    }
  }
  return out;
}

// 同 same_entries，条目字节先过 p:UUID 掩码
bool same_entries_masked(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first ||
        mask_uuid(a.entries[i].second) != mask_uuid(b.entries[i].second))
      return false;
  return true;
}

// buffer 产物写盘后装载（条目比较/合法性检查都经 ThreemfDoc::load）
u1c::Result<u1c::ThreemfDoc> load_buffer(const std::string& path,
                                         const std::vector<uint8_t>& bytes) {
  if (!u1c::fsio::write_file(
          path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
    return u1c::fail(u1c::ErrKind::Io, "buffer 写盘失败: " + path);
  return u1c::ThreemfDoc::load(path);
}

}  // namespace

int main() {
  u1c::init(exe_asset_root(), exe_presets_dir());
  std::vector<Tri> tris = box_tris(20, 0, 0, 0);

  auto one = [&](const std::vector<uint8_t>& bytes) {
    u1c::conv::StlRequest req;
    req.assets.push_back({bytes, "box", "#ff0000"});
    return req;
  };

  namespace fs = std::filesystem;
  std::string tmp = (fs::temp_directory_path() / "u1c_stl_buffer_test").string();
  u1c::fsio::make_dirs(tmp);

  // 1. 单件 binary STL
  u1c::Result<u1c::conv::ThreemfBuffer> b1 =
      u1c::conv::stl_to_3mf_buffer(one(make_binary_stl(tris)));
  check(b1.has_value(), "单件 binary STL 转换成功",
        b1.has_value() ? "" : b1.error().message);
  if (!b1) {
    std::printf("\nFAILED: %d\n", g_failed + 1);
    return 2;
  }
  const u1c::Json& rep = b1.value().report;
  check(rep.value("output", std::string()) == "<memory>", "报告 output = <memory>");
  check(!rep.contains("manifest"), "报告无 manifest 键（内存模式）");
  check(!rep.contains("assemblies"), "平铺请求不发 assemblies 键");
  {
    const u1c::Json& m0 = rep["models"][0];
    check(rep["models"].size() == 1 && m0.value("name", std::string()) == "box" &&
              m0.value("triangles", 0) == 12 && m0.value("vertices", 0) == 8 &&
              m0.value("dropped_degenerate", 1) == 0 && m0.value("instances", 0) == 1,
          "models[0]：焊接后 8 顶点 12 三角形、单实例");
    check(!m0.contains("binary") && !m0.contains("bytes"),
          "models[0] 无 binary/bytes（内存模式）");
  }
  check(rep["settings"].value("nozzle", std::string()) == "0.4" &&
            rep["settings"].value("filament_preset", std::string()) == "Generic PLA",
        "settings 默认（nozzle 0.4 / Generic PLA）");
  u1c::Result<u1c::ThreemfDoc> doc1 = load_buffer(tmp + "/bin.3mf", b1.value().data);
  check(doc1.has_value(), "buffer 写盘后 ThreemfDoc::load 可开",
        doc1.has_value() ? "" : doc1.error().message);
  if (doc1.has_value())
    check(doc1.value().has("3D/3dmodel.model") &&
              doc1.value().has("Metadata/project_settings.config") &&
              doc1.value().has("Metadata/model_settings.config") &&
              doc1.value().has("3D/Objects/box.model"),
          "关键条目齐（主模型 + 两配置 + 对象文件）");

  // 2. ASCII 同几何：条目级逐字节一致
  {
    u1c::Result<u1c::conv::ThreemfBuffer> b2 =
        u1c::conv::stl_to_3mf_buffer(one(make_ascii_stl(tris)));
    check(b2.has_value(), "ASCII STL 转换成功", b2.has_value() ? "" : b2.error().message);
    if (b2.has_value() && doc1.has_value()) {
      u1c::Result<u1c::ThreemfDoc> doc2 = load_buffer(tmp + "/ascii.3mf", b2.value().data);
      check(doc2.has_value() && same_entries(doc1.value(), doc2.value()),
            "ASCII 与 binary 同几何产物条目级逐字节一致");
    }
  }

  // 3. 确定性：同请求跨调用条目字节恒等
  {
    u1c::Result<u1c::conv::ThreemfBuffer> again =
        u1c::conv::stl_to_3mf_buffer(one(make_binary_stl(tris)));
    bool ok = again.has_value();
    if (ok) {
      u1c::Result<u1c::ThreemfDoc> doc2 = load_buffer(tmp + "/bin_2.3mf", again.value().data);
      ok = doc2.has_value() && doc1.has_value() && same_entries(doc1.value(), doc2.value());
    }
    check(ok, "同请求跨调用条目字节恒等");
  }

  // 4. 多件多盘：b1 盘 1（未设）、b2 盘 2、b3 盘 1（nodes 顶层叶 plate）
  {
    u1c::conv::StlRequest req;
    req.assets.push_back({make_binary_stl(box_tris(20, 0, 0, 0)), "b1", "#ff0000"});
    req.assets.push_back({make_binary_stl(box_tris(15, 0, 0, 0)), "b2", "#00ff00"});
    req.assets.push_back({make_binary_stl(box_tris(10, 0, 0, 0)), "b3", "#0000ff"});
    for (size_t i = 0; i < 3; ++i) {
      u1c::conv::SceneNode leaf;
      leaf.resource = i;
      if (i == 1) leaf.plate = u1c::conv::PlateId{2};
      req.nodes.push_back(leaf);
    }
    u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::stl_to_3mf_buffer(req);
    check(r.has_value(), "多件多盘转换成功", r.has_value() ? "" : r.error().message);
    if (r.has_value()) {
      const u1c::Json& rp = r.value().report;
      auto plate_of = [&](const char* name) -> int {
        for (const auto& o : rp["objects"])
          if (o.value("name", std::string()) == name) return o.value("plate", 0);
        return -1;
      };
      check(rp["objects"].size() == 3 && plate_of("b1") == 1 && plate_of("b2") == 2 &&
                plate_of("b3") == 1,
            "objects[].plate：b1→1、b2→2、b3→1");
      const u1c::Json& plates = rp["placement"]["plates"];
      check(plates.size() == 2 && plates[1]["center"] == u1c::Json::array({459.5, 136.0}),
            "placement.plates 盘 2 中心 = 板心 + 床宽×1.2");
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/plates.3mf", r.value().data);
      if (doc.has_value()) {
        const std::string* ms = nullptr;
        for (const auto& e : doc.value().entries)
          if (e.first == "Metadata/model_settings.config") ms = &e.second;
        int nplates = 0;
        if (ms) {
          size_t pos = 0;
          while ((pos = ms->find("key=\"plater_id\"", pos)) != std::string::npos) {
            ++nplates;
            pos += 10;
          }
        }
        check(ms && nplates == 2, "model_settings 两 <plate> 块（plater_id 1/2）");
      }
    }
  }

  // 5. 默认名/默认色
  {
    u1c::conv::StlRequest req;
    req.assets.push_back({make_binary_stl(tris), "", ""});
    u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::stl_to_3mf_buffer(req);
    check(r.has_value() && r.value().report["models"][0].value("name", std::string()) ==
                                "stl_1" &&
              r.value().report["models"][0].value("object_name", std::string()) == "stl_1",
          "空名默认 stl_1（name/object_name）",
          r.has_value() ? "" : r.error().message);
    check(r.has_value() && r.value().report["filament_slots"][0].value("color",
                                                                       std::string()) ==
                                "#808080",
          "空色默认 #808080（filament_slots）",
          r.has_value() ? "" : r.error().message);
  }

  // 6. 退化三角形：一个三顶点重合的三角形 → 丢弃计数
  {
    std::vector<Tri> t = box_tris(20, 0, 0, 0);
    t.push_back(Tri{});  // 三顶点全 (0,0,0) —— 退化
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        u1c::conv::stl_to_3mf_buffer(one(make_binary_stl(t)));
    check(r.has_value() &&
              r.value().report["models"][0].value("dropped_degenerate", 0) == 1 &&
              r.value().report["models"][0].value("triangles", 0) == 12,
          "退化三角形过滤计数（kept 12 / dropped 1）",
          r.has_value() ? "" : r.error().message);
  }

  // 7. 负例
  auto expect_err = [&](const u1c::conv::StlRequest& req, u1c::ErrKind kind,
                        const char* needle, const char* what) {
    u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::stl_to_3mf_buffer(req);
    check(!e && e.error().kind == kind &&
              e.error().message.find(needle) != std::string::npos,
          what, e.has_value() ? "" : e.error().message);
  };
  {
    u1c::conv::StlRequest req;  // assets 空
    expect_err(req, u1c::ErrKind::InvalidArgument, "assets: 必须是非空数组",
               "负例：assets 空报错");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.assets[0].name = "a/b";
    expect_err(req, u1c::ErrKind::InvalidArgument, "含非法字符",
               "负例：名字含路径分隔符报错");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.assets.push_back({make_binary_stl(tris), "box", "#00ff00"});
    expect_err(req, u1c::ErrKind::InvalidArgument, "模型名重复", "负例：名字重复报错");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.assets[0].color = "#12345";
    expect_err(req, u1c::ErrKind::InvalidArgument, "颜色必须形如 #RRGGBB",
               "负例：坏色报错");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    u1c::conv::SceneNode leaf;
    leaf.resource = 0;
    leaf.plate = u1c::conv::PlateId{2};
    req.nodes.push_back(leaf);
    expect_err(req, u1c::ErrKind::InvalidArgument, "盘号必须从 1 连续",
               "负例：单件盘号 2 报错（缺盘 1）");
  }
  {
    u1c::conv::StlRequest req;
    req.assets.push_back({make_binary_stl(tris), "a", "#ff0000"});
    req.assets.push_back({make_binary_stl(tris), "b", "#00ff00"});
    for (size_t i = 0; i < 2; ++i) {
      u1c::conv::SceneNode leaf;
      leaf.resource = i;
      leaf.plate = u1c::conv::PlateId{i == 0 ? 1u : 3u};
      req.nodes.push_back(leaf);
    }
    expect_err(req, u1c::ErrKind::InvalidArgument, "盘号必须从 1 连续",
               "负例：盘号跳号（1+3）报错");
  }
  {
    u1c::conv::StlRequest req = one(std::vector<uint8_t>{});
    expect_err(req, u1c::ErrKind::Parse, "无法识别的 STL 格式", "负例：空字节报错");
  }
  {
    std::string s = "garbage";  // 无 solid 前缀、不满足 binary 尺寸公式
    u1c::conv::StlRequest req = one(std::vector<uint8_t>(s.begin(), s.end()));
    expect_err(req, u1c::ErrKind::Parse, "无法识别的 STL 格式", "负例：非 solid 头报错");
  }
  {
    std::string s = "solid part\nendsolid part\n";  // ASCII 无顶点
    u1c::conv::StlRequest req = one(std::vector<uint8_t>(s.begin(), s.end()));
    expect_err(req, u1c::ErrKind::Parse, "无有效三角形", "负例：ASCII 无顶点报错");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.options = u1c::Json::array({"x"});
    expect_err(req, u1c::ErrKind::InvalidArgument, "options: 必须是对象",
               "负例：options 非对象报错");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.options = u1c::Json{{"threads", "8"}};
    expect_err(req, u1c::ErrKind::InvalidArgument, "未知字段 threads",
               "负例：options 未知键报错（与 manifest settings 同表同文案）");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.unit = "furlong";
    expect_err(req, u1c::ErrKind::InvalidArgument, "未知单位", "负例：未知单位报错");
  }

  // 8. nodes 装配面（语义同 mesh_to_3mf）：组/transform/盘号/实例复用 + 对拍
  {
    std::vector<uint8_t> body_b = make_binary_stl(box_tris(20, 0, 0, 0));
    std::vector<uint8_t> axle_b = make_binary_stl(box_tris(6, 0, 0, 0));
    std::vector<uint8_t> bolt_b = make_binary_stl(box_tris(4, 0, 0, 0));
    auto nreq = [&] {
      u1c::conv::StlRequest req;
      req.options = u1c::Json{{"nozzle", "0.6"}};
      req.assets.push_back({body_b, "body", "#ff0000"});
      req.assets.push_back({axle_b, "axle", "#00ff00"});
      req.assets.push_back({bolt_b, "bolt", "#0000ff"});  // 不在树上 → 独立模型
      u1c::conv::SceneNode gear;  // 根组（盘 2）：body×2（其一平移）+ axle
      gear.name = "gear";
      gear.plate = u1c::conv::PlateId{2};
      u1c::conv::SceneNode c1;
      c1.resource = 0;
      c1.transform.translation[0] = 10;
      u1c::conv::SceneNode c2;
      c2.resource = 1;
      u1c::conv::SceneNode c3;
      c3.resource = 0;
      gear.children.push_back(c1);
      gear.children.push_back(c2);
      gear.children.push_back(c3);
      req.nodes.push_back(gear);
      return req;
    };

    u1c::Result<u1c::conv::ThreemfBuffer> nb = u1c::conv::stl_to_3mf_buffer(nreq());
    check(nb.has_value(), "8 nodes 形态转换成功", nb.has_value() ? "" : nb.error().message);
    if (nb.has_value()) {
      // 文件版对照组：等价 v2 清单（同树形；bolt 不引用 → 顶层独立）
      u1c::Json mf = u1c::Json{
          {"version", "2.0"},
          {"settings", u1c::Json{{"nozzle", "0.6"}}},
          {"assets",
           u1c::Json::array({u1c::Json{{"name", "body.stl"}, {"color", "#ff0000"}},
                             u1c::Json{{"name", "axle.stl"}, {"color", "#00ff00"}},
                             u1c::Json{{"name", "bolt.stl"}, {"color", "#0000ff"}}})},
          {"nodes",
           u1c::Json::array({u1c::Json{
               {"name", "gear"},
               {"plate", 2},
               {"children",
                u1c::Json::array({
                    u1c::Json{{"resource", 0},
                              {"transform", u1c::Json{{"translation", u1c::Json::array({10, 0, 0})}}}},
                    u1c::Json{{"resource", 1}},
                    u1c::Json{{"resource", 0}}})}}})}};
      std::string dir = tmp + "/nodes_case";
      u1c::fsio::make_dirs(dir);
      auto wstl = [&](const char* n, const std::vector<uint8_t>& b) {
        u1c::fsio::write_file(std::string(dir) + "/" + n,
                              std::string_view(reinterpret_cast<const char*>(b.data()),
                                               b.size()));
      };
      wstl("body.stl", body_b);
      wstl("axle.stl", axle_b);
      wstl("bolt.stl", bolt_b);
      u1c::fsio::write_file(dir + "/manifest.json", mf.dump());
      std::string fout = dir + "/out.3mf";
      u1c::Result<u1c::Json> fr = u1c::conv::stl_to_3mf(dir + "/manifest.json", fout);
      check(fr.has_value(), "8 文件版对照组成功", fr.has_value() ? "" : fr.error().message);
      if (fr.has_value()) {
        u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(fout);
        u1c::Result<u1c::ThreemfDoc> bd =
            load_buffer(tmp + "/nodes_from_buffer.3mf", nb.value().data);
        check(fd.has_value() && bd.has_value() && same_entries_masked(fd.value(), bd.value()),
              "8 nodes 形态与文件版 p:UUID 掩码后条目级一致");
      }
      const u1c::Json& rp = nb.value().report;
      check(rp.value("output", std::string()) == "<memory>" && !rp.contains("manifest"),
            "8 报告内存模式形态（output = <memory>、无 manifest 键）");
      check(rp["assemblies"].size() == 1 && rp["assemblies"][0] == "gear",
            "8 报告 assemblies = [gear]");
      check(rp["settings"].value("nozzle", std::string()) == "0.6",
            "8 settings 走 options（nozzle 0.6）");
      const u1c::Json* gear = nullptr;
      const u1c::Json* bolt = nullptr;
      for (const auto& o : rp["objects"]) {
        if (o.value("name", std::string()) == "gear") gear = &o;
        if (o.value("name", std::string()) == "bolt") bolt = &o;
      }
      check(gear && gear->value("kind", std::string()) == "assembly" &&
                gear->at("parts").size() == 3 && gear->value("plate", 0) == 2,
            "8 objects 含 gear 容器（3 part、盘 2）");
      check(bolt && bolt->value("kind", std::string()) == "model" &&
                bolt->value("plate", 0) == 1,
            "8 objects 含 bolt 独立对象（盘 1）");
      check(rp["placement"]["plates"].size() == 2, "8 placement.plates 两盘");
      auto inst = [&](const char* n) -> int {
        for (const auto& r0 : rp["models"])
          if (r0.value("name", std::string()) == n) return r0.value("instances", 0);
        return -1;
      };
      check(inst("body") == 2 && inst("axle") == 1, "8 body 双实例 / axle 单实例");
      bool parent_warn = false;  // nozzle 0.6 的机型链回退告警属预期，只查 parent 面
      for (const auto& w : rp["warnings"])
        if (w.get_ref<const std::string&>().find("以 children 为准") != std::string::npos)
          parent_warn = true;
      check(!parent_warn, "8 无 parent 一致性告警（合成侧已回填）");
    }
    {
      u1c::conv::StlRequest req = nreq();
      u1c::conv::SceneNode empty;  // 既无 resource 也无 children
      req.nodes[0].children.push_back(empty);
      expect_err(req, u1c::ErrKind::InvalidArgument,
                 "节点必须引用 resource 或包含 children", "8 负例：空节点报错");
    }
    {
      u1c::conv::StlRequest req = nreq();
      req.nodes[0].children[1].resource = 3;  // 越界（assets 数 3）
      expect_err(req, u1c::ErrKind::InvalidArgument, "索引越界",
                 "8 负例：resource 下标越界报错");
    }
    {
      u1c::conv::StlRequest req = nreq();
      u1c::conv::SceneNode leaf;  // 顶层叶带 name
      leaf.resource = 2;
      leaf.name = "renamed";
      req.nodes.push_back(leaf);
      expect_err(req, u1c::ErrKind::InvalidArgument, "叶节点不带 name",
                 "8 负例：叶节点带 name 报错");
    }
    {
      u1c::conv::StlRequest req = nreq();
      req.nodes[0].name = "body";  // 组名撞 asset 名
      expect_err(req, u1c::ErrKind::InvalidArgument, "assets: 模型名重复: body",
                 "8 负例：组名与 asset 名重复报错");
    }
    {
      u1c::conv::StlRequest req = nreq();
      u1c::conv::SceneNode top1, top2;  // 同一 asset 两个顶层叶
      top1.resource = 0;
      top2.resource = 0;
      req.nodes.push_back(top1);
      req.nodes.push_back(top2);
      expect_err(req, u1c::ErrKind::InvalidArgument, "被多个顶层节点引用",
                 "8 负例：顶层重复引用报错");
    }
    {
      u1c::conv::StlRequest req = nreq();
      // 盘号超 int 域（uint32_t 回绕为负 → 同一报错面拦下）
      req.nodes[0].children[0].plate = u1c::conv::PlateId{4294967295u};
      expect_err(req, u1c::ErrKind::InvalidArgument, "必须 ≥1 的整数",
                 "8 负例：节点盘号超域报错");
    }
  }

  // 9. nodes property（语义同 mesh_to_3mf）：组 = 对象级、组内叶 = 零件级
  //    （同 asset 多边各自属性）、顶层独立叶 = 对象级——报告回显 +
  //    model_settings <object>/<part> 块行 + 文件版 v2 清单对拍 + 嵌套组告警 +
  //    错误面（表级校验同 mesh/清单面）
  {
    std::vector<uint8_t> body_b = make_binary_stl(box_tris(20, 0, 0, 0));
    std::vector<uint8_t> axle_b = make_binary_stl(box_tris(6, 0, 0, 0));
    std::vector<uint8_t> bolt_b = make_binary_stl(box_tris(4, 0, 0, 0));
    auto preq = [&] {
      u1c::conv::StlRequest req;
      req.assets.push_back({body_b, "body", "#ff0000"});
      req.assets.push_back({axle_b, "axle", "#00ff00"});
      req.assets.push_back({bolt_b, "bolt", "#0000ff"});  // 顶层独立叶 = 对象级
      u1c::conv::SceneNode gear;  // 根组：body×2（其一零件级属性）+ axle
      gear.name = "gear";
      gear.property = u1c::Json{{"sparse_infill_density", "15%"}};  // 对象级
      u1c::conv::SceneNode c1;
      c1.resource = 0;
      c1.property = u1c::Json{{"sparse_infill_pattern", "gyroid"}};
      u1c::conv::SceneNode c2;
      c2.resource = 1;
      u1c::conv::SceneNode c3;
      c3.resource = 0;
      c3.property = u1c::Json{{"wall_loops", "4"}};
      gear.children.push_back(c1);
      gear.children.push_back(c2);
      gear.children.push_back(c3);
      req.nodes.push_back(gear);
      u1c::conv::SceneNode bolt;
      bolt.resource = 2;
      bolt.property = u1c::Json{{"wall_loops", "3"}};
      req.nodes.push_back(bolt);
      return req;
    };
    u1c::Result<u1c::conv::ThreemfBuffer> pb = u1c::conv::stl_to_3mf_buffer(preq());
    check(pb.has_value(), "9 property 请求转换成功", pb.has_value() ? "" : pb.error().message);
    if (pb.has_value()) {
      // 文件版对照组：等价 v2 清单（nodes 同树带 property）
      u1c::Json mf = u1c::Json{
          {"version", "2.0"},
          {"assets",
           u1c::Json::array({u1c::Json{{"name", "body.stl"}, {"color", "#ff0000"}},
                             u1c::Json{{"name", "axle.stl"}, {"color", "#00ff00"}},
                             u1c::Json{{"name", "bolt.stl"}, {"color", "#0000ff"}}})},
          {"nodes",
           u1c::Json::array({
               u1c::Json{{"name", "gear"},
                         {"property", u1c::Json{{"sparse_infill_density", "15%"}}},
                         {"children",
                          u1c::Json::array({
                              u1c::Json{{"resource", 0},
                                        {"property", u1c::Json{{"sparse_infill_pattern", "gyroid"}}}},
                              u1c::Json{{"resource", 1}},
                              u1c::Json{{"resource", 0},
                                        {"property", u1c::Json{{"wall_loops", "4"}}}}})}},
               u1c::Json{{"resource", 2},
                         {"property", u1c::Json{{"wall_loops", "3"}}}}})}};
      std::string dir = tmp + "/prop_case";
      u1c::fsio::make_dirs(dir);
      auto wstl = [&](const char* n, const std::vector<uint8_t>& b) {
        u1c::fsio::write_file(std::string(dir) + "/" + n,
                              std::string_view(reinterpret_cast<const char*>(b.data()),
                                               b.size()));
      };
      wstl("body.stl", body_b);
      wstl("axle.stl", axle_b);
      wstl("bolt.stl", bolt_b);
      u1c::fsio::write_file(dir + "/manifest.json", mf.dump());
      u1c::Result<u1c::Json> fr = u1c::conv::stl_to_3mf(dir + "/manifest.json", dir + "/out.3mf");
      check(fr.has_value(), "9 文件版对照组成功", fr.has_value() ? "" : fr.error().message);
      if (fr.has_value()) {
        u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(dir + "/out.3mf");
        u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/prop_from_buffer.3mf", pb.value().data);
        check(fd.has_value() && bd.has_value() && same_entries_masked(fd.value(), bd.value()),
              "9 nodes property 与文件版清单 p:UUID 掩码后条目级一致");
      }
      const u1c::Json& rp = pb.value().report;
      const u1c::Json* gear = nullptr;
      const u1c::Json* bolt = nullptr;
      for (const auto& o : rp["objects"]) {
        if (o.value("name", std::string()) == "gear") gear = &o;
        if (o.value("name", std::string()) == "bolt") bolt = &o;
      }
      check(gear && gear->at("property") == u1c::Json{{"sparse_infill_density", "15%"}},
            "9 报告 objects[].property：组对象级回显");
      check(bolt && bolt->at("property") == u1c::Json{{"wall_loops", "3"}},
            "9 报告 objects[].property：顶层独立叶对象级回显");
      check(gear && gear->at("parts").size() == 3 &&
                gear->at("parts")[0].value("property", u1c::Json()) ==
                    u1c::Json{{"sparse_infill_pattern", "gyroid"}} &&
                !gear->at("parts")[1].contains("property") &&
                gear->at("parts")[2].value("property", u1c::Json()) ==
                    u1c::Json{{"wall_loops", "4"}},
            "9 报告 parts[].property：多实例边各自属性、无属性不发键");
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/prop_stl.3mf", pb.value().data);
      check(doc.has_value(), "9 property 产物可装载", doc.has_value() ? "" : doc.error().message);
      if (doc.has_value()) {
        const std::string* ms = doc.value().get_text(u1c::MODEL_SETTINGS);
        // 行首缩进即块位（\n 锚定）：<object> 块内行 4 空格、<part> 块内行 6 空格
        check(ms && ms->find("\n    <metadata key=\"sparse_infill_density\" value=\"15%\"/>\n"
                            "    <part ") != std::string::npos &&
                  ms->find("\n    <metadata key=\"wall_loops\" value=\"3\"/>\n"
                           "    <part ") != std::string::npos,
              "9 对象级行落 <object> 块（4 空格缩进，<part> 前）");
        check(ms && ms->find("\n      <metadata key=\"sparse_infill_pattern\" value=\"gyroid\"/>\n"
                            "      <mesh_stat") != std::string::npos &&
                  ms->find("\n      <metadata key=\"wall_loops\" value=\"4\"/>\n"
                           "      <mesh_stat") != std::string::npos,
              "9 零件级行落 <part> 块（6 空格缩进，mesh_stat 前）");
      }
    }
    {
      // 嵌套组 property：告警「不生效」；根组对象级照常生效
      u1c::conv::StlRequest req;
      req.assets.push_back({body_b, "body", "#ff0000"});
      u1c::conv::SceneNode root;
      root.name = "outer";
      root.property = u1c::Json{{"wall_loops", "2"}};
      u1c::conv::SceneNode inner;
      inner.name = "inner";
      inner.property = u1c::Json{{"wall_loops", "5"}};
      u1c::conv::SceneNode leaf;
      leaf.resource = 0;
      inner.children.push_back(leaf);
      root.children.push_back(inner);
      req.nodes.push_back(root);
      u1c::Result<u1c::conv::ThreemfBuffer> nb = u1c::conv::stl_to_3mf_buffer(req);
      check(nb.has_value(), "9 嵌套组 property 请求成功", nb.has_value() ? "" : nb.error().message);
      if (nb.has_value()) {
        const u1c::Json& rp = nb.value().report;
        bool warned = false;
        for (const auto& w : rp["warnings"])
          if (w.get_ref<const std::string&>().find(
                  "(inner) 是嵌套装配，property 不生效") != std::string::npos)
            warned = true;
        check(warned, "9 嵌套组 property 告警「不生效」");
        check(rp["objects"][0].value("property", u1c::Json()) ==
                  u1c::Json{{"wall_loops", "2"}},
              "9 嵌套场景根组对象级照常回显");
      }
    }
    {
      u1c::conv::StlRequest req = preq();
      req.nodes[0].property = u1c::Json{{"extruder", "2"}};
      expect_err(req, u1c::ErrKind::InvalidArgument, "extruder 由模型颜色派生",
                 "9 负例：extruder 保留键拒收");
    }
    {
      u1c::conv::StlRequest req = preq();
      req.nodes[0].children[1].property = u1c::Json{{"threads", "8"}};
      expect_err(req, u1c::ErrKind::InvalidArgument,
                 "nodes[0].children[1].property.threads: 未知字段 threads",
                 "9 负例：未知键报错（组内叶路径锚点）");
    }
    {
      u1c::conv::StlRequest req = preq();
      req.nodes[0].property = u1c::Json{{"wall_loops", 3}};
      expect_err(req, u1c::ErrKind::InvalidArgument,
                 "必须是字符串（内核只检不归一，须传落盘形态）",
                 "9 负例：数字值报错（只检不归一）");
    }
  }

  // 10. settings.space_info 溯源块（options 唯一非工艺特例键）：给定 →
  //     Metadata/space_info.json 条目位与内容（extendInfo 整块透传）；未设
  //     无条目；错误面（非对象/未知键/非串）。
  {
    u1c::Json si = u1c::Json{{"project_id", "1989982"},
                             {"export_id", "9891238"},
                             {"extendInfo", u1c::Json{{"user", "林志强"}}}};
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.options = u1c::Json{{"space_info", si}};
    u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::stl_to_3mf_buffer(req);
    check(r.has_value(), "10 space_info 转换成功", r.has_value() ? "" : r.error().message);
    if (r.has_value()) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/space.3mf", r.value().data);
      check(doc.has_value(), "10 产物装载成功", doc.has_value() ? "" : doc.error().message);
      if (doc.has_value()) {
        size_t pos = doc.value().entries.size();
        for (size_t i = 0; i < doc.value().entries.size(); ++i)
          if (doc.value().entries[i].first == "Metadata/space_info.json") pos = i;
        check(pos + 1 < doc.value().entries.size() &&
                  doc.value().entries[pos - 1].first == "Metadata/model_settings.config" &&
                  doc.value().entries[pos + 1].first == "_rels/.rels",
              "10 条目位 = model_settings 之后、_rels/.rels 之前");
        u1c::Result<u1c::Json> got = doc.value().get_json("Metadata/space_info.json");
        check(got.has_value() && got.value() == si, "10 内容整块透传（extendInfo 中文）",
              got.has_value() ? "" : got.error().message);
      }
    }
    if (doc1.has_value())
      check(!doc1.value().has("Metadata/space_info.json"), "10 未设 → 无条目（§1 产物）");
    {
      u1c::conv::StlRequest e = one(make_binary_stl(tris));
      e.options = u1c::Json{{"space_info", "x"}};
      expect_err(e, u1c::ErrKind::InvalidArgument,
                 "settings.space_info: 必须是对象", "10 负例：非对象报错");
    }
    {
      u1c::conv::StlRequest e = one(make_binary_stl(tris));
      e.options = u1c::Json{{"space_info", u1c::Json{{"project", 1}}}};
      expect_err(e, u1c::ErrKind::InvalidArgument,
                 "settings.space_info: 未知字段 project", "10 负例：未知键报错");
    }
    {
      u1c::conv::StlRequest e = one(make_binary_stl(tris));
      e.options = u1c::Json{{"space_info", u1c::Json{{"project_id", 7}}}};
      expect_err(e, u1c::ErrKind::InvalidArgument,
                 "settings.space_info.project_id: 必须是字符串",
                 "10 负例：project_id 非串报错");
    }
  }

  if (g_failed) {
    std::printf("\nFAILED: %d\n", g_failed);
    return 2;
  }
  std::printf("\n全部通过\n");
  return 0;
}
