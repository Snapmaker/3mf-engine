// 转换编排（模板装载 → 耗材生成 → 工艺迁移 → 几何携带/重定位 → 打包）。
// headless CLI 见 src/cli/u1c_cli.cpp。
#pragma once

#include <string>
#include <vector>

#include "converters/threemf/context.h"
#include "components/config_modifier/config_modifier.h"
#include "components/config_modifier/filament.h"
#include "components/template_gen/template_gen.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::pipe {

// 解析源 3mf：耗材槽 + 机型（喷嘴识别）+ 工艺建议。
// 失败（容器/配置读取、无可识别耗材槽）→ err；
// 无可识别耗材槽 = InvalidArgument("源文件没有可识别的耗材槽")
Result<void> open_source(ConversionContext& ctx);

// open_source 的装载剥离版：调用方已持 ThreemfDoc（单发路径经 load_raw 预读
// 后分发，免二次读 zip；错误文案与顺序和 open_source 完全一致）
Result<void> open_source_doc(ConversionContext& ctx, ThreemfDoc doc);

// 按源槽 1:1 构建耗材计划（就地应用 type_overrides 到 slots，后续调用共享）
fil::FilamentPlan build_plan(ConversionContext& ctx);

// 执行完整迁移：写出 3mf；成功返回报告 dict，失败（耗材生成/几何解析/打包）→ err
Result<Json> convert(ConversionContext& ctx, const std::string& out_path);

}  // namespace u1c::pipe
