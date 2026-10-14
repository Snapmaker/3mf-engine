#include "base/labels.h"

#include <mutex>

#include "base/assets.h"
#include "u1c/json.hpp"
#include "util/fmt.h"
#include "util/fsio.h"

namespace u1c {

namespace {

Json& table() {
  static Json labels = [] {
    std::string text;
    if (!fsio::read_file(assets::root() + "/rules/orca_field_labels.json", text)) {
      return Json::object();  // presentational data: nothing to display when missing, no error
    }
    Json out;
    if (!fmt::parse_json_text(text, out)) return Json::object();  // BOM tolerance; a bad table leaves nothing to display
    return out;
  }();
  return labels;
}

}  // namespace

std::string display_label(const std::string& key) {
  static std::mutex m;
  std::lock_guard<std::mutex> lock(m);
  auto it = table().find(key);
  if (it == table().end() || !it->is_object()) return "";
  const Json& entry = *it;
  auto pick = [&](const char* k) -> const std::string* {
    auto f = entry.find(k);
    if (f != entry.end() && f->is_string() && !f->get_ref<const std::string&>().empty())
      return &f->get_ref<const std::string&>();
    return nullptr;
  };
  if (const std::string* en = pick("en")) return *en;
  if (const std::string* zh = pick("zh")) return *zh;
  return "";
}

}  // namespace u1c
