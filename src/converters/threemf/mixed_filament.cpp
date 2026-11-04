#include "converters/threemf/mixed_filament.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>

namespace u1c::mixed {

namespace {

constexpr size_t kMaxFilaments = 64;
constexpr int kDistributionLayerCycle = 0;
constexpr int kDistributionSimple = 2;
constexpr int kUiModeGradient = 3;
constexpr std::array<float, 2> kDefaultGradient = {0.8f, 0.2f};
constexpr float kMinGradientDifference = 0.05f;

// Project options sharing their name with Snapmaker Orca.
constexpr std::array<const char*, 17> kCarriedSettings = {
    "mixed_filament_gradient_mode",        "mixed_filament_height_lower_bound",
    "mixed_filament_height_upper_bound",   "mixed_filament_advanced_dithering",
    "mixed_filament_component_bias_enabled", "mixed_filament_surface_indentation",
    "mixed_filament_region_collapse",      "mixed_color_layer_height_a",
    "mixed_color_layer_height_b",          "dithering_z_step_size",
    "dithering_local_z_mode",              "dithering_local_z_whole_objects",
    "dithering_local_z_infill",            "dithering_local_z_direct_multicolor",
    "dithering_step_painted_zones_only",   "mixed_filament_pointillism_pixel_size",
    "mixed_filament_pointillism_line_gap",
};

struct Row {
  int a = 0;
  int b = 0;
  int mix = 50;
  int distribution = kDistributionSimple;
  std::vector<int> components;
  std::vector<int> weights;
  std::string pattern;
  long long local_z = 0;
  std::array<float, 2> offsets = {0.f, 0.f};
  std::optional<std::array<float, 2>> gradient;
  std::optional<int> ui_mode;
};

struct RawRow {
  int a = 0;
  int b = 0;
  bool enabled = false;
  long long mix = 0;
  bool pointillism_all = false;
  std::vector<int> components;
  std::vector<int> weights;
  int distribution = kDistributionSimple;
  long long local_z = 0;
  std::array<float, 2> offsets = {0.f, 0.f};
  bool deleted = false;
  std::optional<int> ui_mode;
  std::optional<std::array<float, 2>> range;
  std::string curve;
  bool per_part = false;
  bool creality_gradient = false;
  bool reversed = false;
  bool creality_tokens = false;
  std::vector<std::string> pattern;
  std::vector<std::string> unknown;
};

std::string_view trim(std::string_view text) {
  auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!text.empty() && space(text.front())) text.remove_prefix(1);
  while (!text.empty() && space(text.back())) text.remove_suffix(1);
  return text;
}

std::vector<std::string_view> split(std::string_view text, std::string_view separators) {
  std::vector<std::string_view> out;
  size_t begin = 0;
  for (size_t i = 0; i <= text.size(); ++i) {
    if (i == text.size() || separators.find(text[i]) != std::string_view::npos) {
      out.push_back(text.substr(begin, i - begin));
      begin = i + 1;
    }
  }
  return out;
}

std::optional<long long> parse_int(std::string_view text) {
  text = trim(text);
  long long value = 0;
  auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || ec != std::errc() || end != text.data() + text.size()) return std::nullopt;
  return value;
}

std::optional<float> parse_float(std::string_view text) {
  std::string copy(trim(text));
  if (copy.empty()) return std::nullopt;
  char* end = nullptr;
  double value = std::strtod(copy.c_str(), &end);
  if (*end != '\0' || !std::isfinite(value)) return std::nullopt;
  return static_cast<float>(value);
}

bool is_true(const Json& value) {
  if (value.is_boolean()) return value.get<bool>();
  if (value.is_number()) return value.get<double>() != 0.0;
  if (value.is_string()) {
    std::string_view text = trim(value.get_ref<const std::string&>());
    return text == "1" || text == "true";
  }
  return false;
}

std::vector<std::string> string_list(const Json& cfg, const char* key) {
  std::vector<std::string> out;
  auto it = cfg.find(key);
  if (it == cfg.end()) return out;
  if (it->is_array())
    for (const auto& value : *it) out.push_back(value.is_string() ? value.get<std::string>() : "");
  else if (it->is_string())
    out.push_back(it->get<std::string>());
  return out;
}

