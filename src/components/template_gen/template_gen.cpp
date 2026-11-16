// 3mf template generator implementation — function bodies migrated verbatim
// from converters/threemf/pipeline.cpp (de-ctx'd by changing only parameter
// passing; internal concatenation untouched). Anonymous-ns helpers (truthy/jget)
// migrated under the "whoever uses it takes it" principle, not merged with the
// pipeline side.
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "base/assets.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/process_presets.h"
#include "components/template_gen/template_gen.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/text.h"

namespace fs = std::filesystem;

namespace u1c::tgen {

namespace {

// ── helpers for dict.get / truthiness semantics (migrated as-is from pipeline.cpp) ─────────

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

using fmt::jget;   // formerly a local copy, converged into util
using text::join;  // same as above

}  // namespace

Result<std::string> default_template() {
  auto root = assets::root();
  if (!root) {
    return fail(root.error());
  }
  std::error_code ec;
#ifdef _WIN32
  fs::path p = fs::absolute(fs::path(text::utf8_to_wide(root.value())), ec);
  if (ec) {
    p = fs::path(text::utf8_to_wide(root.value()));
  }
  p = p.lexically_normal() / "template" / "snapmaker-u1-template.3mf";
  return text::wide_to_utf8(p.wstring());  // native separators (\), aligned with str(Path)
#else
  // Non-Windows: narrow bytes are native UTF-8, used directly (aligned with the fsio platform layer)
  fs::path p = fs::absolute(fs::path(root.value()), ec);
  if (ec) {
    p = fs::path(root.value());
  }
  p = p.lexically_normal() / "template" / "snapmaker-u1-template.3mf";
  return p.string();
#endif
}

Result<LoadedTemplate> load_template(const std::optional<std::string>& template_path) {
  LoadedTemplate out;
  if (template_path && !template_path->empty()) {
    out.path = *template_path;
  } else {
    auto path = default_template();
    if (!path) {
      return fail(path.error());
    }
    out.path = std::move(path).value();
  }
  Result<ThreemfDoc> doc = ThreemfDoc::load(out.path);
  if (!doc) {
    ErrorCode code = ErrorCode::RequiredAssetInvalid;
    if (doc.error().code() == ErrorCode::InputFileNotFound) {
      code = ErrorCode::RequiredAssetMissing;
    } else if (doc.error().code() == ErrorCode::InputReadFailed) {
      code = ErrorCode::RequiredAssetReadFailed;
    }
    return fail(code, "template " + out.path + ": " + doc.error().message());
  }
  out.doc = std::move(doc.value());
  Result<Json> cfg = out.doc.get_json("Metadata/project_settings.config");
  if (!cfg) {
    return fail(ErrorCode::RequiredAssetInvalid, "template " + out.path + ": " + cfg.error().message());
  }
  out.cfg = std::move(cfg.value());
  const Json* colors = jget(out.cfg, "filament_colour");
  out.m = (colors && truthy(*colors) && !colors->is_array())
              ? 1
              : static_cast<int>(colors && truthy(*colors) ? colors->size() : 0);
  return out;
}

// 以模板配置为起点，依次叠加目标机器预设、工艺预设，生成后续迁移使用的配置基准
Result<Overlays> apply_overlays(const Json& template_cfg, const std::string& machine_id,
                                const std::string& process_preset_id) {
  // Template → machine chain full overlay → process chain full overlay (per-key
  // overlay within template scope). The diff page (diff_craft) and migration
  // (migrate_craft) share the same baseline; source process fields (keys in the
  // whitelist table) still overlay onto the baseline last. Process after
  // machine: print_settings_id is written by the process chain. A scope miss is
  // an error: silently skipping would produce a "successful" output without the
  // process chain applied (typical source: suggest_for falls back to the
  // default table for machine variants with an empty process table; cross-scope
  // ids are intercepted here)

  // 查找机器预设
  auto machine_result = mpres::lookup(machine_id);
  if (!machine_result) {
    return fail(machine_result.error());
  }
  const mpres::MachinePreset* machine = machine_result.value();
  if (!machine) {
    return fail(u1c::ErrorCode::UnknownMachine, "unknown machine: " + machine_id);
  }

  // 查找工艺预设
  auto preset_result = ppres::require_preset(process_preset_id, machine_id);
  if (!preset_result) {
    return fail(preset_result.error());
  }
  const ppres::ProcessPreset* preset = preset_result.value();

  // 复制模板，依次覆盖
  Overlays out;
  out.cfg = template_cfg;
  out.mkeys = mpres::apply_machine_overlay(out.cfg, *machine);
  out.pkeys = ppres::apply_process_overlay(out.cfg, *preset);

  return out;
}

Result<Json> effective_template_cfg(const Json& template_cfg, const std::string& machine_id,
                                    const std::string& process_preset_id) {
  Result<Overlays> ov = apply_overlays(template_cfg, machine_id, process_preset_id);
  if (!ov) return fail(ov.error());
  return std::move(ov.value().cfg);
}

}  // namespace u1c::tgen
