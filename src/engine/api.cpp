// 公开接口实现（会话模型：open_project 返回 sid，其余带 sid，close 释放）。
// 业务失败（校验/解析/容器/会话）→ err（文案即数据）；入口统一经 guarded()
// 漏斗，残余异常（Init 懒装载/三方逃逸）也兜成 Result 值。
#include "u1c/engine.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "base/assets.h"
#include "converters/threemf/apply_overrides.h"
#include "converters/threemf/context.h"
#include "components/config_modifier/filament.h"
#include "base/labels.h"
#include "components/preset_reader/machine_presets.h"
#include "components/config_modifier/migrate.h"
#include "converters/threemf/pipeline.h"
#include "components/preset_reader/presets.h"
#include "components/preset_reader/process_presets.h"
#include "components/preset_reader/rules.h"
#include "components/template_gen/template_gen.h"
#include "engine/sessions.h"
#include "u1c/error.hpp"
#include "util/fmt.h"

namespace u1c::engine {

namespace {

const char* const kCategories[] = {"PLA",  "PETG",   "ABS", "ASA", "TPU",
                                   "PA",   "PC",     "PVA", "Support"};

// 无效会话统一首查文案（原 SessionTable::get 的 throw 文案迁此）
Fail bad_session(int sid) {
  return fail(ErrKind::Session, "invalid session: " + std::to_string(sid));
}

using fmt::jget;  // 原本地副本收敛至 util

bool truthy(const Json& v) {
  if (v.is_null()) return false;
  if (v.is_boolean()) return v.get<bool>();
  if (v.is_string()) return !v.get_ref<const std::string&>().empty();
  if (v.is_number()) return v.get<double>() != 0.0;
  return !v.empty();
}

// 机型信息块（open_project 与 get_machine_options 共用）
Json machine_block(const ConversionContext& ctx) {
  const mpres::MachinePreset* machine = mpres::lookup(ctx.machine_id);
  Json j = Json::object();
  j["source_printer"] = ctx.source_printer.empty() ? "(未标注)" : ctx.source_printer;
  j["detected_nozzle"] = ctx.detected_nozzle;
  j["selected"] = ctx.machine_id;
  j["manual"] = ctx.machine_manual;
  j["default_print_profile"] = machine ? machine->default_print_profile : "";
  Json variants = Json::array();
  for (const auto& n : mpres::variant_nozzles()) {
    const mpres::MachinePreset& v = mpres::variant_for_nozzle(n);  // 精确命中，无告警
    Json e = Json::object();
    e["id"] = v.id;
    e["nozzle"] = n;
    e["label"] = v.label;
    variants.push_back(std::move(e));
  }
  j["variants"] = std::move(variants);
  return j;
}

// 计划槽位：当前预设（改选优先，否则细分精配/大类默认）+ 全厂商下拉备选
Result<Json> plan_slot(const ConversionContext& ctx, const fil::FilamentPlan& plan, int i) {
  const fil::SourceSlot& s = plan.slots[static_cast<size_t>(i)];
  std::string cur;
  if (ctx.preset_ids) {
    cur = (*ctx.preset_ids)[static_cast<size_t>(i)];
  } else {
    Result<const presets::FilamentPreset*> p =
        fil::preset_for(s.category, ctx.rules, s.subtype, ctx.machine_id, nullptr);
    if (!p) return fail(p.error());
    cur = p.value()->id;
  }
  Json options = Json::array();
  for (const auto* p : presets::presets_for_category(s.category, ctx.machine_id))
    options.push_back(p->id);
  bool has = false;
  for (const auto& e : options)
    if (e.get_ref<const std::string&>() == cur) {
      has = true;
      break;
    }
  if (!has) {  // 细分精配/机型兜底的预设不在大类清单时（如 PA-CF）也要可选可回切
    Json prep = Json::array();
    prep.push_back(cur);
    for (const auto& e : options) prep.push_back(e);
    options = std::move(prep);
  }
  Json j = Json::object();
  j["output_slot"] = i;
  j["category"] = s.category;
  j["color"] = s.color;
  Json si = Json::array();
  for (int g : plan.groups[static_cast<size_t>(i)]) si.push_back(g);
  j["source_indices"] = std::move(si);
  j["preset"] = cur;
  j["preset_options"] = std::move(options);
  const presets::FilamentPreset* p = presets::find_fil_preset(cur);
  j["preset_summary"] = p ? p->summary() : "";
  return j;
}

}  // namespace

// u1c::init 在 assets.cpp（资产面；与裁剪构建兼容）

Result<Json> open_project(const std::string& path, const std::string& template_path,
                          const std::string& rules_path) {
  return guarded([&]() -> Result<Json> {
    auto ctx = std::make_shared<ConversionContext>();
    ctx->source_path = path;
    Result<Rules> rules = load_rules(rules_path);
    if (!rules) return fail(rules.error());
    ctx->rules = std::move(rules.value());
    Result<void> opened = pipe::open_source(*ctx);  // 容器/配置读取、耗材槽识别
    if (!opened) return fail(opened.error());
    auto tmpl_r = tgen::load_template(
        template_path.empty() ? std::nullopt : std::optional<std::string>(template_path));
    if (!tmpl_r) return fail(tmpl_r.error());
    tgen::LoadedTemplate tmpl = std::move(tmpl_r.value());
    ctx->template_path = std::move(tmpl.path);
    ctx->template_doc = std::move(tmpl.doc);
    ctx->template_cfg = std::move(tmpl.cfg);
    ctx->template_m = tmpl.m;
    const int sid = sessions().add(std::move(ctx));
    auto held = sessions().get(sid);  // 只读摘要；与会话内互斥不冲突（此处无并发写者）
    const ConversionContext& c = *held;
    const int craft_total =
        static_cast<int>(collect_craft_keys(c.source_cfg, c.rules).keys.size());

    Json out = Json::object();
    out["session_id"] = sid;
    out["source_path"] = c.source_path;
    out["template_path"] = c.template_path;
    out["template_slots"] = c.template_m;
    out["machine"] = machine_block(c);
    Json fils = Json::array();
    for (const auto& s : c.slots) {
      Json j = Json::object();
      j["index"] = s.index;
      j["type_raw"] = s.type_raw;
      j["category"] = s.category;
      j["color"] = s.color;
      fils.push_back(std::move(j));
    }
    out["filaments"] = std::move(fils);
    out["craft_fields_total"] = craft_total;
    Json pp = Json::object();
    {
      const Json* psi = jget(c.source_cfg, "print_settings_id");
      pp["source_name"] = (psi && truthy(*psi)) ? fmt::py_str(*psi) : "(未标注)";
      pp["suggested"] = c.process_preset_id;
    }
    out["process_preset"] = std::move(pp);
    return out;
  });
}

Result<Json> get_machine_options(int sid) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    return machine_block(*ctx);
  });
}

