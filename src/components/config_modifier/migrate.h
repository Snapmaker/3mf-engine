// 白名单迁移计划收集 + 规则应用（115 键 7 种 action）。
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "components/preset_reader/rules.h"
#include "u1c/json.hpp"

namespace u1c {

struct CraftKey {
  std::string source_key;      // 从源 config 读的键（别名解析后）
  std::string target_key;      // 写入输出 config 的键（== source_key，除非别名）
  const FieldRule* rule = nullptr;
};

struct CraftPlan {
  std::vector<CraftKey> keys;
  // skipped：表外源键按分类归类（有序：首次遇到该分类的位置）
  std::vector<std::pair<std::string, std::vector<std::string>>> skipped;

  const std::vector<std::string>* find_skipped(const std::string& category) const;
};

// 收集本次迁移的键集合（白名单表 ∩ 源定义）与表外键报告分类
CraftPlan collect_craft_keys(const Json& source_cfg, const Rules& rules);

struct FieldDiff {
  std::string field;
  std::string group;
  std::string action;  // copy / remap_enum / fix_zero / fix_negative / enum_guard /
                       // collapse_then_copy / skip / keep_template
  Json source_value = nullptr;
  Json template_value = nullptr;
  Json out_value = nullptr;
  std::string note;
  std::string label;  // Orca 中文显示名（展示用）
};

// 按规则迁移单字段（source_key 用于键名别名；模板/基线始终按 rule.name 读）
FieldDiff apply_field(const FieldRule& rule, const Json& source, const Json& tmpl,
                      const std::string& source_key = "");

// FieldDiff → Json（键序 = 字段声明序，报告/diff_craft 共用）
Json diff_to_json(const FieldDiff& d);

// 按迁移键集合逐字段迁移，返回差异明细（UI 页 3 / 报告共用）。
// 写入守卫：skip 不写；keep_template 且目标键不在模板中不写；其余写入 out_cfg
std::vector<FieldDiff> migrate_craft(const Json& source, const Json& tmpl, Json& out_cfg,
                                     const CraftPlan& plan);

}  // namespace u1c
