// Filament migration (category mapping + preset-driven generation + count alignment).
// Research doc 14.4/14.5/14.6: filament parameters are generated dynamically from
// U1 system presets by category; only the colors come from the source; filament
// slots are output 1:1 for the N source slots (exceeding the template slot count
// goes through greedy color clustering).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "components/preset_reader/presets.h"
#include "components/preset_reader/rules.h"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::fil {

// ── colour math (CIE76 ΔE) ───────────────────────────────────────────────

// Normalize to #RRGGBB (accepts 8-digit #RRGGBBAA, drops alpha); falls back to
// gray on invalid format
std::string normalize_color(const std::string& value);

// CIE76 color difference (double precision, fixed operation order)
double delta_e(const std::string& a, const std::string& b);

// ── source analysis ──────────────────────────────────────────────────────

struct SourceSlot {
  int index = 0;      // 0-based source slot
  std::string type_raw;  // Bambu fine-grained type
  std::string subtype;   // mapped Snapmaker Orca fine-grained subtype
  std::string category;  // category the fine-grained subtype belongs to
  std::string color;     // normalized #RRGGBB
  std::string match_name;       // source identity retained for exact matching
  std::string source_category;  // detected category before user overrides
  std::string source_preset;  // source preset identity including its brand
  std::string source_name;    // original preset name for display
};

// 耗材槽位分配方案
struct FilamentPlan {
  // 输出耗材槽数量
  int out_count = 0;
  
  // 每个输出槽的代表耗材，包含材质类别、颜色、源名称等
  std::vector<SourceSlot> slots;       // representative source slot per output slot
  
  // 每个输出槽对应的源槽索引，索引从 0 开始
  std::vector<std::vector<int>> groups;  // source slot indices per output slot

  // 耗材合并详情，用于转换报告
  Json merges = Json::array();         // merge details (for the report)

  // 是否发生超过色差阈值的强制合并
  bool forced = false;                 // whether forced merge beyond the threshold occurred

  // 本次分配方式，例如直接保留、聚类、强制合并
  std::string status = "direct";       // direct / trim / cluster / forced_merge

  // 混色场景下，源耗材编号到输出编号的映射
  std::vector<int> source_numbers;     // source filament number -> output number; empty = no mixing
};

std::vector<SourceSlot> analyze_source(const Json& cfg, const Rules& rules);

// Count alignment: N <= target is direct 1:1; N > target uses greedy color
// clustering (ΔE < threshold merges into the same slot); if still over, the
// closest pair is force-merged until == target (forced marked for UI confirmation)
FilamentPlan align_count(const std::vector<SourceSlot>& slots, int target_m,
                         double max_delta_e);

/** @brief Keep the first target_m colors; map overflow to the nearest retained color without threshold clustering. */
FilamentPlan select_count(const std::vector<SourceSlot>& slots, int target_m);

// ── preset-driven generation (14.5) ──────────────────────────────────────

/** @return Compatible same-name preset, Snapmaker material, registered grade, category base, or Generic PLA. */
Result<const presets::FilamentPreset*> select_preset(const SourceSlot& slot, const Rules& rules,
                                                     const std::string& printer,
                                                     const std::vector<presets::FilamentPreset>& candidates,
                                                     std::vector<std::string>* warnings = nullptr, int* tier = nullptr);

/** @return Automatic selection from the loaded preset snapshot */
Result<const presets::FilamentPreset*> preset_for(const SourceSlot& slot, const Rules& rules,
                                                  const std::string& printer,
                                                  std::vector<std::string>* warnings = nullptr, int* tier = nullptr);

// Default value of a per-filament field in the template project_settings (wraps
// around beyond the template slot count; returns nullopt when no value is
// available — the caller should omit the whole field)
std::optional<std::string> template_filament_default(const Json& template_cfg,
                                                     const std::string& key, int slot);

/** @return True for options stored as concatenated per-filament flow variant segments. */
bool is_flow_segmented_key(const std::string& key);

/** @return Index of a slot's first flow variant, from filament_flow_step_size in out_cfg. */
size_t flow_segment_start(const Json& out_cfg, int slot);

// Write the filament section into the output config (modifies out_cfg in place;
// events collects report details). preset_ids null → auto-match by category
// (machine-aware fall-back). Failure → err (preset missing; out_cfg may already
// be partially written, same as the original exception path)
Result<void> apply_filaments(Json& out_cfg, const FilamentPlan& plan,
                             const std::vector<std::string>* preset_ids, const Rules& rules,
                             const Json& template_cfg, const std::string& machine_id,
                             const Json& source_cfg, std::vector<std::string>* warnings,
                             Json& events);

}  // namespace u1c::fil
