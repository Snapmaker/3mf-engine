// Conversion session context (internal).
// All intermediate state of one conversion is held by the api layer across UI pages.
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
  // Machine (nozzle variant): detected from the source 3mf, manually
  // re-selectable in UI/CLI (always set after open_source)
  std::string machine_id;
  std::string detected_nozzle;
  std::string source_printer;  // source printer_settings_id
  bool machine_manual = false;
  // User re-selection in the UI (nullopt = all rule defaults)
  std::optional<std::vector<int>> slot_map_override;  // source slot -> output slot (no writer, field kept)
  std::optional<std::map<int, std::string>> type_overrides;  // {source_index: category}
  // Slot subtype/category snapshot before the first filament override
  // ({source slot → (subtype, category)}), for rollback when a null clears
  // overrides
  std::map<int, std::pair<std::string, std::string>> slot_base;
  std::optional<std::vector<std::string>> preset_ids;        // filament preset per output slot
  std::string process_preset_id;  // process preset ("" = unspecified; always has a suggested value after open)
  // Process key pass-through overrides (flat process keys re-selected via
  // Request; the single-shot path parses and normalizes them into this after
  // applying re-selections — key-domain whitelist/per-type validation uses
  // the same table and function as flat settings keys): at convert time each
  // key is written directly into project_settings after process migration,
  // linked with different_settings_to_system. Empty = no overrides. No writer
  // on the session path (not exposed in UI, v1 boundary).
  std::map<std::string, Json> overrides;
  std::vector<std::string> warnings;

  std::mutex mu;  // Per-session mutex (locked at public interface entry, serializes same sid)
};

}  // namespace u1c
