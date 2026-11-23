// Full-pipeline orchestration (the append order of warnings/events is part of
// the report content and must not be reordered).
#include "converters/threemf/pipeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <utility>

#include "base/assets.h"
#include "components/config_modifier/config_modifier.h"
#include "components/config_modifier/filament.h"
#include "converters/threemf/geometry.h"
#include "converters/threemf/generic.h"
#include "converters/threemf/mixed_filament.h"
#include "converters/threemf/project_carry.h"
#include "converters/threemf/source_validation.h"
#include "base/labels.h"
#include "components/preset_reader/machine_presets.h"
#include "components/config_modifier/migrate.h"
#include "components/preset_reader/presets.h"
#include "components/preset_reader/process_presets.h"
#include "components/preset_reader/rules.h"
#include "base/threemf.h"
#include "components/template_gen/template_gen.h"
#include "u1c/error.hpp"
#include "util/et.h"
#include "util/fmt.h"
#include "util/html.h"
#include "util/text.h"

namespace fs = std::filesystem;

namespace u1c::pipe {

namespace {

// ── Helpers with dict.get / truthiness / int() semantics ───────────────────────────

bool truthy(const Json& v) {
  if (v.is_null()) return false;
  if (v.is_boolean()) return v.get<bool>();
  if (v.is_string()) return !v.get_ref<const std::string&>().empty();
  if (v.is_number()) {
    double d = v.get<double>();
    return d != 0.0 && !std::isnan(d);
  }
  return !v.empty();
}

const Json kJsonNull = Json(nullptr);  // dict.get missing → JSON null → displayed as "None"
// (cmod::config_modifier.cpp has its own copy — "whoever uses it takes it
// along"; not shared across files)

using fmt::jget;  // Former local copy, converged into util

// `cfg.get(key) or fallback`: missing/None/empty string/0/False/empty container → fallback
std::string str_or(const Json& cfg, const char* key, const char* fallback) {
  const Json* v = jget(cfg, key);
  return (v && truthy(*v)) ? fmt::py_str(*v) : fallback;
}

// ── Project info (data source for report section 5) ───────────────────────────────────────────

// Hand-rolled _METADATA_NODE_RE scan: <metadata\s+name="..."[^>]*(?<!/)>(.*?)</metadata>
// Self-closing (/ before >) does not match; lazy capture to the first
// </metadata>; on failure the start shifts right by 1 character.
struct MetadataNode {
  std::string name, value;
};

bool is_ws_ascii(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

std::vector<MetadataNode> find_metadata_nodes(std::string_view xml) {
  std::vector<MetadataNode> out;
  size_t pos = 0;
  for (;;) {
    size_t lt = xml.find("<metadata", pos);
    if (lt == std::string_view::npos) break;
    size_t p = lt + 9;
    auto bail = [&] { pos = lt + 1; };  // re engine: retry with the start shifted right by 1 character
    if (p >= xml.size() || !is_ws_ascii(xml[p])) {
      bail();
      continue;
    }
    while (p < xml.size() && is_ws_ascii(xml[p])) ++p;  // \s+ greedy
    if (xml.compare(p, 6, "name=\"") != 0) {
      bail();
      continue;
    }
    size_t vs = p + 6;
    size_t qe = xml.find('"', vs);
    if (qe == std::string_view::npos || qe == vs) {
      bail();  // [^"]+ non-empty
      continue;
    }
    size_t gt = xml.find('>', qe + 1);
    if (gt == std::string_view::npos) {
      bail();
      continue;
    }
    if (gt > qe + 1 && xml[gt - 1] == '/') {
      bail();  // (?<!/): self-closing empty node
      continue;
    }
    size_t ce = xml.find("</metadata>", gt + 1);  // (.*?) lazy → first closing string
    if (ce == std::string_view::npos) {
      bail();
      continue;
    }
    out.push_back({std::string(xml.substr(vs, qe - vs)),
                   std::string(xml.substr(gt + 1, ce - gt - 1))});
    pos = ce + 11;  // Continue after the whole match
  }
  return out;
}

int cp_bytes_at(const std::string& s, size_t i) {
  unsigned char b = static_cast<unsigned char>(s[i]);
  if (b < 0x80) return 1;
  if ((b >> 5) == 0x6) return 2;
  if ((b >> 4) == 0xE) return 3;
  if ((b >> 3) == 0x1E) return 4;
  return 1;  // Broken-sequence bytes fall back to 1 (in-domain input is valid UTF-8)
}

uint32_t decode_cp(const std::string& s, size_t i, int n) {
  unsigned char b = static_cast<unsigned char>(s[i]);
  uint32_t cp = b & (n == 1 ? 0x7F : (n == 2 ? 0x1F : (n == 3 ? 0x0F : 0x07)));
  for (int k = 1; k < n; ++k) {
    if (i + k >= s.size()) return 0xFFFD;  // Truncated sequence: replacement char (Python decoding semantics)
    cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
  }
  return cp;
}

// _description_summary: double unescape → strip tags → \s+ collapse → strip →
// truncate to 60 code points
std::string description_summary(const std::string& raw, size_t limit = 60) {
  std::string text = html::unescape(html::unescape(raw));
  // re.sub(r"<[^>]+>", " "): longest from the left; [^>]+ may contain '<'
  std::string tagless;
  tagless.reserve(text.size());
  {
    size_t i = 0;
    while (i < text.size()) {
      if (text[i] != '<') {
        tagless += text[i++];
        continue;
      }
      size_t gt = text.find('>', i + 1);
      if (gt == std::string::npos || gt == i + 1) {  // No '>' or "<>": no match here
        tagless += text[i++];
        continue;
      }
      tagless += ' ';
      i = gt + 1;
    }
  }
  // re.sub(r"\s+", " "): whitespace set judged per code point
  std::string collapsed;
  {
    size_t i = 0;
    bool ws = false;
    while (i < tagless.size()) {
      int n = cp_bytes_at(tagless, i);
      if (text::py_isspace_cp(decode_cp(tagless, i, n))) {
        ws = true;
      } else {
        if (ws) {
          collapsed += ' ';
          ws = false;
        }
        collapsed.append(tagless, i, static_cast<size_t>(n));
      }
      i += static_cast<size_t>(n);
    }
  }
  std::string stripped = text::py_strip(collapsed);
  size_t cps = 0, b = 0;
  while (b < stripped.size() && cps < limit) {
    b += static_cast<size_t>(cp_bytes_at(stripped, b));
    ++cps;
  }
  if (cps == limit && b < stripped.size()) return stripped.substr(0, b) + "…";
  return stripped;
}

constexpr std::array<const char*, 6> kProjectInfoFields = {
    "title", "designer", "description", "copyright", "license", "origin"};

bool is_project_field(const std::string& key) {
  for (const char* f : kProjectInfoFields)
    if (key == f) return true;
  return false;
}

// _PROJECT_INFO_IGNORE (incl. union with the named fields)
const std::set<std::string>& project_info_ignore() {
  static const std::set<std::string> s = [] {
    std::set<std::string> t = {"application", "bambustudio:3mfversion", "creationdate",
                               "modificationdate", "thumbnail_middle", "thumbnail_small"};
    for (const char* f : kProjectInfoFields) t.insert(f);
    return t;
  }();
  return s;
}

Json collect_project_info(const ThreemfDoc& source_doc) {
  Json fields = Json::object();
  Json extra = Json::array();
  std::set<std::string> seen;
  if (const std::string* model = source_doc.get_text(MODEL)) {
    for (const auto& [name, value] : find_metadata_nodes(*model)) {
      std::string key = text::py_lower_ascii(text::py_strip(name));
      // First one wins for the same name; empty-value nodes are not reported
      // (a missing key on the render side = "source is empty")
      if (seen.count(key) || text::py_strip(value).empty()) continue;
      seen.insert(key);
      if (is_project_field(key)) {
        fields[key] = key == "description" ? description_summary(value)
                                           : html::unescape(text::py_strip(value));
      } else if (!project_info_ignore().count(key)) {
        extra.push_back(text::py_strip(name));  // Original spelling, shows the real node name
      }
    }
  }
  std::vector<std::string> aux;
  for (const auto& e : source_doc.entries)
    if (e.first.rfind("Auxiliaries/", 0) == 0) aux.push_back(e.first);
  std::sort(aux.begin(), aux.end());  // sorted() = code point order = UTF-8 byte order
  Json aux_json = Json::array();
  for (auto& n : aux) aux_json.push_back(std::move(n));
  Json out = Json::object();
  out["fields"] = std::move(fields);
  out["extra"] = std::move(extra);
  out["aux_files"] = std::move(aux_json);
  return out;
}

// ── Wipe tower per-plate relocation ─────────────────────────────────────────────────────

constexpr double kTowerWidthMargin = 10.0;  // Tower width unknown; conservative width reserved when clamping

/** @return False only when enable_prime_tower is explicitly off. */
bool prime_tower_enabled(const Json& cfg) {
  const Json* value = jget(cfg, "enable_prime_tower");
  if (!value) return true;
  const Json& flag = value->is_array() && !value->empty() ? (*value)[0] : *value;
  const std::string text = text::py_strip(fmt::py_str(flag));
  return text != "0" && text != "false" && text != "False";
}

Result<void> relocate_wipe_tower(Json& out_cfg, const Json& source_cfg, const Json& geo_info,
                                 const std::vector<std::array<double, 2>>& grid_shifts,
                                 const geo::Bed& bed, std::vector<std::string>& warnings) {
  const Json* src_x = jget(source_cfg, "wipe_tower_x");
  const Json* src_y = jget(source_cfg, "wipe_tower_y");
  auto ok_list = [](const Json* v) { return v && v->is_array() && !v->empty(); };
  if (!ok_list(src_x) || !ok_list(src_y))
    return {};  // No tower config in the source: keep template defaults, let Orca expand on open

  std::optional<Fail> bad;  // float() bad value: failure propagates (never occurs in-domain)
  // float(arr[i])
  auto src_at = [&](const Json& arr, int i) -> std::optional<double> {
    if (i < 0 || static_cast<size_t>(i) >= arr.size()) return std::nullopt;
    std::string s = fmt::py_str(arr[i]);
    if (auto f = presets::py_float(s)) return f;
    if (!bad) {
      bad = fail(u1c::ErrorCode::InvalidTransform, "could not convert string to float: '" + s + "'");
    }
    return std::nullopt;
  };

  Json out_xs = Json::array();
  Json out_ys = Json::array();
  bool clamped = false;
  if (const Json* plates = jget(geo_info, "plates"); plates && plates->is_array()) {
    size_t plate_index = 0;
    for (const auto& p : *plates) {
      const std::array<double, 2> shift =
          plate_index < grid_shifts.size() ? grid_shifts[plate_index] : std::array<double, 2>{0.0, 0.0};
      ++plate_index;
      int sp = p.value("src_plate", p.value("plate", 0)) - 1;
      std::optional<double> sx = src_at(*src_x, sp), sy = src_at(*src_y, sp);
      // Missing-plate source tower coordinates use Orca defaults (left-rear: x=13, y=bed top-54, PartPlate.cpp:65)
      double tx = sx ? *sx : 13.0;
      double ty = sy ? *sy : bed[3] - 54.0;
      const Json& delta = p.at("delta");
      // Tower coordinates are plate-local, so the grid offset inside the world delta is removed.
      double dx = delta.at(0).get<double>() + shift[0], dy = delta.at(1).get<double>() + shift[1];
      double x = std::min(std::max(tx + dx, bed[0] + 2.0), bed[2] - kTowerWidthMargin - 2.0);
      double y = std::min(std::max(ty + dy, bed[1] + 2.0), bed[3] - kTowerWidthMargin - 2.0);
      if (x != tx + dx || y != ty + dy) clamped = true;
      out_xs.push_back(fmt::g(x));
      out_ys.push_back(fmt::g(y));
    }
  }
  if (bad) return std::move(*bad);
  out_cfg["wipe_tower_x"] = std::move(out_xs);
  out_cfg["wipe_tower_y"] = std::move(out_ys);
  // With the source tower off its coordinates are leftovers, so clamping them means nothing.
  if (clamped && prime_tower_enabled(source_cfg) && prime_tower_enabled(out_cfg))
    warnings.push_back("wipe towers on some plates went out of bounds after translation and were clamped back into the bed (may sit close to models)");
  return {};
}

Json action_counts(const std::vector<FieldDiff>& diffs) {
  Json counts = Json::object();  // first-seen order
  for (const auto& d : diffs) {
    if (counts.contains(d.action))
      counts[d.action] = counts[d.action].get<int>() + 1;
    else
      counts[d.action] = 1;
  }
  return counts;
}

/** @return Machine, process, and mixed-filament selections from source settings. */
Result<void> initialize_source(ConversionContext& ctx, conv::SourceSlicer slicer) {
  // 创建混色处理的plan
  ctx.mix_plan = mixed::make_plan(ctx.source_cfg, slicer, static_cast<int>(ctx.slots.size()));
  // 添加混色分析的 warning
  ctx.warnings.insert(ctx.warnings.end(), ctx.mix_plan.warnings.begin(), ctx.mix_plan.warnings.end());
  for (auto it = ctx.mix_plan.removed_slots.rbegin(); it != ctx.mix_plan.removed_slots.rend(); ++it) {
    ctx.slots.erase(ctx.slots.begin() + *it);
  }

  if (ctx.slots.empty()) {
    return fail(u1c::ErrorCode::UnrecognizedFilamentConfiguration, "source file has no recognizable filament slots");
  }

  // 确定目标机器和工艺预设
  ctx.source_printer = str_or(ctx.source_cfg, "printer_settings_id", "");
  ctx.detected_nozzle = mpres::detect_nozzle(ctx.source_cfg, &ctx.warnings);
  auto machine = mpres::variant_for_nozzle(ctx.detected_nozzle, &ctx.warnings);
  if (!machine) {
    return fail(machine.error());
  }
  ctx.machine_id = machine.value().id;
  auto process = ppres::suggest_for(ctx.source_cfg, ctx.machine_id);
  if (!process) {
    return fail(process.error());
  }
  ctx.process_preset_id = process.value()->id;

  return {};
}

/** @return Parsed editable project settings from one memory entry. */
Result<Json> parse_project_settings(std::string_view bytes) {
  if (bytes.empty()) {
    return fail(ErrorCode::Required3mfEntryMissing, "editable 3MF requires Metadata/project_settings.config");
  }
  auto settings = Json::parse(bytes.begin(), bytes.end(), nullptr, false);
  if (!settings.is_object()) {
    return fail(ErrorCode::MalformedInput, "Metadata/project_settings.config must contain a JSON object");
  }
  return settings;
}

}  // namespace

Result<void> open_source(ConversionContext& ctx) {
  Result<ThreemfDoc> doc = ThreemfDoc::load(ctx.source_path);
  if (!doc) return fail(doc.error());
  return open_source_doc(ctx, std::move(doc.value()));
}

// 接收已经加载的源 3MF 文档，分析耗材和打印配置，为后续转换准备 ConversionContext
Result<void> open_source_doc(ConversionContext& ctx, ThreemfDoc doc) {
  ctx.source_doc = std::move(doc);
  
  Result<Json> cfg = ctx.source_doc->get_json("Metadata/project_settings.config");
  if (!cfg) return fail(cfg.error());
  ctx.source_cfg = std::move(cfg.value());

  // 从源配置识别出的耗材槽位
  ctx.slots = fil::analyze_source(ctx.source_cfg, ctx.rules);

  // 识别3mf的文件形态和切片软件来源
  auto source = conv::detail::probe_document(*ctx.source_doc);
  if (!source) {
    return fail(source.error());
  }

  return initialize_source(ctx, source.value().slicer);
}

Result<void> open_source_entries(ConversionContext& ctx, const conv::ProjectInput& source) {
  auto settings = parse_project_settings(source.project_settings);
  if (!settings) {
    return fail(settings.error());
  }
  if (source.root_model.path.empty() || source.root_model.bytes.empty()) {
    return fail(ErrorCode::Required3mfEntryMissing, "editable 3MF requires a root model entry");
  }
  if (source.root_model.path.front() == '/' || source.root_model.path.find('\\') != std::string_view::npos) {
    return fail(ErrorCode::InvalidInputPath, "expected a package-relative 3MF root model path");
  }
  ctx.source_cfg = std::move(settings.value());
  ctx.slots = fil::analyze_source(ctx.source_cfg, ctx.rules);
  auto probe = conv::detail::probe_project_model(source.root_model.bytes, ctx.source_cfg);
  if (!probe) {
    return fail(probe.error());
  }
  return initialize_source(ctx, probe.value().slicer);
}

fil::FilamentPlan build_plan(ConversionContext& ctx) {
  // Apply type re-selection (persisted into slots; later calls and the
  // report share it)
  if (ctx.type_overrides) {
    for (auto& s : ctx.slots) {
      auto it = ctx.type_overrides->find(s.index);
      if (it != ctx.type_overrides->end()) s.category = it->second;
    }
  }
  fil::FilamentPlan plan;
  plan.out_count = static_cast<int>(ctx.slots.size());
  plan.slots = ctx.slots;
  plan.groups.reserve(ctx.slots.size());
  for (const auto& s : ctx.slots) plan.groups.push_back({s.index});
  plan.status = "source_direct";
  plan.source_numbers = ctx.mix_plan.numbers;
  return plan;
}

// 读取已经准备好的 ConversionContext，以 U1 模板为基础，迁移源项目的配置、模型和附件，最终生成 3MF，并返回转换报告
Result<Json> convert(ConversionContext& ctx, const std::string& out_path,
                     std::vector<uint8_t>* out_buf) {
  return convert(ctx, out_buf ? ThreemfOutput(*out_buf) : ThreemfOutput(out_path));
}

namespace {

/** @return Target baseline, filament numbering, and preset selections. */
Result<SettingsPlan> analyze_settings(ConversionContext& ctx) {
  const auto& rules = ctx.rules;
  // 叠加目标机器和工艺预设
  Result<tgen::Overlays> overlays =
      tgen::apply_overlays(ctx.template_cfg, ctx.machine_id, ctx.process_preset_id);
  if (!overlays) return fail(overlays.error());

  // 目标基准，用来比较配置差异
  Json& base_cfg = overlays.value().cfg;
  Json system_base_cfg = base_cfg;
  for (auto it = ctx.process_config.begin(); it != ctx.process_config.end(); ++it) {
    base_cfg[it.key()] = it.value();
  }
  // (1) Source slots 1:1 + dynamic filament preset generation (presets fall back per machine)
  // 建立耗材方案并确定实际预设
  fil::FilamentPlan plan = build_plan(ctx);
  std::optional<std::vector<std::string>> preset_ids = ctx.preset_ids;
  if (preset_ids && preset_ids->size() != static_cast<size_t>(plan.out_count)) {
    ctx.warnings.push_back("filament preset re-selection count (" +
                           std::to_string(preset_ids->size()) + ") does not match output slot count (" +
                           std::to_string(plan.out_count) + "); fell back to automatic matching");
    preset_ids.reset();
  }
  std::vector<std::string> eff_preset_ids;
  std::vector<int> mapping_tiers(static_cast<size_t>(plan.out_count), 0);
  if (preset_ids) {
    eff_preset_ids = *preset_ids;
  } else {
    for (const auto& s : plan.slots) {
      Result<const presets::FilamentPreset*> p =
          fil::preset_for(s, rules, ctx.machine_id, &ctx.warnings,
                          &mapping_tiers[eff_preset_ids.size()]);
      if (!p) return fail(p.error());
      eff_preset_ids.push_back(p.value()->id);
    }
    // Slots whose category the user chose are deliberate, so only automatic ones are checked.
    std::vector<fil::SourceSlot> automatic_slots;
    std::vector<std::string> automatic_presets;
    for (size_t i = 0; i < plan.slots.size(); ++i) {
      if (ctx.type_overrides && ctx.type_overrides->count(plan.slots[i].index)) continue;
      automatic_slots.push_back(plan.slots[i]);
      automatic_presets.push_back(eff_preset_ids[i]);
    }
    auto warned =
        validation::warn_material_substitutions(automatic_slots, automatic_presets, ctx.source_cfg, ctx.warnings);
    if (!warned) {
      return fail(warned.error());
    }
  }
  return SettingsPlan{std::move(overlays.value()), std::move(system_base_cfg), std::move(plan),
                      std::move(eff_preset_ids),   std::move(mapping_tiers),   preset_ids.has_value()};
}

/** @return Migrated configuration produced from the source settings and shared selections. */
Result<Json> apply_settings(const ConversionContext& ctx, const SettingsPlan& settings, const Json& source_cfg,
                            Json& report, Json& events, std::vector<std::string>& warnings,
                            std::set<std::string>* kernel_process_keys = nullptr) {
  const auto& rules = ctx.rules;
  const auto& base_cfg = settings.overlays.cfg;
  const auto& plan = settings.filaments;
  const auto& eff_preset_ids = settings.preset_ids;
  const auto& mapping_tiers = settings.mapping_tiers;
  Json out_cfg = base_cfg;
  if (Result<void> applied = fil::apply_filaments(out_cfg, plan, &eff_preset_ids, rules, ctx.template_cfg,
                                                  ctx.machine_id, source_cfg, &warnings, events);
      !applied) {
    return fail(applied.error());
  }

  {
    Json ca = Json::object();
    ca["status"] = plan.status;
    ca["n_source"] = ctx.slots.size();
    ca["m_template"] = ctx.template_m;
    ca["k_out"] = plan.out_count;
    ca["forced"] = plan.forced;
    ca["merges"] = plan.merges;
    report["count_align"] = std::move(ca);
  }
  {
    Json slots = Json::array();
    for (int i = 0; i < plan.out_count; ++i) {
      Json j = Json::object();
      j["output_slot"] = i;
      j["category"] = plan.slots[static_cast<size_t>(i)].category;
      j["color"] = plan.slots[static_cast<size_t>(i)].color;
      Json si = Json::array();
      for (int g : plan.groups[static_cast<size_t>(i)]) si.push_back(g);
      j["source_indices"] = std::move(si);
      j["preset"] = eff_preset_ids[static_cast<size_t>(i)];
      j["source_type"] = plan.slots[static_cast<size_t>(i)].type_raw;
      const auto& source_slot = plan.slots[static_cast<size_t>(i)];
      j["source_name"] = source_slot.source_name.empty() ? source_slot.type_raw : source_slot.source_name;
      j["mapping_tier"] = mapping_tiers[static_cast<size_t>(i)];
      j["selection"] = settings.manual_presets ? "manual" : "automatic";
      slots.push_back(std::move(j));
    }
    report["filament_slots"] = std::move(slots);
  }

  // (2) Process migration (14.3 / 14.7): whitelist table ∩ source definitions;
  // baseline = template + machine chain + process chain
  // 按规则迁移工艺参数
  // 源配置中有哪些参数被迁移规则允许处理
  CraftPlan craft_plan = collect_craft_keys(source_cfg, rules);
  // 	本次模式允许迁移其中哪些参数
  scope_craft_plan(craft_plan, source_cfg, ctx.craft_mode, warnings);

  // 每个参数按什么规则处理，并把结果写到哪里
  auto diffs_result = migrate_craft(source_cfg, base_cfg, out_cfg, craft_plan);
  if (!diffs_result) {
    return fail(diffs_result.error());
  }
  auto diffs = std::move(diffs_result).value();
  for (const auto& diff : diffs) {
    if (diff.action == "skip") {
      warnings.push_back("process parameter " + diff.field + ": " + diff.note);
    } else if (kernel_process_keys && diff.action != "keep_template") {
      kernel_process_keys->insert(diff.field);
    }
  }
  // (2¼) User pass-through overrides (ThreemfRequest process keys): written
  // key-by-key after process migration, last writer wins (overriding the
  // migrated value; base_cfg is an independent snapshot, unpolluted — the
  // write_diff override branch compares out-after-override vs
  // base-before-override). Deterministic map key order → reproducible
  // artifact/report
  std::vector<std::string> override_keys;
  for (auto it = ctx.process_config.begin(); it != ctx.process_config.end(); ++it) {
    override_keys.push_back(it.key());
    if (kernel_process_keys) {
      kernel_process_keys->insert(it.key());
    }
  }
  for (const auto& kv : ctx.overrides) {
    out_cfg[kv.first] = kv.second;
    override_keys.push_back(kv.first);
    if (kernel_process_keys) {
      kernel_process_keys->insert(kv.first);
    }
    events.push_back(Json{{"stage", "overrides"}, {"key", kv.first}, {"to", kv.second}});
  }
  {
    Json diffs_json = Json::array();
    for (const auto& d : diffs) diffs_json.push_back(diff_to_json(d));
    Json skipped = Json::object();
    for (const auto& [cat, keys] : craft_plan.skipped) {
      Json arr = Json::array();
      for (const auto& k : keys) arr.push_back(k);
      skipped[cat] = std::move(arr);
    }
    Json craft = Json::object();
    craft["total"] = diffs.size();
    craft["actions"] = action_counts(diffs);
    craft["diffs"] = std::move(diffs_json);
    craft["skipped"] = std::move(skipped);
    report["craft"] = std::move(craft);
  }
  auto preset_result = ppres::lookup(ctx.process_preset_id, ctx.machine_id);
  if (!preset_result) {
    return fail(preset_result.error());
  }
  const ppres::ProcessPreset* preset = preset_result.value();
  {
    Json pp = Json::object();
    pp["source"] = str_or(source_cfg, "print_settings_id", "(unlabeled)");
    const Json* lh = jget(source_cfg, "layer_height");
    pp["source_layer_height"] = lh ? *lh : Json(nullptr);
    pp["id"] = preset ? preset->id : "";
    pp["label"] = preset ? preset->label : "(template as-is)";
    const Json* tpsi = jget(ctx.template_cfg, "print_settings_id");
    pp["print_settings_id"] = preset
                                  ? Json(preset->print_settings_id)
                                  : (tpsi ? *tpsi : Json(nullptr));
    report["process_preset"] = std::move(pp);
  }
  {
    auto machine_result = mpres::lookup(ctx.machine_id);
    if (!machine_result) {
      return fail(machine_result.error());
    }
    const mpres::MachinePreset* machine = machine_result.value();
    Json mm = Json::object();
    mm["source_printer"] = ctx.source_printer.empty() ? "(unlabeled)" : ctx.source_printer;
    mm["detected_nozzle"] = ctx.detected_nozzle;
    mm["selected"] = ctx.machine_id;
    mm["selection"] = ctx.machine_manual ? "manual" : "detected";
    mm["default_print_profile"] = machine ? machine->default_print_profile : "";
    Json ok = Json::object();
    ok["machine"] = settings.overlays.mkeys.size();
    ok["process"] = settings.overlays.pkeys.size();
    mm["overlay_keys"] = std::move(ok);
    // sorted(those in set(mkeys)|set(pkeys) where str(base[k]) != str(tmpl[k]))[:20]
    std::set<std::string> uk(settings.overlays.mkeys.begin(), settings.overlays.mkeys.end());
    uk.insert(settings.overlays.pkeys.begin(), settings.overlays.pkeys.end());
    std::vector<std::string> sample;
    for (const auto& k : uk) {
      const Json* bv = jget(base_cfg, k);
      const Json* tv = jget(ctx.template_cfg, k);
      if (fmt::py_str(bv ? *bv : kJsonNull) != fmt::py_str(tv ? *tv : kJsonNull))
        sample.push_back(k);
      if (sample.size() >= 20) break;
    }
    Json smp = Json::array();
    for (const auto& k : sample) smp.push_back(k);
    mm["overlay_sample"] = std::move(smp);
    report["machine"] = std::move(mm);
  }

  // (2½) different_settings_to_system rebuild: writes out the full set of
  // real differences of "final config vs the selected system preset";
  // otherwise Orca silently overwrites unlisted diff keys with system values
  // on open

  // 重建系统差异标记，写入混色设置，修改 out_cfg 中的 different_settings_to_system，同时返回差异重建的报告信息
  auto diff = cmod::write_diff_to_system(out_cfg, ctx.process_preset_id, ctx.machine_id, eff_preset_ids,
                                         settings.system_base, craft_plan, events, override_keys);
  if (!diff) {
    return fail(diff.error());
  }
  report["diff_to_system"] = std::move(diff).value();
  // 写入虚拟混色耗材定义及相关设置
  mixed::apply_config(out_cfg, source_cfg, ctx.mix_plan);
  if (!ctx.overrides.empty()) {  // Echoed as-is after validation (empty ≡ default: key not emitted)
    Json ov = Json::object();
    for (const auto& kv : ctx.overrides) ov[kv.first] = kv.second;
    report["overrides"] = std::move(ov);
  }

  return out_cfg;
}

/** @brief Records placement warnings and annotates the geometry report. */
void report_geometry_warnings(Json& info, const Json& base_cfg, std::vector<std::string>& warnings) {
  if (const Json* ovf = jget(info, "overflow"); ovf && truthy(*ovf)) {
    warnings.push_back(
        "model groups on some plates exceed the U1 bed and only partially fit; please rearrange or scale manually "
        "after import");
  }
  std::optional<double> ph = geo::parse_printable_height(base_cfg);
  const Json* max_z = jget(info, "max_z");
  if (ph && max_z && !max_z->is_null() && max_z->get<double>() > *ph) {
    info["too_tall"] = true;  // report["geometry"] and info are the same dict; the mutation is visible
    warnings.push_back("max model height Z=" + fmt::py_str(*max_z) + "mm exceeds the U1 printable height " +
                       fmt::g(*ph) + "mm and cannot be sliced; please scale manually or split into parts");
  }
  if (const Json* mv = jget(info, "membership_valid"); mv && mv->is_boolean() && !mv->get<bool>()) {
    warnings.push_back(
        "model_settings plate membership is inconsistent with build instances (instance_id "
        "out of range or sparse); plate assignment has degraded to geometry clustering and "
        "results may be inaccurate");
  }
  if (const Json* outside = jget(info, "outside"); outside && truthy(*outside)) {
    int b = info.value("boundary", 0);
    warnings.push_back("source project has " + std::to_string(outside->get<long long>()) + " off-plate instances" +
                       (b != 0 ? " (" + std::to_string(b) + " crossing plate boundaries)" : "") +
                       "; consolidated outside the target's last plate (10mm gap), not sliced");
  }
}

/** @return Replacement bytes only when the supplied entry changed. */
conv::EntryEdit make_entry_edit(std::string_view source, std::string target, std::vector<std::string> warnings) {
  if (target == source) {
    return {conv::EntryOperation::Keep, {}, std::move(warnings)};
  }
  return {conv::EntryOperation::Replace, std::move(target), std::move(warnings)};
}

}  // namespace

Result<EntryPlan> prepare_entry_plan(ConversionContext& ctx, const conv::ProjectInput& source) {
  auto settings = analyze_settings(ctx);
  if (!settings) {
    return fail(settings.error());
  }
  EntryPlan plan;
  plan.settings = std::move(settings.value());
  plan.root_path = source.root_model.path;
  plan.plate_ids = project_carry::project_plate_ids(source.model_settings.value_or(std::string_view{}));
  const auto& base = plan.settings.overlays.cfg;
  plan.bed = geo::parse_printable_bbox(base);
  if (!plan.bed) {
    plan.geometry_warnings.push_back(
        "template is missing printable_area; geometry coordinates not relocated (source coordinates kept)");
    return plan;
  }
  std::optional<std::string> model_settings;
  if (source.model_settings) {
    model_settings.emplace(*source.model_settings);
  }
  auto memberships = geo::plate_memberships(model_settings);
  if (!memberships) {
    return fail(memberships.error());
  }
  const geo::ModelReader reader = [&](std::string_view path) -> Result<std::string_view> {
    if (path == source.root_model.path) {
      return source.root_model.bytes;
    }
    if (!source.read_model) {
      return fail(ErrorCode::Required3mfEntryMissing, "3MF referenced model entry missing: " + std::string(path));
    }
    return source.read_model(path);
  };
  auto placement = geo::analyze_placement(source.root_model.bytes, geo::parse_printable_bbox(ctx.source_cfg), *plan.bed,
                                          reader, memberships.value());
  if (!placement) {
    return fail(placement.error());
  }
  plan.placement = std::move(placement.value());
  report_geometry_warnings(plan.placement.info, base, plan.geometry_warnings);
  bool moved = false;
  for (auto& delta : plan.placement.item_deltas) {
    if (delta && delta->first == 0.0 && delta->second == 0.0) {
      delta.reset();
    }
    moved = moved || delta.has_value();
  }
  if (!moved) {
    plan.placement.item_deltas.clear();
  }
  return plan;
}

Result<conv::ProjectSettingsEdit> convert_project_entry(const ConversionContext& ctx, const EntryPlan& plan,
                                                        std::string_view source) {
  auto original = parse_project_settings(source);
  if (!original) {
    return fail(original.error());
  }
  if (original.value() != ctx.source_cfg && nlohmann::json(original.value()) != nlohmann::json(ctx.source_cfg)) {
    return fail(ErrorCode::ConflictingOptions, "3MF project settings do not match the conversion plan");
  }
  Json report = Json::object();
  Json events = Json::array();
  auto warnings = ctx.warnings;
  std::set<std::string> process_keys;
  auto target = apply_settings(ctx, plan.settings, original.value(), report, events, warnings, &process_keys);
  if (!target) {
    return fail(target.error());
  }
  if (plan.bed) {
    auto tower = relocate_wipe_tower(target.value(), original.value(), plan.placement.info,
                                     plan.placement.plate_grid_shifts, *plan.bed, warnings);
    if (!tower) {
      return fail(tower.error());
    }
  }
  conv::ProjectSettingsEdit result;
  result.kernel_process_keys.assign(process_keys.begin(), process_keys.end());
  if (const Json* nozzles = jget(target.value(), "nozzle_diameter");
      nozzles && nozzles->is_array() && !nozzles->empty()) {
    report["machine"]["target_nozzle"] = (*nozzles)[0];
  }
  result.report_json = report.dump();
  if (target.value() == original.value() || nlohmann::json(target.value()) == nlohmann::json(original.value())) {
    result.edit = {conv::EntryOperation::Keep, {}, std::move(warnings)};
  } else {
    result.edit = make_entry_edit(source, fmt::json_dump_py(target.value()), std::move(warnings));
  }
  return result;
}

Result<conv::EntryEdit> convert_model_settings_entry(const ConversionContext& ctx, const EntryPlan& plan,
                                                     std::string_view source) {
  ThreemfDoc entry;
  entry.set_text(MODEL_SETTINGS, std::string(source));
  std::vector<std::string> warnings;
  auto remapped =
      cmod::remap_model_settings(entry, plan.settings.filaments, ctx.machine_id, ctx.template_cfg, warnings, true);
  if (!remapped) {
    return fail(remapped.error());
  }
  return make_entry_edit(source, std::move(entry.entries.front().second), std::move(warnings));
}

Result<conv::EntryEdit> convert_model_entry(const ConversionContext& ctx, const EntryPlan& plan,
                                            conv::EntryView source) {
  const bool is_root = source.path == plan.root_path;
  constexpr std::string_view extension = ".model";
  if (source.path.empty() || source.path.front() == '/' || source.path.find('\\') != std::string_view::npos ||
      (!is_root && (source.path.size() <= extension.size() ||
                    source.path.substr(source.path.size() - extension.size()) != extension))) {
    return fail(ErrorCode::InvalidInputPath, "expected a package-relative 3MF model entry path");
  }
  if (source.bytes.empty()) {
    return fail(ErrorCode::MalformedInput, "3MF model entry is empty: " + std::string(source.path));
  }
  if (auto valid = validation::reject_nonfinite_model(source.path, source.bytes); !valid) {
    return fail(valid.error());
  }
  const int slot_count = plan.settings.filaments.out_count + static_cast<int>(ctx.mix_plan.rows.size());
  std::vector<std::string> warnings;
  if (!is_root && !ctx.mix_plan.renumbered) {
    validation::warn_model_paint_out_of_range(source.bytes, slot_count, warnings);
    return conv::EntryEdit{conv::EntryOperation::Keep, {}, std::move(warnings)};
  }
  std::string target(source.bytes);
  if (!mixed::remap_model(target, ctx.mix_plan)) {
    warnings.push_back("could not remap paint filament numbers in " + std::string(source.path));
  }
  validation::warn_model_paint_out_of_range(target, slot_count, warnings);
  if (is_root) {
    project_carry::normalize_application(target, *ctx.template_doc);
    if (!plan.placement.item_deltas.empty()) {
      target = geo::apply_placement(target, plan.placement);
    }
    warnings.insert(warnings.end(), plan.geometry_warnings.begin(), plan.geometry_warnings.end());
  }
  return make_entry_edit(source.bytes, std::move(target), std::move(warnings));
}

Result<conv::EntryEdit> convert_project_metadata_entry(const ConversionContext& ctx, const EntryPlan& plan,
                                                       conv::EntryView source) {
  return project_carry::convert_project_metadata(source, {plan.settings.overlays.cfg, ctx.rules, ctx.mix_plan.numbers},
                                                 plan.plate_ids, ctx.mix_plan);
}

Result<Json> convert(ConversionContext& ctx, const ThreemfOutput& output) {
  const Rules& rules = ctx.rules;
  Json events = Json::array();
  Json report = Json::object();
  if (!ctx.source_path.empty()) {
    report["source"] = ctx.source_path;
  }
  report["template"] = ctx.template_path;
  report["output"] = output.label();

  ThreemfDoc out_doc;
  out_doc.entries = ctx.template_doc->entries;  // dict(shallow copy) semantics: entry-table snapshot
  auto analyzed = analyze_settings(ctx);
  if (!analyzed) {
    return fail(analyzed.error());
  }
  const auto& settings = analyzed.value();
  auto target = apply_settings(ctx, settings, ctx.source_cfg, report, events, ctx.warnings);
  if (!target) {
    return fail(target.error());
  }
  Json out_cfg = std::move(target.value());
  const auto& base_cfg = settings.overlays.cfg;
  const auto& plan = settings.filaments;

  // (3) Geometry carry-over: source 3D/* + object mapping (extruder remap) +
  // thumbnails + project info attachments. The template only provides the
  // config baseline: 3D, thumbnails, and slice_info are all cleared out —
  // thumbnails/slice caches are decided entirely by the source (absent if the
  // source lacks them), and Orca regenerates them on open/slice (same policy
  // as the assembly pipeline's "carry over zero template zip entries")
  // ^Metadata/.*\.png$ ('.' does not match \n)
  auto is_thumb = [](const std::string& n) {
    if (n.compare(0, 9, "Metadata/") != 0 || n.size() < 13) return false;
    if (n.compare(n.size() - 4, 4, ".png") != 0) return false;
    return n.find('\n', 9) == std::string::npos;
  };
  {
    std::vector<std::string> drop;
    for (const auto& e : out_doc.entries)
      if (e.first.rfind("3D/", 0) == 0 || e.first.rfind("Auxiliaries/", 0) == 0 ||
          is_thumb(e.first) || e.first == SLICE_INFO)
        drop.push_back(e.first);  // Built-in templates have no Auxiliaries/; this covers custom-template leftovers
    for (const auto& n : drop) out_doc.remove(n);
  }
  {
    for (const auto& [name, data] : ctx.source_doc->entries) {
      if (name.rfind("3D/", 0) == 0 || name == MODEL_SETTINGS || is_thumb(name) ||
          name.rfind("Auxiliaries/", 0) == 0)
        out_doc.set_text(name, data);
    }
  }
  report["project_info"] = collect_project_info(*ctx.source_doc);
  auto remapped = cmod::remap_model_settings(out_doc, plan, ctx.machine_id, ctx.template_cfg, ctx.warnings);
  if (!remapped) {
    return fail(remapped.error());
  }
  project_carry::carry_layer_gcode(*ctx.source_doc, out_doc, ctx.warnings);
  if (Result<void> carried =
          project_carry::carry_object_files(*ctx.source_doc, out_doc, {base_cfg, rules, ctx.mix_plan.numbers}, ctx.warnings);
      !carried)
    return fail(carried.error());
  mixed::remap_documents(out_doc, ctx.mix_plan, ctx.warnings);
  validation::warn_paint_out_of_range(out_doc, plan.out_count + static_cast<int>(ctx.mix_plan.rows.size()),
                                      ctx.warnings);
  if (Result<void> finite = validation::reject_nonfinite_geometry(out_doc); !finite)
    return fail(finite.error());
  if (auto change = project_carry::normalize_application(out_doc, *ctx.template_doc))
    events.push_back(Json{{"stage", "application"}, {"key", "Application"}, {"from", change->from}, {"to", change->to}});
  if (!out_doc.has(MODEL)) {
    ctx.warnings.push_back("source is missing 3D/3dmodel.model; geometry carry-over incomplete");
  } else {
    // After the machine switch, per-plate translation clamps out-of-bounds
    // models into the U1 bed; the target bed comes from the post-overlay
    // baseline (machine-chain printable_area; the four U1 variants share the
    // same plate, value unchanged)
    std::optional<geo::Bed> bed = geo::parse_printable_bbox(base_cfg);
    std::optional<geo::Bed> src_bed = geo::parse_printable_bbox(ctx.source_cfg);
    if (!bed) {
      ctx.warnings.push_back("template is missing printable_area; geometry coordinates not relocated (source coordinates kept)");
    } else {
      geo::Loader loader = [&out_doc](const std::string& rel) -> std::optional<std::string> {
        const std::string* t = out_doc.get_text(rel);
        if (t) return *t;
        return std::nullopt;
      };
      std::optional<std::string> ms_text;
      if (const std::string* t = out_doc.get_text(MODEL_SETTINGS)) ms_text = *t;
      Result<std::optional<geo::Memberships>> mem = geo::plate_memberships(ms_text);
      if (!mem) return fail(mem.error());
      std::vector<std::array<double, 2>> grid_shifts;
      Result<std::pair<std::string, Json>> geo_r =
          geo::relocate_plates(*out_doc.get_text(MODEL), src_bed, *bed, loader,
                               mem.value(), &grid_shifts);
      if (!geo_r) return fail(geo_r.error());
      auto [xml, info] = std::move(geo_r.value());
      out_doc.set_text(MODEL, std::move(xml));
      report_geometry_warnings(info, base_cfg, ctx.warnings);
      report["geometry"] = info;
      Result<void> wt =
          relocate_wipe_tower(out_cfg, ctx.source_cfg, info, grid_shifts, *bed, ctx.warnings);
      if (!wt) return fail(wt.error());
    }
  }

  // (4) Write back the config and deliver the completed document.
  out_doc.set_json("Metadata/project_settings.config", out_cfg);
  if (auto delivered = output.write(std::move(out_doc)); !delivered) {
    return fail(delivered.error());
  }
  report["events"] = std::move(events);
  report["warnings"] = ctx.warnings;
  return report;
}

}  // namespace u1c::pipe
