// stl_to_3mf_buffer in-memory byte output parity (framework-free assert
// style, same as mesh_buffer_test):
//   1. single binary STL part: buffer is valid (ThreemfDoc::load opens it
//      after writing to disk, key entries present) + report shape
//      (output = "<memory>", no manifest key, models rows without
//      binary/bytes — the in-memory mode contract; flat requests emit no
//      assemblies key);
//   2. ASCII STL with the same geometry: entry-level byte-identical to the
//      binary version's output (both detection paths pass, identical weld
//      results);
//   3. determinism: the same request across calls yields identical entry
//      bytes (p:UUID is derived from the request content);
//   4. multiple parts on multiple plates (nodes top-level leaf plate,
//      semantics same as manifest): objects[].plate, placement.plates
//      details (plate 2 center = plate center + bed width x1.2),
//      model_settings two <plate> blocks;
//   5. default name/default color (empty → stl_<i+1> / #808080);
//   6. degenerate triangle filtering count (dropped_degenerate, semantics
//      same as the STL file path);
//   7. negative cases: empty assets / illegal name / duplicate name / bad
//      color / plate number contiguity (single part ≥2 and the 1+3 skip
//      forms, nodes plate) / bad STL bytes (empty, non-solid header, no
//      vertices) → Parse / options non-object / unknown key (same table,
//      same message as manifest settings) / unknown unit;
//   8. nodes assembly surface (semantics same as mesh_to_3mf): groups /
//      transforms / plate numbers / instance reuse + unreferenced stl placed
//      on its own plate + equivalence manifest check against the file
//      version's stl_to_3mf;
//   9. nodes property (semantics same as mesh_to_3mf): group = object level,
//      in-group leaf = part level, top-level standalone leaf = object
//      level — report echo + model_settings <object>/<part> block rows +
//      file-version manifest check + nested group warning + error surface.
//  10. settings.space_info provenance block (the only non-process
//      special-case key in options): given → Metadata/space_info.json entry
//      position and content (extendInfo passed through whole); unset → no
//      entry; error surface (non-object / unknown key / non-string).
//     (entry-level equality after p:UUID masking — the seed name carries no
//      .stl, same caliber as stl_e2e §15) + nodes-side negative cases
//      (empty node / index out of range / leaf carrying a name / group name
//      collision / duplicate top-level reference / negative plate number).
// Usage: u1c_stl_tests; the asset root defaults to exe/../.. (= repo root).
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
  // Two-hop probe: bin/.. with rules/ = standalone repo root; otherwise
  // bin/../u1c-kernel (mounting-side layout); if neither hits, return the
  // first hop — init's lazy-loading error message covers it
  std::string up = exe_dir() + "/..";
  if (has_dir(up + "/rules")) return up;
  if (has_dir(up + "/u1c-kernel/rules")) return up + "/u1c-kernel";
  return up;
}

std::string exe_presets_dir() {
  // Preset snapshots are the consumer's responsibility: the mounting-side
  // layout keeps them at bin/../presets/snapmaker; a standalone borrowed copy
  // falls back to the default <asset root>/presets/snapmaker — return empty
  // to use the default
  std::string p = exe_dir() + "/../presets/snapmaker";
  return has_dir(p) ? p : "";
}

// Axis-aligned cube triangle faces (same topology as mesh_buffer_test's
// push_box; expressed here as STL facets — each triangle's 3 vertices are
// written independently; welding yields the same 8 vertices 12 triangles)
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

// binary STL: 80B header (zero-filled) + uint32 triangle count + 50B per
// triangle (12B zero normal + 3x12B float vertices + 2B attr)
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

// ASCII STL: solid/facet normal/outer loop/vertex×3/endloop/endfacet
// (vertices %.9g — float round-trips exactly, the precondition for the weld
// result matching the binary version on the same geometry)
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

// Entry-level archive equality (name order + per-entry bytes; a whole-file
// comparison would be disturbed by zip's second-resolution timestamps)
bool same_entries(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first || a.entries[i].second != b.entries[i].second)
      return false;
  return true;
}