std::vector<bool> flag_list(const Json& cfg, const char* key) {
  std::vector<bool> out;
  auto it = cfg.find(key);
  if (it == cfg.end()) return out;
  if (it->is_array())
    for (const auto& value : *it) out.push_back(is_true(value));
  else
    out.push_back(is_true(*it));
  return out;
}

template <typename T>
T value_at(const std::vector<T>& values, size_t index, const T& fallback = T()) {
  return index < values.size() ? values[index] : fallback;
}

float round4(float value) { return std::round(value * 1e4f) / 1e4f; }

std::string decimal(float value) {
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%.4f", value);
  std::string text = buffer;
  text.erase(text.find_last_not_of('0') + 1);
  if (!text.empty() && text.back() == '.') text.pop_back();
  return text.empty() || text == "-0" ? "0" : text;
}

std::string join_ints(const std::vector<int>& values, const char* separator) {
  std::string out;
  for (size_t i = 0; i < values.size(); ++i) {
    if (i) out += separator;
    out += std::to_string(values[i]);
  }
  return out;
}

/** @brief Single digits run together; any id above 9 switches to '/' separators. */
std::string encode_components(const std::vector<int>& ids) {
  const bool compact = std::all_of(ids.begin(), ids.end(), [](int id) { return id <= 9; });
  if (compact) return join_ints(ids, "");
  return (ids.size() == 1 ? "/" : "") + join_ints(ids, "/");
}

std::string serialize_row(const Row& row, size_t stable_id) {
  std::string text = std::to_string(row.a) + "," + std::to_string(row.b) + ",1,1," + std::to_string(row.mix) +
                     ",0,g" + encode_components(row.components) + ",w" + join_ints(row.weights, "/") + ",m" +
                     std::to_string(row.distribution) + ",z" + std::to_string(row.local_z) + ",xa" +
                     decimal(row.offsets[0]) + ",xb" + decimal(row.offsets[1]) + ",d0,o0,u" +
                     std::to_string(stable_id);
  if (row.ui_mode) text += ",cm" + std::to_string(*row.ui_mode);
  if (row.gradient) text += ",r1/" + decimal((*row.gradient)[0]) + "/" + decimal((*row.gradient)[1]);
  if (!row.pattern.empty()) text += "," + row.pattern;
  return text;
}

/** @brief Makes a two-filament gradient, or a fixed mean blend when too narrow for Orca to keep. */
void apply_gradient(Row& row, float start, float end, const std::string& name, std::vector<std::string>& warnings) {
  const float clamped_start = round4(std::clamp(start, 0.01f, 0.99f));
  const float clamped_end = round4(std::clamp(end, 0.01f, 0.99f));
  if (std::fabs(clamped_start - clamped_end) < kMinGradientDifference) {
    row.mix = std::clamp(static_cast<int>(std::lround((1.f - (start + end) / 2.f) * 100.f)), 0, 100);
    warnings.push_back(name + ": gradient " + decimal(start) + " to " + decimal(end) +
                       " is too narrow and became a fixed blend");
    return;
  }
  row.distribution = kDistributionLayerCycle;
  row.components.clear();
  row.weights.clear();
  row.pattern.clear();
  row.gradient = std::array<float, 2>{clamped_start, clamped_end};
  row.ui_mode = kUiModeGradient;
}

struct CurveEnds {
  float start = 0.f;
  float end = 0.f;
  bool exact = false;
};

/** @return First and last anchor of an "x,y[,in,out]" curve split by ';' or '|'. */
std::optional<CurveEnds> curve_ends(std::string_view curve) {
  std::vector<std::array<float, 2>> anchors;
  bool tangents = false;
  for (std::string_view anchor : split(curve, ";|")) {
    if (trim(anchor).empty()) continue;
    std::vector<std::string_view> fields = split(anchor, ",");
    if (fields.size() < 2) return std::nullopt;
    auto x = parse_float(fields[0]);
    auto y = parse_float(fields[1]);
    if (!x || !y) return std::nullopt;
    anchors.push_back({*x, *y});
    for (size_t i = 2; i < fields.size(); ++i) {
      std::string_view tangent = trim(fields[i]);
      if (!tangent.empty() && tangent != "nan" && tangent != "NaN") tangents = true;
    }
  }
  if (anchors.size() < 2) return std::nullopt;
  std::stable_sort(anchors.begin(), anchors.end(), [](const auto& l, const auto& r) { return l[0] < r[0]; });
  const auto& first = anchors.front();
  const auto& last = anchors.back();
  const bool exact = anchors.size() == 2 && !tangents && std::fabs(first[0]) < 1e-4f && std::fabs(last[0] - 1.f) < 1e-4f;
  return CurveEnds{first[1], last[1], exact};
}

