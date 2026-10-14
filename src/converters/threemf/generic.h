// 通用模型路径（internal）——纯模型 3MF → U1 工程 3MF 的解析前端。
// single_shot.cpp 按「源 zip 无 Metadata/project_settings.config」分发至此；
// 场景解析与 Scene 场景树直建见 generic.cpp，公开探测面 probe_3mf 见
// include/u1c/converters.hpp。
#pragma once

#include <string>
#include <utility>

#include "base/threemf.h"
#include "u1c/converters.hpp"
#include "u1c/result.hpp"

namespace u1c::conv::detail {

// doc = load_raw 所得源（调用方保证无 project_settings.config，工程 3MF 走
// 迁移路径不进此函数）。解析 3MF Core 场景（mesh/组件树/build item 变换/
// 多实例/p:path 跨文件/unit 换算）→ 直建 Scene 场景树 → conv::detail::
// assemble（默认 Settings + Request 改选映射）。out_path 已含默认值解析（空
// output → converted_u1.3mf）。报告 = assemble 内存模式形态 + 尾插 mode/
// source。
Result<Json> convert_generic(const Request& req, ThreemfDoc doc, const std::string& out_path);

}  // namespace u1c::conv::detail
