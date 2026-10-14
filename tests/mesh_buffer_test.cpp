// mesh_to_3mf_buffer 内存输出版对照（无框架 assert 式，风格同 m2_dump）：
//   1. 同请求两出口产物条目级逐字节一致（pack ≡ save；整文件 zip 元数据带
//      秒级墙钟时间戳，跨时刻必差——确定性口径是条目字节，同 stl_e2e 的
//      「逐条目字节一致」）；
//   2. 报告 dict 与落盘版逐键一致（唯 output = "<memory>"）；
//   3. buffer 是合法 3mf 档案（写盘后 ThreemfDoc::load 可开，关键条目齐）；
//   4. 同请求跨调用条目字节恒等（p:UUID 确定性）；
//   5. 出口互斥：buffer 版 output 非空 / 落盘版 output 空 → InvalidArgument；
//   6. nodes 场景图（组 + 顶层叶 + 同 mesh 多处引用实例）：两出口一致、
//      报告 assemblies/objects/kind/instances、plate 多盘（顶层组分盘 + 成员
//      告警 + placement.plates）、负例（空节点 / mesh 越界 / plate 负值 /
//      盘号跳号）。
// 用法：u1c_mesh_tests，资产根默认取 exe/../..（= 仓库根）。
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "base/threemf.h"
#include "u1c/converters.hpp"  // u1c::conv::mesh_to_3mf(_buffer)/MeshRequest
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

