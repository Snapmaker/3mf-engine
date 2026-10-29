// threemf_to_3mf_buffer in-memory output parity (framework-free assert
// style, same as stl_buffer_test):
//   1. file entry ≡ buffer entry: identical archive entries (name order +
//      per-entry bytes) and identical reports except output ("<memory>") and
//      source (the buffer face reads bytes → no source key);
//   2. determinism: the same request across calls yields identical entry
//      bytes (p:UUID is derived from the request content);
//   3. exit mutual exclusion: buffer rejects non-empty output and non-empty
//      source; the file entry rejects source_bytes;
//   4. report shape: output = "<memory>", mode = "generic", no source key;
//      no artifact written to disk;
//   5. negatives through the buffer entry: garbage bytes → Threemf("not a
//      valid 3mf/zip", no path in message); package without a 3D model → Parse.
// Generic model mode only — the project/migration mode has no in-kernel
// fixture builder; its file path stays gated by the mounting repo's e2e /
// golden replay (both exits share the same body up to the pack fork).
// Usage: u1c_threemf_tests; the asset root defaults to exe/../.. (= repo root).
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "base/threemf.h"
#include "u1c/converters.hpp"  // u1c::conv::threemf_to_3mf(_buffer)
#include "u1c/error.hpp"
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

template <typename T>
bool err_is(const u1c::Result<T>& r, u1c::ErrKind k, const char* needle) {
  return !r && r.error().kind == k && r.error().message.find(needle) != std::string::npos;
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

// Buffer output written to disk then loaded (entry comparison/validity checks all go through ThreemfDoc::load)
u1c::Result<u1c::ThreemfDoc> load_buffer(const std::string& path,
                                         const std::vector<uint8_t>& bytes) {
  if (!u1c::fsio::write_file(
          path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
    return u1c::fail(u1c::ErrKind::Io, "failed to write buffer: " + path);
  return u1c::ThreemfDoc::load(path);
}

// File bytes → ThreemfRequest.source_bytes
std::vector<uint8_t> file_bytes(const std::string& path) {
  std::string raw;
  if (!u1c::fsio::read_file(path, raw)) return {};
  return std::vector<uint8_t>(raw.begin(), raw.end());
}

// ---- Minimal pure-model 3MF source (constants mirror generic3mf_e2e.py) ----

const char* kCt =
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType="
    "\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"model\" ContentType="
    "\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/></Types>";
const char* kRels =
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Target=\"/3D/3dmodel.model\" Id=\"rel0\" "
    "Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>"
    "</Relationships>";
const double kCubeV[8][3] = {{0, 0, 0}, {10, 0, 0}, {10, 10, 0}, {0, 10, 0},
                             {0, 0, 10}, {10, 0, 10}, {10, 10, 10}, {0, 10, 10}};
const int kCubeT[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4},
                           {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};

std::string cube_mesh() {
  std::string verts;
  char v[96];
  for (const auto& p : kCubeV) {
    std::snprintf(v, sizeof v, "<vertex x=\"%g\" y=\"%g\" z=\"%g\"/>", p[0], p[1], p[2]);
    verts += v;
  }
  std::string tris;
  char t[64];
  for (const auto& f : kCubeT) {
    std::snprintf(t, sizeof t, "<triangle v1=\"%d\" v2=\"%d\" v3=\"%d\"/>", f[0], f[1], f[2]);
    tris += t;
  }
  return "<mesh><vertices>" + verts + "</vertices><triangles>" + tris + "</triangles></mesh>";
}

std::string wrap_model(const std::string& resources, const std::string& build) {
  return "<model unit=\"millimeter\" xml:lang=\"en-US\" "
         "xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\">"
         "<resources>" +
         resources + "</resources><build>" + build + "</build></model>";
}

// [Content_Types] + rels + one model entry, no Metadata/project_settings.config
// (the generic branch trigger); load_raw is a plain zip read, so assembling
// via ThreemfDoc needs no extra container entries
void make_3mf(const std::string& path, const std::string& model_xml, bool with_model = true,
              bool with_rels = true) {
  u1c::ThreemfDoc doc;
  doc.set_text("[Content_Types].xml", kCt);
  if (with_rels) doc.set_text("_rels/.rels", kRels);
  if (with_model) doc.set_text("3D/3dmodel.model", model_xml);
  if (u1c::Result<void> saved = doc.save(path); !saved) {
    std::printf("FAIL fixture save %s — %s\n", path.c_str(), saved.error().message.c_str());
    ++g_failed;
  }
}

}  // namespace

int main() {
  u1c::init(exe_asset_root(), exe_presets_dir());
  namespace fs = std::filesystem;
  std::string tmp = (fs::temp_directory_path() / "u1c_threemf_buffer_test").string();
  u1c::fsio::make_dirs(tmp);

  std::string src = tmp + "/src.3mf";
  make_3mf(src, wrap_model("<object id=\"1\" type=\"model\">" + cube_mesh() + "</object>",
                           "<item objectid=\"1\"/>"));

  u1c::conv::ThreemfRequest br;  // buffer face: source arrives as bytes; source/output stay empty
  br.source_bytes = file_bytes(src);

  // ---- 1. file entry ≡ buffer entry -------------------------------------------------
  u1c::conv::ThreemfRequest fr;  // file face: same source via path
  fr.source = src;
  fr.output = tmp + "/out_file.3mf";
  u1c::Result<u1c::Json> f = u1c::conv::threemf_to_3mf(fr);
  check(f.has_value(), "1.1 file entry succeeds", f.has_value() ? "" : f.error().message);
  u1c::Result<u1c::conv::ThreemfBuffer> b = u1c::conv::threemf_to_3mf_buffer(br);
  check(b.has_value(), "1.2 buffer entry succeeds", b.has_value() ? "" : b.error().message);
  if (f && b) {
    u1c::Result<u1c::ThreemfDoc> fd = u1c::ThreemfDoc::load(tmp + "/out_file.3mf");
    u1c::Result<u1c::ThreemfDoc> bd = load_buffer(tmp + "/out_buf.3mf", b.value().data);
    check(fd.has_value() && bd.has_value(), "1.3 both artifacts open via ThreemfDoc::load");
    if (fd && bd) check(same_entries(fd.value(), bd.value()),
                        "1.4 buffer ≡ file (entry names + per-entry bytes)");
    u1c::Json frn = f.value();
    frn["output"] = "<memory>";
    frn.erase("source");  // bytes input carries no path → the buffer report has no source key
    check(frn == b.value().report, "1.5 reports equal except output/source");
  }

  // ---- 2. determinism -----------------------------------------------------------------
  {
    u1c::Result<u1c::conv::ThreemfBuffer> b2 = u1c::conv::threemf_to_3mf_buffer(br);
    check(b2.has_value(), "2.1 second buffer call succeeds", b2.has_value() ? "" : b2.error().message);
    if (b && b2) {
      u1c::Result<u1c::ThreemfDoc> d1 = load_buffer(tmp + "/det1.3mf", b.value().data);
      u1c::Result<u1c::ThreemfDoc> d2 = load_buffer(tmp + "/det2.3mf", b2.value().data);
      check(d1 && d2 && same_entries(d1.value(), d2.value()),
            "2.2 same request → identical entry bytes");
    }
  }

  // ---- 3. exit mutual exclusion --------------------------------------------------------
  {
    u1c::conv::ThreemfRequest bad = br;
    bad.output = tmp + "/x.3mf";
    check(err_is(u1c::conv::threemf_to_3mf_buffer(bad), u1c::ErrKind::InvalidArgument,
                 "output: must be empty"),
          "3.1 non-empty output → InvalidArgument (same contract as mesh)");
    u1c::conv::ThreemfRequest with_path = br;
    with_path.source = src;
    check(err_is(u1c::conv::threemf_to_3mf_buffer(with_path), u1c::ErrKind::InvalidArgument,
                 "source: must be empty"),
          "3.2 non-empty source → InvalidArgument (buffer reads source_bytes)");
    u1c::conv::ThreemfRequest with_bytes;
    with_bytes.source = src;
    with_bytes.source_bytes = br.source_bytes;
    check(err_is(u1c::conv::threemf_to_3mf(with_bytes), u1c::ErrKind::InvalidArgument,
                 "source_bytes: must be empty"),
          "3.3 file entry rejects source_bytes (path face)");
  }

  // ---- 4. report shape + nothing on disk ----------------------------------------------
  if (b) {
    check(b.value().report.value("output", std::string()) == "<memory>",
          "4.1 report output = <memory>");
    check(b.value().report.value("mode", std::string()) == "generic", "4.2 mode = generic");
    check(!b.value().report.contains("source"), "4.3 no source key (bytes input)");
  }
  check(!fs::exists(tmp + "/x.3mf"), "4.4 buffer request wrote no artifact");

  // ---- 5. negatives through the buffer entry -------------------------------------------
  {
    u1c::conv::ThreemfRequest garbage;
    garbage.source_bytes = {'P', 'K', 3, 4, 'j', 'u', 'n', 'k'};
    check(err_is(u1c::conv::threemf_to_3mf_buffer(garbage), u1c::ErrKind::Threemf,
                 "not a valid 3mf/zip"),
          "5.1 garbage bytes → Threemf error (message without path)");
    // No rels either — with a rels target find_root_model defers to the later
    // "3MF entry missing" error instead of the Parse branch asserted here
    std::string nomodel = tmp + "/nomodel.3mf";
    make_3mf(nomodel, "", false, false);
    u1c::conv::ThreemfRequest nm;
    nm.source_bytes = file_bytes(nomodel);
    check(err_is(u1c::conv::threemf_to_3mf_buffer(nm), u1c::ErrKind::Parse, "missing 3D model"),
          "5.2 package without a model entry → Parse");
  }

  if (g_failed) {
    std::printf("\n%d FAILED\n", g_failed);
    return 2;
  }
  std::printf("\nall passed\n");
  return 0;
}
