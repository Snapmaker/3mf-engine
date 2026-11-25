#include "converters/threemf/project_carry.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <set>
#include <string_view>

#include "components/config_modifier/config_modifier.h"
#include "components/preset_reader/override_fields.h"
#include "converters/threemf/mixed_filament.h"
#include "pugixml.hpp"
#include "util/fmt.h"

namespace u1c::project_carry {

namespace {

// ---- Per-object files --------------------------------------------------------------------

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

bool entry_name_equals(std::string_view entry, std::string_view name) {
  auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::equal(entry.begin(), entry.end(), name.begin(), name.end(),
                    [&](char x, char y) { return lower(x) == lower(y); });
}

const std::string* find_entry(const ThreemfDoc& doc, std::string_view name) {
  for (const auto& [entry, data] : doc.entries) {
    if (entry_name_equals(entry, name)) {
      return &data;
    }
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
bool valid_cut_information(std::string_view source) {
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

/** @return The mapped filament selector, preserving default or unknown numbers. */
std::string remap_range_filament(const std::string& value, const std::vector<int>& source_numbers) {
  std::string_view selector = trim(value);
  if (!selector.empty() && selector.front() == '+') {
    selector.remove_prefix(1);
  }
  if (selector.empty()) {
    return value;
  }
  long long number = 0;
  const char* end = selector.data() + selector.size();
  const auto parsed = std::from_chars(selector.data(), end, number);
  if (parsed.ec == std::errc{} && parsed.ptr == end) {
    if (auto mapped = cmod::mapped_filament_number(number, source_numbers)) {
      return std::to_string(*mapped);
    }
  }
  return value;
}

/** @return The option value for the target; nullopt drops the option. */
Result<std::optional<std::string>> translate_option(std::string& key, const std::string& value,
                                                    const CarryContext& context) {
  if (auto alias = context.rules.aliases.find(key); alias != context.rules.aliases.end() && alias->is_string())
    key = alias->get<std::string>();

  if (key == "extruder") {
    return std::make_optional(remap_range_filament(value, context.source_numbers));
  }

  auto field = override_field(key);
  if (!field) return fail(field.error());
  if (!field.value() || !field.value()->role.empty()) return std::optional<std::string>();
  if (cmod::is_feature_filament_key(key)) {
    return std::make_optional(remap_range_filament(value, context.source_numbers));
  }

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
Result<RangesResult> filter_ranges(std::string_view source, const CarryContext& context, const LayerLimits& limits) {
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
    result.text = std::string(source);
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

// ---- Per-layer G-code --------------------------------------------------------------------

constexpr std::string_view kLayerGcode = "Metadata/custom_gcode_per_layer.xml";

// Custom G-code item types of the Orca project format.
constexpr const char* kTypeTemplate = "3";
constexpr const char* kTypeCustom = "4";

/** @brief Cuts plate blocks by text span, so kept entries stay byte-identical. */
std::string drop_stale_plates(std::string_view xml, const std::set<std::string>& plate_ids, int& stale_items) {
  constexpr std::string_view kOpen = "<plate", kClose = "</plate>", kInfo = "<plate_info", kId = "id=\"";
  if (plate_ids.empty()) {
    return std::string(xml);
  }
  std::string kept;
  size_t copied = 0;
  size_t pos = 0;
  while ((pos = xml.find(kOpen, pos)) != std::string::npos) {
    const size_t after = pos + kOpen.size();
    if (after < xml.size() && xml[after] == '_') {
      pos = after;
      continue;
    }
    const size_t close = xml.find(kClose, after);
    if (close == std::string::npos) break;
    const size_t end = close + kClose.size();
    const std::string_view block = std::string_view(xml).substr(pos, end - pos);
    pos = end;

    const size_t info = block.find(kInfo);
    const size_t id = info == std::string_view::npos ? info : block.find(kId, info);
    const size_t quote = id == std::string_view::npos ? id : block.find('"', id + kId.size());
    if (quote == std::string_view::npos) continue;
    const std::string_view value = block.substr(id + kId.size(), quote - id - kId.size());
    if (plate_ids.count(std::string(trim(value)))) continue;

    for (size_t at = block.find("<layer"); at != std::string_view::npos; at = block.find("<layer", at + 1)) ++stale_items;
    kept.append(xml.substr(copied, end - block.size() - copied));
    copied = end;
    while (copied < xml.size() && (xml[copied] == '\n' || xml[copied] == '\r')) ++copied;
    pos = copied;
  }
  kept.append(xml.substr(copied));
  return kept;
}

/** @return Number of layer items with the given type; 0 on unparsable XML. */
int count_items(const pugi::xml_document& doc, const char* type) {
  int count = 0;
  for (pugi::xml_node plate : doc.document_element().children("plate"))
    for (pugi::xml_node layer : plate.children("layer"))
      count += std::strcmp(layer.attribute("type").value(), type) == 0;
  return count;
}

/** @return The carried layer G-code, or no entry when no layer commands remain. */
std::optional<std::string> filter_layer_gcode(std::string_view text, const std::set<std::string>& plate_ids,
                                              std::vector<std::string>& warnings) {
  int stale_items = 0;
  std::string carried = drop_stale_plates(text, plate_ids, stale_items);
  if (stale_items > 0) {
    warnings.push_back(std::to_string(stale_items) +
                       " per-layer entries on plates the project no longer has were dropped");
  }
  if (carried.find("<layer") == std::string::npos) {
    return std::nullopt;
  }

  pugi::xml_document doc;
  if (doc.load_buffer(carried.data(), carried.size())) {
    if (int items = count_items(doc, kTypeTemplate); items > 0) {
      warnings.push_back(std::to_string(items) +
                         " per-layer template G-code entries now run the U1 template G-code; please review");
    }
    if (int items = count_items(doc, kTypeCustom); items > 0) {
      warnings.push_back(std::to_string(items) +
                         " per-layer custom G-code entries were written for the source printer; please review");
    }
  }
  return carried;
}

conv::EntryEdit metadata_edit(std::string_view source, std::optional<std::string> output,
                              std::vector<std::string> warnings) {
  if (!output) {
    return {conv::EntryOperation::Remove, {}, std::move(warnings)};
  }
  if (source == *output) {
    return {conv::EntryOperation::Keep, {}, std::move(warnings)};
  }
  return {conv::EntryOperation::Replace, std::move(*output), std::move(warnings)};
}

Result<conv::EntryEdit> convert_object_file(conv::EntryView source, const CarryContext& context) {
  const LayerLimits limits{first_number(context.target_cfg, "min_layer_height"),
                           first_number(context.target_cfg, "max_layer_height")};
  std::vector<std::string> warnings;
  if (entry_name_equals(source.path, kLayerHeights)) {
    auto outside = check_layer_heights(source.bytes, limits);
    if (!outside) {
      return conv::EntryEdit{
          conv::EntryOperation::Remove, {}, {"variable layer height profile is malformed and was dropped"}};
    }
    if (*outside > 0) {
      warnings.push_back(outside_message(*outside, "the variable layer height profile", limits));
    }
  } else if (entry_name_equals(source.path, kLayerRanges)) {
    auto ranges = filter_ranges(source.bytes, context, limits);
    if (!ranges) {
      return fail(ranges.error());
    }
    if (!ranges.value().text) {
      return conv::EntryEdit{
          conv::EntryOperation::Remove, {}, {"height range modifiers are malformed and were dropped"}};
    }
    if (!ranges.value().dropped.empty()) {
      warnings.push_back("height range options not supported by the target were dropped: " +
                         join_keys(ranges.value().dropped));
    }
    if (ranges.value().outside > 0) {
      warnings.push_back(outside_message(ranges.value().outside, "height range modifiers", limits));
    }
    return metadata_edit(source.bytes, std::move(ranges.value().text), std::move(warnings));
  } else if (entry_name_equals(source.path, kBrimEars) && !valid_brim_ears(source.bytes)) {
    return conv::EntryEdit{conv::EntryOperation::Remove, {}, {"brim ear points are malformed and were dropped"}};
  } else if (entry_name_equals(source.path, kCutInformation) && !valid_cut_information(source.bytes)) {
    return conv::EntryEdit{conv::EntryOperation::Remove, {}, {"cut information is malformed and was dropped"}};
  }
  return conv::EntryEdit{conv::EntryOperation::Keep, {}, std::move(warnings)};
}

// ---- Application -------------------------------------------------------------------------

constexpr std::string_view kFallbackApplication = "Snapmaker_Orca-2.4.0";
constexpr std::string_view kCloseTag = "</metadata>";

struct ApplicationSpan {
  size_t tag_begin = 0;
  size_t tag_end = 0;       // one past '>' of the start tag
  size_t element_end = 0;   // one past the close tag, or tag_end when self-closing
  std::string value;
};

struct ModelHeader {
  std::optional<size_t> root_end;  // one past '>' of the root start tag; nullopt when absent or self-closing
  std::optional<ApplicationSpan> application;
};

bool is_recognised(std::string_view value) {
  return value.substr(0, 12) == "BambuStudio-" || value.substr(0, 15) == "Snapmaker_Orca-";
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/** @return Position of the tag's closing '>', skipping quoted attribute values. */
size_t tag_close(std::string_view xml, size_t pos) {
  char quote = '\0';
  for (; pos < xml.size(); ++pos) {
    const char c = xml[pos];
    if (quote != '\0') {
      if (c == quote) quote = '\0';
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '>') {
      return pos;
    }
  }
  return std::string_view::npos;
}

/** @return True when the tag's attributes hold name="Application" in either quote style. */
bool names_application(std::string_view attributes) {
  for (std::string_view pattern : {std::string_view("name=\"Application\""), std::string_view("name='Application'")}) {
    size_t pos = attributes.find(pattern);
    if (pos != std::string_view::npos && pos > 0 && is_space(attributes[pos - 1])) return true;
  }
  return false;
}

/** @brief Scans start tags up to resources, so meshes are never walked. */
ModelHeader scan_header(std::string_view xml) {
  ModelHeader header;
  bool root_seen = false;
  size_t pos = 0;
  while ((pos = xml.find('<', pos)) != std::string_view::npos) {
    if (xml.compare(pos, 4, "<!--") == 0) {
      pos = xml.find("-->", pos + 4);
      if (pos == std::string_view::npos) break;
      continue;
    }
    if (xml.compare(pos, 2, "<?") == 0 || xml.compare(pos, 2, "<!") == 0 || xml.compare(pos, 2, "</") == 0) {
      ++pos;
      continue;
    }
    const size_t name_begin = pos + 1;
    size_t name_end = name_begin;
    while (name_end < xml.size() && !is_space(xml[name_end]) && xml[name_end] != '/' && xml[name_end] != '>') ++name_end;
    std::string_view name = xml.substr(name_begin, name_end - name_begin);
    if (size_t colon = name.rfind(':'); colon != std::string_view::npos) name.remove_prefix(colon + 1);
    const size_t close = tag_close(xml, name_end);
    if (close == std::string_view::npos) break;
    const bool self_closing = xml[close - 1] == '/';

    if (!root_seen) {
      root_seen = true;
      if (!self_closing) header.root_end = close + 1;
    } else if (name == "resources" || name == "build") {
      break;
    } else if (name == "metadata" && names_application(xml.substr(name_end, close - name_end))) {
      ApplicationSpan span;
      span.tag_begin = pos;
      span.tag_end = close + 1;
      span.element_end = close + 1;
      if (!self_closing) {
        const size_t end = xml.find(kCloseTag, close + 1);
        if (end == std::string_view::npos) break;
        span.value = std::string(xml.substr(close + 1, end - close - 1));
        span.element_end = end + kCloseTag.size();
      }
      header.application = std::move(span);
      break;
    }
    pos = close + 1;
  }
  return header;
}

std::string target_application(const ThreemfDoc& template_doc) {
  if (const std::string* model = template_doc.get_text(MODEL)) {
    ModelHeader header = scan_header(*model);
    if (header.application && is_recognised(header.application->value)) return header.application->value;
  }
  return std::string(kFallbackApplication);
}

}  // namespace

std::set<std::string> project_plate_ids(std::string_view model_settings) {
  std::set<std::string> ids;
  pugi::xml_document doc;
  if (model_settings.empty() || !doc.load_buffer(model_settings.data(), model_settings.size())) {
    return ids;
  }
  for (pugi::xml_node plate : doc.document_element().children("plate")) {
    for (pugi::xml_node metadata : plate.children("metadata")) {
      if (std::strcmp(metadata.attribute("key").value(), "plater_id") == 0) {
        ids.insert(std::string(trim(metadata.attribute("value").value())));
      }
    }
  }
  return ids;
}

Result<conv::EntryEdit> convert_project_metadata(conv::EntryView source, const CarryContext& context,
                                                 const std::set<std::string>& plate_ids, const mixed::Plan& mix_plan) {
  if (!entry_name_equals(source.path, kLayerGcode)) {
    return convert_object_file(source, context);
  }
  std::vector<std::string> warnings;
  auto carried = filter_layer_gcode(source.bytes, plate_ids, warnings);
  if (carried && !mixed::remap_layer_gcode(*carried, mix_plan)) {
    warnings.push_back("could not remap layer filament numbers in " + std::string(kLayerGcode));
  }
  return metadata_edit(source.bytes, std::move(carried), std::move(warnings));
}

void carry_layer_gcode(const ThreemfDoc& source, ThreemfDoc& out, std::vector<std::string>& warnings) {
  const auto* text = find_entry(source, kLayerGcode);
  if (!text) {
    return;
  }
  const auto* settings = find_entry(source, MODEL_SETTINGS);
  const auto ids = project_plate_ids(settings ? std::string_view(*settings) : std::string_view{});
  if (auto carried = filter_layer_gcode(*text, ids, warnings)) {
    out.set_text(std::string(kLayerGcode), std::move(*carried));
  }
}

Result<void> carry_object_files(const ThreemfDoc& source, ThreemfDoc& out, const CarryContext& context,
                                std::vector<std::string>& warnings) {
  for (auto path : {kLayerHeights, kLayerRanges, kBrimEars, kCutInformation}) {
    const auto* text = find_entry(source, path);
    if (!text) {
      continue;
    }
    auto converted = convert_object_file({path, *text}, context);
    if (!converted) {
      return fail(converted.error());
    }
    auto& edit = converted.value();
    if (edit.operation == conv::EntryOperation::Keep) {
      out.set_text(std::string(path), *text);
    } else if (edit.operation == conv::EntryOperation::Replace) {
      out.set_text(std::string(path), std::move(edit.bytes));
    }
    warnings.insert(warnings.end(), std::make_move_iterator(edit.warnings.begin()),
                    std::make_move_iterator(edit.warnings.end()));
  }
  return {};
}

std::optional<ApplicationChange> normalize_application(ThreemfDoc& doc, const ThreemfDoc& template_doc) {
  for (auto& [path, bytes] : doc.entries) {
    if (path == MODEL) {
      return normalize_application(bytes, template_doc);
    }
  }
  return std::nullopt;
}

std::optional<ApplicationChange> normalize_application(std::string& model, const ThreemfDoc& template_doc) {
  ModelHeader header = scan_header(model);
  if (header.application && is_recognised(header.application->value)) return std::nullopt;
  if (!header.application && !header.root_end) return std::nullopt;

  const std::string target = target_application(template_doc);
  const std::string element = "<metadata name=\"Application\">" + target + "</metadata>";
  ApplicationChange change;
  change.to = target;
  if (header.application) {
    change.from = header.application->value;
    model.replace(header.application->tag_begin, header.application->element_end - header.application->tag_begin,
                  element);
  } else {
    model.insert(*header.root_end, element);
  }
  return change;
}

std::string normalized_application(std::string_view model, const ThreemfDoc& template_doc) {
  const auto header = scan_header(model);
  if (header.application && is_recognised(header.application->value)) {
    return header.application->value;
  }
  return target_application(template_doc);
}

}  // namespace u1c::project_carry
