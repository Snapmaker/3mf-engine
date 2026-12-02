// Public API implementation (session model: open_project returns a sid, the
// rest take a sid, close releases it). Business failures (validation/parsing/
// container/session) → err (message is data); every entry goes through the
// guarded() funnel, and residual exceptions (third-party
// escapes) also land as Result values.
#include "u1c/engine.hpp"

#include <algorithm>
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

// Unified invalid-session probe message (moved from SessionTable::get's throw text)
Fail bad_session(int sid) { return fail(u1c::ErrorCode::InvalidSession, "invalid session: " + std::to_string(sid)); }

using fmt::jget;  // former local copy, now consolidated into util

bool truthy(const Json& v) {
  if (v.is_null()) return false;
  if (v.is_boolean()) return v.get<bool>();
  if (v.is_string()) return !v.get_ref<const std::string&>().empty();
  if (v.is_number()) return v.get<double>() != 0.0;
  return !v.empty();
}

// Machine info block (shared by open_project and get_machine_options)
Result<Json> machine_block(const ConversionContext& ctx) {
  auto machine_result = mpres::lookup(ctx.machine_id);
  if (!machine_result) {
    return fail(machine_result.error());
  }
  const mpres::MachinePreset* machine = machine_result.value();
  Json j = Json::object();
  j["source_printer"] = ctx.source_printer.empty() ? "(unlabeled)" : ctx.source_printer;
  j["detected_nozzle"] = ctx.detected_nozzle;
  j["selected"] = ctx.machine_id;
  j["manual"] = ctx.machine_manual;
  j["default_print_profile"] = machine ? machine->default_print_profile : "";
  Json variants = Json::array();
  auto options_result_1 = mpres::variant_nozzles();
  if (!options_result_1) {
    return fail(options_result_1.error());
  }
  for (const auto& n : options_result_1.value()) {
    auto v_result = mpres::variant_for_nozzle(n);
    if (!v_result) {
      return fail(v_result.error());
    }
    const mpres::MachinePreset& v = v_result.value();  // exact hit, no warning
    Json e = Json::object();
    e["id"] = v.id;
    e["nozzle"] = n;
    e["label"] = v.label;
    variants.push_back(std::move(e));
  }
  j["variants"] = std::move(variants);
  return j;
}

// Plan slot: current preset (manual re-selection wins, else subtype refine /
// category default) + full-vendor dropdown alternatives
Result<Json> plan_slot(const ConversionContext& ctx, const fil::FilamentPlan& plan, int i) {
  const fil::SourceSlot& s = plan.slots[static_cast<size_t>(i)];
  std::string cur;
  if (ctx.preset_ids) {
    cur = (*ctx.preset_ids)[static_cast<size_t>(i)];
  } else {
    Result<const presets::FilamentPreset*> p = fil::preset_for(s, ctx.rules, ctx.machine_id, nullptr);
    if (!p) return fail(p.error());
    cur = p.value()->id;
  }
  Json options = Json::array();
  auto candidates_result_1 = presets::presets_for_category(s.category, ctx.machine_id);
  if (!candidates_result_1) {
    return fail(candidates_result_1.error());
  }
  for (const auto* p : candidates_result_1.value()) {
    options.push_back(p->id);
  }
  bool has = false;
  for (const auto& e : options)
    if (e.get_ref<const std::string&>() == cur) {
      has = true;
      break;
    }
  if (!has) {  // subtype-refined / machine-fallback presets absent from the category list (e.g. PA-CF) must stay selectable and revertible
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
  auto p_result = presets::find_fil_preset(cur);
  if (!p_result) {
    return fail(p_result.error());
  }
  const presets::FilamentPreset* p = p_result.value();
  j["preset_summary"] = p ? p->summary() : "";
  return j;
}

}  // namespace

// u1c::init lives in assets.cpp (asset surface; compatible with trimmed builds)

