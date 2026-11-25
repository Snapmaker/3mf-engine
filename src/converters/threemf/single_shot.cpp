// 3MF->3MF single-shot conversion (sessionless path) — dispatches two ways on
// whether the source zip contains Metadata/project_settings.config: present ->
// migration path, the assembly sequence mirrors engine/api.cpp's open_project
// + four setters + convert line by line: rules loading -> open_source ->
// template loading -> apply_* in order (validation + mutation core is the same
// implementation as the session path) -> pipe::convert (behavior and report
// byte-for-byte unchanged, golden replay gates it); absent -> generic model
// path detail::convert_generic (pure-model 3MF Core scene parsing ->
// assembly pipeline, see generic.cpp). Re-selection application order (the
// four setters follow the UI page order): machine -> process -> filament
// category -> filament preset — a machine re-selection resets the process
// suggestion and per-slot presets, and a category re-selection resets
// per-slot presets and changes the output slot count, so preset validation
// must come last. File, packed-buffer, and uncompressed-document outputs
// share this body and differ only in final delivery.
#include "base/threemf.h"
#include "converters/mesh/assemble.h"  // detail::parse_settings_field (table-driven single-key parsing)
#include "converters/threemf/apply_overrides.h"
#include "converters/threemf/generic.h"
#include "converters/threemf/pipeline.h"
#include "components/preset_reader/rules.h"
#include "components/preset_reader/override_fields.h"
#include "components/template_gen/template_gen.h"
#include "u1c/converters.hpp"

