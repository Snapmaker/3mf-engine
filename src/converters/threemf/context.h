// Conversion session context (internal).
// All intermediate state of one conversion is held by the api layer across UI pages.
#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "components/config_modifier/filament.h"
#include "components/config_modifier/migrate.h"
#include "components/preset_reader/rules.h"
#include "base/threemf.h"
#include "converters/threemf/mixed_filament.h"
#include "u1c/json.hpp"

namespace u1c {

struct ConversionContext {
  // 源 3MF 路径；内存输入时为空
  std::string source_path;
  // U1 模板路径，同时用于转换报告
  std::string template_path;
  // 工艺迁移、材料类型映射和预设匹配规则
  Rules rules;
  // 源项目的 project_settings.config
  Json source_cfg = Json::object();
  // 模板项目配置，作为目标配置的基础
  Json template_cfg = Json::object();
  // 源 3MF 文档及其内部文件条目；加载前为空
  std::optional<ThreemfDoc> source_doc;
  // 模板 3MF 文档，输出从其条目副本开始构建；加载前为空
  std::optional<ThreemfDoc> template_doc;
  // 源物理耗材槽，保留源索引、材料类型和颜色，不含虚拟混色槽
  std::vector<fil::SourceSlot> slots;
  // 混色定义、虚拟槽处理和源耗材编号到输出编号的映射
  mixed::Plan mix_plan;
  // 模板耗材槽数，用于展示和报告，不限制当前迁移的输出槽数
  int template_m = 0;
  // 当前目标机器预设 ID，可由喷嘴检测推荐或手动选择
  std::string machine_id;
  // 从源配置识别的喷嘴直径，不随手动机器选择改变
  std::string detected_nozzle;
  // 源配置中的 printer_settings_id，用于展示和报告
  std::string source_printer;
  // 目标机器是否由用户手动选择
  bool machine_manual = false;
  // 当前未使用的槽映射覆盖字段，不参与转换
  std::optional<std::vector<int>> slot_map_override;
  // 源槽索引（从 0 开始）到用户指定材料大类的覆盖；未设置时自动识别
  std::optional<std::map<int, std::string>> type_overrides;
  // 首次材料覆盖前的源槽索引到 (subtype, category) 快照，用于撤销覆盖
  std::map<int, std::pair<std::string, std::string>> slot_base;
  // 按输出槽顺序指定的耗材预设 ID；未设置时自动匹配
  std::optional<std::vector<std::string>> preset_ids;
  // 当前工艺预设 ID，用于构建目标工艺基准
  std::string process_preset_id;
  // Validated host process values applied before source migration.
  Json process_config = Json::object();
  // 参数名到显式覆盖值的映射，在工艺迁移后写入，覆盖迁移结果
  std::map<std::string, Json> overrides;
  // 工艺迁移范围：System 不迁移，Modified 仅源差异项，Full 全部白名单项
  CraftMode craft_mode = CraftMode::Full;
  // 按产生顺序累积的可恢复问题和降级提示，最终写入报告
  std::vector<std::string> warnings;

  // 同一会话的访问互斥锁，由会话 API 显式加锁
  std::mutex mu;
};

}  // namespace u1c
