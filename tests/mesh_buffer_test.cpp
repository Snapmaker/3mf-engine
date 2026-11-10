// mesh_to_3mf_buffer in-memory output comparison (framework-free assert style, same as m2_dump):
//   1. Same request through both exits produces entry-level byte-for-byte
//      identical artifacts (pack == save; whole-file zip metadata carries
//      second-resolution wall-clock timestamps, which necessarily differ across
//      moments -- the determinism criterion is entry bytes, same "entry-level
//      byte-for-byte identity" as stl_e2e);
//   2. Report dict matches the on-disk version key-for-key (only output = "<memory>");
//   3. buffer is a valid 3mf archive (written to disk, opens with ThreemfDoc::load, key entries present);
//   4. Same request across calls yields identical entry bytes (p:UUID determinism);
//   5. Exit mutual exclusion: buffer version with non-empty output / on-disk version with empty output -> InvalidArgument;
//   6. nodes scene graph (group + top-level leaf + multiple reference instances of the same mesh): both exits consistent,
//      report assemblies/objects/kind/instances, multi-plate (top-level group plate assignment + member
//      warning + placement.plates), negative cases (empty node / mesh index out of range / negative plate /
//      non-contiguous plate numbers).
// Usage: u1c_mesh_tests, asset root defaults to exe/../.. (= repo root).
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
              detail.empty() ? "" : " - ", detail.c_str());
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
  // Two-hop probe: bin/.. with rules/ = standalone repo root; otherwise
  // bin/../u1c-kernel (mounting-side layout); if both miss, return the first hop and let init's lazy-load error text handle it
  std::string up = exe_dir() + "/..";
  if (has_dir(up + "/rules")) return up;
  if (has_dir(up + "/u1c-kernel/rules")) return up + "/u1c-kernel";
  return up;
}

std::string exe_presets_dir() {
  // Preset snapshots are supplied by the consumer: mounting-side layout at
  // bin/../presets/snapmaker; standalone borrowed copies use the default
  // <asset root>/presets/snapmaker; empty return = use the default
  std::string p = exe_dir() + "/../presets/snapmaker";
  return has_dir(p) ? p : "";
}

// Axis-aligned cube (8 vertices, 12 triangles, same as the convert_mesh example)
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

// Two archives equal at entry level (name order + per-entry bytes; whole-file comparison would be disturbed by zip second-resolution timestamps)
bool same_entries(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first || a.entries[i].second != b.entries[i].second)
      return false;
  return true;
}

