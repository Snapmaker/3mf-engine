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
// must come last. Two public exits share this body: threemf_to_3mf reads a
// source path and writes to disk (default output converted_u1.3mf),
// threemf_to_3mf_buffer reads source_bytes and packs in memory (source/output
// must be empty; report output = "<memory>", no source key).
#include "base/threemf.h"
#include "converters/mesh/assemble.h"  // detail::parse_settings_field (table-driven single-key parsing)
#include "converters/threemf/apply_overrides.h"
#include "converters/threemf/generic.h"
#include "converters/threemf/pipeline.h"
#include "components/preset_reader/rules.h"
#include "components/template_gen/template_gen.h"
#include "u1c/converters.hpp"

namespace u1c::conv {

namespace {

Result<Json> run_threemf(const ThreemfRequest& req, const std::string& out_path,
                         std::vector<uint8_t>* out_buf) {
  ConversionContext ctx;
  ctx.source_path = req.source;  // empty in source_bytes mode → report omits the source key
  Result<Rules> rules = load_rules(req.rules_path);  // rules before source (error-order contract)
  if (!rules) return fail(rules.error());
  ctx.rules = std::move(rules.value());
  Result<ThreemfDoc> doc = req.source_bytes.empty()
                               ? ThreemfDoc::load_raw(req.source)
                               : ThreemfDoc::load_raw(req.source_bytes.data(),
                                                      req.source_bytes.size());
  if (!doc) return fail(doc.error());
  if (!doc.value().has(PROJECT_SETTINGS))  // pure-model/generic 3MF -> assembly path
    return detail::convert_generic(req, std::move(doc.value()), out_path, out_buf);
  if (Result<void> opened = pipe::open_source_doc(ctx, std::move(doc.value())); !opened)
    return fail(opened.error());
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
        return fail(ErrKind::InvalidArgument,
                    "manifest settings." + it.key() +
                        ": migration-channel machine/preset re-selection goes "
                        "through request fields (machine_id/process_preset/"
                        "filament_presets); override keys are not supported");
    }
  }
  return pipe::convert(ctx, out_path, out_buf);
}

}  // namespace

Result<Json> threemf_to_3mf(const ThreemfRequest& req) {
  return guarded([&]() -> Result<Json> {
    if (!req.source_bytes.empty())
      return fail(ErrKind::InvalidArgument,
                  "source_bytes: must be empty (the file variant reads source paths only; "
                  "the in-memory variant is threemf_to_3mf_buffer)");
    return run_threemf(req, req.output.empty() ? "converted_u1.3mf" : req.output, nullptr);
  });
}

Result<ThreemfBuffer> threemf_to_3mf_buffer(const ThreemfRequest& req) {
  return guarded([&]() -> Result<ThreemfBuffer> {
    if (!req.source.empty())
      return fail(ErrKind::InvalidArgument,
                  "source: must be empty (the in-memory variant reads source_bytes, "
                  "not a path; the file variant is threemf_to_3mf)");
    if (!req.output.empty())
      return fail(ErrKind::InvalidArgument,
                  "output: must be empty (the in-memory output version does not write "
                  "to disk; the artifact is in the return value data)");
    std::vector<uint8_t> data;
    Result<Json> rep = run_threemf(req, std::string(), &data);
    if (!rep) return fail(rep.error());
    return ThreemfBuffer{std::move(rep.value()), std::move(data)};
  });
}

}  // namespace u1c::conv
