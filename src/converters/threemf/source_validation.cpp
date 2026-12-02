#include "converters/threemf/source_validation.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string_view>

#include "components/preset_reader/presets.h"
#include "u1c/error.hpp"

namespace u1c::validation {

namespace {

constexpr std::string_view kPaintColorAttr = "paint_color=\"";

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool is_model_entry(std::string_view name) {
  constexpr std::string_view kExt = ".model";
  return name.substr(0, 3) == "3D/" && name.size() > kExt.size() &&
         name.substr(name.size() - kExt.size()) == kExt;
}

/** @brief Calls visit(local_name, attrs_begin) per start tag; skips comments, no full XML parse. */
template <typename Visit>
void for_each_tag(std::string_view xml, Visit visit) {
  size_t pos = 0;
  while ((pos = xml.find('<', pos)) != std::string_view::npos) {
    if (xml.compare(pos, 4, "<!--") == 0) {
      pos = xml.find("-->", pos + 4);
      if (pos == std::string_view::npos) return;
      continue;
    }
    size_t begin = pos + 1;
    size_t end = begin;
    while (end < xml.size() && !is_space(xml[end]) && xml[end] != '/' && xml[end] != '>') ++end;
    std::string_view name = xml.substr(begin, end - begin);
    if (size_t colon = name.rfind(':'); colon != std::string_view::npos) name.remove_prefix(colon + 1);
    visit(name, end);
    pos = end;
  }
}

/** @brief Calls visit(name, value) per attribute from pos until the tag ends; stops at malformed input. */
template <typename Visit>
void for_each_attr(std::string_view xml, size_t pos, Visit visit) {
  for (;;) {
    while (pos < xml.size() && is_space(xml[pos])) ++pos;
    if (pos >= xml.size() || xml[pos] == '>' || xml[pos] == '/') return;
    size_t name_begin = pos;
    while (pos < xml.size() && !is_space(xml[pos]) && xml[pos] != '=') ++pos;
    std::string_view name = xml.substr(name_begin, pos - name_begin);
    while (pos < xml.size() && is_space(xml[pos])) ++pos;
    if (pos >= xml.size() || xml[pos] != '=') return;
    ++pos;
    while (pos < xml.size() && is_space(xml[pos])) ++pos;
    if (pos >= xml.size() || (xml[pos] != '"' && xml[pos] != '\'')) return;
    size_t close = xml.find(xml[pos], pos + 1);
    if (close == std::string_view::npos) return;
    visit(name, xml.substr(pos + 1, close - pos - 1));
    pos = close + 1;
  }
}

/** @brief Letter pre-filter keeps plain decimals off strtod; exponents can still overflow to infinity. */
bool is_nonfinite_number(std::string_view text) {
  if (text.find_first_of("nNiIeE") == std::string_view::npos) return false;
  std::string copy(text);
  char* end = nullptr;
  double value = std::strtod(copy.c_str(), &end);
  return end != copy.c_str() && !std::isfinite(value);
}

bool has_nonfinite_field(std::string_view list) {
  size_t pos = 0;
  while (pos < list.size()) {
    while (pos < list.size() && is_space(list[pos])) ++pos;
    size_t begin = pos;
    while (pos < list.size() && !is_space(list[pos])) ++pos;
    if (pos > begin && is_nonfinite_number(list.substr(begin, pos - begin))) return true;
  }
  return false;
}

int hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

/**
 * @brief Highest leaf state in a triangle paint code, read back to front as nibbles.
 * Low two bits != 0 mark a split node; high bits 3 on a leaf extend the state in later nibbles.
 */
int max_paint_state(std::string_view code) {
  size_t remaining = code.size();
  auto next = [&]() { return remaining == 0 ? -1 : hex_nibble(code[--remaining]); };
  int max_state = 0;
  for (int nibble = next(); nibble >= 0; nibble = next()) {
    if ((nibble & 0b11) != 0) continue;
    int state = nibble >> 2;
    if (state == 3) {
      int extension = next();
      while (extension == 0xF) {
        state += 0xF;
        extension = next();
      }
      if (extension < 0) break;
      state += extension;
    }
    max_state = std::max(max_state, state);
  }
  return max_state;
}

// ---- Material substitutions --------------------------------------------------------------

struct Material {
  std::string base;
  std::string reinforcement;  // "cf", "gf" or empty
  bool flame_retardant = false;
};

std::string lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

/** @brief Splits "PETG-CF" style names; a trailing '+' is a grade of the same base. */
Material parse_material(std::string_view type) {
  std::string name = lower(type.substr(0, type.find('@')));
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
    } else if (token == "fr") {
      material.flame_retardant = true;
    }
    begin = end + 1;
  }
  return material;
}

bool mentions_support(std::string_view name) { return lower(name).find("support") != std::string::npos; }

