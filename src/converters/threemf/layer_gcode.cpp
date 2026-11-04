#include "converters/threemf/layer_gcode.h"

#include <algorithm>
#include <cstring>
#include <string_view>

#include "pugixml.hpp"

namespace u1c::layer_gcode {

namespace {

constexpr std::string_view kEntry = "Metadata/custom_gcode_per_layer.xml";

// Custom G-code item types of the Orca project format.
constexpr const char* kTypeTemplate = "3";
constexpr const char* kTypeCustom = "4";

bool iequals_ascii(std::string_view a, std::string_view b) {
  auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return a.size() == b.size() &&
         std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return lower(x) == lower(y); });
}

/** @return Number of layer items with the given type; 0 on unparsable XML. */
int count_items(const pugi::xml_document& doc, const char* type) {
  int count = 0;
  for (pugi::xml_node plate : doc.document_element().children("plate"))
    for (pugi::xml_node layer : plate.children("layer"))
      count += std::strcmp(layer.attribute("type").value(), type) == 0;
  return count;
}

}  // namespace

void carry(const ThreemfDoc& source, ThreemfDoc& out, std::vector<std::string>& warnings) {
  auto entry = std::find_if(source.entries.begin(), source.entries.end(),
                            [](const auto& item) { return iequals_ascii(item.first, kEntry); });
  if (entry == source.entries.end()) return;
  out.set_text(std::string(kEntry), entry->second);

  pugi::xml_document doc;
  if (!doc.load_buffer(entry->second.data(), entry->second.size())) return;
  if (int items = count_items(doc, kTypeTemplate); items > 0)
    warnings.push_back(std::to_string(items) +
                       " per-layer template G-code entries now run the U1 template G-code; please review");
  if (int items = count_items(doc, kTypeCustom); items > 0)
    warnings.push_back(std::to_string(items) +
                       " per-layer custom G-code entries were written for the source printer; please review");
}

}  // namespace u1c::layer_gcode
