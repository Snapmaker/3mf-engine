#include "converters/threemf/object_metadata.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <set>
#include <string_view>

#include "components/config_modifier/migrate.h"
#include "components/preset_reader/override_fields.h"
#include "pugixml.hpp"
#include "util/fmt.h"

namespace u1c::object_metadata {

namespace {

constexpr std::string_view kLayerHeights = "Metadata/layer_heights_profile.txt";
constexpr std::string_view kLayerRanges = "Metadata/layer_config_ranges.xml";
constexpr std::string_view kBrimEars = "Metadata/brim_ear_points.txt";
constexpr std::string_view kCutInformation = "Metadata/cut_information.xml";
constexpr std::string_view kLayerHeightsHeader = "layer_heights_profile_format_version=";
constexpr std::string_view kBrimHeader = "brim_points_format_version=";

struct LayerLimits {
  std::optional<double> min;
  std::optional<double> max;
  bool excludes(double height) const { return (min && height < *min) || (max && height > *max); }
};

std::string_view trim(std::string_view text) {
  auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!text.empty() && space(text.front())) text.remove_prefix(1);
  while (!text.empty() && space(text.back())) text.remove_suffix(1);
  return text;
}

std::vector<std::string_view> split(std::string_view text, char separator) {
  std::vector<std::string_view> out;
  size_t begin = 0;
  for (size_t i = 0; i <= text.size(); ++i) {
    if (i == text.size() || text[i] == separator) {
      out.push_back(text.substr(begin, i - begin));
      begin = i + 1;
    }
  }
  return out;
}

std::optional<double> parse_finite(std::string_view text) {
  std::string copy(trim(text));
  if (copy.empty()) return std::nullopt;
  char* end = nullptr;
  const double value = std::strtod(copy.c_str(), &end);
  if (*end != '\0' || !std::isfinite(value)) return std::nullopt;
  return value;
}

const std::string* find_entry(const ThreemfDoc& doc, std::string_view name) {
  auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  for (const auto& [entry, data] : doc.entries) {
    if (entry.size() == name.size() && std::equal(entry.begin(), entry.end(), name.begin(), [&](char x, char y) {
          return lower(x) == lower(y);
        }))
      return &data;
  }
  return nullptr;
}

/** @brief Reads the first element of an option stored as array or scalar. */
std::optional<double> first_number(const Json& cfg, const char* key) {
  auto it = cfg.find(key);
  if (it == cfg.end()) return std::nullopt;
  const Json& value = it->is_array() ? (it->empty() ? *it : (*it)[0]) : *it;
  if (value.is_array() || value.is_null()) return std::nullopt;
  return parse_finite(fmt::py_str(value));
}

/**
 * @brief Splits one "object_id=N|payload" line, rejecting a zero or repeated N.
 * @return The payload; nullopt when malformed.
 */
std::optional<std::string_view> object_payload(std::string_view line, std::set<long long>& seen) {
  std::vector<std::string_view> parts = split(line, '|');
  if (parts.size() != 2) return std::nullopt;
  std::vector<std::string_view> id = split(parts[0], '=');
  if (id.size() != 2) return std::nullopt;
  auto number = parse_finite(id[1]);
  if (!number || *number <= 0 || !seen.insert(static_cast<long long>(*number)).second) return std::nullopt;
  return parts[1];
}

/** @return Number of heights outside limits; nullopt when any entry is malformed. */
std::optional<int> check_layer_heights(std::string_view text, const LayerLimits& limits) {
  std::vector<std::string_view> lines = split(text, '\n');
  std::set<long long> seen;
  int outside = 0;
  for (size_t index = 0; index < lines.size(); ++index) {
    std::string_view line = trim(lines[index]);
    if (line.empty() || (index == 0 && line.substr(0, kLayerHeightsHeader.size()) == kLayerHeightsHeader)) continue;
    auto payload = object_payload(line, seen);
    if (!payload) return std::nullopt;
    std::vector<std::string_view> values = split(*payload, ';');
    if (values.size() <= 4 || values.size() % 2 != 0) return std::nullopt;
    for (size_t i = 0; i < values.size(); ++i) {
      auto value = parse_finite(values[i]);
      if (!value) return std::nullopt;
      if (i % 2 == 1 && *value > 0.0 && limits.excludes(*value)) ++outside;
    }
  }
  return outside;
}

/** @brief The importer reads four values per point without a bounds check, so counts must fit. */
bool valid_brim_ears(std::string_view text) {
  std::vector<std::string_view> lines = split(text, '\n');
  std::set<long long> seen;
  for (size_t index = 0; index < lines.size(); ++index) {
    std::string_view line = trim(lines[index]);
    if (line.empty() || (index == 0 && line.substr(0, kBrimHeader.size()) == kBrimHeader)) continue;
    auto payload = object_payload(line, seen);
    if (!payload) return false;
    std::vector<std::string_view> values = split(*payload, ' ');
    if (values.size() % 4 != 0) return false;
    for (std::string_view value : values)
      if (!parse_finite(value)) return false;
  }
  return true;
}

bool is_unsigned_text(const char* text) {
  std::string_view value = trim(text);
  return !value.empty() && std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; });
}

