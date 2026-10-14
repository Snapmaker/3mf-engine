// M2 data-layer reference dump (compared item-by-item against golden baselines via replay.py).
// Usage: u1c_tests <mode> [args...], asset root defaults to exe/../.. (= repo root).
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>

#include <fcntl.h>
#include <io.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "base/labels.h"
#include "components/config_modifier/filament.h"
#include "converters/threemf/geometry.h"
#include "components/preset_reader/machine_presets.h"
#include "components/config_modifier/migrate.h"
#include "components/preset_reader/presets.h"
#include "components/preset_reader/process_presets.h"
#include "components/preset_reader/rules.h"
#include "base/threemf.h"
#include "u1c/u1c.hpp"
#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "util/fmt.h"
#include "util/fsio.h"

namespace {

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

int usage() {
  std::fprintf(stderr,
               "modes:\n"
               "  entries <3mf>                 entry names, one per line\n"
               "  dumpall <3mf> <outdir>        extract all entries as files\n"
               "  loadsave <3mf> <out.3mf>      load + save roundtrip\n"
               "  err_entries <3mf>             try load -> OK / ERR<TAB>kind<TAB>message\n"
               "  rules_craft                   name\\taction\\tgroup per line\n"
               "  type_map <source_type>        mapped type\n"
               "  filpres                       id\\tcategory\\tfilament_id\\tsummary\n"
               "  catdefault <category>         resolved default (empty line if none)\n"
               "  filcat <category> [printer]   preset ids per line\n"
               "  machines                      id\\tnozzle\\tlabel\\tdefault_print_profile\n"
               "  variant_nozzles               space-joined\n"
               "  process [printer]             id\\tlayer_height\\tlabel\\tsummary\n"
               "  suggest <printer> <cfg.json>  suggested preset id\n"
               "  labels <key>                  display_label\n"
               "  fmt <corpus.json>             g/j/r<TAB>index<TAB>result per line\n"
               "  craft <src.json> <tpl.json>   plan/skip/diff/out 4-section comparison\n"
               "  filament <src.json> <tpl.json> <machine> [presets.json]\n"
               "                                plan/warn/out/events comparison\n"
               "  platemem <settings.xml|->     plate membership table (ids + mem lines)\n"
               "  geo <model.xml> <settings|-> <srcbed|-> <dstbed> <root|->\n"
               "                                xml/info two-line comparison (bed like a,b,c,d)\n");
  return 2;
}

// ── M3: migrate / filament intermediate-product comparison ────────────────────────────────────

// Line-protocol escaping: \ and newlines (a multi-line JSON dump would break splitlines alignment); same rule on both sides
std::string esc(std::string s) {
  std::string out;
  for (char c : s) {
    if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else out += c;
  }
  return out;
}

int run_craft(const char* src_path, const char* tpl_path) {
  std::string s_text, t_text;
  if (!u1c::fsio::read_file(src_path, s_text) || !u1c::fsio::read_file(tpl_path, t_text))
    return 1;
  auto source = u1c::Json::parse(s_text);
  auto tmpl = u1c::Json::parse(t_text);
  auto rules_r = u1c::load_rules();
  if (!rules_r) throw rules_r.error();  // reported by main's catch
  auto rules = std::move(rules_r.value());
  auto plan = u1c::collect_craft_keys(source, rules);
  for (const auto& ck : plan.keys)
    std::printf("%s\n", esc("plan\t" + ck.source_key + "\t" + ck.target_key + "\t" +
                            ck.rule->action)
                            .c_str());
  for (const auto& [cat, keys] : plan.skipped)
    for (const auto& key : keys) std::printf("%s\n", esc("skip\t" + cat + "\t" + key).c_str());
  auto out = tmpl;
  auto diffs = u1c::migrate_craft(source, tmpl, out, plan);
  for (const auto& d : diffs) {
    // note contains newlines? No (repr already escaped) -- escape the whole line once more for uniformity
    std::printf("%s\n",
                esc("diff\t" + d.field + "\t" + d.group + "\t" + d.action + "\t" + d.note +
                    "\t" + d.label + "\t" + u1c::fmt::json_dump_py(d.out_value))
                    .c_str());
  }
  std::printf("%s\n", esc("out\t" + u1c::fmt::json_dump_py(out)).c_str());
  return 0;
}

int run_filament(const char* src_path, const char* tpl_path, const char* machine,
                 const char* presets_path) {
  std::string s_text, t_text;
  if (!u1c::fsio::read_file(src_path, s_text) || !u1c::fsio::read_file(tpl_path, t_text))
    return 1;
  auto source = u1c::Json::parse(s_text);
  auto tmpl = u1c::Json::parse(t_text);
  auto rules_r = u1c::load_rules();
  if (!rules_r) throw rules_r.error();  // reported by main's catch
  auto rules = std::move(rules_r.value());
  int target_m = 0;
  {
    auto it = tmpl.find("filament_type");
    if (it != tmpl.end() && it->is_array()) target_m = static_cast<int>(it->size());
  }
  auto slots = u1c::fil::analyze_source(source, rules);
  auto plan = u1c::fil::align_count(slots, target_m, rules.cluster_max_delta_e);
  std::printf("%s\n", esc("plan\tout_count=" + std::to_string(plan.out_count) +
                          "\tstatus=" + plan.status + "\tforced=" +
                          (plan.forced ? "1" : "0"))
                          .c_str());
  for (size_t i = 0; i < plan.slots.size(); ++i)
    std::printf("%s\n", esc("slot\t" + std::to_string(i) + "\t" + plan.slots[i].type_raw +
                            "\t" + plan.slots[i].category + "\t" + plan.slots[i].color)
                            .c_str());
  for (size_t i = 0; i < plan.groups.size(); ++i) {
    std::string g;
    for (int idx : plan.groups[i]) g += std::to_string(idx) + ",";
    std::printf("%s\n", esc("group\t" + std::to_string(i) + "\t" + g).c_str());
  }
  std::printf("%s\n", esc("merges\t" + u1c::fmt::json_dump_py(plan.merges)).c_str());

  std::vector<std::string>* preset_ids = nullptr;
  std::vector<std::string> ids;
  if (presets_path) {
    std::string p_text;
    if (!u1c::fsio::read_file(presets_path, p_text)) return 1;
    for (auto& v : u1c::Json::parse(p_text)) ids.push_back(v.get_ref<const std::string&>());
    preset_ids = &ids;
  }
  std::vector<std::string> warnings;
  auto out = tmpl;
  auto events = u1c::Json::array();
  if (auto applied = u1c::fil::apply_filaments(out, plan, preset_ids, rules, tmpl, machine,
                                               source, &warnings, events);
      !applied)
    throw applied.error();  // reported by main's catch
  for (const auto& w : warnings) std::printf("%s\n", esc("warn\t" + w).c_str());
  std::printf("%s\n", esc("out\t" + u1c::fmt::json_dump_py(out)).c_str());
  std::printf("%s\n", esc("events\t" + u1c::fmt::json_dump_py(events)).c_str());
  return 0;
}

// ── M4: geometry comparison ─────────────────────────────────────────────────────

int run_platemem(const char* settings_path) {
  std::optional<std::string> xml;
  if (std::strcmp(settings_path, "-") != 0) {
    std::string text;
    if (!u1c::fsio::read_file(settings_path, text)) return 1;
    xml = text;
  }
  auto mem_r = u1c::geo::plate_memberships(xml);
  if (!mem_r) throw mem_r.error();  // reported by main's catch
  auto mem = std::move(mem_r.value());
  if (!mem) {
    std::printf("none\n");
    return 0;
  }
  u1c::Json ids = u1c::Json::array();
  for (const auto& p : mem->plate_ids) ids.push_back(p);
  std::printf("%s\n", esc("ids\t" + u1c::fmt::json_dump_py(ids)).c_str());
  // members printed sorted by (oid, inst) (std::map iteration order; replay.py assembles in the same order)
  for (const auto& [key, pid] : mem->members)
    std::printf("%s\n", esc("mem\t" + key.first + "\t" + std::to_string(key.second) + "\t" + pid)
                            .c_str());
  return 0;
}

std::optional<u1c::geo::Bed> parse_bed_arg(const char* arg) {
  std::string s = arg;
  if (s == "-") return std::nullopt;
  u1c::geo::Bed bed{};
  size_t i = 0;
  for (int n = 0; n < 4; ++n) {
    size_t k = (n < 3) ? s.find(',', i) : s.size();
    if (k == std::string::npos) return std::nullopt;
    auto v = u1c::presets::py_float(std::string_view(s).substr(i, k - i));
    if (!v) return std::nullopt;
    bed[n] = *v;
    i = k + 1;
  }
  return bed;
}

int run_geo(const char* model_path, const char* settings_path, const char* src_bed_arg,
            const char* dst_bed_arg, const char* root_arg) {
  std::string model_xml;
  if (!u1c::fsio::read_file(model_path, model_xml)) return 1;
  std::optional<std::string> settings;
  if (std::strcmp(settings_path, "-") != 0) {
    std::string text;
    if (!u1c::fsio::read_file(settings_path, text)) return 1;
    settings = text;
  }
  auto src_bed = parse_bed_arg(src_bed_arg);
  auto dst_bed = parse_bed_arg(dst_bed_arg);
  if (!dst_bed) return 1;
  u1c::geo::Loader loader;
  std::string root = root_arg;
  if (root != "-")
    loader = [root](const std::string& rel) -> std::optional<std::string> {
      std::string text;
      if (u1c::fsio::read_file(root + "/" + rel, text)) return text;
      return std::nullopt;
    };
  auto mem_r = u1c::geo::plate_memberships(settings);
  if (!mem_r) throw mem_r.error();  // reported by main's catch
  auto geo_r = u1c::geo::relocate_plates(model_xml, src_bed, *dst_bed, loader,
                                         std::move(mem_r.value()));
  if (!geo_r) throw geo_r.error();  // reported by main's catch
  auto [xml, info] = std::move(geo_r.value());
  // Separators stay literal (replay.py parses by key); the payload is escaped as a whole
  std::printf("xml\t%s\n", esc(xml).c_str());
  std::printf("info\t%s\n", esc(u1c::fmt::json_dump_py(info)).c_str());
  return 0;
}

int run(int argc, char** argv) {
  const std::string mode = argv[1];
  if (mode == "entries") {
    auto doc_r = u1c::ThreemfDoc::load(argv[2]);
    if (!doc_r) throw doc_r.error();  // reported by main's catch
    auto doc = std::move(doc_r.value());
    for (const auto& [name, data] : doc.entries) std::printf("%s\t%zu\n", name.c_str(), data.size());
    return 0;
  }
  if (mode == "dumpall") {
    auto doc_r = u1c::ThreemfDoc::load(argv[2]);
    if (!doc_r) throw doc_r.error();
    auto doc = std::move(doc_r.value());
    for (const auto& [name, data] : doc.entries) {
      std::string path = std::string(argv[3]) + "/" + name;
      auto slash = path.find_last_of("/\\");
      if (slash != std::string::npos && slash > 0) u1c::fsio::make_dirs(path.substr(0, slash));
      if (!u1c::fsio::write_file(path, data)) {
        std::fprintf(stderr, "write failed: %s\n", path.c_str());
        return 1;
      }
    }
    return 0;
  }
  if (mode == "loadsave") {
    auto doc_r = u1c::ThreemfDoc::load(argv[2]);
    if (!doc_r) throw doc_r.error();
    auto doc = std::move(doc_r.value());
    if (u1c::Result<void> saved = doc.save(argv[3]); !saved) throw saved.error();
    return 0;
  }
  if (mode == "err_entries") {
    if (auto r = u1c::ThreemfDoc::load(argv[2]); r)
      std::printf("OK\n");
    else
      std::printf("ERR\t%d\t%s\n", static_cast<int>(r.error().kind), r.error().message.c_str());
    return 0;
  }
  if (mode == "rules_craft") {
    auto rules_r = u1c::load_rules();
    if (!rules_r) throw rules_r.error();  // reported by main's catch
    auto rules = std::move(rules_r.value());
    for (const auto& r : rules.craft_fields)
      std::printf("%s\t%s\t%s\n", r.name.c_str(), r.action.c_str(), r.group.c_str());
    return 0;
  }
  if (mode == "type_map") {
    auto rules_r = u1c::load_rules();
    if (!rules_r) throw rules_r.error();  // reported by main's catch
    auto rules = std::move(rules_r.value());
    std::printf("%s\n", rules.map_type(argv[2]).c_str());
    return 0;
  }
  if (mode == "filpres") {
    for (const auto& p : u1c::presets::fil_presets())
      std::printf("%s\t%s\t%s\t%s\n", p.id.c_str(), p.category.c_str(), p.filament_id.c_str(),
                  p.summary().c_str());
    return 0;
  }
  if (mode == "filcat") {
    std::optional<std::string> printer;
    if (argc > 3) printer = argv[3];
    for (const auto* p : u1c::presets::presets_for_category(argv[2], printer))
      std::printf("%s\n", p->id.c_str());
    return 0;
  }
  if (mode == "machines") {
    for (const auto& v : u1c::mpres::variants())
      std::printf("%s\t%s\t%s\t%s\n", v.id.c_str(), v.nozzle.c_str(), v.label.c_str(),
                  v.default_print_profile.c_str());
    return 0;
  }
  if (mode == "variant_nozzles") {
    for (const auto& n : u1c::mpres::variant_nozzles()) std::printf("%s ", n.c_str());
    std::printf("\n");
    return 0;
  }
  if (mode == "process") {
    const std::string printer = argc > 2 ? argv[2] : u1c::ppres::default_printer();
    for (const auto& p : u1c::ppres::presets_for(printer))
      std::printf("%s\t%s\t%s\t%s\n", p.id.c_str(), p.layer_height.c_str(), p.label.c_str(),
                  p.summary().c_str());
    return 0;
  }
  if (mode == "suggest") {
    std::string text;
    if (!u1c::fsio::read_file(argv[3], text)) return 1;
    auto cfg = u1c::Json::parse(text);
    std::printf("%s\n", u1c::ppres::suggest_for(cfg, argv[2]).id.c_str());
    return 0;
  }
  if (mode == "labels") {
    std::printf("%s\n", u1c::display_label(argv[2]).c_str());
    return 0;
  }
  if (mode == "fmt") {
    std::string text;
    if (!u1c::fsio::read_file(argv[2], text)) return 1;
    auto corpus = u1c::Json::parse(text);
    // Line protocol: \ and newlines in results need escaping (json dumps are multi-line)
    int i = 0;
    for (const auto& c : corpus["g"])
      std::printf("g\t%d\t%s\n", i++,
                  u1c::fmt::g(u1c::presets::py_float(
                                  c["in"].get_ref<const std::string&>())
                                  .value_or(0.0))
                                  .c_str());
    i = 0;
    for (const auto& c : corpus["json"])
      std::printf("j\t%d\t%s\n", i++,
                  esc(u1c::fmt::json_dump_py(u1c::Json::parse(
                          c["text"].get_ref<const std::string&>())))
                          .c_str());
    i = 0;
    for (const auto& c : corpus["round"]) {
      double x = c["in"].get<double>();
      std::printf("r\t%d\t%s\t%lld\n", i++,
                  u1c::Json(u1c::fmt::round3(x)).dump().c_str(),
                  static_cast<long long>(std::nearbyint(x)));
    }
    return 0;
  }
  if (mode == "craft") return run_craft(argv[2], argv[3]);
  if (mode == "filament")
    return run_filament(argv[2], argv[3], argv[4], argc > 5 ? argv[5] : nullptr);
  if (mode == "platemem") return run_platemem(argv[2]);
  if (mode == "geo") return run_geo(argv[2], argv[3], argv[4], argv[5], argv[6]);
  return usage();
}

}  // namespace

int main(int argc, char** argv) {
  _setmode(_fileno(stdout), _O_BINARY);
  if (argc < 2) return usage();
  try {
    u1c::init(exe_asset_root(), exe_presets_dir());
    return run(argc, argv);
  } catch (const u1c::Error& e) {
    std::fprintf(stderr, "u1c error(%d): %s\n", static_cast<int>(e.kind), e.message.c_str());
    return 2;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "std error: %s\n", e.what());
    return 3;
  }
}