std::array<float, 2> gradient_ends(std::string_view curve, std::array<float, 2> fallback, const std::string& name,
                                   std::vector<std::string>& warnings) {
  if (trim(curve).empty()) return fallback;
  auto ends = curve_ends(curve);
  if (!ends) {
    warnings.push_back(name + ": unreadable gradient curve was replaced by a straight ramp");
    return fallback;
  }
  if (!ends->exact)
    warnings.push_back(name + ": gradient curve became a straight ramp " + decimal(ends->start) + " to " +
                       decimal(ends->end));
  return {ends->start, ends->end};
}

/** @return Positive normalized shares when every component has one, else equal shares. */
std::vector<double> sublayer_shares(std::string_view text, size_t count) {
  std::vector<double> shares;
  for (std::string_view token : split(text, ",")) {
    auto share = parse_float(token);
    if (share && *share > 0.f) shares.push_back(*share);
  }
  if (shares.size() != count) return std::vector<double>(count, 1.0 / static_cast<double>(count));
  double total = 0.0;
  for (double share : shares) total += share;
  for (double& share : shares) share /= total;
  return shares;
}

std::optional<std::array<float, 2>> gradient_range(std::string_view text) {
  std::vector<std::string_view> fields = split(text, ",");
  if (fields.size() != 2) return std::nullopt;
  auto start = parse_float(fields[0]);
  auto end = parse_float(fields[1]);
  if (!start || !end || *start <= 0.f || *start >= 1.f || *end <= 0.f || *end >= 1.f) return std::nullopt;
  return std::array<float, 2>{*start, *end};
}

