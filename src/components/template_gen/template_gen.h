// 3mf template generator (internal) — machine/process selection → effective template config.
// Extracted from pipeline and de-ctx'd: parameters are exactly the required
// state; session assembly is done by the caller (open_project in engine/api.cpp,
// one-shot paths in converters). Machine chain overlays before the process chain
// — the order is the semantics; keep it.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "base/threemf.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::tgen {

// Built-in template <asset_root>/template/snapmaker-u1-template.3mf (DEFAULT_TEMPLATE)
Result<std::string> default_template();

// Load a template (empty path → built-in default). path is the actually loaded
// path (native separators, goes straight into report["template"]); cfg =
// Metadata/project_settings.config; m = template slot count.
struct LoadedTemplate {
  std::string path;
  ThreemfDoc doc;
  Json cfg;
  int m = 0;
};
// Failure → err (Threemf/Io, from ThreemfDoc::load / get_json)
Result<LoadedTemplate> load_template(const std::optional<std::string>& template_path);

struct Overlays {
  Json cfg;  // template + machine chain overlay + process chain overlay = migration baseline (shallow dict copy semantics)
  std::vector<std::string> mkeys;  // keys written by the machine overlay
  std::vector<std::string> pkeys;  // keys written by the process overlay
};
Result<Overlays> apply_overlays(const Json& template_cfg, const std::string& machine_id,
                                const std::string& process_preset_id);

// Migration baseline (see apply_overlays)
Result<Json> effective_template_cfg(const Json& template_cfg, const std::string& machine_id,
                                    const std::string& process_preset_id);

}  // namespace u1c::tgen
