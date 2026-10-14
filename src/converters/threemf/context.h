// 转换会话上下文（internal）。
// 一次转换的全部中间状态由 api 层在 UI 各页之间持有。
#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "components/config_modifier/filament.h"
#include "components/preset_reader/rules.h"
#include "base/threemf.h"
#include "u1c/json.hpp"

namespace u1c {

struct ConversionContext {
  std::string source_path;
  std::string template_path;
  Rules rules;
  Json source_cfg = Json::object();
  Json template_cfg = Json::object();
  std::optional<ThreemfDoc> source_doc;
  std::optional<ThreemfDoc> template_doc;
  std::vector<fil::SourceSlot> slots;
  int template_m = 0;
  // 机型（喷嘴变体）：识别自源 3mf，UI/CLI 可手动改选（open_source 后必有值）
  std::string machine_id;
  std::string detected_nozzle;
  std::string source_printer;  // 源 printer_settings_id
  bool machine_manual = false;
  // 用户在 UI 的改选（nullopt = 全按规则默认）
  std::optional<std::vector<int>> slot_map_override;  // 源槽 -> 输出槽（无写入方，保字段）
  std::optional<std::map<int, std::string>> type_overrides;  // {source_index: category}
  // 首次耗材覆盖前的槽位 subtype/category 快照（{源槽 → (subtype, category)}），
  // null 清除覆盖时回滚用
  std::map<int, std::pair<std::string, std::string>> slot_base;
  std::optional<std::vector<std::string>> preset_ids;        // 每输出槽耗材预设
  std::string process_preset_id;  // 工艺预设（"" = 未指定；open 后必有建议值）
  // 工艺键透传覆盖（Request 改选的平铺工艺键，单发路径在改选应用后解析规整
  // 填入——键域白名单/按 type 校验与 settings 平铺键同表同函数）：convert 时
  // 在工艺迁移后逐键直写 project_settings 并联动 different_settings_to_system。
  // 空 = 无覆盖。会话路径无写入方（UI 不暴露，v1 边界）。
  std::map<std::string, Json> overrides;
  std::vector<std::string> warnings;

  std::mutex mu;  // 每会话互斥（公开接口入口加锁，同 sid 串行化）
};

}  // namespace u1c
