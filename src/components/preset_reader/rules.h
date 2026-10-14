// YAML 迁移规则表装载（保文档序——craft_fields 键序即展示序）。
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c {

struct FieldRule {
  std::string name;
  std::string action = "copy";
  std::string group = "其他";
  Json map = Json::object();  // remap_enum / enum_guard 的取值映射（有序 str→str）
  bool has_fallback = false;
  std::string fallback;
  std::vector<std::string> enum_values;
};

struct Rules {
  std::vector<FieldRule> craft_fields;  // YAML 文档序（collect_craft_keys 遍历序）
  const FieldRule* find(const std::string& name) const;

  Json aliases = Json::object();  // 源键 → 输出键（Bambu/Orca 分叉改名登记处）
  Json type_map = Json::object();          // Bambu 细分 -> Snapmaker Orca 细分
  Json subtype_categories = Json::object();  // Snapmaker 细分 -> 大类
  Json category_presets = Json::object();    // 大类 -> 预设
  Json subtype_presets = Json::object();     // Snapmaker 细分 -> 预设
  std::vector<std::string> copy_from_source = {"filament_colour"};
  std::string count_target = "template";
  std::string overflow = "cluster_then_ask";
  double cluster_max_delta_e = 40.0;

  // Bambu 细分类型 -> Snapmaker Orca 细分；规范化后精确优先、前缀兜底、最后 default
  std::string map_type(const std::string& source_type) const;
  // Snapmaker 细分 -> 大类；未登记细分回退 default 大类（再缺省 PLA）
  std::string category_of(const std::string& subtype) const;
  // 是否大类名（filament_subtypes 值域）
  bool is_major(const std::string& type) const;
  // subtype 为大类时从厂商预设名（filament_settings_id，如
  // "Bambu PLA Silk @BBL H2D"）取最长细分键提升细分；无命中返回原值
  std::string refine_type(const std::string& subtype, const std::string& preset_name) const;
};

// path 为空 → <asset_root>/rules/u1_craft_migration.yaml；失败 → err（Io/Parse）
Result<Rules> load_rules(const std::string& path = "");

}  // namespace u1c
