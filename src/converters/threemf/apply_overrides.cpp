// apply_overrides 实现 —— 校验与变异逻辑自 engine/api.cpp 四个 setter 逐字
// 迁入（锁与响应装配留在 api.cpp）。匿名 ns 小助手（join/py_int）按
// 「谁用谁带走」随迁 api 版副本（py_int 纯数字版，与 pipeline 版语义不同，
// 不可合并）。
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "converters/threemf/apply_overrides.h"
#include "converters/threemf/pipeline.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/presets.h"
#include "components/preset_reader/process_presets.h"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/text.h"

namespace u1c::pipe {

namespace {

using text::join;  // 原本地副本收敛至 util

// int(k) 语义（set_filament_options 的键规范化）
std::optional<long long> py_int(std::string_view s) {
  auto isws = [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
  };
  size_t b = 0, e = s.size();
  while (b < e && isws(s[b])) ++b;
  while (e > b && isws(s[e - 1])) --e;
  if (b == e) return std::nullopt;
  bool neg = false;
  if (s[b] == '+' || s[b] == '-') {
    neg = s[b] == '-';
    ++b;
  }
  if (b == e) return std::nullopt;
  // 超长数字串饱和到 LLONG_MAX（同 geo::digits_to_ll）——裸乘累加会静默回绕
  constexpr long long kMax = std::numeric_limits<long long>::max();
  long long v = 0;
  for (size_t i = b; i < e; ++i) {
    if (s[i] < '0' || s[i] > '9') return std::nullopt;
    int d = s[i] - '0';
    if (v > (kMax - d) / 10) v = kMax;
    else v = v * 10 + d;
  }
  return neg ? -v : v;
}

}  // namespace

Result<void> apply_machine_selection(ConversionContext& ctx, const std::string& machine_id) {
  if (!mpres::lookup(machine_id)) {
    return fail(ErrKind::InvalidArgument,
                "未知机型: " + machine_id + "（可选: " +
                    join(" / ", mpres::variant_nozzles()) + "）");
  }
  ctx.machine_id = machine_id;
  ctx.machine_manual = true;
  ctx.process_preset_id = ppres::suggest_for(ctx.source_cfg, machine_id).id;
  ctx.preset_ids.reset();
  return {};
}

Result<void> apply_process_selection(ConversionContext& ctx, const std::string& preset_id) {
  if (!ppres::lookup(preset_id, ctx.machine_id)) {
    std::vector<std::string> ids;
    for (const auto& p : ppres::presets_for(ctx.machine_id)) ids.push_back(p.id);
    return fail(ErrKind::InvalidArgument,
                "未知或不兼容工艺预设: " + preset_id + "（" + ctx.machine_id +
                    " 可选: " + join(" / ", ids) + "）");
  }
  ctx.process_preset_id = preset_id;
  return {};
}

Result<void> apply_filament_overrides(ConversionContext& ctx, const Json& type_overrides) {
  if (type_overrides.is_null()) {
    // null 契约：清除已设覆盖，槽位回首次覆盖前快照；预设恢复自动建议
    if (ctx.type_overrides) {
      for (const auto& [ix, base] : ctx.slot_base) {
        if (ix >= 0 && static_cast<size_t>(ix) < ctx.slots.size()) {
          ctx.slots[static_cast<size_t>(ix)].subtype = base.first;
          ctx.slots[static_cast<size_t>(ix)].category = base.second;
        }
      }
      ctx.slot_base.clear();
      ctx.type_overrides.reset();
      ctx.preset_ids.reset();
    }
    return {};
  }
  if (!type_overrides.is_object())
    return fail(ErrKind::InvalidArgument, "filament_overrides 须为 {源槽号: 大类} 对象");
  if (!type_overrides.empty()) {
    std::map<int, std::string> ov;
    for (auto it = type_overrides.begin(); it != type_overrides.end(); ++it) {
      auto k = py_int(it.key());
      if (!k)
        return fail(ErrKind::InvalidArgument,
                    "invalid literal for int() with base 10: '" + it.key() + "'");
      ov[static_cast<int>(*k)] = fmt::py_str(it.value());
    }
    // 首次覆盖前拍快照（后续叠写不重拍，null 清除回滚到最初）
    if (!ctx.type_overrides) {
      for (size_t i = 0; i < ctx.slots.size(); ++i)
        ctx.slot_base[ctx.slots[i].index] = {ctx.slots[i].subtype, ctx.slots[i].category};
    }
    ctx.type_overrides = std::move(ov);
    // 立即重算 slots 的 category（build_plan 也会读 overrides）
    for (auto& s : ctx.slots) {
      auto f = ctx.type_overrides->find(s.index);
      if (f != ctx.type_overrides->end()) s.category = f->second;
    }
    ctx.preset_ids.reset();  // 大类变了 → 逐槽预设按新大类重新自动建议
  }
  return {};
}

Result<void> apply_preset_selection(ConversionContext& ctx, const Json& preset_ids) {
  if (!preset_ids.is_null()) {
    if (!preset_ids.is_array())
      return fail(ErrKind::InvalidArgument, "preset_ids 须为预设 id 字符串数组");
    std::vector<std::string> unknown;
    std::vector<std::string> ids;
    for (const auto& e : preset_ids) {
      std::string p = fmt::py_str(e);
      if (!presets::find_fil_preset(p)) unknown.push_back(p);
      ids.push_back(std::move(p));
    }
    if (!unknown.empty())
      return fail(ErrKind::InvalidArgument, "未知耗材预设: " + join(", ", unknown));
    const int k = build_plan(ctx).out_count;
    if (ids.size() != static_cast<size_t>(k))
      return fail(ErrKind::InvalidArgument,
                  "预设列表长度 " + std::to_string(ids.size()) + " 与输出槽数 " +
                      std::to_string(k) + " 不符");
    ctx.preset_ids = std::move(ids);
  } else {
    ctx.preset_ids.reset();  // None = 恢复自动建议
  }
  return {};
}

}  // namespace u1c::pipe
