#include "components/config_modifier/migrate.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>

#include "base/labels.h"
#include "components/preset_reader/override_fields.h"
#include "components/preset_reader/presets.h"
#include "util/fmt.h"

namespace u1c {

namespace {

// ── report noise-reduction category table (only affects grouping in report section ⑨; does not affect migration itself) ──

const std::set<std::string>& identity_meta() {
  static const std::set<std::string> s = {
      "inherits", "inherits_group", "from", "name", "notes", "description",
      "setting_id", "instantiation", "renamed_from",
      "printer_settings_id", "print_settings_id", "filament_settings_id", "filament_ids",
      "printer_model", "printer_variant", "printer_technology", "printer_structure",
      "print_compatible_printers", "compatible_printers", "compatible_printers_condition",
      "upward_compatible_machine", "default_print_profile", "default_filament_profile",
      "version", "different_settings_to_system", "curr_bed_type", "default_bed_type",
      "best_object_pos", "preferred_orientation", "exclude_object", "print_order",
      "filament_type", "filament_colour", "flush_volumes_matrix", "flush_volumes_vector",
      "flush_multiplier", "flush_into_infill", "flush_into_objects", "flush_into_support",
      "thumbnails", "thumbnails_format", "time_cost", "template_custom_gcode",
      "first_layer_print_sequence", "other_layers_print_sequence", "other_layers_print_sequence_nums",
  };
  return s;
}

const std::vector<std::string>& filament_prefixes() {
  static const std::vector<std::string> s = {
      "filament_", "fan_", "slow_down_", "close_fan_the_first_x_layers",
      "flush_", "nozzle_temperature", "overhang_fan", "full_fan_speed_layer",
      "delta_temperature", "idle_temperature", "tool_change_temprature_wait",
      "temperature_", "chamber_temperature", "activate_air_filtration",
      "enable_overhang_bridge_fan", "additional_cooling_fan_speed", "reduce_fan_stop_start_freq",
  };
  return s;
}

const std::vector<std::string>& machine_prefixes() {
  static const std::vector<std::string> s = {
      "machine_", "gcode_", "printable_", "nozzle_diameter", "nozzle_hrc", "nozzle_type",
      "nozzle_volume", "nozzle_height", "bed_", "extruder_", "deretraction_",
      "retract_", "z_hop", "host_", "silent_mode", "cooling_tube", "single_extruder",
      "parking_pos", "extra_loading_move", "scan_first_layer", "emit_machine_limits",
      "max_layer_height", "min_layer_height", "wipe_", "high_current_on_filament_swap",
      "enable_long_retraction_when_cut", "long_retractions_when_cut",
      "retraction_distances_when_cut", "enable_filament_ramming", "pellet_",
      "preheat_steps", "pressure_advance", "adaptive_pressure_advance",
      "enable_pressure_advance", "best_object", "before_layer_change", "layer_change",
      "change_filament", "printing_by_object", "post_process", "use_relative_e",
      "use_firmware_retraction", "required_nozzle", "upward_compatible",
  };
  return s;
}

const std::set<std::string>& deliberate_exclude() {
  // Evaluated and excluded from migration (removed from the whitelist 2026-09-01):
  // not exposed in the Bambu Studio UI; the source 3mf hardcodes pre-fork
  // constants (which happen to equal the U1 baseline) — migrating would only
  // overwrite U1's future tuning with stale constants
  static const std::set<std::string> s = {
      "default_jerk", "travel_jerk", "top_surface_jerk", "infill_jerk",
  };
  return s;
}

// Bambu proprietary hardware/features:
// r"^(bbl_|bambu_)" anchors a prefix; the rest are plain substrings
bool bambu_match(const std::string& key) {
  if (key.rfind("bbl_", 0) == 0 || key.rfind("bambu_", 0) == 0) return true;
  static const std::vector<std::string> needles = {
      "chamber_temp", "activate_chamber", "timelapse", "time_lapse",
      "dithering", "mixed_filament", "mixed_color", "local_z", "plate_temp",
      "graphic_effect", "supertack", "textured_", "adaptive_bed_mesh", "head_wrap",
      "auxiliary_fan", "exhaust_fan", "counterbore", "hole_to_polyhole",
      "interlocking", "mmu_segmented", "lateral_lattice", "skeleton_infill",
      "skin_infill", "skeleton_", "make_overhang_printable", "calib_",
      "filament_multi_colors", "filament_colour_mode", "filament_tower_",
      "spiral_starting", "spiral_finishing", "enable_change_pressure_when_wiping",
      "disable_m73", "bbl_use_printhost", "printer_structure", "counterbore_hole_bridging",
  };
  for (const auto& n : needles)
    if (key.find(n) != std::string::npos) return true;
  return false;
}

// Off-table source keys → report category (for noise reduction;
// misclassification doesn't affect migration, only report grouping)
std::string skip_category(const std::string& key) {
  if (deliberate_exclude().count(key)) return "evaluated, not migrated";
  if (identity_meta().count(key)) return "identity/metadata";
  for (const auto& p : filament_prefixes())
    if (key.rfind(p, 0) == 0) return "filament domain";
  for (const auto& p : machine_prefixes())
    if (key.rfind(p, 0) == 0) return "machine domain";
  if (bambu_match(key)) return "Bambu proprietary";
  return "outside whitelist";
}

// Numeric conversion: bool/container/null → none; numbers taken directly;
// strings strip + rstrip("%") then float() (i.e. presets::py_num_percent)
std::optional<double> to_num(const Json& v) { return presets::py_num_percent(v); }

}  // namespace

const std::vector<std::string>* CraftPlan::find_skipped(const std::string& category) const {
  for (const auto& [cat, ks] : skipped)
    if (cat == category) return &ks;
  return nullptr;
}

CraftPlan collect_craft_keys(const Json& source_cfg, const Rules& rules) {
  // rev_aliases: target key → candidate source keys (sorted)
  std::map<std::string, std::vector<std::string>> rev;
  for (auto it = rules.aliases.begin(); it != rules.aliases.end(); ++it) {
    const std::string& t = it.value().get_ref<const std::string&>();
    rev[t].push_back(it.key());
  }
  for (auto& [t, ss] : rev) std::sort(ss.begin(), ss.end());

  CraftPlan plan;
  std::set<std::string> listed;  // source/target keys already covered by the table; only the rest go to report categorization

  for (const auto& rule : rules.craft_fields) {
    std::string src_key = rule.name;
    if (!source_cfg.contains(rule.name)) {
      auto it = rev.find(rule.name);
      if (it != rev.end())
        for (const auto& s : it->second)
          if (source_cfg.contains(s)) { src_key = s; break; }
    }
    if (!source_cfg.contains(src_key)) {
      listed.insert(rule.name);
      continue;
    }
    plan.keys.push_back(CraftKey{src_key, rule.name, &rule});
    listed.insert(rule.name);
    listed.insert(src_key);
  }

  for (auto it = source_cfg.begin(); it != source_cfg.end(); ++it) {
    const std::string& key = it.key();
    if (listed.count(key) || rules.aliases.contains(key)) continue;
    std::string cat = skip_category(key);
    bool found = false;
    for (auto& [c, keys] : plan.skipped) {
      if (c == cat) { keys.push_back(key); found = true; break; }
    }
    if (!found) plan.skipped.emplace_back(cat, std::vector<std::string>{key});
  }
  return plan;
}

void scope_craft_plan(CraftPlan& plan, const Json& source_cfg, CraftMode mode,
                      std::vector<std::string>& warnings) {
  if (mode == CraftMode::Full) return;
  std::set<std::string> modified;
  if (mode == CraftMode::Modified) {
    // Entry 0 is the process list (later entries: per-filament, then printer)
    auto it = source_cfg.find("different_settings_to_system");
    const Json* list = nullptr;
    if (it != source_cfg.end()) {
      if (it->is_string()) list = &*it;
      else if (it->is_array() && !it->empty() && (*it)[0].is_string()) list = &(*it)[0];
    }
    if (!list) {
      warnings.push_back(
          "source has no different_settings_to_system; no process values were migrated");
    } else {
      const std::string& text = list->get_ref<const std::string&>();
      for (size_t b = 0; b <= text.size();) {
        size_t e = std::min(text.find(';', b), text.size());
        if (e > b) modified.insert(text.substr(b, e - b));
        b = e + 1;
      }
    }
  }
  std::vector<CraftKey> kept;
  std::vector<std::string> dropped;
  for (const CraftKey& ck : plan.keys) {
    if (modified.count(ck.source_key) || modified.count(ck.target_key))
      kept.push_back(ck);
    else
      dropped.push_back(ck.source_key);
  }
  plan.keys = std::move(kept);
  if (!dropped.empty()) plan.skipped.emplace_back("outside conversion_mode", std::move(dropped));
}

FieldDiff apply_field(const FieldRule& rule, const Json& source, const Json& tmpl,
                      const std::string& source_key) {
  const std::string key = source_key.empty() ? rule.name : source_key;
  auto src_it = source.find(key);
  Json src_val = (src_it != source.end()) ? *src_it : Json(nullptr);
  auto tpl_it = tmpl.find(rule.name);
  Json tpl_val = (tpl_it != tmpl.end()) ? *tpl_it : Json(nullptr);

  if (src_val.is_null()) {
    FieldDiff d{rule.name, rule.group, "keep_template", nullptr, tpl_val, tpl_val, "", ""};
    d.note = "source missing, template value kept";
    return d;
  }

  // Flow-variant process (baseline is a variant array, i.e. 0.20mm Standard in
  // the snapshot): variant keys are not migrated as a group, preserving the
  // chain baseline — source values have no variant dimension; migrating them
  // would break the process chain's per-variant tuning
  if (tpl_val.is_array() && !tpl_val.empty() && is_process_flow_variant(rule.name)) {
    FieldDiff d{rule.name, rule.group, "keep_template", src_val, tpl_val, tpl_val, "", ""};
    d.note = "flow-variant process, baseline kept";
    return d;
  }

  bool collapsed = false;
  if (src_val.is_array()) {
    if (!src_val.empty()) src_val = src_val[0];  // _collapse: multi-extruder array → first element
    collapsed = true;
  }

  std::string action = rule.action;
  Json out_val = src_val;
  std::string note;
  const auto field = override_field(rule.name);
  if (field && field.value() && (field.value()->min || field.value()->max)) {
    const auto& bounds = *field.value();
    const auto number = to_num(src_val);
    if (number &&
        (!std::isfinite(*number) || (bounds.min && *number < *bounds.min) || (bounds.max && *number > *bounds.max))) {
      FieldDiff d{rule.name, rule.group, "skip", source.at(key), tpl_val, tpl_val, "", ""};
      const std::string lower = bounds.min ? Json(*bounds.min).dump() : "-inf";
      const std::string upper = bounds.max ? Json(*bounds.max).dump() : "inf";
      d.note = "source value out of range [" + lower + ", " + upper + "]; not migrated, baseline kept";
      return d;
    }
  }
  if (collapsed) {
    if (action == "copy") {
      action = "collapse_then_copy";
    }
    note = "multi-extruder array collapsed to first element";
  }

  if (action == "remap_enum") {
    std::string raw = fmt::py_str(src_val);
    auto m = rule.map.find(raw);
    if (m != rule.map.end())
      out_val = m.value();
    else {
      auto def = rule.map.find("default");
      out_val = (def != rule.map.end()) ? def.value() : tpl_val;
    }
    note = fmt::py_str(out_val) != raw
               ? "enum " + fmt::py_repr_string(raw) + " → " + fmt::py_repr(out_val)
               : "enum unchanged";
  } else if (action == "enum_guard") {
    std::string raw = fmt::py_str(src_val);
    bool legal = std::find(rule.enum_values.begin(), rule.enum_values.end(), raw) !=
                     rule.enum_values.end() ||
                 to_num(src_val).has_value() || fmt::py_str(tpl_val) == raw;
    if (legal) {
      action = "copy";
      out_val = src_val;
      note = "enum legal, migrated directly";
    } else if (!tpl_val.is_null()) {
      out_val = tpl_val;
      note = "illegal enum " + fmt::py_repr_string(raw) + " → baseline " + fmt::py_repr(tpl_val);
    } else {
      FieldDiff d{rule.name, rule.group, "skip", src_val, nullptr, nullptr, "", ""};
      d.note = "illegal enum " + fmt::py_repr_string(raw) + " with no baseline value, not migrated";
      return d;
    }
  } else if (action == "fix_zero" || action == "fix_negative") {
    auto num = to_num(src_val);
    bool bad = (action == "fix_zero" && num == 0.0) ||
               (action == "fix_negative" && num.has_value() && *num < 0);
    if (bad) {
      out_val = !tpl_val.is_null() ? tpl_val : src_val;
      note = "sentinel value " + fmt::py_repr(src_val) + " → template value " + fmt::py_repr(out_val);
    } else {
      action = "copy";
      note = "value legal, migrated directly";
    }
  }

  return FieldDiff{rule.name, rule.group, action, src_val, tpl_val, out_val, note, ""};
}

std::vector<FieldDiff> migrate_craft(const Json& source, const Json& tmpl, Json& out_cfg,
                                     const CraftPlan& plan) {
  std::vector<FieldDiff> diffs;
  diffs.reserve(plan.keys.size());
  for (const auto& ck : plan.keys) {
    FieldDiff d = apply_field(*ck.rule, source, tmpl, ck.source_key);
    d.label = display_label(ck.target_key);
    if (ck.source_key != ck.target_key) {
      d.note = d.note.empty() ? "" : d.note + "; ";
      d.note += "key alias " + ck.source_key + " → " + ck.target_key;
    }
    if (d.action == "skip") {
      // skip is not written
    } else if (d.action == "keep_template" && !tmpl.contains(ck.target_key)) {
      // keep_template with the target key absent from the baseline is not
      // written (prevents injecting null into the output)
    } else {
      out_cfg[ck.target_key] = d.out_value;
    }
    diffs.push_back(std::move(d));
  }
  return diffs;
}

Json diff_to_json(const FieldDiff& d) {
  Json j = Json::object();
  j["field"] = d.field;
  j["group"] = d.group;
  j["action"] = d.action;
  j["source_value"] = d.source_value;
  j["template_value"] = d.template_value;
  j["out_value"] = d.out_value;
  j["note"] = d.note;
  j["label"] = d.label;
  return j;
}

}  // namespace u1c
