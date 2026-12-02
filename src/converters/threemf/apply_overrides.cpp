// apply_overrides implementation — validation and mutation logic moved here
// verbatim from the four setters in engine/api.cpp (locking and response
// assembly stay in api.cpp). Anonymous-ns helpers (join/py_int) migrate under
// the "whoever uses it takes it along" rule as api-side copies (py_int is the
// digits-only variant, semantically different from the pipeline version and
// not mergeable).
#include <algorithm>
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

using text::join;  // Former local copy, converged into util

// int(k) semantics (key normalization in set_filament_options)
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
  // Oversized digit strings saturate at LLONG_MAX (same as
  // geo::digits_to_ll) — bare multiply-accumulate would silently wrap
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
  auto machine = mpres::lookup(machine_id);
  if (!machine) {
    return fail(machine.error());
  }
  if (!machine.value()) {
    auto nozzles = mpres::variant_nozzles();
    if (!nozzles) {
      return fail(nozzles.error());
    }
    return fail(u1c::ErrorCode::UnknownMachine,
                "unknown machine: " + machine_id + " (options: " + join(" / ", nozzles.value()) + ")");
  }
  auto process = ppres::suggest_for(ctx.source_cfg, machine_id);
  if (!process) {
    return fail(process.error());
  }
  ctx.machine_id = machine_id;
  ctx.machine_manual = true;
  ctx.process_preset_id = process.value()->id;
  ctx.preset_ids.reset();
  return {};
}

Result<void> apply_process_selection(ConversionContext& ctx, const std::string& preset_id) {
  auto preset = ppres::require_preset(preset_id, ctx.machine_id);
  if (!preset) {
    return fail(preset.error());
  }

  ctx.process_preset_id = preset_id;
  return {};
}

Result<void> apply_filament_overrides(ConversionContext& ctx, const Json& type_overrides) {
  if (type_overrides.is_null()) {
    // null contract: clear existing overrides, roll slots back to the
    // pre-first-override snapshot; presets restored to automatic suggestion
    if (ctx.type_overrides) {
      for (const auto& [ix, base] : ctx.slot_base) {
        // Keyed by source slot; virtual slots are absent, so positions may differ.
        for (auto& slot : ctx.slots) {
          if (slot.index != ix) continue;
          slot.subtype = base.first;
          slot.category = base.second;
        }
      }
      ctx.slot_base.clear();
      ctx.type_overrides.reset();
      ctx.preset_ids.reset();
    }
    return {};
  }
  if (!type_overrides.is_object()) {
    return fail(u1c::ErrorCode::InvalidOptionType,
                "filament_overrides must be an object of {source slot index: category}");
  }
  if (!type_overrides.empty()) {
    std::map<int, std::string> ov;
    for (auto it = type_overrides.begin(); it != type_overrides.end(); ++it) {
      auto k = py_int(it.key());
      if (!k) {
        return fail(u1c::ErrorCode::InvalidFilamentAssignment,
                    "invalid literal for int() with base 10: '" + it.key() + "'");
      }
      const std::string path = "filament_overrides." + it.key();
      if (*k < 0 || *k > std::numeric_limits<int>::max()) {
        return fail(u1c::ErrorCode::InvalidFilamentAssignment, path + ": source slot index out of range");
      }
      const int index = static_cast<int>(*k);
      if (std::none_of(ctx.slots.begin(), ctx.slots.end(),
                       [index](const fil::SourceSlot& slot) { return slot.index == index; })) {
        return fail(u1c::ErrorCode::InvalidFilamentAssignment, path + ": unknown source slot");
      }
      if (!it->is_string()) {
        return fail(u1c::ErrorCode::InvalidOptionType, path + ": category must be a string");
      }
      const std::string& category = it->get_ref<const std::string&>();
      if (std::find(ctx.rules.subtype_categories.begin(), ctx.rules.subtype_categories.end(), *it) ==
          ctx.rules.subtype_categories.end()) {
        return fail(u1c::ErrorCode::InvalidFilamentAssignment, path + ": unknown filament category: " + category);
      }
      if (!ov.emplace(index, category).second) {
        return fail(u1c::ErrorCode::InvalidFilamentAssignment, path + ": duplicate source slot index");
      }
    }
    // Snapshot before the first override (later overwrites do not re-snapshot;
    // a null clear rolls back to the original)
    if (!ctx.type_overrides) {
      for (size_t i = 0; i < ctx.slots.size(); ++i)
        ctx.slot_base[ctx.slots[i].index] = {ctx.slots[i].subtype, ctx.slots[i].category};
    }
    ctx.type_overrides = std::move(ov);
    // Recompute slot categories immediately (build_plan also reads overrides)
    for (auto& s : ctx.slots) {
      auto f = ctx.type_overrides->find(s.index);
      if (f != ctx.type_overrides->end()) s.category = f->second;
    }
    ctx.preset_ids.reset();  // category changed -> per-slot presets re-suggested per the new category
  }
  return {};
}

Result<void> apply_preset_selection(ConversionContext& ctx, const Json& preset_ids) {
  if (!preset_ids.is_null()) {
    if (!preset_ids.is_array()) {
      return fail(u1c::ErrorCode::InvalidFilamentAssignment, "preset_ids must be an array of preset id strings");
    }
    std::vector<std::string> unknown;
    std::vector<std::string> ids;
    for (const auto& e : preset_ids) {
      std::string p = fmt::py_str(e);
      auto selected_result = presets::find_fil_preset(p);
      if (!selected_result) {
        return fail(selected_result.error());
      }
      const auto* selected = selected_result.value();
      if (!selected) {
        unknown.push_back(p);
      } else if (std::find(selected->compatible_printers.begin(), selected->compatible_printers.end(),
                           ctx.machine_id) == selected->compatible_printers.end()) {
        return fail(u1c::ErrorCode::IncompatibleFilamentPreset,
                    "filament preset " + p + " incompatible with " + ctx.machine_id);
      }
      ids.push_back(std::move(p));
    }
    if (!unknown.empty()) {
      return fail(u1c::ErrorCode::UnknownFilamentPreset, "unknown filament preset: " + join(", ", unknown));
    }
    const int k = build_plan(ctx).out_count;
    if (ids.size() != static_cast<size_t>(k)) {
      return fail(u1c::ErrorCode::InvalidFilamentAssignment, "preset list length " + std::to_string(ids.size()) +
                                                                 " does not match output slot count " +
                                                                 std::to_string(k));
    }
    ctx.preset_ids = std::move(ids);
  } else {
    ctx.preset_ids.reset();  // None = restore automatic suggestion
  }
  return {};
}

}  // namespace u1c::pipe