// Load the buffer artifact after writing it to disk (entry comparison / validity checks all go through ThreemfDoc::load)
u1c::Result<u1c::ThreemfDoc> load_buffer(const std::string& path,
                                         const std::vector<uint8_t>& bytes) {
  if (!u1c::fsio::write_file(
          path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
    return u1c::fail(u1c::ErrKind::Io, "buffer write to disk failed: " + path);
  return u1c::ThreemfDoc::load(path);
}

}  // namespace

int main() {
  u1c::init(exe_asset_root(), exe_presets_dir());

  // Three meshes: two with explicit colors + one with default name/color; the
  // third carries one degenerate triangle (dropped_degenerate path -- both
  // exits' counts must appear consistently in the same report)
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
    req.meshes.push_back({"", "", pos2, idx2});  // default name mesh_3 / color #808080
    req.options = u1c::Json{{"nozzle", "0.4"}, {"layer_height", "0.2"}};
    return req;
  };

  namespace fs = std::filesystem;
  std::string tmp = (fs::temp_directory_path() / "u1c_mesh_buffer_test").string();
  u1c::fsio::make_dirs(tmp);
  std::string out_path = tmp + "/mesh.3mf";

  // On-disk version (reference)
  u1c::Result<u1c::Json> file_r = u1c::conv::mesh_to_3mf(build_req(out_path));
  check(file_r.has_value(), "mesh_to_3mf on-disk succeeds",
        file_r.has_value() ? "" : file_r.error().message);
  if (!file_r) {
    std::printf("\nFAILED: %d\n", g_failed + 1);
    return 2;
  }
  u1c::Result<u1c::ThreemfDoc> on_disk = u1c::ThreemfDoc::load(out_path);
  check(on_disk.has_value(), "on-disk artifact opens with ThreemfDoc::load",
        on_disk.has_value() ? "" : on_disk.error().message);

  // In-memory output version
  u1c::Result<u1c::conv::ThreemfBuffer> buf_r = u1c::conv::mesh_to_3mf_buffer(build_req(""));
  check(buf_r.has_value(), "mesh_to_3mf_buffer succeeds",
        buf_r.has_value() ? "" : buf_r.error().message);
  if (!buf_r) {
    std::printf("\nFAILED: %d\n", g_failed + 1);
    return 2;
  }
  const std::vector<uint8_t>& bytes = buf_r.value().data;
  std::string buf_path = tmp + "/from_buffer.3mf";
  u1c::Result<u1c::ThreemfDoc> buf_doc = load_buffer(buf_path, bytes);

  // 1. pack == save: entry-level byte-for-byte identical (zip metadata timestamps out of scope)
  check(buf_doc.has_value(), "buffer artifact opens with ThreemfDoc::load after writing to disk",
        buf_doc.has_value() ? "" : buf_doc.error().message);
  if (on_disk.has_value() && buf_doc.has_value()) {
    size_t n = buf_doc.value().entries.size();
    check(same_entries(on_disk.value(), buf_doc.value()), "buffer and on-disk byte-for-byte identical at entry level",
          std::to_string(n) + " entries");
  }

  // 2. Report alignment (except the output key)
  check(buf_r.value().report.value("output", std::string()) == "<memory>",
        "buffer report output = <memory>");
  u1c::Json rep_file = file_r.value();
  rep_file["output"] = "<memory>";
  check(rep_file == buf_r.value().report, "report dict matches key-for-key");

  // 3. Valid archive: key entries present (load already verified in 1)
  if (buf_doc.has_value())
    check(buf_doc.value().has("3D/3dmodel.model") &&
              buf_doc.value().has("Metadata/project_settings.config") &&
              buf_doc.value().has("Metadata/model_settings.config"),
          "key entries present (main model + two configs)");

  // 4. Determinism: same request across calls yields identical entry bytes
  {
    u1c::Result<u1c::conv::ThreemfBuffer> again = u1c::conv::mesh_to_3mf_buffer(build_req(""));
    bool ok = again.has_value();
    if (ok) {
      u1c::Result<u1c::ThreemfDoc> doc2 =
          load_buffer(tmp + "/from_buffer_2.3mf", again.value().data);
      ok = doc2.has_value() && buf_doc.has_value() && same_entries(buf_doc.value(), doc2.value());
    }
    check(ok, "same request across calls yields identical entry bytes");
  }

  // 5. Exit mutual exclusion
  {
    u1c::Result<u1c::conv::ThreemfBuffer> e1 = u1c::conv::mesh_to_3mf_buffer(build_req(out_path));
    check(!e1 && e1.error().kind == u1c::ErrKind::InvalidArgument &&
              e1.error().message.find("must be empty") != std::string::npos,
          "buffer version with non-empty output -> InvalidArgument",
          e1.has_value() ? "" : e1.error().message);
    u1c::Result<u1c::Json> e2 = u1c::conv::mesh_to_3mf(build_req(""));
    check(!e2 && e2.error().kind == u1c::ErrKind::InvalidArgument &&
              e2.error().message.find("must be non-empty") != std::string::npos,
          "on-disk version with empty output -> InvalidArgument",
          e2.has_value() ? "" : e2.error().message);
  }

  // 6. nodes scene graph: group "gear" (90° about Z, three leaves = box_20 x2
  //    instances + box_15) + top-level standalone leaf (box_10 with translation)
  //    -- both exits consistent / report assemblies/objects kind/instances /
  //    determinism / negative cases (empty node, index out of range)
  {
    auto build_tree = [&](const std::string& out) {
      u1c::conv::MeshRequest req;
      req.output = out;
      req.meshes.push_back({"box_20", "#ff0000", pos0, idx0});
      req.meshes.push_back({"box_15", "#00ff00", pos1, idx1});
      req.meshes.push_back({"box_10", "#0000ff", pos2, idx2});
      u1c::conv::MeshTransform gtf;  // group: rotate 90° about Z
      gtf.rotation[2] = 90;
      u1c::conv::MeshTransform l0;  // in-group leaf 1: translate (10,0,0)
      l0.translation[0] = 10;
      // property slot takes an explicit Json::object(): once fields were inserted, a trailing {} would bind to property by mistake
      u1c::conv::SceneNode group{"gear", std::nullopt, gtf, std::nullopt,
                                 u1c::Json::object(), {}};
      group.children.push_back({"", size_t(0), l0, std::nullopt, u1c::Json::object(), {}});
      group.children.push_back({"", size_t(1), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json::object(), {}});
      group.children.push_back({"", size_t(0), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json::object(), {}});
      req.nodes.push_back(std::move(group));
      u1c::conv::MeshTransform top;  // top-level standalone leaf: translate (60,0,0)
      top.translation[0] = 60;
      req.nodes.push_back({"", size_t(2), top, std::nullopt, u1c::Json::object(), {}});
      req.options = u1c::Json{{"nozzle", "0.4"}, {"layer_height", "0.2"}};
      return req;
    };
    std::string tree_out = tmp + "/tree.3mf";
    u1c::Result<u1c::Json> tf = u1c::conv::mesh_to_3mf(build_tree(tree_out));
    check(tf.has_value(), "nodes request on-disk succeeds", tf.has_value() ? "" : tf.error().message);
    u1c::Result<u1c::conv::ThreemfBuffer> tb = u1c::conv::mesh_to_3mf_buffer(build_tree(""));
    check(tb.has_value(), "nodes request buffer succeeds", tb.has_value() ? "" : tb.error().message);
    if (tf && tb) {
      u1c::Result<u1c::ThreemfDoc> td = u1c::ThreemfDoc::load(tree_out);
      u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/tree_from_buffer.3mf", tb.value().data);
      check(td.has_value() && bd.has_value() && same_entries(td.value(), bd.value()),
            "nodes request: both exits byte-for-byte identical at entry level");
      u1c::Result<u1c::conv::ThreemfBuffer> tb2 = u1c::conv::mesh_to_3mf_buffer(build_tree(""));
      bool det = tb2.has_value();
      if (det) {
        u1c::Result<u1c::ThreemfDoc> d2 =
            load_buffer(tmp + "/tree_from_buffer_2.3mf", tb2.value().data);
        det = d2.has_value() && bd.has_value() && same_entries(bd.value(), d2.value());
      }
      check(det, "nodes request: identical entry bytes across calls (group object p:UUID seed determinism)");
      u1c::Json tr = tb.value().report;
      tr["output"] = tree_out;
      check(tr == tf.value(), "nodes request: report dict matches key-for-key (after output normalization)");
      const u1c::Json& rep = tf.value();
      check(rep.contains("assemblies") && rep["assemblies"].size() == 1 &&
                rep["assemblies"][0] == "gear",
            "report assemblies = [gear]");
      const u1c::Json* gear = nullptr;
      const u1c::Json* single = nullptr;
      for (const auto& o : rep["objects"]) {
        if (o.value("name", std::string()) == "gear") gear = &o;
        if (o.value("name", std::string()) == "box_10") single = &o;
      }
      check(gear && gear->value("kind", std::string()) == "assembly" &&
                gear->at("parts").size() == 3,
            "objects contains gear container (kind=assembly, 3 parts)");
      check(single && single->value("kind", std::string()) == "model",
            "objects contains box_10 standalone object (kind=model)");
      auto instances = [&](const char* name) -> int {
        for (const auto& mrow : rep["models"])
          if (mrow.value("name", std::string()) == name) return mrow.value("instances", 0);
        return -1;
      };
      check(instances("box_20") == 2 && instances("box_15") == 1 && instances("box_10") == 1,
            "instance counts: box_20 double reference 2, box_15/box_10 one each");
    }
    {
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes.clear();
      req.nodes.push_back({"empty", std::nullopt, {}, {}});
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find("must reference resource or contain children") != std::string::npos,
            "negative: empty node errors", e.has_value() ? "" : e.error().message);
    }
    {
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes.push_back({"", size_t(9), {}, std::nullopt, u1c::Json::object(), {}});
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find("index out of range") != std::string::npos,
            "negative: resource index out of range errors", e.has_value() ? "" : e.error().message);
    }
    {
      // plate multi-plate: top-level group gear -> plate 2, top-level standalone
      // leaf -> plate 1; in-group member leaf plate passed through as-is
      // -> core warning "has no effect"
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes[0].plate = 2;
      req.nodes[0].children[1].plate = 3;
      u1c::Result<u1c::conv::ThreemfBuffer> pb = u1c::conv::mesh_to_3mf_buffer(req);
      check(pb.has_value(), "plate multi-plate request succeeds", pb.has_value() ? "" : pb.error().message);
      if (pb) {
        const u1c::Json& rep = pb.value().report;
        const u1c::Json* gear = nullptr;
        const u1c::Json* single = nullptr;
        for (const auto& o : rep["objects"]) {
          if (o.value("name", std::string()) == "gear") gear = &o;
          if (o.value("name", std::string()) == "box_10") single = &o;
        }
        check(gear && gear->value("plate", 0) == 2 && single && single->value("plate", 0) == 1,
              "objects[].plate: gear->2, box_10->1");
        bool warned = false;
        for (const auto& w : rep["warnings"])
          if (w.get_ref<const std::string&>().find("plate has no effect") != std::string::npos)
            warned = true;
        check(warned, "member plate warning (no effect)");
        const u1c::Json& plates = rep["placement"]["plates"];
        check(plates.size() == 2 &&
                  plates[1]["center"] == u1c::Json::array({459.5, 136.0}),
              "placement.plates plate 2 center = plate center + bed width x1.2");
      }
    }
    {
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes[1].plate = -1;
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find("plate") != std::string::npos,
            "negative: negative plate errors", e.has_value() ? "" : e.error().message);
    }
    {
      u1c::conv::MeshRequest req = build_tree("");
      req.nodes[1].plate = 3;  // only 1 and 3 -- non-contiguous
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find("plate numbers must be contiguous starting from 1") != std::string::npos,
            "negative: non-contiguous plate numbers error", e.has_value() ? "" : e.error().message);
    }
  }

  // 7. options full key table (direct-write process keys): multi-type happy
  //    path on-disk/echo/diff/events + determinism + error surface (same table
  //    and message text as manifest settings; values validated only, not
  //    normalized -- on-disk form is all strings, vector keys take arrays or
  //    scalar pass-through)
  {
    auto craft_req = [&] {
      u1c::conv::MeshRequest req = build_req("");
      req.options = u1c::Json{
          {"nozzle", "0.4"},                                // slot key (machine reselection)
          {"layer_height", "0.16"},                         // coFloat (overrides the process preset)
          {"initial_layer_print_height", "1.8"},            // coFloat
          {"wall_loops", "3"},                              // coInt
          {"sparse_infill_density", "15%"},                 // coPercent original form including %
          {"enable_arc_fitting", "1"},                      // coBool
          {"ironing_type", "top"},                          // coEnum hit
          {"notes", ""},                                    // coString any string (including empty)
          {"default_acceleration", u1c::Json::array({"3000", "2000"})},  // coFloats array
          {"initial_layer_speed", "35"}};                   // coFloats scalar pass-through
      return req;
    };
    u1c::Result<u1c::conv::ThreemfBuffer> hb = u1c::conv::mesh_to_3mf_buffer(craft_req());
    check(hb.has_value(), "7 multi-type process keys convert successfully", hb.has_value() ? "" : hb.error().message);
    if (hb) {
      const u1c::Json& st = hb.value().report["settings"];
      check(st["layer_height"] == "0.16" && st["initial_layer_print_height"] == "1.8" &&
                st["wall_loops"] == "3" && st["sparse_infill_density"] == "15%" &&
                st["enable_arc_fitting"] == "1" && st["ironing_type"] == "top" &&
                st["notes"] == "" && st["default_acceleration"].size() == 2 &&
                st["default_acceleration"][1] == "2000" && st["initial_layer_speed"] == "35",
            "7 settings echoed verbatim after validation (arrays not collapsed / scalar pass-through)", st.dump());
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/craft.3mf", hb.value().data);
      check(doc.has_value(), "7 override artifact loads", doc.has_value() ? "" : doc.error().message);
      if (doc) {
        u1c::Result<u1c::Json> ps = doc.value().get_json("Metadata/project_settings.config");
        bool land = false;
        if (ps) {
          const u1c::Json& cfg = ps.value();
          land = cfg["layer_height"] == "0.16" && cfg["initial_layer_print_height"] == "1.8" &&
                 cfg["wall_loops"] == "3" && cfg["sparse_infill_density"] == "15%" &&
                 cfg["enable_arc_fitting"] == "1" && cfg["ironing_type"] == "top" &&
                 cfg["notes"] == "" && cfg["default_acceleration"].size() == 2 &&
                 cfg["default_acceleration"][0] == "3000" &&
                 cfg["initial_layer_speed"] == "35";
        }
        check(land, "7 process keys written key-by-key into project_settings (verbatim on disk)",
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
            "7 overridden keys with real diffs enter different_settings_to_system (process list)", proc.dump());
      bool saw_lh = false;
      for (const auto& e : hb.value().report["events"])
        if (e.contains("stage") && e["stage"] == "overrides" && e["key"] == "layer_height" &&
            e["to"] == "0.16")
          saw_lh = true;
      check(saw_lh, "7 events contain overrides stage (key/to)", hb.value().report["events"].dump());
      u1c::Result<u1c::conv::ThreemfBuffer> hb2 = u1c::conv::mesh_to_3mf_buffer(craft_req());
      bool det = hb2.has_value();
      if (det) {
        u1c::Result<u1c::ThreemfDoc> doc2 = load_buffer(tmp + "/craft_2.3mf", hb2.value().data);
        det = doc2.has_value() && doc.has_value() && same_entries(doc.value(), doc2.value());
      }
      check(det, "7 override request deterministic across two runs", hb2.has_value() ? "" : hb2.error().message);
    }
    auto opt_err = [&](const u1c::Json& opt, const char* needle, const char* what) {
      u1c::conv::MeshRequest req = build_req("");
      req.options = opt;
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find(needle) != std::string::npos,
            what, e.has_value() ? "" : e.error().message);
    };
    opt_err(u1c::Json{{"wall_loops", 3}}, "settings.wall_loops: must be a string",
            "7 numeric value errors (validate-only; pass the on-disk form)");
    opt_err(u1c::Json{{"enable_arc_fitting", "yes"}}, "settings.enable_arc_fitting: must be \"0\" or \"1\"",
            "7 coBool other than 0/1 errors");
    opt_err(u1c::Json{{"ironing_type", "zzz"}},
            "settings.ironing_type: must be one of the following values: no ironing, top, topmost, solid",
            "7 coEnum miss errors");
    opt_err(u1c::Json{{"layer_height", "abc"}}, "settings.layer_height: not a valid number: abc",
            "7 unparseable numeric key errors");
    opt_err(u1c::Json{{"wall_loops", "1.5"}}, "settings.wall_loops: must be an integer",
            "7 fractional integer override rejected");
    opt_err(u1c::Json{{"sparse_infill_density", "101%"}}, "settings.sparse_infill_density: must be in range",
            "7 out-of-range percentage override rejected");
    opt_err(u1c::Json{{"default_acceleration", u1c::Json::array({"3000", "nan"})}},
            "settings.default_acceleration[1]: must be a finite number",
            "7 non-finite vector element reports its index");
    opt_err(u1c::Json{{"default_acceleration", u1c::Json::array()}},
            "settings.default_acceleration: array must not be empty", "7 vector key empty array errors");
    opt_err(u1c::Json{{"default_acceleration", u1c::Json::array({"3000", 2000})}},
            "settings.default_acceleration[1]: must be a string",
            "7 non-string array element errors (per-element path)");
    opt_err(u1c::Json{{"threads", "8"}}, "settings: unknown field threads",
            "7 unknown key errors (threads not in the table, same message text as manifest/glb)");
  }

  // 8. Per-node property: group = object level / in-group leaf = part level
  //    (each edge of the same mesh carries its own property) / top-level
  //    standalone leaf = object level -- XML lands in model_settings
  //    <object>/<part> blocks + report echo + nested group warning + empty
  //    property byte-for-byte unchanged; error surface same as the
  //    settings table (extruder/slot key/array/unknown key/non-string/coBool verbatim)
  {
    auto prop_tree = [&](const std::string& out) {
      u1c::conv::MeshRequest req;
      req.output = out;
      req.meshes.push_back({"box_20", "#ff0000", pos0, idx0});
      req.meshes.push_back({"box_15", "#00ff00", pos1, idx1});
      req.meshes.push_back({"box_10", "#0000ff", pos2, idx2});
      u1c::conv::MeshTransform gtf;  // group: rotate 90° about Z
      gtf.rotation[2] = 90;
      u1c::conv::MeshTransform l0;  // in-group leaf 1: translate (10,0,0)
      l0.translation[0] = 10;
      u1c::conv::SceneNode group{"gear", std::nullopt, gtf, std::nullopt,
                                 u1c::Json{{"sparse_infill_density", "15%"}}, {}};  // object level
      group.children.push_back({"", size_t(0), l0, std::nullopt,
                                u1c::Json{{"sparse_infill_pattern", "gyroid"}}, {}});  // part level
      group.children.push_back({"", size_t(1), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json::object(), {}});  // part without property emits no key
      group.children.push_back({"", size_t(0), u1c::conv::MeshTransform{}, std::nullopt,
                                u1c::Json{{"wall_loops", "4"}}, {}});  // second edge of the same mesh with its own property
      req.nodes.push_back(std::move(group));
      u1c::conv::MeshTransform top;  // top-level standalone leaf = object level
      top.translation[0] = 60;
      req.nodes.push_back({"", size_t(2), top, std::nullopt,
                           u1c::Json{{"wall_loops", "3"}}, {}});
      req.options = u1c::Json{{"nozzle", "0.4"}, {"layer_height", "0.2"}};
      return req;
    };
    u1c::Result<u1c::conv::ThreemfBuffer> pb = u1c::conv::mesh_to_3mf_buffer(prop_tree(""));
    check(pb.has_value(), "8 property request converts successfully", pb.has_value() ? "" : pb.error().message);
    if (pb) {
      const u1c::Json& rep = pb.value().report;
      const u1c::Json* gear = nullptr;
      const u1c::Json* single = nullptr;
      for (const auto& o : rep["objects"]) {
        if (o.value("name", std::string()) == "gear") gear = &o;
        if (o.value("name", std::string()) == "box_10") single = &o;
      }
      check(gear && gear->at("property") == u1c::Json{{"sparse_infill_density", "15%"}},
            "8 report objects[].property: group object-level echo");
      check(single && single->at("property") == u1c::Json{{"wall_loops", "3"}},
            "8 report objects[].property: top-level standalone leaf object-level echo");
      check(gear && gear->at("parts").size() == 3 &&
                gear->at("parts")[0].value("property", u1c::Json()) ==
                    u1c::Json{{"sparse_infill_pattern", "gyroid"}} &&
                !gear->at("parts")[1].contains("property") &&  // part without property emits no key
                gear->at("parts")[2].value("property", u1c::Json()) ==
                    u1c::Json{{"wall_loops", "4"}},
            "8 report parts[].property: per-edge properties for multi-instance, no key without property", rep.dump());
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/prop.3mf", pb.value().data);
      check(doc.has_value(), "8 property artifact loads", doc.has_value() ? "" : doc.error().message);
      if (doc) {
        const std::string* ms = doc.value().get_text(u1c::MODEL_SETTINGS);
        // Line-leading indentation marks the block position (\n-anchored to
        // prevent substring misses on 6-space lines): lines inside <object>
        // blocks are 4 spaces, inside <part> blocks 6 spaces; object-level
        // lines are <object> trailing lines (right after <part>), part-level
        // lines come after the part's name/matrix/extruder and before mesh_stat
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
        check(obj_ok, "8 object-level lines land in the <object> block (after extruder line, 4-space indent)",
              ms ? "" : "model_settings missing");
        check(part_ok, "8 part-level lines land in the <part> block (before mesh_stat, 6-space indent)",
              ms ? "" : "model_settings missing");
      }
      // Empty property = byte-level no-op: entry-level identical to the section 6 baseline tree (property all empty)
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
      check(noop, "8 empty property request byte-for-byte identical at entry level to the no-property baseline",
            bb.has_value() ? "" : bb.error().message);
    }
    {
      // Nested group property: "has no effect" warning (same as the plate case); root group object level still applies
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
      check(nb.has_value(), "8 nested group property request succeeds", nb.has_value() ? "" : nb.error().message);
      if (nb) {
        const u1c::Json& rep = nb.value().report;
        bool warned = false;
        for (const auto& w : rep["warnings"])
          if (w.get_ref<const std::string&>().find("(inner) is a nested assembly; property has no effect") !=
              std::string::npos)
            warned = true;
        check(warned, "8 nested group property warning (no effect)");
        check(rep["objects"][0].value("property", u1c::Json()) ==
                  u1c::Json{{"wall_loops", "2"}},
              "8 nested scenario: root group object level echoed as usual");
      }
    }
    auto prop_err = [&](const u1c::Json& property, const char* needle, const char* what) {
      u1c::conv::MeshRequest req = prop_tree("");
      req.nodes[0].property = property;  // top-level group slot (object-level entry)
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find(needle) != std::string::npos,
            what, e.has_value() ? "" : e.error().message);
    };
    prop_err(u1c::Json{{"extruder", "2"}},
             "manifest nodes[0].property.extruder: extruder is derived from model colors",
             "8 negative: extruder reserved key rejected (verbatim message)");
    prop_err(u1c::Json{{"nozzle", "0.6"}},
             "manifest nodes[0].property.nozzle: slot key nozzle (nozzle) is a project-global quantity",
             "8 negative: slot key rejected (role echoed)");
    prop_err(u1c::Json{{"default_acceleration", u1c::Json::array({"3000", "2000"})}},
             "manifest nodes[0].property.default_acceleration: vector keys (array form) are not supported yet",
             "8 negative: vector key array form rejected");
    prop_err(u1c::Json{{"threads", "8"}}, "manifest nodes[0].property.threads: unknown field threads",
             "8 negative: unknown key errors (off-table key)");
    prop_err(u1c::Json{{"wall_loops", 3}},
             "manifest nodes[0].property.wall_loops: must be a string (the kernel validates without normalizing; pass the on-disk form)",
             "8 negative: numeric value errors (validate-only)");
    prop_err(u1c::Json{{"enable_arc_fitting", "yes"}},
             "manifest nodes[0].property.enable_arc_fitting: must be \"0\" or \"1\"",
             "8 negative: coBool other than 0/1 errors (same validate_scalar source)");
    prop_err(u1c::Json{{"wall_loops", "-1"}}, "nodes[0].property.wall_loops: must be in range",
             "8 negative: per-node integer bounds checked");
    prop_err(u1c::Json{{"wall_loops", "1.5"}}, "nodes[0].property.wall_loops: must be an integer",
             "8 negative: per-node fractional integer rejected");
    prop_err(u1c::Json{{"layer_height", "inf"}}, "nodes[0].property.layer_height: must be a finite number",
             "8 negative: per-node non-finite value rejected");
    {
      // Child node path: in-group leaf property error carries the children[j] anchor
      u1c::conv::MeshRequest req = prop_tree("");
      req.nodes[0].children[1].property = u1c::Json{{"threads", "8"}};
      u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::mesh_to_3mf_buffer(req);
      check(!e && e.error().kind == u1c::ErrKind::InvalidArgument &&
                e.error().message.find(
                    "manifest nodes[0].children[1].property.threads: unknown field threads") !=
                    std::string::npos,
            "8 negative: in-group leaf path children[1] anchor", e.has_value() ? "" : e.error().message);
    }
  }

  if (g_failed) {
    std::printf("\nFAILED: %d\n", g_failed);
    return 2;
  }
  std::printf("\nall passed\n");
  return 0;
}