// 轴对齐立方体（8 顶点 12 三角形，同 convert_mesh 示例）
void push_box(std::vector<float>& pos, std::vector<uint32_t>& idx,
              float size, float ox, float oy, float oz) {
  const float h = size / 2;
  const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
  const float c[8][3] = {{-h, -h, -h}, {+h, -h, -h}, {+h, +h, -h}, {-h, +h, -h},
                         {-h, -h, +h}, {+h, -h, +h}, {+h, +h, +h}, {-h, +h, +h}};
  for (const auto& v : c) pos.insert(pos.end(), {ox + v[0], oy + v[1], oz + v[2]});
  const uint32_t t[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
                             {0, 1, 5}, {0, 5, 4}, {1, 2, 6}, {1, 6, 5},
                             {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};
  for (const auto& f : t) idx.insert(idx.end(), {base + f[0], base + f[1], base + f[2]});
}

// 两档案条目级相等（名字序 + 每条字节；整文件比较会被 zip 秒级时间戳干扰）
bool same_entries(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first || a.entries[i].second != b.entries[i].second)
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

  // 三个网格：两色显式 + 默认名/色；第三个带一个退化三角形（dropped_degenerate
  // 路径——两出口计数须一致地出现在同一份报告里）
  std::vector<float> pos0, pos1, pos2;
  std::vector<uint32_t> idx0, idx1, idx2;
  push_box(pos0, idx0, 20, 0, 0, 0);
  push_box(pos1, idx1, 15, 30, 0, 0);
  push_box(pos2, idx2, 10, 55, 0, 0);
  idx2.insert(idx2.end(), {idx2.back(), idx2.back(), idx2.back()});

  auto build_req = [&](const std::string& out) {
    u1c::conv::MeshRequest req;
    req.output = out;
    req.meshes.push_back({"box_20", "#ff0000", pos0, idx0});
    req.meshes.push_back({"box_15", "#00ff00", pos1, idx1});
    req.meshes.push_back({"", "", pos2, idx2});  // 默认名 mesh_3 / 色 #808080
    req.options = u1c::Json{{"nozzle", "0.4"}, {"layer_height", "0.2"}};
    return req;
  };

  namespace fs = std::filesystem;
  std::string tmp = (fs::temp_directory_path() / "u1c_mesh_buffer_test").string();
  u1c::fsio::make_dirs(tmp);
  std::string out_path = tmp + "/mesh.3mf";

  // 落盘版（对照组）
  u1c::Result<u1c::Json> file_r = u1c::conv::mesh_to_3mf(build_req(out_path));
  check(file_r.has_value(), "mesh_to_3mf 落盘成功",
        file_r.has_value() ? "" : file_r.error().message);
  if (!file_r) {
    std::printf("\nFAILED: %d\n", g_failed + 1);
    return 2;
  }
  u1c::Result<u1c::ThreemfDoc> on_disk = u1c::ThreemfDoc::load(out_path);
  check(on_disk.has_value(), "落盘产物 ThreemfDoc::load 可开",
        on_disk.has_value() ? "" : on_disk.error().message);

  // 内存输出版
  u1c::Result<u1c::conv::ThreemfBuffer> buf_r = u1c::conv::mesh_to_3mf_buffer(build_req(""));
  check(buf_r.has_value(), "mesh_to_3mf_buffer 成功",
        buf_r.has_value() ? "" : buf_r.error().message);
  if (!buf_r) {
    std::printf("\nFAILED: %d\n", g_failed + 1);
    return 2;
  }
  const std::vector<uint8_t>& bytes = buf_r.value().data;
  std::string buf_path = tmp + "/from_buffer.3mf";
  u1c::Result<u1c::ThreemfDoc> buf_doc = load_buffer(buf_path, bytes);

  // 1. pack ≡ save：条目级逐字节一致（zip 元数据时间戳不在口径内）
  check(buf_doc.has_value(), "buffer 产物写盘后 ThreemfDoc::load 可开",
        buf_doc.has_value() ? "" : buf_doc.error().message);
  if (on_disk.has_value() && buf_doc.has_value()) {
    size_t n = buf_doc.value().entries.size();
    check(same_entries(on_disk.value(), buf_doc.value()), "buffer 与落盘条目级逐字节一致",
          std::to_string(n) + " 条目");
  }

  // 2. 报告对齐（output 键除外）
  check(buf_r.value().report.value("output", std::string()) == "<memory>",
        "buffer 报告 output = <memory>");
  u1c::Json rep_file = file_r.value();
  rep_file["output"] = "<memory>";
  check(rep_file == buf_r.value().report, "报告 dict 逐键一致");

  // 3. 合法档案：关键条目齐（load 已在 1 验证）
  if (buf_doc.has_value())
    check(buf_doc.value().has("3D/3dmodel.model") &&
              buf_doc.value().has("Metadata/project_settings.config") &&
              buf_doc.value().has("Metadata/model_settings.config"),
          "关键条目齐（主模型 + 两配置）");

  // 4. 确定性：同请求跨调用条目字节恒等
  {
    u1c::Result<u1c::conv::ThreemfBuffer> again = u1c::conv::mesh_to_3mf_buffer(build_req(""));
    bool ok = again.has_value();
    if (ok) {
      u1c::Result<u1c::ThreemfDoc> doc2 =
          load_buffer(tmp + "/from_buffer_2.3mf", again.value().data);
      ok = doc2.has_value() && buf_doc.has_value() && same_entries(buf_doc.value(), doc2.value());
    }
    check(ok, "同请求跨调用条目字节恒等");
  }

  // 5. 出口互斥
  {
    u1c::Result<u1c::conv::ThreemfBuffer> e1 = u1c::conv::mesh_to_3mf_buffer(build_req(out_path));
    check(!e1 && e1.error().kind == u1c::ErrKind::InvalidArgument &&
              e1.error().message.find("必须为空") != std::string::npos,
          "buffer 版 output 非空 → InvalidArgument",
          e1.has_value() ? "" : e1.error().message);
    u1c::Result<u1c::Json> e2 = u1c::conv::mesh_to_3mf(build_req(""));
    check(!e2 && e2.error().kind == u1c::ErrKind::InvalidArgument &&
              e2.error().message.find("必须非空") != std::string::npos,
          "落盘版 output 空 → InvalidArgument",
          e2.has_value() ? "" : e2.error().message);
  }

  // 6. nodes 场景图：组「gear」（绕 Z 90°，三叶 = box_20×2 实例 + box_15）
  //    + 顶层独立叶（box_10 带平移）——两出口一致 / 报告 assemblies/
  //    objects kind/instances / 确定性 / 负例（空节点、下标越界）
  {
    auto build_tree = [&](const std::string& out) {
      u1c::conv::MeshRequest req;
      req.output = out;
      req.meshes.push_back({"box_20", "#ff0000", pos0, idx0});
      req.meshes.push_back({"box_15", "#00ff00", pos1, idx1});
      req.meshes.push_back({"box_10", "#0000ff", pos2, idx2});
      u1c::conv::MeshTransform gtf;  // 组：绕 Z 转 90°
      gtf.rotation[2] = 90;
      u1c::conv::MeshTransform l0;  // 组内叶 1：平移 (10,0,0)
      l0.translation[0] = 10;
      // property 位显式 Json::object()：字段插入后尾部 {} 会误绑 property
      u1c::conv::SceneNode group{"gear", std::nullopt, gtf, std::nullopt,
                                 u1c::Json::object(), {}};
      group.children.push_back({"", size_t(0), l0, std::nullopt, u1c::Json::object(), {}});
      group.children.push_back({"", size_t(1), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json::object(), {}});
      group.children.push_back({"", size_t(0), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json::object(), {}});
      req.nodes.push_back(std::move(group));
      u1c::conv::MeshTransform top;  // 顶层独立叶：平移 (60,0,0)
      top.translation[0] = 60;
      req.nodes.push_back({"", size_t(2), top, std::nullopt, u1c::Json::object(), {}});
      req.options = u1c::Json{{"nozzle", "0.4"}, {"layer_height", "0.2"}};
      return req;
    };
    std::string tree_out = tmp + "/tree.3mf";
    u1c::Result<u1c::Json> tf = u1c::conv::mesh_to_3mf(build_tree(tree_out));
    check(tf.has_value(), "nodes 请求落盘成功", tf.has_value() ? "" : tf.error().message);
    u1c::Result<u1c::conv::ThreemfBuffer> tb = u1c::conv::mesh_to_3mf_buffer(build_tree(""));
    check(tb.has_value(), "nodes 请求 buffer 成功", tb.has_value() ? "" : tb.error().message);
    if (tf && tb) {
      u1c::Result<u1c::ThreemfDoc> td = u1c::ThreemfDoc::load(tree_out);
      u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/tree_from_buffer.3mf", tb.value().data);
      check(td.has_value() && bd.has_value() && same_entries(td.value(), bd.value()),
            "nodes 请求两出口条目级逐字节一致");
      u1c::Result<u1c::conv::ThreemfBuffer> tb2 = u1c::conv::mesh_to_3mf_buffer(build_tree(""));
      bool det = tb2.has_value();
      if (det) {
        u1c::Result<u1c::ThreemfDoc> d2 =
            load_buffer(tmp + "/tree_from_buffer_2.3mf", tb2.value().data);
        det = d2.has_value() && bd.has_value() && same_entries(bd.value(), d2.value());
      }
      check(det, "nodes 请求跨调用条目字节恒等（组对象 p:UUID 种子确定性）");
      u1c::Json tr = tb.value().report;
      tr["output"] = tree_out;
      check(tr == tf.value(), "nodes 请求报告 dict 逐键一致（output 归一后）");
      const u1c::Json& rep = tf.value();
      check(rep.contains("assemblies") && rep["assemblies"].size() == 1 &&
                rep["assemblies"][0] == "gear",
            "报告 assemblies = [gear]");
      const u1c::Json* gear = nullptr;
      const u1c::Json* single = nullptr;
      for (const auto& o : rep["objects"]) {
        if (o.value("name", std::string()) == "gear") gear = &o;
        if (o.value("name", std::string()) == "box_10") single = &o;
      }
      check(gear && gear->value("kind", std::string()) == "assembly" &&
                gear->at("parts").size() == 3,
            "objects 含 gear 容器（kind=assembly，3 part）");
      check(single && single->value("kind", std::string()) == "model",
            "objects 含 box_10 独立对象（kind=model）");
      auto instances = [&](const char* name) -> int {
        for (const auto& mrow : rep["models"])
          if (mrow.value("name", std::string()) == name) return mrow.value("instances", 0);
        return -1;
      };
      check(instances("box_20") == 2 && instances("box_15") == 1 && instances("box_10") == 1,
            "实例数：box_20 双引用 2、box_15/box_10 各 1");
    }
    {
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes.clear();
      req.nodes.push_back({"empty", std::nullopt, {}, {}});
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find("必须引用 resource 或包含 children") != std::string::npos,
            "负例：空节点报错", e.has_value() ? "" : e.error().message);
    }
    {
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes.push_back({"", size_t(9), {}, std::nullopt, u1c::Json::object(), {}});
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find("索引越界") != std::string::npos,
            "负例：resource 下标越界报错", e.has_value() ? "" : e.error().message);
    }
    {
      // plate 多盘：顶层组 gear → 盘 2、顶层独立叶 → 盘 1；组内成员叶 plate
      // 照传 → 核心告警「不生效」
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes[0].plate = 2;
      req.nodes[0].children[1].plate = 3;
      u1c::Result<u1c::conv::ThreemfBuffer> pb = u1c::conv::mesh_to_3mf_buffer(req);
      check(pb.has_value(), "plate 多盘请求成功", pb.has_value() ? "" : pb.error().message);
      if (pb) {
        const u1c::Json& rep = pb.value().report;
        const u1c::Json* gear = nullptr;
        const u1c::Json* single = nullptr;
        for (const auto& o : rep["objects"]) {
          if (o.value("name", std::string()) == "gear") gear = &o;
          if (o.value("name", std::string()) == "box_10") single = &o;
        }
        check(gear && gear->value("plate", 0) == 2 && single && single->value("plate", 0) == 1,
              "objects[].plate：gear→2、box_10→1");
        bool warned = false;
        for (const auto& w : rep["warnings"])
          if (w.get_ref<const std::string&>().find("plate 不生效") != std::string::npos)
            warned = true;
        check(warned, "成员 plate 告警「不生效」");
        const u1c::Json& plates = rep["placement"]["plates"];
        check(plates.size() == 2 &&
                  plates[1]["center"] == u1c::Json::array({459.5, 136.0}),
              "placement.plates 盘 2 中心 = 板心 + 床宽×1.2");
      }
    }
    {
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes[1].plate = -1;
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find("plate") != std::string::npos,
            "负例：plate 为负报错", e.has_value() ? "" : e.error().message);
    }
    {
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes[1].plate = 3;  // 仅 1 与 3 —— 跳号
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find("盘号必须从 1 连续") != std::string::npos,
            "负例：盘号跳号报错", e.has_value() ? "" : e.error().message);
    }
  }

  // 7. options 全键表（直写工艺键）：多类型 happy 落盘/回显/diff/events +
  //    确定性 + 错误面（与 manifest settings 同表同文案；值只检不归一——
  //    落盘形态全字符串，向量键收数组或标量直通）
  {
    auto craft_req = [&] {
      u1c::conv::MeshRequest req = build_req("");
      req.options = u1c::Json{
          {"nozzle", "0.4"},                                // 槽位键（机型改选）
          {"layer_height", "0.2"},                          // coFloat（覆盖链基线 0.08）
          {"initial_layer_print_height", "1.8"},            // coFloat
          {"wall_loops", "3"},                              // coInt
          {"sparse_infill_density", "15%"},                 // coPercent 原形含 %
          {"enable_arc_fitting", "1"},                      // coBool
          {"ironing_type", "top"},                          // coEnum 命中
          {"notes", ""},                                    // coString 任意串（含空）
          {"default_acceleration", u1c::Json::array({"3000", "2000"})},  // coFloats 数组
          {"initial_layer_speed", "35"}};                   // coFloats 标量直通
      return req;
    };
    u1c::Result<u1c::conv::ThreemfBuffer> hb = u1c::conv::mesh_to_3mf_buffer(craft_req());
    check(hb.has_value(), "7 多类型工艺键转换成功", hb.has_value() ? "" : hb.error().message);
    if (hb) {
      const u1c::Json& st = hb.value().report["settings"];
      check(st["layer_height"] == "0.2" && st["initial_layer_print_height"] == "1.8" &&
                st["wall_loops"] == "3" && st["sparse_infill_density"] == "15%" &&
                st["enable_arc_fitting"] == "1" && st["ironing_type"] == "top" &&
                st["notes"] == "" && st["default_acceleration"].size() == 2 &&
                st["default_acceleration"][1] == "2000" && st["initial_layer_speed"] == "35",
            "7 settings 回显校验后原样（数组不折叠/标量直通）", st.dump());
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/craft.3mf", hb.value().data);
      check(doc.has_value(), "7 覆盖产物可装载", doc.has_value() ? "" : doc.error().message);
      if (doc) {
        u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
        bool land = false;
        if (ps) {
          const u1c::Json& cfg = ps.value();
          land = cfg["layer_height"] == "0.2" && cfg["initial_layer_print_height"] == "1.8" &&
                 cfg["wall_loops"] == "3" && cfg["sparse_infill_density"] == "15%" &&
                 cfg["enable_arc_fitting"] == "1" && cfg["ironing_type"] == "top" &&
                 cfg["notes"] == "" && cfg["default_acceleration"].size() == 2 &&
                 cfg["default_acceleration"][0] == "3000" &&
                 cfg["initial_layer_speed"] == "35";
        }
        check(land, "7 工艺键逐键直写 project_settings（原样落盘）",
              ps.has_value() ? ps.value().dump() : ps.error().message);
      }
      const u1c::Json& proc = hb.value().report["diff_to_system"]["process"];
      auto diff_has = [&](const char* k) {
        for (const auto& x : proc)
          if (x == k) return true;
        return false;
      };
      check(diff_has("layer_height") && diff_has("initial_layer_print_height") &&
                diff_has("wall_loops"),
            "7 覆盖键真差异进 different_settings_to_system（process 名单）", proc.dump());
      bool saw_lh = false;
      for (const auto& e : hb.value().report["events"])
        if (e.contains("stage") && e["stage"] == "overrides" && e["key"] == "layer_height" &&
            e["to"] == "0.2")
          saw_lh = true;
      check(saw_lh, "7 events 含 overrides 阶段（key/to）", hb.value().report["events"].dump());
      u1c::Result<u1c::conv::ThreemfBuffer> hb2 = u1c::conv::mesh_to_3mf_buffer(craft_req());
      bool det = hb2.has_value();
      if (det) {
        u1c::Result<u1c::ThreemfDoc> doc2 = load_buffer(tmp + "/craft_2.3mf", hb2.value().data);
        det = doc2.has_value() && doc.has_value() && same_entries(doc.value(), doc2.value());
      }
      check(det, "7 覆盖请求双跑确定性", hb2.has_value() ? "" : hb2.error().message);
    }
    auto opt_err = [&](const u1c::Json& opt, const char* needle, const char* what) {
      u1c::conv::MeshRequest req = build_req("");
      req.options = opt;
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find(needle) != std::string::npos,
            what, e.has_value() ? "" : e.error().message);
    };
    opt_err(u1c::Json{{"wall_loops", 3}}, "settings.wall_loops: 必须是字符串",
            "7 数字值报错（只检不归一，须传落盘形态）");
    opt_err(u1c::Json{{"enable_arc_fitting", "yes"}}, "settings.enable_arc_fitting: 必须是 \"0\" 或 \"1\"",
            "7 coBool 非 0/1 报错");
    opt_err(u1c::Json{{"ironing_type", "zzz"}},
            "settings.ironing_type: 必须是以下值之一: no ironing, top, topmost, solid",
            "7 coEnum 未命中报错");
    opt_err(u1c::Json{{"layer_height", "abc"}}, "settings.layer_height: 不是合法数值: abc",
            "7 数值键不可解析报错");
    opt_err(u1c::Json{{"default_acceleration", u1c::Json::array()}},
            "settings.default_acceleration: 数组不能为空", "7 向量键空数组报错");
    opt_err(u1c::Json{{"default_acceleration", u1c::Json::array({"3000", 2000})}},
            "settings.default_acceleration[1]: 必须是字符串",
            "7 数组内非字符串报错（逐元素路径）");
    opt_err(u1c::Json{{"threads", "8"}}, "settings: 未知字段 threads",
            "7 未知键报错（threads 不在表，与 manifest/glb 同文案）");
  }

  // 8. 逐节点 property：组 = 对象级 / 组内叶 = 零件级（同 mesh 多边各自
  //    属性）/ 顶层独立叶 = 对象级——XML 落 model_settings 的 <object>/<part>
  //    块 + 报告回显 + 嵌套组告警 + 空 property 逐字节不变；错误面同
  //    settings 表（extruder/槽位键/数组/未知键/非字符串/coBool 逐字）
  {
    auto prop_tree = [&](const std::string& out) {
      u1c::conv::MeshRequest req;
      req.output = out;
      req.meshes.push_back({"box_20", "#ff0000", pos0, idx0});
      req.meshes.push_back({"box_15", "#00ff00", pos1, idx1});
      req.meshes.push_back({"box_10", "#0000ff", pos2, idx2});
      u1c::conv::MeshTransform gtf;  // 组：绕 Z 转 90°
      gtf.rotation[2] = 90;
      u1c::conv::MeshTransform l0;  // 组内叶 1：平移 (10,0,0)
      l0.translation[0] = 10;
      u1c::conv::SceneNode group{"gear", std::nullopt, gtf, std::nullopt,
                                 u1c::Json{{"sparse_infill_density", "15%"}}, {}};  // 对象级
      group.children.push_back({"", size_t(0), l0, std::nullopt,
                                u1c::Json{{"sparse_infill_pattern", "gyroid"}}, {}});  // 零件级
      group.children.push_back({"", size_t(1), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json::object(), {}});  // 无属性 part 不发键
      group.children.push_back({"", size_t(0), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json{{"wall_loops", "4"}}, {}});  // 同 mesh 第二边独立属性
      req.nodes.push_back(std::move(group));
      u1c::conv::MeshTransform top;  // 顶层独立叶 = 对象级
      top.translation[0] = 60;
      req.nodes.push_back({"", size_t(2), top, std::nullopt,
                           u1c::Json{{"wall_loops", "3"}}, {}});
      req.options = u1c::Json{{"nozzle", "0.4"}, {"layer_height", "0.2"}};
      return req;
    };
    u1c::Result<u1c::conv::ThreemfBuffer> pb = u1c::conv::mesh_to_3mf_buffer(prop_tree(""));
    check(pb.has_value(), "8 property 请求转换成功", pb.has_value() ? "" : pb.error().message);
    if (pb) {
      const u1c::Json& rep = pb.value().report;
      const u1c::Json* gear = nullptr;
      const u1c::Json* single = nullptr;
      for (const auto& o : rep["objects"]) {
        if (o.value("name", std::string()) == "gear") gear = &o;
        if (o.value("name", std::string()) == "box_10") single = &o;
      }
      check(gear && gear->at("property") == u1c::Json{{"sparse_infill_density", "15%"}},
            "8 报告 objects[].property：组对象级回显");
      check(single && single->at("property") == u1c::Json{{"wall_loops", "3"}},
            "8 报告 objects[].property：顶层独立叶对象级回显");
      check(gear && gear->at("parts").size() == 3 &&
                gear->at("parts")[0].value("property", u1c::Json()) ==
                    u1c::Json{{"sparse_infill_pattern", "gyroid"}} &&
                !gear->at("parts")[1].contains("property") &&  // 无属性 part 不发键
                gear->at("parts")[2].value("property", u1c::Json()) ==
                    u1c::Json{{"wall_loops", "4"}},
            "8 报告 parts[].property：多实例边各自属性、无属性不发键", rep.dump());
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/prop.3mf", pb.value().data);
      check(doc.has_value(), "8 property 产物可装载", doc.has_value() ? "" : doc.error().message);
      if (doc) {
        const std::string* ms = doc.value().get_text(u1c::MODEL_SETTINGS);
        // 行首缩进即块位（\n 锚定防 6 空格行的子串误命中）：<object> 块内行
        // 4 空格、<part> 块内行 6 空格；对象级行是 <object> 尾行（紧随 <part）、
        // 零件级行在 part 的 name/matrix/extruder 后 mesh_stat 前
        bool obj_ok = ms &&
                      ms->find("\n    <metadata key=\"sparse_infill_density\" value=\"15%\"/>\n"
                               "    <part ") != std::string::npos &&
                      ms->find("\n    <metadata key=\"wall_loops\" value=\"3\"/>\n"
                               "    <part ") != std::string::npos;
        bool part_ok = ms &&
                       ms->find("\n      <metadata key=\"sparse_infill_pattern\" value=\"gyroid\"/>\n"
                                "      <mesh_stat") != std::string::npos &&
                       ms->find("\n      <metadata key=\"wall_loops\" value=\"4\"/>\n"
                                "      <mesh_stat") != std::string::npos;
        check(obj_ok, "8 对象级行落 <object> 块（extruder 行后，4 空格缩进）",
              ms ? "" : "model_settings 缺失");
        check(part_ok, "8 零件级行落 <part> 块（mesh_stat 前，6 空格缩进）",
              ms ? "" : "model_settings 缺失");
      }
      // 空 property = 逐字节无操作：与 §6 基线树（property 全空）条目级一致
      u1c::conv::MeshRequest blank = prop_tree("");
      blank.nodes[0].property = u1c::Json::object();
      for (auto& c : blank.nodes[0].children) c.property = u1c::Json::object();
      blank.nodes[1].property = u1c::Json::object();
      u1c::Result<u1c::conv::ThreemfBuffer> bb = u1c::conv::mesh_to_3mf_buffer(blank);
      u1c::Result<u1c::ThreemfDoc> base = u1c::ThreemfDoc::load(tmp + "/tree.3mf");
      bool noop = bb.has_value() && base.has_value();
      if (noop) {
        u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/prop_blank.3mf", bb.value().data);
        noop = bd.has_value() && same_entries(base.value(), bd.value());
      }
      check(noop, "8 空 property 请求与无 property 基线条目级逐字节一致",
            bb.has_value() ? "" : bb.error().message);
    }
    {
      // 嵌套组 property：告警「不生效」（plate 同例）；根组对象级照常生效
      u1c::conv::MeshRequest req;
      req.output = "";
      req.meshes.push_back({"box_20", "#ff0000", pos0, idx0});
      u1c::conv::SceneNode root{"outer", std::nullopt, {}, std::nullopt,
                                u1c::Json{{"wall_loops", "2"}}, {}};
      u1c::conv::SceneNode inner{"inner", std::nullopt, {}, std::nullopt,
                                 u1c::Json{{"wall_loops", "5"}}, {}};
      inner.children.push_back({"", size_t(0), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json::object(), {}});
      root.children.push_back(std::move(inner));
      req.nodes.push_back(std::move(root));
      u1c::Result<u1c::conv::ThreemfBuffer> nb = u1c::conv::mesh_to_3mf_buffer(req);
      check(nb.has_value(), "8 嵌套组 property 请求成功", nb.has_value() ? "" : nb.error().message);
      if (nb) {
        const u1c::Json& rep = nb.value().report;
        bool warned = false;
        for (const auto& w : rep["warnings"])
          if (w.get_ref<const std::string&>().find("(inner) 是嵌套装配，property 不生效") !=
              std::string::npos)
            warned = true;
        check(warned, "8 嵌套组 property 告警「不生效」");
        check(rep["objects"][0].value("property", u1c::Json()) ==
                  u1c::Json{{"wall_loops", "2"}},
              "8 嵌套场景根组对象级照常回显");
      }
    }
    auto prop_err = [&](const u1c::Json& property, const char* needle, const char* what) {
      u1c::conv::MeshRequest req = prop_tree("");
      req.nodes[0].property = property;  // 顶层组位（对象级入口）
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find(needle) != std::string::npos,
            what, e.has_value() ? "" : e.error().message);
    };
    prop_err(u1c::Json{{"extruder", "2"}},
             "manifest nodes[0].property.extruder: extruder 由模型颜色派生",
             "8 负例：extruder 保留键拒收（逐字文案）");
    prop_err(u1c::Json{{"nozzle", "0.6"}},
             "manifest nodes[0].property.nozzle: 槽位键 nozzle（nozzle）是工程全局量",
             "8 负例：槽位键拒收（role 回显）");
    prop_err(u1c::Json{{"default_acceleration", u1c::Json::array({"3000", "2000"})}},
             "manifest nodes[0].property.default_acceleration: 暂不支持向量键（数组形态）",
             "8 负例：向量键数组形态拒收");
    prop_err(u1c::Json{{"threads", "8"}}, "manifest nodes[0].property.threads: 未知字段 threads",
             "8 负例：未知键报错（表外键）");
    prop_err(u1c::Json{{"wall_loops", 3}},
             "manifest nodes[0].property.wall_loops: 必须是字符串（内核只检不归一，须传落盘形态）",
             "8 负例：数字值报错（只检不归一）");
    prop_err(u1c::Json{{"enable_arc_fitting", "yes"}},
             "manifest nodes[0].property.enable_arc_fitting: 必须是 \"0\" 或 \"1\"",
             "8 负例：coBool 非 0/1 报错（validate_scalar 同源）");
    {
      // 子节点路径：组内叶 property 错误带 children[j] 锚点
      u1c::conv::MeshRequest req = prop_tree("");
      req.nodes[0].children[1].property = u1c::Json{{"threads", "8"}};
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find(
                    "manifest nodes[0].children[1].property.threads: 未知字段 threads") !=
                    std::string::npos,
            "8 负例：组内叶路径 children[1] 锚点", e.has_value() ? "" : e.error().message);
    }
  }

  if (g_failed) {
    std::printf("\nFAILED: %d\n", g_failed);
    return 2;
  }
  std::printf("\n全部通过\n");
  return 0;
}