/** @brief The importer throws on missing cut_id or connector attributes, so all are required. */
bool valid_cut_information(const std::string& source) {
  pugi::xml_document doc;
  if (!doc.load_buffer(source.data(), source.size())) return false;
  pugi::xml_node root = doc.child("objects");
  if (!root) return false;
  std::set<int> seen;
  for (pugi::xml_node object : root.children("object")) {
    const int id = object.attribute("id").as_int(-1);
    if (id <= 0 || !seen.insert(id).second) return false;
    for (pugi::xml_node cut_id : object.children("cut_id")) {
      for (const char* attribute : {"id", "check_sum", "connectors_cnt"})
        if (!is_unsigned_text(cut_id.attribute(attribute).value())) return false;
    }
    for (pugi::xml_node connectors : object.children("connectors")) {
      for (pugi::xml_node connector : connectors.children("connector")) {
        for (const char* attribute : {"volume_id", "type", "r_tolerance", "h_tolerance"})
          if (!parse_finite(connector.attribute(attribute).value())) return false;
      }
    }
  }
  return true;
}

struct StringWriter final : pugi::xml_writer {
  std::string text;
  void write(const void* data, size_t size) override { text.append(static_cast<const char*>(data), size); }
};

/** @return The option value for the target; nullopt drops the option. */
Result<std::optional<std::string>> translate_option(std::string& key, const std::string& value,
                                                    const CarryContext& context) {
  if (key == "extruder") {
    auto number = parse_finite(value);
    if (number && *number >= 1 && *number < static_cast<double>(context.source_numbers.size()))
      return std::optional<std::string>(std::to_string(context.source_numbers[static_cast<size_t>(*number)]));
    return std::optional<std::string>(value);
  }
  if (auto alias = context.rules.aliases.find(key); alias != context.rules.aliases.end() && alias->is_string())
    key = alias->get<std::string>();

  auto field = override_field(key);
  if (!field) return fail(field.error());
  if (!field.value() || !field.value()->role.empty()) return std::optional<std::string>();

  std::string translated = value;
  if (const FieldRule* rule = context.rules.find(key)) {
    FieldDiff diff = apply_field(*rule, Json{{key, value}}, Json::object(), key);
    if (diff.action == "skip" || diff.out_value.is_null()) return std::optional<std::string>();
    translated = fmt::py_str(diff.out_value);
  }
  const auto& allowed = field.value()->enum_values;
  if (field.value()->type == "coEnum" && std::find(allowed.begin(), allowed.end(), translated) == allowed.end())
    return std::optional<std::string>();
  return std::optional<std::string>(std::move(translated));
}

struct RangesResult {
  std::optional<std::string> text;  // nullopt = structurally invalid
  std::set<std::string> dropped;
  int outside = 0;
};