Result<Json> open_project(const std::string& path, const std::string& template_path,
                          const std::string& rules_path) {
  return guarded([&]() -> Result<Json> {
    auto ctx = std::make_shared<ConversionContext>();
    ctx->source_path = path;
    Result<Rules> rules = load_rules(rules_path);
    if (!rules) return fail(rules.error());
    ctx->rules = std::move(rules.value());
    Result<void> opened = pipe::open_source(*ctx);  // container/config reading, filament slot detection
    if (!opened) return fail(opened.error());
    auto tmpl_r = tgen::load_template(
        template_path.empty() ? std::nullopt : std::optional<std::string>(template_path));
    if (!tmpl_r) return fail(tmpl_r.error());
    tgen::LoadedTemplate tmpl = std::move(tmpl_r.value());
    ctx->template_path = std::move(tmpl.path);
    ctx->template_doc = std::move(tmpl.doc);
    ctx->template_cfg = std::move(tmpl.cfg);
    ctx->template_m = tmpl.m;
    auto machine = machine_block(*ctx);
    if (!machine) {
      return fail(machine.error());
    }
    const int sid = sessions().add(std::move(ctx));
    auto held = sessions().get(sid);  // read-only summary; no conflict with the in-session mutex (no concurrent writers here)
    const ConversionContext& c = *held;
    const int craft_total =
        static_cast<int>(collect_craft_keys(c.source_cfg, c.rules).keys.size());

    Json out = Json::object();
    out["session_id"] = sid;
    out["source_path"] = c.source_path;
    out["template_path"] = c.template_path;
    out["template_slots"] = c.template_m;
    out["machine"] = std::move(machine).value();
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
      pp["source_name"] = (psi && truthy(*psi)) ? fmt::py_str(*psi) : "(unlabeled)";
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
      return fail(ok.error());  // validate + mutate (shared with the single-shot path)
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
    for (const auto& category : ctx->rules.subtype_categories) {
      if (std::find(cats.begin(), cats.end(), category) == cats.end()) {
        cats.push_back(category);
      }
    }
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
      return fail(ok.error());  // validate + mutate (shared with the single-shot path)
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
      auto label = display_label(ck.target_key);
      if (!label) {
        return fail(label.error());
      }
      d.label = std::move(label).value();
      if (ck.source_key != ck.target_key) {
        d.note = d.note.empty() ? "" : d.note + "; ";
        d.note += "key alias " + ck.source_key + " → " + ck.target_key;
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
      out["source_preset"] = (psi && truthy(*psi)) ? fmt::py_str(*psi) : "(unlabeled)";
    }
    const Json* lh = jget(ctx->source_cfg, "layer_height");
    out["source_layer_height"] = lh ? *lh : Json(nullptr);
    out["machine"] = ctx->machine_id;
    auto suggested = ppres::suggest_for(ctx->source_cfg, ctx->machine_id);
    if (!suggested) {
      return fail(suggested.error());
    }
    out["suggested"] = suggested.value()->id;
    out["selected"] = ctx->process_preset_id;
    Json ps = Json::array();
    auto options_result_2 = ppres::presets_for(ctx->machine_id);
    if (!options_result_2) {
      return fail(options_result_2.error());
    }
    for (const auto& p : *options_result_2.value()) {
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
      return fail(ok.error());  // validate + mutate (shared with the single-shot path)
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
    auto candidates_result_2 = presets::fil_presets();
    if (!candidates_result_2) {
      return fail(candidates_result_2.error());
    }
    for (const auto& p : *candidates_result_2.value()) {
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
      // both preset_for calls pass no warnings (none are produced here)
      Result<const presets::FilamentPreset*> suggested = fil::preset_for(s, ctx->rules, ctx->machine_id, nullptr);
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
      return fail(ok.error());  // validate + mutate (shared with the single-shot path)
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
  sessions().remove(sid);  // idempotent: OK even if absent
  return Json{{"ok", true}};
}

}  // namespace u1c::engine
