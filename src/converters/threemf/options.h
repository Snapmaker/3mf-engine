#pragma once

#include <optional>
#include <string>

#include "components/config_modifier/migrate.h"
#include "u1c/json.hpp"

namespace u1c::conv::detail {

struct ThreemfOptions {
  std::string template_path;
  std::string rules_path;
  std::optional<std::string> machine_id;
  std::optional<std::string> process_preset;
  std::optional<Json> process_config;
  std::optional<Json> filament_overrides;
  std::optional<Json> filament_presets;
  std::optional<Json> overrides;
  CraftMode conversion_mode = CraftMode::System;
};

}  // namespace u1c::conv::detail