/** @brief Filters range options; unknown keys and bad enum values abort the slicer's import. */
Result<RangesResult> filter_ranges(const std::string& source, const CarryContext& context, const LayerLimits& limits) {
  RangesResult result;
  pugi::xml_document doc;
  if (!doc.load_buffer(source.data(), source.size())) return result;
  pugi::xml_node root = doc.child("objects");
  if (!root) return result;

  bool changed = false;
  for (pugi::xml_node object : root.children("object")) {
    if (object.attribute("id").as_int(-1) <= 0) return result;
    for (pugi::xml_node range : object.children("range")) {
      if (!parse_finite(range.attribute("min_z").value()) || !parse_finite(range.attribute("max_z").value()))
        return result;
      std::vector<pugi::xml_node> options;
      for (pugi::xml_node option : range.children("option")) options.push_back(option);
      for (pugi::xml_node option : options) {
        const std::string original_key = option.attribute("opt_key").value();
        const std::string original_value = option.text().get();
        std::string key = original_key;
        auto translated = translate_option(key, original_value, context);
        if (!translated) return fail(translated.error());
        if (!translated.value()) {
          result.dropped.insert(original_key);
          range.remove_child(option);
          changed = true;
          continue;
        }
        if (key == "layer_height") {
          auto height = parse_finite(*translated.value());
          if (height && limits.excludes(*height)) ++result.outside;
        }
        if (key != original_key) {
          option.attribute("opt_key").set_value(key.c_str());
          changed = true;
        }
        if (*translated.value() != original_value) {
          option.text().set(translated.value()->c_str());
          changed = true;
        }
      }
    }
  }
  if (!changed) {
    result.text = source;
    return result;
  }
  StringWriter writer;
  doc.save(writer, "", pugi::format_raw);
  result.text = std::move(writer.text);
  return result;
}

std::string join_keys(const std::set<std::string>& keys) {
  std::string out;
  for (const std::string& key : keys) {
    if (!out.empty()) out += ", ";
    out += key;
  }
  return out;
}

std::string outside_message(int count, const char* where, const LayerLimits& limits) {
  std::string range = "the printer's limits";
  if (limits.min && limits.max) range = fmt::g(*limits.min) + " to " + fmt::g(*limits.max) + " mm";
  return std::to_string(count) + " layer heights in " + where + " fall outside " + range + "; please review";
}

}  // namespace

Result<void> carry(const ThreemfDoc& source, ThreemfDoc& out, const CarryContext& context,
                   std::vector<std::string>& warnings) {
  const LayerLimits limits{first_number(context.target_cfg, "min_layer_height"),
                           first_number(context.target_cfg, "max_layer_height")};

  if (const std::string* text = find_entry(source, kLayerHeights)) {
    if (auto outside = check_layer_heights(*text, limits)) {
      out.set_text(std::string(kLayerHeights), *text);
      if (*outside > 0) warnings.push_back(outside_message(*outside, "the variable layer height profile", limits));
    } else {
      warnings.push_back("variable layer height profile is malformed and was dropped");
    }
  }

  if (const std::string* text = find_entry(source, kLayerRanges)) {
    Result<RangesResult> ranges = filter_ranges(*text, context, limits);
    if (!ranges) return fail(ranges.error());
    if (ranges.value().text) {
      out.set_text(std::string(kLayerRanges), std::move(*ranges.value().text));
      if (!ranges.value().dropped.empty())
        warnings.push_back("height range options not supported by the target were dropped: " +
                           join_keys(ranges.value().dropped));
      if (ranges.value().outside > 0)
        warnings.push_back(outside_message(ranges.value().outside, "height range modifiers", limits));
    } else {
      warnings.push_back("height range modifiers are malformed and were dropped");
    }
  }

  if (const std::string* text = find_entry(source, kBrimEars)) {
    if (valid_brim_ears(*text)) out.set_text(std::string(kBrimEars), *text);
    else warnings.push_back("brim ear points are malformed and were dropped");
  }

  if (const std::string* text = find_entry(source, kCutInformation)) {
    if (valid_cut_information(*text)) out.set_text(std::string(kCutInformation), *text);
    else warnings.push_back("cut information is malformed and was dropped");
  }
  return {};
}

}  // namespace u1c::object_metadata