void plan_from_slots(const Json& cfg, const std::vector<bool>& mixed, Plan& plan) {
  const size_t slots = static_cast<size_t>(plan.source_slots);
  auto is_mixed = [&](size_t slot) { return slot < mixed.size() && mixed[slot]; };

  plan.numbers.assign(slots + 1, 0);
  int physical = 0;
  for (size_t slot = 0; slot < slots; ++slot) {
    if (is_mixed(slot)) plan.removed_slots.push_back(static_cast<int>(slot));
    else plan.numbers[slot + 1] = ++physical;
  }

  const std::vector<std::string> components = string_list(cfg, "filament_mixed_components");
  const std::vector<std::string> ratios = string_list(cfg, "filament_mixed_sublayer_ratios");
  const std::vector<bool> gradients = flag_list(cfg, "filament_mixed_gradient");
  const std::vector<std::string> ranges = string_list(cfg, "filament_mixed_gradient_range");
  const std::vector<std::string> curves = string_list(cfg, "filament_mixed_gradient_curve");
  const std::vector<bool> per_part = flag_list(cfg, "filament_mixed_gradient_per_part");

  for (int removed : plan.removed_slots) {
    const size_t slot = static_cast<size_t>(removed);
    const std::string name = "mixed filament " + std::to_string(slot + 1);
    const std::string text = value_at(components, slot);
    size_t source_count = 0;
    std::vector<int> ids;
    for (std::string_view token : split(text, ",")) {
      auto number = parse_int(token);
      if (!number || *number < 0) continue;
      ++source_count;
      int id = *number < static_cast<long long>(plan.numbers.size()) ? plan.numbers[static_cast<size_t>(*number)] : 0;
      if (id != 0 && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    }
    const size_t total = static_cast<size_t>(physical) + plan.rows.size();
    if (ids.size() < 2 || ids.size() != source_count || total >= kMaxFilaments) {
      const int fallback = ids.empty() ? 0 : ids.front();
      plan.warnings.push_back(name + ": components \"" + text + "\" are not usable; it now prints as filament " +
                              std::to_string(fallback));
      plan.numbers[slot + 1] = fallback;
      continue;
    }
    const std::vector<double> shares = sublayer_shares(value_at(ratios, slot), ids.size());
    Row row;
    row.a = ids[0];
    row.b = ids[1];
    row.mix = std::clamp(static_cast<int>(std::lround(shares[1] * 100.0)), 0, 100);
    if (ids.size() >= 3) {
      row.distribution = kDistributionLayerCycle;
      row.components = ids;
      for (double share : shares) row.weights.push_back(static_cast<int>(std::lround(share * 100.0)));
    }
    if (value_at<bool>(gradients, slot, false)) {
      if (ids.size() >= 3) {
        plan.warnings.push_back(name + ": Z gradient over " + std::to_string(ids.size()) +
                                " components became a fixed blend");
      } else {
        auto linear = gradient_range(value_at(ranges, slot));
        if (!linear) plan.warnings.push_back(name + ": no gradient range; Snapmaker Orca's default was used");
        auto [start, end] = gradient_ends(value_at(curves, slot), linear.value_or(kDefaultGradient), name, plan.warnings);
        if (value_at<bool>(per_part, slot, false))
          plan.warnings.push_back(name + ": per-part gradient now runs over the whole object");
        apply_gradient(row, start, end, name, plan.warnings);
      }
    }
    plan.rows.push_back(serialize_row(row, plan.rows.size() + 1));
    plan.numbers[slot + 1] = physical + static_cast<int>(plan.rows.size());
  }
  if (!plan.rows.empty())
    plan.warnings.push_back(
        "Bambu Studio mixed filaments split a layer into sublayers; Snapmaker Orca alternates whole layers "
        "unless Local-Z dithering is enabled, so the blend can look different");
}

std::vector<int> component_ids(std::string_view text) {
  text = trim(text);
  std::vector<int> ids;
  if (text.find_first_of("|/") != std::string_view::npos) {
    for (std::string_view token : split(text, "|/"))
      if (auto id = parse_int(token); id && *id >= 0) ids.push_back(static_cast<int>(*id));
  } else {
    for (char c : text)
      if (c >= '0' && c <= '9') ids.push_back(c - '0');
  }
  return ids;
}

void parse_tagged(std::string_view token, RawRow& raw) {
  const char tag = static_cast<char>(token[0] >= 'A' && token[0] <= 'Z' ? token[0] + 32 : token[0]);
  std::string_view body = token.substr(1);
  const auto number = parse_int(body);
  switch (tag) {
    case 'g': raw.components = component_ids(body); return;
    case 'w':
      raw.weights.clear();
      for (std::string_view weight : split(body, "/"))
        if (auto value = parse_int(weight); value && *value >= 0) raw.weights.push_back(static_cast<int>(*value));
      return;
    case 'm':
      if (number) raw.distribution = static_cast<int>(std::clamp<long long>(*number, 0, 2));
      return;
    case 'z': raw.local_z = std::max<long long>(number.value_or(0), 0); return;
    case 'x':
      if (body.size() >= 2) {
        auto value = parse_float(body.substr(1));
        const char side = body[0];
        if ((side == 'a' || side == 'A' || side == 'b' || side == 'B')) {
          if (value) raw.offsets[side == 'a' || side == 'A' ? 0 : 1] = round4(std::clamp(*value, -2.f, 2.f));
          return;
        }
      }
      break;
    case 'd': raw.deleted = number.value_or(0) != 0; return;
    case 'o':
    case 'u': return;
    case 'c':
      // "cm<n>" is Snapmaker's dialog mode; other bodies are Creality curves encoding ',' ';' as '<' '~'.
      if (body.size() >= 2 && (body[0] == 'm' || body[0] == 'M')) {
        auto mode = parse_int(body.substr(1));
        if (mode && *mode >= 0 && *mode <= 3) raw.ui_mode = static_cast<int>(*mode);
        else raw.ui_mode.reset();
        return;
      }
      raw.creality_tokens = true;
      raw.curve.assign(body);
      std::replace(raw.curve.begin(), raw.curve.end(), '<', ',');
      std::replace(raw.curve.begin(), raw.curve.end(), '~', ';');
      return;
    case 'p':
      raw.creality_tokens = true;
      raw.per_part = number.value_or(0) != 0;
      return;
    case 'e':
      raw.creality_tokens = true;
      raw.creality_gradient = number.value_or(0) != 0;
      return;
    case 'i':
      raw.creality_tokens = true;
      raw.reversed = number.value_or(0) != 0;
      return;
    case 'r': {
      std::vector<std::string_view> fields = split(body, "/");
      if (fields.size() == 3 && trim(fields[0]) != "0") {
        auto start = parse_float(fields[1]);
        auto end = parse_float(fields[2]);
        if (start && end) raw.range = std::array<float, 2>{*start, *end};
      }
      return;
    }
    default: break;
  }
  const bool pattern_like = std::all_of(token.begin(), token.end(), [](char c) {
    const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    return !alpha || c == 'a' || c == 'A' || c == 'b' || c == 'B';
  });
  if (pattern_like) raw.pattern.emplace_back(token);
  else raw.unknown.emplace_back(token);
}

/** @return Parsed "a,b,enabled,custom,mix[,pointillism][,tags...]" or legacy "a,b,enabled,mix" row. */
std::optional<RawRow> parse_row(std::string_view text) {
  std::vector<std::string_view> tokens = split(text, ",");
  for (auto& token : tokens) token = trim(token);
  if (tokens.size() < 4) return std::nullopt;
  auto a = parse_int(tokens[0]);
  auto b = parse_int(tokens[1]);
  auto enabled = parse_int(tokens[2]);
  if (!a || !b || !enabled || *a < 0 || *b < 0) return std::nullopt;
  RawRow raw;
  raw.a = static_cast<int>(*a);
  raw.b = static_cast<int>(*b);
  raw.enabled = *enabled != 0;
  size_t next = 4;
  if (tokens.size() == 4) {
    auto mix = parse_int(tokens[3]);
    if (!mix) return std::nullopt;
    raw.mix = *mix;
  } else {
    auto custom = parse_int(tokens[3]);
    auto mix = parse_int(tokens[4]);
    if (!custom || !mix) return std::nullopt;
    raw.mix = *mix;
    next = 5;
  }
  if (next < tokens.size() && !tokens[next].empty()) {
    std::string_view token = tokens[next];
    const char first = static_cast<char>(token[0] >= 'A' && token[0] <= 'Z' ? token[0] + 32 : token[0]);
    if (token == "0" || token == "1") {
      raw.pointillism_all = token == "1";
      ++next;
    } else if (first != 'g' && first != 'm' && first != 'r') {
      raw.pattern.emplace_back(token);
      ++next;
    }
  }
  for (; next < tokens.size(); ++next)
    if (!tokens[next].empty()) parse_tagged(tokens[next], raw);
  return raw;
}

/** @return Pattern in Snapmaker's alphabet; nullopt when a reference is not a physical filament. */
std::optional<std::string> normalize_pattern(const std::vector<std::string>& tokens, int physical) {
  std::string out;
  for (size_t index = 0; index < tokens.size(); ++index) {
    const std::string& token = tokens[index];
    std::string group;
    for (size_t i = 0; i < token.size(); ++i) {
      const char c = token[i];
      if (c == '1' || c == '2') {
        group += c;
      } else if (c == 'a' || c == 'A') {
        group += '1';
      } else if (c == 'b' || c == 'B') {
        group += '2';
      } else if (c >= '3' && c <= '9') {
        if (c - '0' > physical) return std::nullopt;
        group += c;
      } else if (c == '[') {
        size_t close = token.find(']', i);
        if (close == std::string::npos) return std::nullopt;
        auto id = parse_int(std::string_view(token).substr(i + 1, close - i - 1));
        if (!id || *id < 1 || *id > 99 || *id > std::max(physical, 2)) return std::nullopt;
        group += *id < 10 ? std::to_string(*id) : "[" + std::to_string(*id) + "]";
        i = close;
      } else if (std::string_view(" /-_|:").find(c) == std::string_view::npos) {
        return std::nullopt;
      }
    }
    if (group.empty()) return std::nullopt;
    if (index) out += ',';
    out += group;
  }
  return out;
}

bool row_available(const RawRow& raw, int physical) {
  auto usable = [&](int id) { return id >= 1 && id <= physical; };
  return raw.enabled && usable(raw.a) && usable(raw.b) && raw.a != raw.b &&
         std::all_of(raw.components.begin(), raw.components.end(), usable);
}

Row build_row(const RawRow& raw, int physical, const std::string& name, std::vector<std::string>& warnings) {
  Row row;
  row.a = raw.a;
  row.b = raw.b;
  row.mix = static_cast<int>(std::clamp<long long>(raw.mix, 0, 100));
  row.local_z = raw.local_z;
  row.offsets = raw.offsets;
  row.ui_mode = raw.ui_mode;
  for (int id : raw.components)
    if (std::find(row.components.begin(), row.components.end(), id) == row.components.end()) row.components.push_back(id);
  long long weight_total = 0;
  for (int weight : raw.weights) weight_total += weight;
  if (raw.weights.size() == row.components.size() && weight_total > 0) row.weights = raw.weights;
  if (raw.distribution == 0) {
    row.distribution = kDistributionLayerCycle;
  } else if (raw.distribution == 1) {
    warnings.push_back(name + ": Snapmaker Orca has no same-layer pointillism; it alternates layers instead");
    row.distribution = row.components.size() >= 3 ? kDistributionLayerCycle : kDistributionSimple;
  }
  if (raw.pointillism_all) warnings.push_back(name + ": all-filament pointillism was dropped");
  if (!raw.pattern.empty()) {
    if (auto pattern = normalize_pattern(raw.pattern, physical)) row.pattern = *pattern;
    else warnings.push_back(name + ": layer pattern was dropped");
  }
  if (raw.range) {
    apply_gradient(row, (*raw.range)[0], (*raw.range)[1], name, warnings);
    if (raw.ui_mode) row.ui_mode = raw.ui_mode;
  } else if (raw.creality_gradient) {
    if (row.components.size() >= 3) {
      warnings.push_back(name + ": gradient over " + std::to_string(row.components.size()) +
                         " components became a fixed blend");
    } else {
      // Creality stores no range for a linear ramp; the direction picks Snapmaker's default ends.
      const std::array<float, 2> linear =
          raw.reversed ? std::array<float, 2>{kDefaultGradient[1], kDefaultGradient[0]} : kDefaultGradient;
      if (trim(raw.curve).empty())
        warnings.push_back(name + ": linear gradient uses Snapmaker Orca's range " + decimal(linear[0]) + " to " +
                           decimal(linear[1]));
      auto [start, end] = gradient_ends(raw.curve, linear, name, warnings);
      if (raw.per_part) warnings.push_back(name + ": per-part gradient now runs over the whole object");
      apply_gradient(row, start, end, name, warnings);
    }
  }
  return row;
}

/** @brief Creality numbers incomplete rows too, Snapmaker only available ones; numbers are rebuilt. */
void plan_from_rows(std::string_view definitions, std::string_view application, Plan& plan) {
  const int physical = plan.source_slots;
  std::vector<std::optional<RawRow>> parsed;
  for (std::string_view text : split(definitions, ";"))
    if (!trim(text).empty()) parsed.push_back(parse_row(text));
  bool creality = application.substr(0, 8) == "Creality";
  for (const auto& raw : parsed) creality = creality || (raw && raw->creality_tokens);

  plan.numbers.resize(static_cast<size_t>(physical) + 1);
  for (int number = 0; number <= physical; ++number) plan.numbers[static_cast<size_t>(number)] = number;

  for (size_t index = 0; index < parsed.size(); ++index) {
    const std::string name = "mixed filament row " + std::to_string(index + 1);
    if (!parsed[index]) {
      plan.warnings.push_back(name + " could not be parsed and was dropped");
      continue;
    }
    const RawRow& raw = *parsed[index];
    if (!raw.unknown.empty()) plan.warnings.push_back(name + ": unknown tokens were ignored");
    const bool missing = raw.a == 0 || raw.b == 0 ||
                         std::find(raw.components.begin(), raw.components.end(), 0) != raw.components.end();
    const bool available = row_available(raw, physical);
    const bool has_number = creality ? !raw.deleted && (raw.enabled || missing) : !raw.deleted && available;
    const bool keep = !raw.deleted && available &&
                      static_cast<size_t>(physical) + plan.rows.size() < kMaxFilaments;
    if (keep) {
      plan.rows.push_back(serialize_row(build_row(raw, physical, name, plan.warnings), plan.rows.size() + 1));
      if (has_number) plan.numbers.push_back(physical + static_cast<int>(plan.rows.size()));
    } else if (has_number) {
      int fallback = 0;
      if (raw.a >= 1 && raw.a <= physical) fallback = raw.a;
      else if (raw.b >= 1 && raw.b <= physical) fallback = raw.b;
      plan.warnings.push_back(name + " is not available and now prints as filament " + std::to_string(fallback));
      plan.numbers.push_back(fallback);
    } else if (raw.enabled && !raw.deleted) {
      plan.warnings.push_back(name + " is not valid and was dropped");
    }
  }
}

void report_multi_colour_spools(const Json& cfg, const std::vector<bool>& mixed, Plan& plan) {
  const std::vector<std::string> spools = string_list(cfg, "filament_multi_colour");
  for (size_t slot = 0; slot < spools.size() && slot < static_cast<size_t>(plan.source_slots); ++slot) {
    if (slot < mixed.size() && mixed[slot]) continue;
    size_t colours = 0;
    for (std::string_view token : split(spools[slot], " \t"))
      colours += !token.empty();
    if (colours >= 2)
      plan.warnings.push_back("multi-colour spool on filament " + std::to_string(slot + 1) +
                              " is shown with its main colour only");
  }
}

void plan_settings(const Json& cfg, Plan& plan) {
  for (const char* key : kCarriedSettings) {
    auto it = cfg.find(key);
    if (it == cfg.end() || !it->is_string()) continue;
    std::string_view value = trim(it->get_ref<const std::string&>());
    if (parse_float(value)) plan.settings.emplace_back(key, std::string(value));
    else plan.warnings.push_back(std::string(key) + " value is not a number; the template value was kept");
  }
  auto sublayer = cfg.find("enable_mixed_color_sublayer");
  if (sublayer != cfg.end() && is_true(*sublayer)) {
    plan.settings.erase(std::remove_if(plan.settings.begin(), plan.settings.end(),
                                       [](const auto& item) { return item.first == "dithering_local_z_mode"; }),
                        plan.settings.end());
    plan.settings.emplace_back("dithering_local_z_mode", "1");
    plan.warnings.push_back(
        "mixed colour sublayers enabled Local-Z dithering, which may split layers differently");
  }
}

int hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

/** @return Paint code with leaf states remapped and the split tree kept; nullopt when malformed. */
std::optional<std::string> remap_paint(std::string_view code, const std::vector<int>& numbers) {
  std::vector<int> out;
  out.reserve(code.size());
  size_t remaining = code.size();
  auto next = [&]() { return remaining == 0 ? -2 : hex_nibble(code[--remaining]); };
  while (remaining > 0) {
    const int nibble = next();
    if (nibble < 0) return std::nullopt;
    if ((nibble & 0b11) != 0) {
      out.push_back(nibble);
      continue;
    }
    int state = nibble >> 2;
    if (state == 3) {
      int extension = next();
      while (extension == 0xF) {
        state += 0xF;
        extension = next();
      }
      if (extension < 0) return std::nullopt;
      state += extension;
    }
    if (state != 0 && static_cast<size_t>(state) < numbers.size()) state = numbers[static_cast<size_t>(state)];
    if (state < 3) {
      out.push_back(state << 2);
    } else {
      out.push_back(0b1100);
      const int extension = state - 3;
      out.insert(out.end(), static_cast<size_t>(extension / 15), 0xF);
      out.push_back(extension % 15);
    }
  }
  std::string text;
  text.reserve(out.size());
  for (auto it = out.rbegin(); it != out.rend(); ++it) text += "0123456789ABCDEF"[*it];
  return text;
}

/** @brief Replaces every attr="value" by rewrite(value); rewrite returns nullopt to keep it. */
template <typename Rewrite>
void rewrite_attribute(std::string& xml, std::string_view attr, Rewrite rewrite) {
  const std::string prefix = std::string(attr) + "=\"";
  size_t pos = xml.find(prefix);
  if (pos == std::string::npos) return;
  std::string out;
  out.reserve(xml.size());
  size_t copied = 0;
  while (pos != std::string::npos) {
    const size_t begin = pos + prefix.size();
    const size_t close = xml.find('"', begin);
    if (close == std::string::npos) break;
    if (auto value = rewrite(std::string_view(xml).substr(begin, close - begin))) {
      out.append(xml, copied, begin - copied);
      out += *value;
      copied = close;
    }
    pos = xml.find(prefix, close + 1);
  }
  out.append(xml, copied, std::string::npos);
  xml = std::move(out);
}

bool is_model_entry(std::string_view name) {
  constexpr std::string_view kExt = ".model";
  return name.substr(0, 3) == "3D/" && name.size() > kExt.size() && name.substr(name.size() - kExt.size()) == kExt;
}

/** @brief Keeps the source rows and columns of physical slots from a square N*N flush matrix. */
void narrow_flush_tables(Json& out_cfg, const Json& source_cfg, const Plan& plan) {
  const size_t slots = static_cast<size_t>(plan.source_slots);
  std::vector<size_t> kept;
  for (size_t slot = 0; slot < slots; ++slot)
    if (std::find(plan.removed_slots.begin(), plan.removed_slots.end(), static_cast<int>(slot)) == plan.removed_slots.end())
      kept.push_back(slot);

  auto matrix = source_cfg.find("flush_volumes_matrix");
  if (matrix != source_cfg.end() && matrix->is_array() && matrix->size() >= slots * slots) {
    Json narrowed = Json::array();
    for (size_t row : kept)
      for (size_t col : kept) narrowed.push_back((*matrix)[row * slots + col]);
    out_cfg["flush_volumes_matrix"] = std::move(narrowed);
  }
  auto vector = source_cfg.find("flush_volumes_vector");
  if (vector != source_cfg.end() && vector->is_array() && vector->size() == 2 * slots) {
    Json narrowed = Json::array();
    for (size_t slot : kept) {
      narrowed.push_back((*vector)[slot * 2]);
      narrowed.push_back((*vector)[slot * 2 + 1]);
    }
    out_cfg["flush_volumes_vector"] = std::move(narrowed);
  }
}

}  // namespace

