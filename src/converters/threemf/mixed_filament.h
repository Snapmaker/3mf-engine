// Translates vendor colour mixing into Snapmaker Orca virtual filaments.
// Physical slots stay in the filament list; virtual ones are numbered after them
// from mixed_filament_definitions. Bambu slots and Creality rows are rebuilt.
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/threemf.h"
#include "u1c/json.hpp"
#include "u1c/converters.hpp"

namespace u1c::mixed {

struct Plan {
  int source_slots = 0;

  // 从物理槽列表中移除哪些源混色槽
  std::vector<int> removed_slots;  // 0-based source slots that are virtual

  // 规范化后的虚拟耗材定义
  std::vector<std::string> rows;   // canonical mixed_filament_definitions rows

  // 准备携带的混色设置
  std::vector<std::pair<std::string, std::string>> settings;

  // 源耗材编号到输出编号的映射
  std::vector<int> numbers;  // source filament number -> output number; empty = no mixing

  // 是否确实发生编号变化
  bool renumbered = false;   // false: every number maps to itself

  // 降级、丢弃、推断等警告
  std::vector<std::string> warnings;
};

/** @param slicer Shared source classification; only Unknown permits token-based numbering inference. */
Plan make_plan(const Json& source_cfg, conv::SourceSlicer slicer, int slot_count);

/** @brief Writes definitions and tuning options; narrows flush tables when slots were removed. */
void apply_config(Json& out_cfg, const Json& source_cfg, const Plan& plan);

/** @return Whether the triangle paint in one model could be remapped. */
bool remap_model(std::string& xml, const Plan& plan);

/** @return Whether the layer G-code's extruder selectors could be remapped. */
bool remap_layer_gcode(std::string& xml, const Plan& plan);

/** @brief Rewrites paint_color trees and layer G-code extruders when numbers changed. */
void remap_documents(ThreemfDoc& doc, const Plan& plan, std::vector<std::string>& warnings);

}  // namespace u1c::mixed