Result<Json> set_machine_options(int sid, const std::string& machine_id) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    if (Result<void> ok = pipe::apply_machine_selection(*ctx, machine_id); !ok)
      return fail(ok.error());  // 校验 + 变异（与单发路径共用）
    return Json{{"ok", true}};
  });
}

Result<Json> get_filament_options(int sid) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    fil::FilamentPlan plan = pipe::build_plan(*ctx);
    Json out = Json::object();
    Json cats = Json::array();
    for (const char* c : kCategories) cats.push_back(c);
    out["categories"] = std::move(cats);
    Json sugg = Json::array();
    for (const auto& s : ctx->slots) {
      Json j = Json::object();
      j["index"] = s.index;
      j["type_raw"] = s.type_raw;
      j["subtype"] = s.subtype;
      j["suggested"] = s.category;
      j["color"] = s.color;
      sugg.push_back(std::move(j));
    }
    out["suggestions"] = std::move(sugg);
    Json p = Json::object();
    p["status"] = plan.status;
    p["forced"] = plan.forced;
    p["n_source"] = ctx->slots.size();
    p["m_template"] = ctx->template_m;
    p["out_count"] = plan.out_count;
    Json groups = Json::array();
    for (const auto& g : plan.groups) {
      Json arr = Json::array();
      for (int x : g) arr.push_back(x);
      groups.push_back(std::move(arr));
    }
    p["groups"] = std::move(groups);
    p["merges"] = plan.merges;
    Json slots = Json::array();
    for (int i = 0; i < plan.out_count; ++i) {
      Result<Json> slot = plan_slot(*ctx, plan, i);
      if (!slot) return fail(slot.error());
      slots.push_back(std::move(slot.value()));
    }
    p["slots"] = std::move(slots);
    out["plan"] = std::move(p);
    return out;
  });
}

Result<Json> set_filament_options(int sid, const Json& type_overrides) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    if (Result<void> ok = pipe::apply_filament_overrides(*ctx, type_overrides); !ok)
      return fail(ok.error());  // 校验 + 变异（与单发路径共用）
    return Json{{"ok", true}};
  });
}

