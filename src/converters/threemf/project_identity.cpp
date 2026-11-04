#include "converters/threemf/project_identity.h"

#include <string_view>

namespace u1c::identity {

namespace {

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

std::optional<ApplicationChange> normalize_application(ThreemfDoc& doc, const ThreemfDoc& template_doc) {
  const std::string* model = doc.get_text(MODEL);
  if (!model) return std::nullopt;
  ModelHeader header = scan_header(*model);
  if (header.application && is_recognised(header.application->value)) return std::nullopt;
  if (!header.application && !header.root_end) return std::nullopt;

  const std::string target = target_application(template_doc);
  const std::string element = "<metadata name=\"Application\">" + target + "</metadata>";
  std::string rewritten = *model;
  ApplicationChange change;
  change.to = target;
  if (header.application) {
    change.from = header.application->value;
    rewritten.replace(header.application->tag_begin, header.application->element_end - header.application->tag_begin,
                      element);
  } else {
    rewritten.insert(*header.root_end, element);
  }
  doc.set_text(MODEL, std::move(rewritten));
  return change;
}

}  // namespace u1c::identity