/** @return The support flag for the given physical slot in scalar or array form. */
bool support_flag(const Json& cfg, size_t slot) {
  auto it = cfg.find("filament_is_support");
  if (it == cfg.end() || (it->is_array() ? slot >= it->size() : slot != 0)) {
    return false;
  }
  const auto& value = it->is_array() ? (*it)[slot] : *it;
  return value == "1" || value == 1 || value == true || value == "true";
}

int model_max_paint_state(std::string_view xml) {
  int max_state = 0;
  size_t pos = 0;
  while ((pos = xml.find(kPaintColorAttr, pos)) != std::string_view::npos) {
    size_t begin = pos + kPaintColorAttr.size();
    size_t close = xml.find('"', begin);
    if (close == std::string_view::npos) {
      break;
    }
    max_state = std::max(max_state, max_paint_state(xml.substr(begin, close - begin)));
    pos = close + 1;
  }
  return max_state;
}

void warn_paint_state(int max_state, int slot_count, std::vector<std::string>& warnings) {
  if (max_state > slot_count) {
    warnings.push_back("face painting references filament " + std::to_string(max_state) + " but the output has only " +
                       std::to_string(slot_count) + " filament slots; those faces may print with the wrong filament");
  }
}

}  // namespace

void warn_paint_out_of_range(const ThreemfDoc& doc, int slot_count, std::vector<std::string>& warnings) {
  int max_state = 0;
  for (const auto& [name, data] : doc.entries) {
    if (is_model_entry(name)) {
      max_state = std::max(max_state, model_max_paint_state(data));
    }
  }
  warn_paint_state(max_state, slot_count, warnings);
}

Result<void> reject_nonfinite_model(std::string_view entry_name, std::string_view xml) {
  std::optional<std::string> found;
  for_each_tag(xml, [&](std::string_view tag, size_t attrs) {
    const bool vertex = tag == "vertex";
    if (found || (!vertex && tag != "component" && tag != "item")) {
      return;
    }
    for_each_attr(xml, attrs, [&](std::string_view name, std::string_view value) {
      if (found) {
        return;
      }
      const bool bad = vertex ? (name == "x" || name == "y" || name == "z") && is_nonfinite_number(value)
                              : name == "transform" && has_nonfinite_field(value);
      if (bad) {
        found = std::string(tag) + " " + std::string(name) + "=\"" + std::string(value) + "\"";
      }
    });
  });
  if (found) {
    return fail(ErrorCode::InvalidGeometry, "non-finite geometry in " + std::string(entry_name) + ": " + *found);
  }
  return {};
}

Result<void> reject_nonfinite_geometry(const ThreemfDoc& doc) {
  for (const auto& [entry_name, data] : doc.entries) {
    if (is_model_entry(entry_name)) {
      if (auto valid = reject_nonfinite_model(entry_name, data); !valid) {
        return fail(valid.error());
      }
    }
  }
  return {};
}

Result<void> warn_material_substitutions(const std::vector<fil::SourceSlot>& slots,
                                         const std::vector<std::string>& preset_ids, const Json& source_cfg,
                                         std::vector<std::string>& warnings) {
  for (size_t i = 0; i < slots.size() && i < preset_ids.size(); ++i) {
    auto preset_result = presets::find_fil_preset(preset_ids[i]);
    if (!preset_result) {
      return fail(preset_result.error());
    }
    const presets::FilamentPreset* preset = preset_result.value();
    if (!preset) continue;
    const std::string filament = "filament " + std::to_string(slots[i].index + 1);
    const auto& slot = slots[i];
    const auto& source_name = slot.source_name.empty() ? slot.type_raw : slot.source_name;
    const bool source_support = mentions_support(source_name) || support_flag(source_cfg, slot.index);
    const bool target_support = mentions_support(preset->id) || support_flag(preset->config, 0);
    if (source_support != target_support) {
      if (source_support) {
        warnings.push_back(filament + " (" + source_name + ") has no matching support preset; using " + preset->id +
                           " as an ordinary filament. Review the support material before printing");
      } else {
        warnings.push_back(filament + " (" + source_name + ") maps to support preset " + preset->id +
                           ", please review");
      }
    }
    const Material from = parse_material(slot.type_raw);
    const Material to = parse_material(preset->category);
    if ((from.flame_retardant || parse_material(source_name).flame_retardant) &&
        !(to.flame_retardant || parse_material(preset->id).flame_retardant)) {
      warnings.push_back(filament + " (" + source_name + "): " + preset->id +
                         " does not specify the source flame-retardant (FR) grade");
    }
    if (slot.type_raw.empty() || preset->category.empty() || source_support || target_support) {
      continue;
    }
    if (from.base != to.base || from.reinforcement != to.reinforcement)
      warnings.push_back(filament + " (" + slots[i].type_raw + ") has no matching preset; using " + preset->id + " (" +
                         preset->category + "), please review");
  }
  return {};
}

}  // namespace u1c::validation