// p:UUID attribute value masking (the nodes front end's seed name carries no
// .stl; the equivalent manifest output differs only in the p:UUID attribute
// value — same comparison caliber as the mesh check in stl_e2e.py §15)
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

// Same as same_entries, entry bytes pass through p:UUID masking first
bool same_entries_masked(const u1c::ThreemfDoc& a, const u1c::ThreemfDoc& b) {
  if (a.entries.size() != b.entries.size()) return false;
  for (size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first ||
        mask_uuid(a.entries[i].second) != mask_uuid(b.entries[i].second))
      return false;
  return true;
}

// Buffer output written to disk then loaded (entry comparison/validity checks all go through ThreemfDoc::load)
u1c::Result<u1c::ThreemfDoc> load_buffer(const std::string& path,
                                         const std::vector<uint8_t>& bytes) {
  if (!u1c::fsio::write_file(
          path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
    return u1c::fail(u1c::ErrKind::Io, "failed to write buffer: " + path);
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

  // 1. Single binary STL part
  u1c::Result<u1c::conv::ThreemfBuffer> b1 =
      u1c::conv::stl_to_3mf_buffer(one(make_binary_stl(tris)));
  check(b1.has_value(), "single-part binary STL converts",
        b1.has_value() ? "" : b1.error().message);
  if (!b1) {
    std::printf("\nFAILED: %d\n", g_failed + 1);
    return 2;
  }
  const u1c::Json& rep = b1.value().report;
  check(rep.value("output", std::string()) == "<memory>", "report output = <memory>");
  check(!rep.contains("manifest"), "report has no manifest key (in-memory mode)");
  check(!rep.contains("assemblies"), "flat request emits no assemblies key");
  {
    const u1c::Json& m0 = rep["models"][0];
    check(rep["models"].size() == 1 && m0.value("name", std::string()) == "box" &&
              m0.value("triangles", 0) == 12 && m0.value("vertices", 0) == 8 &&
              m0.value("dropped_degenerate", 1) == 0 && m0.value("instances", 0) == 1,
          "models[0]: 8 vertices 12 triangles after welding, single instance");
    check(!m0.contains("binary") && !m0.contains("bytes"),
          "models[0] has no binary/bytes (in-memory mode)");
  }
  check(rep["settings"].value("nozzle", std::string()) == "0.4" &&
            rep["settings"].value("filament_preset", std::string()) == "Generic PLA",
        "settings defaults (nozzle 0.4 / Generic PLA)");
  u1c::Result<u1c::ThreemfDoc> doc1 = load_buffer(tmp + "/bin.3mf", b1.value().data);
  check(doc1.has_value(), "buffer opens with ThreemfDoc::load after being written to disk",
        doc1.has_value() ? "" : doc1.error().message);
  if (doc1.has_value())
    check(doc1.value().has("3D/3dmodel.model") &&
              doc1.value().has("Metadata/project_settings.config") &&
              doc1.value().has("Metadata/model_settings.config") &&
              doc1.value().has("3D/Objects/box.model"),
          "key entries present (main model + two configs + object file)");

  // 2. ASCII same geometry: entry-level byte-identical
  {
    u1c::Result<u1c::conv::ThreemfBuffer> b2 =
        u1c::conv::stl_to_3mf_buffer(one(make_ascii_stl(tris)));
    check(b2.has_value(), "ASCII STL converts", b2.has_value() ? "" : b2.error().message);
    if (b2.has_value() && doc1.has_value()) {
      u1c::Result<u1c::ThreemfDoc> doc2 = load_buffer(tmp + "/ascii.3mf", b2.value().data);
      check(doc2.has_value() && same_entries(doc1.value(), doc2.value()),
            "ASCII and binary outputs on the same geometry are byte-identical per entry");
    }
  }

  // 3. Determinism: the same request across calls yields identical entry bytes
  {
    u1c::Result<u1c::conv::ThreemfBuffer> again =
        u1c::conv::stl_to_3mf_buffer(one(make_binary_stl(tris)));
    bool ok = again.has_value();
    if (ok) {
      u1c::Result<u1c::ThreemfDoc> doc2 = load_buffer(tmp + "/bin_2.3mf", again.value().data);
      ok = doc2.has_value() && doc1.has_value() && same_entries(doc1.value(), doc2.value());
    }
    check(ok, "same request across calls yields identical entry bytes");
  }

  // 4. Multiple parts on multiple plates: b1 plate 1 (unset), b2 plate 2, b3 plate 1 (nodes top-level leaf plate)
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
    check(r.has_value(), "multi-part multi-plate converts", r.has_value() ? "" : r.error().message);
    if (r.has_value()) {
      const u1c::Json& rp = r.value().report;
      auto plate_of = [&](const char* name) -> int {
        for (const auto& o : rp["objects"])
          if (o.value("name", std::string()) == name) return o.value("plate", 0);
        return -1;
      };
      check(rp["objects"].size() == 3 && plate_of("b1") == 1 && plate_of("b2") == 2 &&
                plate_of("b3") == 1,
            "objects[].plate: b1→1, b2→2, b3→1");
      const u1c::Json& plates = rp["placement"]["plates"];
      check(plates.size() == 2 && plates[1]["center"] == u1c::Json::array({459.5, 136.0}),
            "placement.plates plate 2 center = plate center + bed width x1.2");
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
        check(ms && nplates == 2, "model_settings two <plate> blocks (plater_id 1/2)");
      }
    }
  }

  // 5. Default name/default color
  {
    u1c::conv::StlRequest req;
    req.assets.push_back({make_binary_stl(tris), "", ""});
    u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::stl_to_3mf_buffer(req);
    check(r.has_value() && r.value().report["models"][0].value("name", std::string()) ==
                                "stl_1" &&
              r.value().report["models"][0].value("object_name", std::string()) == "stl_1",
          "empty name defaults to stl_1 (name/object_name)",
          r.has_value() ? "" : r.error().message);
    check(r.has_value() && r.value().report["filament_slots"][0].value("color",
                                                                       std::string()) ==
                                "#808080",
          "empty color defaults to #808080 (filament_slots)",
          r.has_value() ? "" : r.error().message);
  }

  // 6. Degenerate triangle: one triangle with coincident vertices → dropped count
  {
    std::vector<Tri> t = box_tris(20, 0, 0, 0);
    t.push_back(Tri{});  // all three vertices (0,0,0) — degenerate
    u1c::Result<u1c::conv::ThreemfBuffer> r =
        u1c::conv::stl_to_3mf_buffer(one(make_binary_stl(t)));
    check(r.has_value() &&
              r.value().report["models"][0].value("dropped_degenerate", 0) == 1 &&
              r.value().report["models"][0].value("triangles", 0) == 12,
          "degenerate triangle filtering count (kept 12 / dropped 1)",
          r.has_value() ? "" : r.error().message);
  }

  // 7. Negative cases
  auto expect_err = [&](const u1c::conv::StlRequest& req, u1c::ErrKind kind,
                        const char* needle, const char* what) {
    u1c::Result<u1c::conv::ThreemfBuffer> e = u1c::conv::stl_to_3mf_buffer(req);
    check(!e && e.error().kind == kind &&
              e.error().message.find(needle) != std::string::npos,
          what, e.has_value() ? "" : e.error().message);
  };
  {
    u1c::conv::StlRequest req;  // empty assets
    expect_err(req, u1c::ErrKind::InvalidArgument, "assets: must be a non-empty array",
               "negative: empty assets errors");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.assets[0].name = "a/b";
    expect_err(req, u1c::ErrKind::InvalidArgument, "illegal characters",
               "negative: name with a path separator errors");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.assets.push_back({make_binary_stl(tris), "box", "#00ff00"});
    expect_err(req, u1c::ErrKind::InvalidArgument, "duplicate model name", "negative: duplicate name errors");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.assets[0].color = "#12345";
    expect_err(req, u1c::ErrKind::InvalidArgument, "color must look like #RRGGBB",
               "negative: bad color errors");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    u1c::conv::SceneNode leaf;
    leaf.resource = 0;
    leaf.plate = u1c::conv::PlateId{2};
    req.nodes.push_back(leaf);
    expect_err(req, u1c::ErrKind::InvalidArgument, "plate numbers must be contiguous starting from 1",
               "negative: single part with plate 2 errors (plate 1 missing)");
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
    expect_err(req, u1c::ErrKind::InvalidArgument, "plate numbers must be contiguous starting from 1",
               "negative: plate number skip (1+3) errors");
  }
  {
    u1c::conv::StlRequest req = one(std::vector<uint8_t>{});
    expect_err(req, u1c::ErrKind::Parse, "unrecognized STL format", "negative: empty bytes errors");
  }
  {
    std::string s = "garbage";  // no solid prefix, does not satisfy the binary size formula
    u1c::conv::StlRequest req = one(std::vector<uint8_t>(s.begin(), s.end()));
    expect_err(req, u1c::ErrKind::Parse, "unrecognized STL format", "negative: non-solid header errors");
  }
  {
    std::string s = "solid part\nendsolid part\n";  // ASCII with no vertices
    u1c::conv::StlRequest req = one(std::vector<uint8_t>(s.begin(), s.end()));
    expect_err(req, u1c::ErrKind::Parse, "no valid triangles", "negative: ASCII with no vertices errors");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.options = u1c::Json::array({"x"});
    expect_err(req, u1c::ErrKind::InvalidArgument, "options: must be an object",
               "negative: options non-object errors");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.options = u1c::Json{{"threads", "8"}};
    expect_err(req, u1c::ErrKind::InvalidArgument, "unknown field threads",
               "negative: options unknown key errors (same table, same message as manifest settings)");
  }
  {
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.unit = "furlong";
    expect_err(req, u1c::ErrKind::InvalidArgument, "unknown unit", "negative: unknown unit errors");
  }

  // 8. nodes assembly surface (semantics same as mesh_to_3mf): groups / transforms / plate numbers / instance reuse + comparison
  {
    std::vector<uint8_t> body_b = make_binary_stl(box_tris(20, 0, 0, 0));
    std::vector<uint8_t> axle_b = make_binary_stl(box_tris(6, 0, 0, 0));
    std::vector<uint8_t> bolt_b = make_binary_stl(box_tris(4, 0, 0, 0));
    auto nreq = [&] {
      u1c::conv::StlRequest req;
      req.options = u1c::Json{{"nozzle", "0.6"}};
      req.assets.push_back({body_b, "body", "#ff0000"});
      req.assets.push_back({axle_b, "axle", "#00ff00"});
      req.assets.push_back({bolt_b, "bolt", "#0000ff"});  // not on the tree → standalone model
      u1c::conv::SceneNode gear;  // root group (plate 2): body×2 (one translated) + axle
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
    check(nb.has_value(), "8 nodes form converts", nb.has_value() ? "" : nb.error().message);
    if (nb.has_value()) {
      // File-version control group: an equivalent v2 manifest (same tree shape; bolt unreferenced → top-level standalone)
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
      check(fr.has_value(), "8 file-version control group succeeds", fr.has_value() ? "" : fr.error().message);
      if (fr.has_value()) {
        u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(fout);
        u1c::Result<u1c::ThreemfDoc> bd =
            load_buffer(tmp + "/nodes_from_buffer.3mf", nb.value().data);
        check(fd.has_value() && bd.has_value() && same_entries_masked(fd.value(), bd.value()),
              "8 nodes form matches the file version entry-level after p:UUID masking");
      }
      const u1c::Json& rp = nb.value().report;
      check(rp.value("output", std::string()) == "<memory>" && !rp.contains("manifest"),
            "8 report in-memory mode shape (output = <memory>, no manifest key)");
      check(rp["assemblies"].size() == 1 && rp["assemblies"][0] == "gear",
            "8 report assemblies = [gear]");
      check(rp["settings"].value("nozzle", std::string()) == "0.6",
            "8 settings comes from options (nozzle 0.6)");
      const u1c::Json* gear = nullptr;
      const u1c::Json* bolt = nullptr;
      for (const auto& o : rp["objects"]) {
        if (o.value("name", std::string()) == "gear") gear = &o;
        if (o.value("name", std::string()) == "bolt") bolt = &o;
      }
      check(gear && gear->value("kind", std::string()) == "assembly" &&
                gear->at("parts").size() == 3 && gear->value("plate", 0) == 2,
            "8 objects contains the gear container (3 parts, plate 2)");
      check(bolt && bolt->value("kind", std::string()) == "model" &&
                bolt->value("plate", 0) == 1,
            "8 objects contains bolt as a standalone object (plate 1)");
      check(rp["placement"]["plates"].size() == 2, "8 placement.plates two plates");
      auto inst = [&](const char* n) -> int {
        for (const auto& r0 : rp["models"])
          if (r0.value("name", std::string()) == n) return r0.value("instances", 0);
        return -1;
      };
      check(inst("body") == 2 && inst("axle") == 1, "8 body two instances / axle one instance");
      bool parent_warn = false;  // the machine-chain fallback warning for nozzle 0.6 is expected; only check the parent face
      for (const auto& w : rp["warnings"])
        if (w.get_ref<const std::string&>().find("children take precedence") != std::string::npos)
          parent_warn = true;
      check(!parent_warn, "8 no parent-consistency warning (the synthesis side backfills)");
    }
    {
      u1c::conv::StlRequest req = nreq();
      u1c::conv::SceneNode empty;  // neither resource nor children
      req.nodes[0].children.push_back(empty);
      expect_err(req, u1c::ErrKind::InvalidArgument,
                 "node must reference resource or contain children", "8 negative: empty node errors");
    }
    {
      u1c::conv::StlRequest req = nreq();
      req.nodes[0].children[1].resource = 3;  // out of range (assets count 3)
      expect_err(req, u1c::ErrKind::InvalidArgument, "index out of range",
                 "8 negative: resource index out of range errors");
    }
    {
      u1c::conv::StlRequest req = nreq();
      u1c::conv::SceneNode leaf;  // top-level leaf carrying a name
      leaf.resource = 2;
      leaf.name = "renamed";
      req.nodes.push_back(leaf);
      expect_err(req, u1c::ErrKind::InvalidArgument, "leaf nodes do not carry a name",
                 "8 negative: leaf node carrying a name errors");
    }
    {
      u1c::conv::StlRequest req = nreq();
      req.nodes[0].name = "body";  // group name collides with an asset name
      expect_err(req, u1c::ErrKind::InvalidArgument, "assets: duplicate model name: body",
                 "8 negative: group name duplicating an asset name errors");
    }
    {
      u1c::conv::StlRequest req = nreq();
      u1c::conv::SceneNode top1, top2;  // two top-level leaves of the same asset
      top1.resource = 0;
      top2.resource = 0;
      req.nodes.push_back(top1);
      req.nodes.push_back(top2);
      expect_err(req, u1c::ErrKind::InvalidArgument, "referenced by multiple top-level nodes",
                 "8 negative: duplicate top-level reference errors");
    }
    {
      u1c::conv::StlRequest req = nreq();
      // plate number beyond int range (uint32_t wraps to negative → caught by the same error face)
      req.nodes[0].children[0].plate = u1c::conv::PlateId{4294967295u};
      expect_err(req, u1c::ErrKind::InvalidArgument, "must be an integer >=1",
                 "8 negative: node plate number out of range errors");
    }
  }

  // 9. nodes property (semantics same as mesh_to_3mf): group = object level,
  //    in-group leaf = part level (multiple instances of the same asset carry
  //    their own properties), top-level standalone leaf = object level —
  //    report echo + model_settings <object>/<part> block rows + file-version
  //    v2 manifest check + nested group warning + error surface
  //    (table-level validation same as the mesh/manifest face)
  {
    std::vector<uint8_t> body_b = make_binary_stl(box_tris(20, 0, 0, 0));
    std::vector<uint8_t> axle_b = make_binary_stl(box_tris(6, 0, 0, 0));
    std::vector<uint8_t> bolt_b = make_binary_stl(box_tris(4, 0, 0, 0));
    auto preq = [&] {
      u1c::conv::StlRequest req;
      req.assets.push_back({body_b, "body", "#ff0000"});
      req.assets.push_back({axle_b, "axle", "#00ff00"});
      req.assets.push_back({bolt_b, "bolt", "#0000ff"});  // top-level standalone leaf = object level
      u1c::conv::SceneNode gear;  // root group: body×2 (one with part-level property) + axle
      gear.name = "gear";
      gear.property = u1c::Json{{"sparse_infill_density", "15%"}};  // object level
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
    check(pb.has_value(), "9 property request converts", pb.has_value() ? "" : pb.error().message);
    if (pb.has_value()) {
      // File-version control group: an equivalent v2 manifest (same tree with property)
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
      check(fr.has_value(), "9 file-version control group succeeds", fr.has_value() ? "" : fr.error().message);
      if (fr.has_value()) {
        u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(dir + "/out.3mf");
        u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/prop_from_buffer.3mf", pb.value().data);
        check(fd.has_value() && bd.has_value() && same_entries_masked(fd.value(), bd.value()),
              "9 nodes property matches the file-version manifest entry-level after p:UUID masking");
      }
      const u1c::Json& rp = pb.value().report;
      const u1c::Json* gear = nullptr;
      const u1c::Json* bolt = nullptr;
      for (const auto& o : rp["objects"]) {
        if (o.value("name", std::string()) == "gear") gear = &o;
        if (o.value("name", std::string()) == "bolt") bolt = &o;
      }
      check(gear && gear->at("property") == u1c::Json{{"sparse_infill_density", "15%"}},
            "9 report objects[].property: group object-level echo");
      check(bolt && bolt->at("property") == u1c::Json{{"wall_loops", "3"}},
            "9 report objects[].property: top-level standalone leaf object-level echo");
      check(gear && gear->at("parts").size() == 3 &&
                gear->at("parts")[0].value("property", u1c::Json()) ==
                    u1c::Json{{"sparse_infill_pattern", "gyroid"}} &&
                !gear->at("parts")[1].contains("property") &&
                gear->at("parts")[2].value("property", u1c::Json()) ==
                    u1c::Json{{"wall_loops", "4"}},
            "9 report parts[].property: per-instance properties on multi-instance edges, no key emitted when absent");
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/prop_stl.3mf", pb.value().data);
      check(doc.has_value(), "9 property output loads", doc.has_value() ? "" : doc.error().message);
      if (doc.has_value()) {
        const std::string* ms = doc.value().get_text(u1c::MODEL_SETTINGS);
        // Leading indent marks the block position (\n-anchored): rows inside
        // <object> blocks are 4 spaces, inside <part> blocks 6 spaces
        check(ms && ms->find("\n    <metadata key=\"sparse_infill_density\" value=\"15%\"/>\n"
                            "    <part ") != std::string::npos &&
                  ms->find("\n    <metadata key=\"wall_loops\" value=\"3\"/>\n"
                           "    <part ") != std::string::npos,
              "9 object-level rows land in the <object> block (4-space indent, before <part>)");
        check(ms && ms->find("\n      <metadata key=\"sparse_infill_pattern\" value=\"gyroid\"/>\n"
                            "      <mesh_stat") != std::string::npos &&
                  ms->find("\n      <metadata key=\"wall_loops\" value=\"4\"/>\n"
                           "      <mesh_stat") != std::string::npos,
              "9 part-level rows land in the <part> block (6-space indent, before mesh_stat)");
      }
    }
    {
      // Nested group property: "no effect" warning; the root group's object level still takes effect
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
      check(nb.has_value(), "9 nested group property request succeeds", nb.has_value() ? "" : nb.error().message);
      if (nb.has_value()) {
        const u1c::Json& rp = nb.value().report;
        bool warned = false;
        for (const auto& w : rp["warnings"])
          if (w.get_ref<const std::string&>().find(
                  "(inner) is a nested assembly; property has no effect") != std::string::npos)
            warned = true;
        check(warned, "9 nested group property \"no effect\" warning");
        check(rp["objects"][0].value("property", u1c::Json()) ==
                  u1c::Json{{"wall_loops", "2"}},
              "9 nested scenario root group object level still echoed");
      }
    }
    {
      u1c::conv::StlRequest req = preq();
      req.nodes[0].property = u1c::Json{{"extruder", "2"}};
      expect_err(req, u1c::ErrKind::InvalidArgument, "extruder is derived from model colors",
                 "9 negative: reserved extruder key rejected");
    }
    {
      u1c::conv::StlRequest req = preq();
      req.nodes[0].children[1].property = u1c::Json{{"threads", "8"}};
      expect_err(req, u1c::ErrKind::InvalidArgument,
                 "nodes[0].children[1].property.threads: unknown field threads",
                 "9 negative: unknown key errors (in-group leaf path anchor)");
    }
    {
      u1c::conv::StlRequest req = preq();
      req.nodes[0].property = u1c::Json{{"wall_loops", 3}};
      expect_err(req, u1c::ErrKind::InvalidArgument,
                 "must be a string (the kernel validates without normalizing; pass the on-disk form)",
                 "9 negative: numeric value errors (validate only, no normalization)");
    }
  }

  // 10. settings.space_info provenance block (the only non-process
  //     special-case key in options): given → Metadata/space_info.json entry
  //     position and content (extendInfo passed through whole); unset → no
  //     entry; error surface (non-object / unknown key / non-string).
  {
    u1c::Json si = u1c::Json{{"project_id", "1989982"},
                             {"export_id", "9891238"},
                             {"extendInfo", u1c::Json{{"user", "José Müller"}}}};
    u1c::conv::StlRequest req = one(make_binary_stl(tris));
    req.options = u1c::Json{{"space_info", si}};
    u1c::Result<u1c::conv::ThreemfBuffer> r = u1c::conv::stl_to_3mf_buffer(req);
    check(r.has_value(), "10 space_info converts", r.has_value() ? "" : r.error().message);
    if (r.has_value()) {
      u1c::Result<u1c::ThreemfDoc> doc = load_buffer(tmp + "/space.3mf", r.value().data);
      check(doc.has_value(), "10 output loads", doc.has_value() ? "" : doc.error().message);
      if (doc.has_value()) {
        size_t pos = doc.value().entries.size();
        for (size_t i = 0; i < doc.value().entries.size(); ++i)
          if (doc.value().entries[i].first == "Metadata/space_info.json") pos = i;
        check(pos + 1 < doc.value().entries.size() &&
                  doc.value().entries[pos - 1].first == "Metadata/model_settings.config" &&
                  doc.value().entries[pos + 1].first == "_rels/.rels",
              "10 entry position = after model_settings, before _rels/.rels");
        u1c::Result<u1c::Json> got = doc.value().get_json("Metadata/space_info.json");
        check(got.has_value() && got.value() == si, "10 content passed through whole (extendInfo)",
              got.has_value() ? "" : got.error().message);
      }
    }
    if (doc1.has_value())
      check(!doc1.value().has("Metadata/space_info.json"), "10 unset → no entry (§1 output)");
    {
      u1c::conv::StlRequest e = one(make_binary_stl(tris));
      e.options = u1c::Json{{"space_info", "x"}};
      expect_err(e, u1c::ErrKind::InvalidArgument,
                 "settings.space_info: must be an object", "10 negative: non-object errors");
    }
    {
      u1c::conv::StlRequest e = one(make_binary_stl(tris));
      e.options = u1c::Json{{"space_info", u1c::Json{{"project", 1}}}};
      expect_err(e, u1c::ErrKind::InvalidArgument,
                 "settings.space_info: unknown field project", "10 negative: unknown key errors");
    }
    {
      u1c::conv::StlRequest e = one(make_binary_stl(tris));
      e.options = u1c::Json{{"space_info", u1c::Json{{"project_id", 7}}}};
      expect_err(e, u1c::ErrKind::InvalidArgument,
                 "settings.space_info.project_id: must be a string",
                 "10 negative: non-string project_id errors");
    }
  }

  if (g_failed) {
    std::printf("\nFAILED: %d\n", g_failed);
    return 2;
  }
  std::printf("\nall passed\n");
  return 0;
}