Result<Json> diff_craft(int sid) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    Result<Json> base = tgen::effective_template_cfg(ctx->template_cfg, ctx->machine_id,
                                                     ctx->process_preset_id);
    if (!base) return fail(base.error());
    Json base_cfg = std::move(base.value());
    CraftPlan plan = collect_craft_keys(ctx->source_cfg, ctx->rules);
    Json diffs = Json::array();
    for (const auto& ck : plan.keys) {
      FieldDiff d = apply_field(*ck.rule, ctx->source_cfg, base_cfg, ck.source_key);
      d.label = display_label(ck.target_key);
      if (ck.source_key != ck.target_key) {
        d.note = d.note.empty() ? "" : d.note + "; ";
        d.note += "键名别名 " + ck.source_key + " → " + ck.target_key;
      }
      diffs.push_back(diff_to_json(d));
    }
    Json out = Json::object();
    out["total"] = diffs.size();
    out["diffs"] = std::move(diffs);
    Json skipped = Json::object();
    for (const auto& [cat, keys] : plan.skipped) {
      Json arr = Json::array();
      for (const auto& k : keys) arr.push_back(k);
      skipped[cat] = std::move(arr);
    }
    out["skipped"] = std::move(skipped);
    return out;
  });
}

Result<Json> get_process_options(int sid) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    Json out = Json::object();
    {
      const Json* psi = jget(ctx->source_cfg, "print_settings_id");
      out["source_preset"] = (psi && truthy(*psi)) ? fmt::py_str(*psi) : "(未标注)";
    }
    const Json* lh = jget(ctx->source_cfg, "layer_height");
    out["source_layer_height"] = lh ? *lh : Json(nullptr);
    out["machine"] = ctx->machine_id;
    out["suggested"] = ppres::suggest_for(ctx->source_cfg, ctx->machine_id).id;
    out["selected"] = ctx->process_preset_id;
    Json ps = Json::array();
    for (const auto& p : ppres::presets_for(ctx->machine_id)) {
      Json j = Json::object();
      j["id"] = p.id;
      j["label"] = p.label;
      j["layer_height"] = p.layer_height;
      j["print_settings_id"] = p.print_settings_id;
      j["summary"] = p.summary();
      ps.push_back(std::move(j));
    }
    out["presets"] = std::move(ps);
    return out;
  });
}

Result<Json> set_process_options(int sid, const std::string& preset_id) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    if (Result<void> ok = pipe::apply_process_selection(*ctx, preset_id); !ok)
      return fail(ok.error());  // 校验 + 变异（与单发路径共用）
    return Json{{"ok", true}};
  });
}

Result<Json> get_preset_options(int sid) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    fil::FilamentPlan plan = pipe::build_plan(*ctx);
    Json out = Json::object();
    Json all = Json::array();
    for (const auto& p : presets::fil_presets()) {
      Json j = Json::object();
      j["id"] = p.id;
      j["label"] = p.label;
      j["category"] = p.category;
      j["summary"] = p.summary();
      all.push_back(std::move(j));
    }
    out["presets"] = std::move(all);
    Json slots = Json::array();
    for (int i = 0; i < plan.out_count; ++i) {
      const fil::SourceSlot& s = plan.slots[static_cast<size_t>(i)];
      // 两次 preset_for 均不带 warnings（此处不产生告警）
      Result<const presets::FilamentPreset*> suggested =
          fil::preset_for(s.category, ctx->rules, s.subtype, ctx->machine_id, nullptr);
      if (!suggested) return fail(suggested.error());
      Json j = Json::object();
      j["output_slot"] = i;
      j["category"] = s.category;
      j["color"] = s.color;
      j["suggested"] = suggested.value()->id;
      j["summary"] = suggested.value()->summary();
      slots.push_back(std::move(j));
    }
    out["slots"] = std::move(slots);
    return out;
  });
}

Result<Json> set_preset_options(int sid, const Json& preset_ids) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    if (Result<void> ok = pipe::apply_preset_selection(*ctx, preset_ids); !ok)
      return fail(ok.error());  // 校验 + 变异（与单发路径共用）
    return Json{{"ok", true}};
  });
}

Result<Json> convert(int sid, const std::string& out_path) {
  return guarded([&]() -> Result<Json> {
    auto ctx = sessions().get(sid);
    if (!ctx) return bad_session(sid);
    std::lock_guard<std::mutex> lock(ctx->mu);
    return pipe::convert(*ctx, out_path);
  });
}

Result<Json> close(int sid) {
  sessions().remove(sid);  // 幂等：不存在也 OK
  return Json{{"ok", true}};
}

}  // namespace u1c::engine
