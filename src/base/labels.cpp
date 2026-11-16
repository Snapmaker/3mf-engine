#include "base/labels.h"

#include <mutex>
#include <optional>

#include "base/assets.h"
#include "u1c/json.hpp"
#include "util/fmt.h"
#include "util/fsio.h"

namespace u1c {

namespace {

Result<const Json*> table() {
  static std::optional<Json> labels;
  if (!labels) {
    auto root = assets::root();
    if (!root) {
      return fail(root.error());
    }
    std::string text;
    Json loaded = Json::object();
    if (fsio::read_file(root.value() + "/rules/orca_field_labels.json", text)) {
      if (!fmt::parse_json_text(text, loaded)) {
        loaded = Json::object();
      }
    }
    labels = std::move(loaded);
  }
  return &*labels;
}

}  // namespace

Result<std::string> display_label(const std::string& key) {
  static std::mutex m;
  std::lock_guard<std::mutex> lock(m);
  auto loaded = table();
  if (!loaded) {
    return fail(loaded.error());
  }
  const Json& labels = *loaded.value();
  auto it = labels.find(key);
  if (it == labels.end() || !it->is_object()) {
    return std::string();
  }
  const Json& entry = *it;
  auto pick = [&](const char* k) -> const std::string* {
    auto f = entry.find(k);
    if (f != entry.end() && f->is_string() && !f->get_ref<const std::string&>().empty())
      return &f->get_ref<const std::string&>();
    return nullptr;
  };
  if (const std::string* en = pick("en")) return *en;
  if (const std::string* zh = pick("zh")) return *zh;
  return std::string();
}

}  // namespace u1c
