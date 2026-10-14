// 3mf 模板生成器实现 —— 函数体自 converters/threemf/pipeline.cpp 逐字迁入
//（去 ctx 化仅改参数传递，不动内部拼接）。匿名 ns 小助手（truthy/jget）
// 按「谁用谁带走」原则随迁，不与 pipeline 侧合并。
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

// ── dict.get / 真值语义的小助手（自 pipeline.cpp 同款迁入） ─────────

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

using fmt::jget;   // 原本地副本收敛至 util
using text::join;  // 同上

}  // namespace

std::string default_template() {
  std::error_code ec;
#ifdef _WIN32
  fs::path p = fs::absolute(fs::path(text::utf8_to_wide(assets::root())), ec);
  if (ec) p = fs::path(text::utf8_to_wide(assets::root()));
  p = p.lexically_normal() / "template" / "snapmaker-u1-template.3mf";
  return text::wide_to_utf8(p.wstring());  // 原生分隔符（\），对齐 str(Path)
#else
  // 非 Windows：窄字节即 UTF-8 原生编码，直用（对齐 fsio 平台层）
  fs::path p = fs::absolute(fs::path(assets::root()), ec);
  if (ec) p = fs::path(assets::root());
  p = p.lexically_normal() / "template" / "snapmaker-u1-template.3mf";
  return p.string();
#endif
}

Result<LoadedTemplate> load_template(const std::optional<std::string>& template_path) {
  LoadedTemplate out;
  out.path = (template_path && !template_path->empty()) ? *template_path
                                                        : default_template();
  Result<ThreemfDoc> doc = ThreemfDoc::load(out.path);
  if (!doc) return fail(doc.error());
  out.doc = std::move(doc.value());
  Result<Json> cfg = out.doc.get_json("Metadata/project_settings.config");
  if (!cfg) return fail(cfg.error());
  out.cfg = std::move(cfg.value());
  const Json* colors = jget(out.cfg, "filament_colour");
  out.m = (colors && truthy(*colors) && !colors->is_array())
              ? 1
              : static_cast<int>(colors && truthy(*colors) ? colors->size() : 0);
  return out;
}

Result<Overlays> apply_overlays(const Json& template_cfg, const std::string& machine_id,
                                const std::string& process_preset_id) {
  // 模板 → 机型链全量覆盖 → 工艺链全量覆盖（模板作用域按键覆盖）。
  // 差异页（diff_craft）与迁移（migrate_craft）共用同一基线；源工艺字段
  // （白名单表内键）最后仍盖在基线上。工艺后于机型：print_settings_id 由工艺写。
  // 作用域未命中即报错：静默跳过会产出未套用工艺链的「成功」输出（典型来源：
  // suggest_for 对工艺表为空的机型变体回退默认表，跨作用域 id 此处拦截）
  const mpres::MachinePreset* machine = mpres::lookup(machine_id);
  if (!machine)
    return fail(ErrKind::InvalidArgument, "未知机型: " + machine_id);
  const ppres::ProcessPreset* preset = ppres::lookup(process_preset_id, machine_id);
  if (!preset) {
    std::vector<std::string> ids;
    for (const auto& p : ppres::presets_for(machine_id)) ids.push_back(p.id);
    return fail(ErrKind::InvalidArgument,
                "工艺预设 " + process_preset_id + " 在机型 " + machine_id +
                    " 作用域不可用（可选: " + join(" / ", ids) + "）");
  }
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
