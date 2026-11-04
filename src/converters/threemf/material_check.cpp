#include "converters/threemf/material_check.h"

#include <algorithm>
#include <cctype>
#include <string_view>

#include "components/preset_reader/presets.h"

namespace u1c::material {

namespace {

struct Material {
  std::string base;
  std::string reinforcement;  // "cf", "gf" or empty
};

std::string lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

/** @brief Splits "PETG-CF" style names; a trailing '+' is a grade of the same base. */
Material parse_material(std::string_view type) {
  std::string name = lower(type);
  std::replace_if(name.begin(), name.end(), [](char c) { return c == ' ' || c == '_'; }, '-');
  Material material;
  size_t begin = 0;
  bool first = true;
  while (begin <= name.size()) {
    size_t end = std::min(name.find('-', begin), name.size());
    std::string token = name.substr(begin, end - begin);
    if (first) {
      if (!token.empty() && token.back() == '+') token.pop_back();
      material.base = token;
      first = false;
    } else if (token == "cf" || token == "gf") {
      material.reinforcement = token;
    }
    begin = end + 1;
  }
  return material;
}

bool mentions_support(std::string_view name) { return lower(name).find("support") != std::string::npos; }

std::string source_preset_name(const Json& source_cfg, int slot) {
  auto names = source_cfg.find("filament_settings_id");
  if (names == source_cfg.end()) return "";
  if (names->is_string()) return slot == 0 ? names->get<std::string>() : "";
  if (!names->is_array() || slot < 0 || static_cast<size_t>(slot) >= names->size()) return "";
  const Json& name = (*names)[static_cast<size_t>(slot)];
  return name.is_string() ? name.get<std::string>() : "";
}

}  // namespace

void warn_substitutions(const std::vector<fil::SourceSlot>& slots, const std::vector<std::string>& preset_ids,
                        const Json& source_cfg, std::vector<std::string>& warnings) {
  for (size_t i = 0; i < slots.size() && i < preset_ids.size(); ++i) {
    const presets::FilamentPreset* preset = presets::find_fil_preset(preset_ids[i]);
    if (!preset) continue;
    const std::string filament = "filament " + std::to_string(slots[i].index + 1);
    const std::string source_name = source_preset_name(source_cfg, slots[i].index);
    if (mentions_support(source_name) != mentions_support(preset->id)) {
      warnings.push_back(filament + " (" + source_name + ") has no matching support preset; using " + preset->id +
                         ", please review");
      continue;
    }
    if (slots[i].type_raw.empty() || preset->category.empty() || mentions_support(source_name)) continue;
    const Material from = parse_material(slots[i].type_raw);
    const Material to = parse_material(preset->category);
    if (from.base != to.base || from.reinforcement != to.reinforcement)
      warnings.push_back(filament + " (" + slots[i].type_raw + ") has no matching preset; using " + preset->id + " (" +
                         preset->category + "), please review");
  }
}

}  // namespace u1c::material
