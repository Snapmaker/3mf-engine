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
  std::string source_path;
  std::string template_path;
  Rules rules;
  Json source_cfg = Json::object();
  Json template_cfg = Json::object();
  std::optional<ThreemfDoc> source_doc;
  std::optional<ThreemfDoc> template_doc;
  std::vector<fil::SourceSlot> slots;  // physical slots only
  mixed::Plan mix_plan;
  int template_m = 0;
  std::string machine_id;
  std::string detected_nozzle;
  std::string source_printer;
  bool machine_manual = false;
  std::optional<std::vector<int>> slot_map_override;
  std::optional<std::map<int, std::string>> type_overrides;
  std::map<int, std::pair<std::string, std::string>> slot_base;
  std::optional<std::vector<std::string>> preset_ids;
  std::string process_preset_id;
  std::map<std::string, Json> overrides;
  CraftMode craft_mode = CraftMode::Full;  // single-shot path sets it from options
  std::vector<std::string> warnings;

  std::mutex mu;
};

}
