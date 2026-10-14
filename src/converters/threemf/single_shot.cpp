// 3MF→3MF 单发（无会话路径）——按「源 zip 是否含 Metadata/project_settings.config」
// 二路分发：有 → 迁移路径，装配序列逐行对照 engine/api.cpp 的 open_project +
// 四个 setter + convert：规则装载 → open_source → 模板装载 → 依序 apply_*
//（校验 + 变异核心与会话路径同一实现）→ pipe::convert（行为与报告逐字节
// 不变，golden 回放把门）；无 → 通用模型路径 detail::convert_generic（纯模型
// 3MF Core 场景解析 → 组装管线，见 generic.cpp）。改选应用顺序（4 个 setter
// 在 UI 的页序）：机型 → 工艺 → 耗材大类 → 耗材预设——机型改选会重置工艺建议
// 与逐槽预设、大类改选会重置逐槽预设且改变输出槽数，故预设校验必须落在最后。
#include "base/threemf.h"
#include "converters/mesh/assemble.h"  // detail::parse_settings_field（表驱动单键解析）
#include "converters/threemf/apply_overrides.h"
#include "converters/threemf/generic.h"
#include "converters/threemf/pipeline.h"
#include "components/preset_reader/rules.h"
#include "components/template_gen/template_gen.h"
#include "u1c/converters.hpp"

namespace u1c::conv {

Result<Json> convert_3mf_to_3mf(const Request& req) {
  return guarded([&]() -> Result<Json> {
    ConversionContext ctx;
    ctx.source_path = req.source;
    Result<Rules> rules = load_rules(req.rules_path);  // 规则先于源（错误顺序契约）
    if (!rules) return fail(rules.error());
    ctx.rules = std::move(rules.value());
    Result<ThreemfDoc> doc = ThreemfDoc::load_raw(req.source);
    if (!doc) return fail(doc.error());
    if (!doc.value().has(PROJECT_SETTINGS))  // 纯模型/通用 3MF → 组装路径
      return detail::convert_generic(req, std::move(doc.value()),
                                     req.output.empty() ? "converted_u1.3mf" : req.output);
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
    // 工艺键透传覆盖：改选应用后解析规整（快速失败——白名单/校验错误在 convert
    // 前返回，与其它改选同一错误时机）。全键表驱动：无 role 的直写键
    //（layer_height 亦是）迁移后直写（见 pipeline）；槽位键（nozzle/
    // filament_preset/process_preset）= 请求字段的 settings 面拼写，迁移通道
    // 改选走请求字段（machine_id/process_preset/filament_presets），明确拒绝
    if (req.overrides && !req.overrides->empty()) {
      for (auto it = req.overrides->begin(); it != req.overrides->end(); ++it) {
        Result<detail::SettingsField> f = detail::parse_settings_field(it.key(), *it);
        if (!f) return fail(f.error());
        if (f.value().role.empty())
          ctx.overrides[it.key()] = std::move(f.value().value);
        else
          return fail(ErrKind::InvalidArgument,
                      "manifest settings." + it.key() +
                          ": 迁移通道机型/预设改选走请求字段（machine_id/"
                          "process_preset/filament_presets），不支持覆盖键");
      }
    }
    return pipe::convert(ctx, req.output.empty() ? "converted_u1.3mf" : req.output);
  });
}

}  // namespace u1c::conv