namespace u1c::conv {

namespace {

using detail::ThreemfOptions;

/** @return Validated selections and flat process overrides from the options object. */
Result<ThreemfOptions> parse_options(const Json& options) {
  if (!options.is_object()) {
    return fail(u1c::ErrorCode::InvalidOptionType, "options: must be an object");
  }
  ThreemfOptions req;
  Json overrides = Json::object();
  for (auto it = options.begin(); it != options.end(); ++it) {
    const std::string& key = it.key();
    const Json& value = it.value();
    if (key == "source" || key == "output" || key == "source_bytes") {
      return fail(u1c::ErrorCode::InvalidInputPath,
                  "options." + key + ": use file path arguments or ThreemfRequest.source_bytes instead");
    }
    if (key == "template_path" || key == "rules_path" || key == "machine_id" ||
        key == "process_preset") {
      if (value.is_null()) continue;
      if (!value.is_string()) {
        return fail(u1c::ErrorCode::InvalidOptionType, "options." + key + ": must be a string");
      }
      const std::string& text = value.get_ref<const std::string&>();
      if (key == "template_path") req.template_path = text;
      else if (key == "rules_path") req.rules_path = text;
      else if (key == "machine_id") req.machine_id = text;
      else req.process_preset = text;
    } else if (key == "process_config") {
      if (!value.is_object()) {
        return fail(ErrorCode::InvalidOptionType, "options.process_config: must be an object");
      }
      Json baseline = Json::object();
      for (auto field = value.begin(); field != value.end(); ++field) {
        auto spec = override_field(field.key());
        if (!spec) {
          return fail(spec.error());
        }
        // Hosts retain native fields absent from the kernel's process schema.
        if (!spec.value()) {
          continue;
        }
        if (!spec.value()->role.empty()) {
          return fail(ErrorCode::InvalidOptionValue, "options.process_config: selection key " + field.key());
        }
        // Empty native vectors represent disabled lists, unlike explicit override inputs.
        const std::string& type = spec.value()->type;
        if (field.value().is_array() && field.value().empty() && !type.empty() && type.back() == 's') {
          baseline[field.key()] = field.value();
          continue;
        }
        auto parsed = detail::parse_settings_field(field.key(), field.value());
        if (!parsed) {
          return fail(parsed.error());
        }
        baseline[field.key()] = std::move(parsed.value().value);
      }
      req.process_config = std::move(baseline);
    } else if (key == "filament_overrides") {
      if (value.is_null()) continue;
      if (!value.is_object()) {
        return fail(u1c::ErrorCode::InvalidOptionType, "options.filament_overrides: must be an object");
      }
      req.filament_overrides = value;
    } else if (key == "filament_presets") {
      if (value.is_null()) continue;
      if (!value.is_array()) {
        return fail(u1c::ErrorCode::InvalidOptionType, "options.filament_presets: must be an array");
      }
      req.filament_presets = value;
    } else if (key == "conversion_mode") {
      if (value.is_null()) continue;
      const std::string text = value.is_string() ? value.get<std::string>() : std::string();
      if (text == "system") req.conversion_mode = CraftMode::System;
      else if (text == "modified") req.conversion_mode = CraftMode::Modified;
      else if (text == "full") req.conversion_mode = CraftMode::Full;
      else
        return fail(u1c::ErrorCode::InvalidOptionValue,
                    "options.conversion_mode: must be one of system, modified, full");
    } else {
      overrides[key] = value;
    }
  }
  if (!overrides.empty()) req.overrides = std::move(overrides);
  return req;
}

/** @brief Loads the shared rules and request settings before reading the source. */
Result<void> configure_request(ConversionContext& ctx, const ThreemfOptions& req) {
  ctx.craft_mode = req.conversion_mode;
  if (req.process_config) {
    ctx.process_config = *req.process_config;
  }

  Result<Rules> rules = load_rules(req.rules_path);  // rules before source (error-order contract)
  if (!rules) return fail(rules.error());
  ctx.rules = std::move(rules.value());
  return {};
}

/** @brief Loads the target template and applies validated project selections. */
Result<void> configure_target(ConversionContext& ctx, const ThreemfOptions& req) {
  auto tmpl_r = tgen::load_template(
      req.template_path.empty() ? std::nullopt : std::optional<std::string>(req.template_path));
  if (!tmpl_r) return fail(tmpl_r.error());
  
  tgen::LoadedTemplate tmpl = std::move(tmpl_r.value());
  ctx.template_path = std::move(tmpl.path);
  ctx.template_doc = std::move(tmpl.doc);
  ctx.template_cfg = std::move(tmpl.cfg);
  ctx.template_m = tmpl.m;
  
  if (req.machine_id) {
    Result<void> ok = pipe::apply_machine_selection(ctx, *req.machine_id);
    if (!ok) return fail(ok.error());
  }
  if (req.process_preset) {
    Result<void> ok = pipe::apply_process_selection(ctx, *req.process_preset);
    if (!ok) return fail(ok.error());
  }
  if (req.filament_overrides) {
    Result<void> ok = pipe::apply_filament_overrides(ctx, *req.filament_overrides);
    if (!ok) return fail(ok.error());
  }
  if (req.filament_presets) {
    Result<void> ok = pipe::apply_preset_selection(ctx, *req.filament_presets);
    if (!ok) return fail(ok.error());
  }
  // Process key pass-through overrides: parsed and normalized after the
  // re-selections are applied (fail fast — whitelist/validation errors are
  // returned before convert, the same error timing as the other
  // re-selections). Fully table-driven: role-less direct-write keys
  // (layer_height included) are written directly after migration (see
  // pipeline); slot keys (nozzle/filament_preset/process_preset) are the
  // settings-side spelling of request fields — the migration channel takes
  // re-selections via request fields (machine_id/process_preset/
  // filament_presets); explicitly rejected
  if (req.overrides && !req.overrides->empty()) {
    for (auto it = req.overrides->begin(); it != req.overrides->end(); ++it) {
      Result<detail::SettingsField> f = detail::parse_settings_field(it.key(), *it);
      if (!f) return fail(f.error());
      if (f.value().role.empty())
        ctx.overrides[it.key()] = std::move(f.value().value);
      else
        return fail(u1c::ErrorCode::InvalidOptionValue, "manifest settings." + it.key() +
                                                            ": migration-channel machine/preset re-selection goes "
                                                            "through request fields (machine_id/process_preset/"
                                                            "filament_presets); override keys are not supported");
    }
  }
  return {};
}

/** @param source_bytes Null for file input; otherwise reads the supplied bytes directly. */
Result<Json> run_threemf(const ThreemfOptions& req, const std::string& source_path, const ThreemfOutput& output,
                         const std::vector<uint8_t>* source_bytes = nullptr) {
  ConversionContext ctx;
  ctx.source_path = source_path;
  if (auto configured = configure_request(ctx, req); !configured) {
    return fail(configured.error());
  }

  Result<ThreemfDoc> doc = source_bytes ? ThreemfDoc::load_raw(source_bytes->data(), source_bytes->size())
                                        : ThreemfDoc::load_raw(source_path);
  if (!doc) {
    return fail(doc.error());
  }

  // 源文件没有 project_settings.config
  if (!doc.value().has(PROJECT_SETTINGS)) {
    auto report = detail::convert_generic(req, doc.value(), output);
    if (report && req.process_config) {
      report.value()["process_config_keys"] = Json::array();
      for (auto it = req.process_config->begin(); it != req.process_config->end(); ++it) {
        report.value()["process_config_keys"].push_back(it.key());
      }
    }
    if (report && !source_path.empty()) {
      report.value()["source"] = source_path;
    }
    return report;
  }

  // 初始化ctx
  if (Result<void> opened = pipe::open_source_doc(ctx, std::move(doc.value())); !opened) {
    return fail(opened.error());
  }

  if (auto configured = configure_target(ctx, req); !configured) {
    return fail(configured.error());
  }

  Result<Json> report = pipe::convert(ctx, output);
  if (report && req.process_config) {
    report.value()["process_config_keys"] = Json::array();
    for (auto it = req.process_config->begin(); it != req.process_config->end(); ++it) {
      report.value()["process_config_keys"].push_back(it.key());
    }
  }
  if (report)
    report.value()["conversion_mode"] = req.conversion_mode == CraftMode::Full       ? "full"
                                        : req.conversion_mode == CraftMode::Modified ? "modified"
                                                                                     : "system";
  return report;
}

}  // namespace

Result<Json> threemf_to_3mf(const std::string& source_path, const std::string& out_path,
                           const Json& options) {
  return guarded([&]() -> Result<Json> {
    auto parsed = parse_options(options);
    if (!parsed) return fail(parsed.error());
    return run_threemf(parsed.value(), source_path, ThreemfOutput(out_path.empty() ? "converted_u1.3mf" : out_path));
  });
}

Result<ThreemfBuffer> threemf_to_3mf_buffer(const ThreemfRequest& req) {
  return guarded([&]() -> Result<ThreemfBuffer> {
    if (req.source_bytes.empty()) {
      return fail(u1c::ErrorCode::RequiredArgumentMissing, "source_bytes must not be empty");
    }
    auto options = parse_options(req.options);
    if (!options) {
      return fail(options.error());
    }
    std::vector<uint8_t> data;
    Result<Json> rep = run_threemf(options.value(), std::string(), ThreemfOutput(data), &req.source_bytes);
    if (!rep) {
      return fail(rep.error());
    }
    return ThreemfBuffer{std::move(rep.value()), std::move(data)};
  });
}

Result<ThreemfDocument> threemf_to_document(const std::string& source_path, const Json& options) {
  return guarded([&]() -> Result<ThreemfDocument> {
    auto parsed = parse_options(options);
    if (!parsed) {
      return fail(parsed.error());
    }
    ThreemfEntries entries;
    auto report = run_threemf(parsed.value(), source_path, ThreemfOutput(entries));
    if (!report) {
      return fail(report.error());
    }
    return ThreemfDocument{std::move(report.value()), std::move(entries)};
  });
}

struct EntryConversionPlan::Data {
  std::shared_ptr<ConversionContext> context = std::make_shared<ConversionContext>();
  pipe::EntryPlan plan;
};

EntryConversionPlan::EntryConversionPlan(std::shared_ptr<const Data> data) : data_(std::move(data)) {}

Result<EntryConversionPlan> prepare_entry_conversion(const ProjectInput& source, const Json& options) {
  return guarded([&]() -> Result<EntryConversionPlan> {
    auto request = parse_options(options);
    if (!request) {
      return fail(request.error());
    }
    auto data = std::make_shared<EntryConversionPlan::Data>();
    auto& ctx = *data->context;
    if (auto configured = configure_request(ctx, request.value()); !configured) {
      return fail(configured.error());
    }
    if (auto opened = pipe::open_source_entries(ctx, source); !opened) {
      return fail(opened.error());
    }
    if (auto configured = configure_target(ctx, request.value()); !configured) {
      return fail(configured.error());
    }
    auto plan = pipe::prepare_entry_plan(ctx, source);
    if (!plan) {
      return fail(plan.error());
    }
    data->plan = std::move(plan.value());
    return EntryConversionPlan(std::move(data));
  });
}

Result<PlacedEntryPlan> finish_entry_geometry(const std::vector<InstanceBounds>& instances,
                                              const EntryConversionPlan& plan) {
  return guarded([&]() -> Result<PlacedEntryPlan> {
    if (!plan.data_) {
      return fail(ErrorCode::InvalidSession, "3MF entry conversion plan is empty");
    }
    auto data = std::make_shared<EntryConversionPlan::Data>(*plan.data_);
    auto finished = pipe::finish_entry_geometry(*data->context, data->plan, instances);
    if (!finished) {
      return fail(finished.error());
    }
    std::vector<std::array<double, 2>> offsets(instances.size(), {0.0, 0.0});
    for (size_t i = 0; i < data->plan.placement.item_deltas.size(); ++i) {
      if (i >= offsets.size()) {
        return fail(ErrorCode::ConflictingOptions, "placement does not match host instances");
      }
      if (const auto& delta = data->plan.placement.item_deltas[i]) {
        offsets[i] = {delta->first, delta->second};
      }
    }
    auto warnings = data->plan.geometry_warnings;
    return PlacedEntryPlan{EntryConversionPlan(std::move(data)), std::move(offsets), std::move(warnings)};
  });
}

Result<std::string> entry_application(const EntryConversionPlan& plan) {
  return guarded([&]() -> Result<std::string> {
    if (!plan.data_) {
      return fail(ErrorCode::InvalidSession, "3MF entry conversion plan is empty");
    }
    return plan.data_->plan.application;
  });
}

Result<ProjectSettingsEdit> convert_project_settings_with_process(std::string_view source,
                                                                  const EntryConversionPlan& plan) {
  return guarded([&]() -> Result<ProjectSettingsEdit> {
    if (!plan.data_) {
      return fail(ErrorCode::InvalidSession, "3MF entry conversion plan is empty");
    }
    return pipe::convert_project_entry(*plan.data_->context, plan.data_->plan, source);
  });
}

Result<EntryEdit> convert_model_settings(std::string_view source, const EntryConversionPlan& plan) {
  return guarded([&]() -> Result<EntryEdit> {
    if (!plan.data_) {
      return fail(ErrorCode::InvalidSession, "3MF entry conversion plan is empty");
    }
    return pipe::convert_model_settings_entry(*plan.data_->context, plan.data_->plan, source);
  });
}

Result<EntryEdit> convert_project_metadata(EntryView source, const EntryConversionPlan& plan) {
  return guarded([&]() -> Result<EntryEdit> {
    if (!plan.data_) {
      return fail(ErrorCode::InvalidSession, "3MF entry conversion plan is empty");
    }
    return pipe::convert_project_metadata_entry(*plan.data_->context, plan.data_->plan, source);
  });
}

}  // namespace u1c::conv
