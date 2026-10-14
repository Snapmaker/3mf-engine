// 全流程编排（告警/事件的追加顺序是报告内容的一部分，不可重排）。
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

// ── dict.get / 真值 / int() 语义的小助手 ───────────────────────────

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

const Json kJsonNull = Json(nullptr);  // dict.get 缺失 → JSON null → 显示为 "None"
//（cmod::config_modifier.cpp 侧另有同款副本——「谁用谁带走」，不跨文件共享）

using fmt::jget;  // 原本地副本收敛至 util

// `cfg.get(key) or fallback`：缺失/None/空串/0/False/空容器 → fallback
std::string str_or(const Json& cfg, const char* key, const char* fallback) {
  const Json* v = jget(cfg, key);
  return (v && truthy(*v)) ? fmt::py_str(*v) : fallback;
}

// ── 项目信息（报告 ⑤ 节数据源）──────────────────────────────────────────

// _METADATA_NODE_RE 手扫：<metadata\s+name="…"[^>]*(?<!/)>(.*?)</metadata>
// 自闭合（> 前是 /）不匹配；惰性捕获到首个 </metadata>；失败起点右移 1 字符。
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
    auto bail = [&] { pos = lt + 1; };  // re 引擎：起点右移 1 字符重试
    if (p >= xml.size() || !is_ws_ascii(xml[p])) {
      bail();
      continue;
    }
    while (p < xml.size() && is_ws_ascii(xml[p])) ++p;  // \s+ 贪婪
    if (xml.compare(p, 6, "name=\"") != 0) {
      bail();
      continue;
    }
    size_t vs = p + 6;
    size_t qe = xml.find('"', vs);
    if (qe == std::string_view::npos || qe == vs) {
      bail();  // [^"]+ 非空
      continue;
    }
    size_t gt = xml.find('>', qe + 1);
    if (gt == std::string_view::npos) {
      bail();
      continue;
    }
    if (gt > qe + 1 && xml[gt - 1] == '/') {
      bail();  // (?<!/)：自闭合空节点
      continue;
    }
    size_t ce = xml.find("</metadata>", gt + 1);  // (.*?) 惰性 → 首个闭串
    if (ce == std::string_view::npos) {
      bail();
      continue;
    }
    out.push_back({std::string(xml.substr(vs, qe - vs)),
                   std::string(xml.substr(gt + 1, ce - gt - 1))});
    pos = ce + 11;  // 整个匹配之后继续
  }
  return out;
}

int cp_bytes_at(const std::string& s, size_t i) {
  unsigned char b = static_cast<unsigned char>(s[i]);
  if (b < 0x80) return 1;
  if ((b >> 5) == 0x6) return 2;
  if ((b >> 4) == 0xE) return 3;
  if ((b >> 3) == 0x1E) return 4;
  return 1;  // 断链字节按 1 兜底（域内为合法 UTF-8）
}

uint32_t decode_cp(const std::string& s, size_t i, int n) {
  unsigned char b = static_cast<unsigned char>(s[i]);
  uint32_t cp = b & (n == 1 ? 0x7F : (n == 2 ? 0x1F : (n == 3 ? 0x0F : 0x07)));
  for (int k = 1; k < n; ++k) {
    if (i + k >= s.size()) return 0xFFFD;  // 截断序列：按替换符（Python 解码语义）
    cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
  }
  return cp;
}

// _description_summary：双层 unescape → 去标签 → \s+ 折叠 → strip → 60 码点截断
std::string description_summary(const std::string& raw, size_t limit = 60) {
  std::string text = html::unescape(html::unescape(raw));
  // re.sub(r"<[^>]+>", " ")：左起最长，[^>]+ 可含 '<'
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
      if (gt == std::string::npos || gt == i + 1) {  // 无 '>' 或 "<>"：本处不匹配
        tagless += text[i++];
        continue;
      }
      tagless += ' ';
      i = gt + 1;
    }
  }
  // re.sub(r"\s+", " ")：空白集按码点判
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

// _PROJECT_INFO_IGNORE（含 ∪ 具名字段）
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
      // 同名取首个；空值节点不报（渲染侧缺键 = 「源为空」）
      if (seen.count(key) || text::py_strip(value).empty()) continue;
      seen.insert(key);
      if (is_project_field(key)) {
        fields[key] = key == "description" ? description_summary(value)
                                           : html::unescape(text::py_strip(value));
      } else if (!project_info_ignore().count(key)) {
        extra.push_back(text::py_strip(name));  // 原拼写，展示真实节点名
      }
    }
  }
  std::vector<std::string> aux;
  for (const auto& e : source_doc.entries)
    if (e.first.rfind("Auxiliaries/", 0) == 0) aux.push_back(e.first);
  std::sort(aux.begin(), aux.end());  // sorted() = 码点序 = UTF-8 字节序
  Json aux_json = Json::array();
  for (auto& n : aux) aux_json.push_back(std::move(n));
  Json out = Json::object();
  out["fields"] = std::move(fields);
  out["extra"] = std::move(extra);
  out["aux_files"] = std::move(aux_json);
  return out;
}

