// 3mf 模板生成器（internal）—— 机型/工艺选择 → 有效模板配置。
// 自 pipeline 抽出并去 ctx 化：入参即所需状态，会话装配由调用方
// （engine/api.cpp 的 open_project、converters 的单发路径）完成。
// 机型链先于工艺链覆盖——顺序即语义，保持。
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "base/threemf.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::tgen {

// 内置模板 <asset_root>/template/snapmaker-u1-template.3mf（DEFAULT_TEMPLATE）
std::string default_template();

// 装载模板（空路径 → 内置默认）。path 为实际装载路径（原生分隔符，直接进
// report["template"]）；cfg = Metadata/project_settings.config；m = 模板槽数。
struct LoadedTemplate {
  std::string path;
  ThreemfDoc doc;
  Json cfg;
  int m = 0;
};
// 失败 → err（Threemf/Io，源自 ThreemfDoc::load / get_json）
Result<LoadedTemplate> load_template(const std::optional<std::string>& template_path);

struct Overlays {
  Json cfg;  // 模板 + 机型链覆盖 + 工艺链覆盖 = 迁移基线（浅 dict 复制语义）
  std::vector<std::string> mkeys;  // 机型覆盖写入键
  std::vector<std::string> pkeys;  // 工艺覆盖写入键
};
Result<Overlays> apply_overlays(const Json& template_cfg, const std::string& machine_id,
                                const std::string& process_preset_id);

// 迁移基线（见 apply_overlays）
Result<Json> effective_template_cfg(const Json& template_cfg, const std::string& machine_id,
                                    const std::string& process_preset_id);

}  // namespace u1c::tgen