Plan make_plan(const Json& source_cfg, std::string_view application, int slot_count) {
  Plan plan;
  plan.source_slots = slot_count;
  const std::vector<bool> mixed = flag_list(source_cfg, "filament_is_mixed");
  report_multi_colour_spools(source_cfg, mixed, plan);
  std::string definitions;
  if (auto it = source_cfg.find("mixed_filament_definitions"); it != source_cfg.end() && it->is_string())
    definitions = it->get<std::string>();

  const bool has_slots = std::any_of(mixed.begin(), mixed.end(), [](bool flag) { return flag; });
  if (has_slots) {
    if (!trim(definitions).empty())
      plan.warnings.push_back("mixed_filament_definitions next to mixed filament slots; the slots were used");
    plan_from_slots(source_cfg, mixed, plan);
  } else if (!trim(definitions).empty()) {
    plan_from_rows(definitions, application, plan);
  } else {
    return plan;
  }
  for (size_t number = 0; number < plan.numbers.size(); ++number)
    plan.renumbered = plan.renumbered || plan.numbers[number] != static_cast<int>(number);
  if (!plan.rows.empty()) plan_settings(source_cfg, plan);
  return plan;
}

void apply_config(Json& out_cfg, const Json& source_cfg, const Plan& plan) {
  if (!plan.removed_slots.empty()) narrow_flush_tables(out_cfg, source_cfg, plan);
  if (plan.rows.empty()) return;
  for (const auto& [key, value] : plan.settings)
    if (out_cfg.contains(key)) out_cfg[key] = value;
  std::string definitions;
  for (size_t i = 0; i < plan.rows.size(); ++i) {
    if (i) definitions += ';';
    definitions += plan.rows[i];
  }
  out_cfg["mixed_filament_definitions"] = std::move(definitions);
}

void remap_documents(ThreemfDoc& doc, const Plan& plan) {
  if (!plan.renumbered) return;
  for (auto& [name, data] : doc.entries) {
    if (is_model_entry(name)) {
      rewrite_attribute(data, "paint_color", [&](std::string_view code) { return remap_paint(code, plan.numbers); });
    } else if (name == "Metadata/custom_gcode_per_layer.xml") {
      rewrite_attribute(data, "extruder", [&](std::string_view value) -> std::optional<std::string> {
        auto number = parse_int(value);
        if (!number || *number < 1 || *number >= static_cast<long long>(plan.numbers.size())) return std::nullopt;
        return std::to_string(plan.numbers[static_cast<size_t>(*number)]);
      });
    }
  }
}

}  // namespace u1c::mixed