// ── 擦料塔随盘重定位 ─────────────────────────────────────────────────────

constexpr double kTowerWidthMargin = 10.0;  // 塔宽未知，钳制时预留的保守宽度

Result<void> relocate_wipe_tower(Json& out_cfg, const Json& source_cfg, const Json& geo_info,
                                 const geo::Bed& bed, std::vector<std::string>& warnings) {
  const Json* src_x = jget(source_cfg, "wipe_tower_x");
  const Json* src_y = jget(source_cfg, "wipe_tower_y");
  auto ok_list = [](const Json* v) { return v && v->is_array() && !v->empty(); };
  if (!ok_list(src_x) || !ok_list(src_y))
    return {};  // 源无塔配置：保持模板默认，交给 Orca 打开后自行展开

  std::optional<Fail> bad;  // float() 坏值：失败传播（域内不出现）
  // float(arr[i])
  auto src_at = [&](const Json& arr, int i) -> std::optional<double> {
    if (i < 0 || static_cast<size_t>(i) >= arr.size()) return std::nullopt;
    std::string s = fmt::py_str(arr[i]);
    if (auto f = presets::py_float(s)) return f;
    if (!bad)
      bad = fail(ErrKind::InvalidArgument, "could not convert string to float: '" + s + "'");
    return std::nullopt;
  };

  Json out_xs = Json::array();
  Json out_ys = Json::array();
  bool clamped = false;
  if (const Json* plates = jget(geo_info, "plates"); plates && plates->is_array()) {
    for (const auto& p : *plates) {
      int sp = p.value("src_plate", p.value("plate", 0)) - 1;
      std::optional<double> sx = src_at(*src_x, sp), sy = src_at(*src_y, sp);
      // 缺失盘的源塔坐标用 Orca 默认（左后：x=13，y=床顶-54，PartPlate.cpp:65）
      double tx = sx ? *sx : 13.0;
      double ty = sy ? *sy : bed[3] - 54.0;
      const Json& delta = p.at("delta");
      double dx = delta.at(0).get<double>(), dy = delta.at(1).get<double>();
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
  if (clamped)
    warnings.push_back("部分盘的擦料塔平移后越界，已钳制回热床内（可能与模型贴近）");
  return {};
}

Json action_counts(const std::vector<FieldDiff>& diffs) {
  Json counts = Json::object();  // 首见序
  for (const auto& d : diffs) {
    if (counts.contains(d.action))
      counts[d.action] = counts[d.action].get<int>() + 1;
    else
      counts[d.action] = 1;
  }
  return counts;
}

}  // namespace

Result<void> open_source(ConversionContext& ctx) {
  Result<ThreemfDoc> doc = ThreemfDoc::load(ctx.source_path);
  if (!doc) return fail(doc.error());
  return open_source_doc(ctx, std::move(doc.value()));
}

Result<void> open_source_doc(ConversionContext& ctx, ThreemfDoc doc) {
  ctx.source_doc = std::move(doc);
  Result<Json> cfg = ctx.source_doc->get_json("Metadata/project_settings.config");
  if (!cfg) return fail(cfg.error());
  ctx.source_cfg = std::move(cfg.value());
  ctx.slots = fil::analyze_source(ctx.source_cfg, ctx.rules);
  if (ctx.slots.empty())
    return fail(ErrKind::InvalidArgument, "源文件没有可识别的耗材槽");
  ctx.source_printer = str_or(ctx.source_cfg, "printer_settings_id", "");
  ctx.detected_nozzle = mpres::detect_nozzle(ctx.source_cfg, &ctx.warnings);
  ctx.machine_id = mpres::variant_for_nozzle(ctx.detected_nozzle, &ctx.warnings).id;
  ctx.process_preset_id = ppres::suggest_for(ctx.source_cfg, ctx.machine_id).id;
  return {};
}

fil::FilamentPlan build_plan(ConversionContext& ctx) {
  // 应用类型改选（持久化到 slots，后续调用与报告共享）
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
  return plan;
}

Result<Json> convert(ConversionContext& ctx, const std::string& out_path) {
  const Rules& rules = ctx.rules;
  Json events = Json::array();
  Json report = Json::object();
  report["source"] = ctx.source_path;
  report["template"] = ctx.template_path;
  report["output"] = out_path;

  ThreemfDoc out_doc;
  out_doc.entries = ctx.template_doc->entries;  // dict(浅复制) 语义：条目表快照
  Result<tgen::Overlays> overlays =
      tgen::apply_overlays(ctx.template_cfg, ctx.machine_id, ctx.process_preset_id);
  if (!overlays) return fail(overlays.error());
  Json& base_cfg = overlays.value().cfg;
  Json out_cfg = base_cfg;

  // ① 源槽 1:1 + 耗材预设动态生成（预设按机型回退）
  fil::FilamentPlan plan = build_plan(ctx);
  std::optional<std::vector<std::string>> preset_ids = ctx.preset_ids;
  if (preset_ids && preset_ids->size() != static_cast<size_t>(plan.out_count)) {
    ctx.warnings.push_back("耗材预设改选数（" + std::to_string(preset_ids->size()) +
                           "）与输出槽数（" + std::to_string(plan.out_count) +
                           "）不符，已回退自动匹配");
    preset_ids.reset();
  }
  std::vector<std::string> eff_preset_ids;
  if (preset_ids) {
    eff_preset_ids = *preset_ids;
  } else {
    for (const auto& s : plan.slots) {
      Result<const presets::FilamentPreset*> p =
          fil::preset_for(s.category, rules, s.subtype, ctx.machine_id, &ctx.warnings);
      if (!p) return fail(p.error());
      eff_preset_ids.push_back(p.value()->id);
    }
  }
  if (Result<void> applied =
          fil::apply_filaments(out_cfg, plan, &eff_preset_ids, rules, ctx.template_cfg,
                               ctx.machine_id, ctx.source_cfg, &ctx.warnings, events);
      !applied)
    return fail(applied.error());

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
      slots.push_back(std::move(j));
    }
    report["filament_slots"] = std::move(slots);
  }

  // ② 工艺迁移（14.3 / 14.7）：白名单表 ∩ 源定义，基线 = 模板 + 机型链 + 工艺链
  CraftPlan craft_plan = collect_craft_keys(ctx.source_cfg, rules);
  std::vector<FieldDiff> diffs = migrate_craft(ctx.source_cfg, base_cfg, out_cfg, craft_plan);
  // ②¼ 用户透传覆盖（Request 工艺键）：工艺迁移后逐键直写，最后写者胜（覆盖
  // 迁移值；base_cfg 是独立快照不污染——write_diff 的 override 分支比 out 覆盖
  // 后 vs base 覆盖前）。map 键序确定 → 产物/报告可复现
  std::vector<std::string> override_keys;
  for (const auto& kv : ctx.overrides) {
    out_cfg[kv.first] = kv.second;
    override_keys.push_back(kv.first);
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
  const ppres::ProcessPreset* preset = ppres::lookup(ctx.process_preset_id, ctx.machine_id);
  {
    Json pp = Json::object();
    pp["source"] = str_or(ctx.source_cfg, "print_settings_id", "(未标注)");
    const Json* lh = jget(ctx.source_cfg, "layer_height");
    pp["source_layer_height"] = lh ? *lh : Json(nullptr);
    pp["id"] = preset ? preset->id : "";
    pp["label"] = preset ? preset->label : "(模板原样)";
    const Json* tpsi = jget(ctx.template_cfg, "print_settings_id");
    pp["print_settings_id"] = preset
                                  ? Json(preset->print_settings_id)
                                  : (tpsi ? *tpsi : Json(nullptr));
    report["process_preset"] = std::move(pp);
  }
  {
    const mpres::MachinePreset* machine = mpres::lookup(ctx.machine_id);
    Json mm = Json::object();
    mm["source_printer"] = ctx.source_printer.empty() ? "(未标注)" : ctx.source_printer;
    mm["detected_nozzle"] = ctx.detected_nozzle;
    mm["selected"] = ctx.machine_id;
    mm["selection"] = ctx.machine_manual ? "manual" : "detected";
    mm["default_print_profile"] = machine ? machine->default_print_profile : "";
    Json ok = Json::object();
    ok["machine"] = overlays.value().mkeys.size();
    ok["process"] = overlays.value().pkeys.size();
    mm["overlay_keys"] = std::move(ok);
    // sorted(set(mkeys)|set(pkeys) 中 str(base[k]) != str(tmpl[k]) 者)[:20]
    std::set<std::string> uk(overlays.value().mkeys.begin(), overlays.value().mkeys.end());
    uk.insert(overlays.value().pkeys.begin(), overlays.value().pkeys.end());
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

  // ②½ different_settings_to_system 重建：把「最终配置 vs 所选系统预设」的
  // 真实差异写全，否则 Orca 打开时未列出的差异键被系统值静默覆盖
  report["diff_to_system"] = cmod::write_diff_to_system(
      out_cfg, ctx.process_preset_id, ctx.machine_id, eff_preset_ids, base_cfg, craft_plan,
      events, override_keys);
  if (!ctx.overrides.empty()) {  // 校验后原样回显（空 ≡ 缺省：不发键）
    Json ov = Json::object();
    for (const auto& kv : ctx.overrides) ov[kv.first] = kv.second;
    report["overrides"] = std::move(ov);
  }

  // ③ 几何携带：源 3D/* + 对象映射（挤出机重映射）+ 缩略图 + 项目信息附件。
  // 模板只出配置基线：3D 与缩略图、slice_info 一并清出——缩略图/切片缓存
  // 全由源决定（源没有就没有），Orca 打开/切片时自行再生成（与组装管线
  // 「零模板 zip 条目直携」同口径）
  // ^Metadata/.*\.png$（'.' 不匹配 \n）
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
        drop.push_back(e.first);  // 内置模板无 Auxiliaries/，兜底自定义模板残留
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
  cmod::remap_model_settings(out_doc, plan, ctx.machine_id, ctx.template_cfg, ctx.warnings);
  if (!out_doc.has(MODEL)) {
    ctx.warnings.push_back("源缺少 3D/3dmodel.model，几何携带不完整");
  } else {
    // 切机后逐盘把越界模型平移钳制进 U1 热床；目标床取覆盖后基线（机型链
    // printable_area；U1 四变体板面相同，值不变）
    std::optional<geo::Bed> bed = geo::parse_printable_bbox(base_cfg);
    std::optional<geo::Bed> src_bed = geo::parse_printable_bbox(ctx.source_cfg);
    if (!bed) {
      ctx.warnings.push_back("模板缺 printable_area，几何坐标未重定位（保持源坐标）");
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
      Result<std::pair<std::string, Json>> geo_r =
          geo::relocate_plates(*out_doc.get_text(MODEL), src_bed, *bed, loader,
                               std::move(mem.value()));
      if (!geo_r) return fail(geo_r.error());
      auto [xml, info] = std::move(geo_r.value());
      out_doc.set_text(MODEL, std::move(xml));
      report["geometry"] = info;
      if (const Json* ovf = jget(info, "overflow"); ovf && truthy(*ovf))
        ctx.warnings.push_back("部分盘的模型组超出 U1 热床，仅部分放入；请导入后手动重排或缩放");
      std::optional<double> ph = geo::parse_printable_height(base_cfg);
      const Json* max_z = jget(info, "max_z");
      if (ph && max_z && !max_z->is_null() && max_z->get<double>() > *ph) {
        info["too_tall"] = true;  // report["geometry"] 与 info 同一 dict，突变可见
        report["geometry"] = info;
        ctx.warnings.push_back("模型最大高度 Z=" + fmt::py_str(*max_z) +
                               "mm 超出 U1 可打印高度 " + fmt::g(*ph) +
                               "mm，无法切片；请手动缩放或分件");
      }
      if (const Json* mv = jget(info, "membership_valid"); mv && mv->is_boolean() && !mv->get<bool>())
        ctx.warnings.push_back(
            "model_settings 盘成员与 build 实例不一致（instance_id 越界或稀疏），"
            "盘归属已退化为几何聚类，结果可能不准");
      if (const Json* outside = jget(info, "outside"); outside && truthy(*outside)) {
        int b = info.value("boundary", 0);
        ctx.warnings.push_back(
            "源工程有 " + std::to_string(outside->get<long long>()) + " 个盘外实例" +
            (b != 0 ? "（其中 " + std::to_string(b) + " 个跨盘边界）" : "") +
            "，已集中重排到目标最后一盘外侧（间距 10mm），不会被切片");
      }
      Result<void> wt = relocate_wipe_tower(out_cfg, ctx.source_cfg, info, *bed, ctx.warnings);
      if (!wt) return fail(wt.error());
    }
  }

  // ④ 写回配置并打包
  out_doc.set_json("Metadata/project_settings.config", out_cfg);
  if (Result<void> saved = out_doc.save(out_path); !saved) return fail(saved.error());
  report["events"] = std::move(events);
  report["warnings"] = ctx.warnings;
  return report;
}

}  // namespace u1c::pipe
