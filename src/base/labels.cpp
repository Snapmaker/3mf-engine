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
      return Json::object();  // 展示性数据：缺失即无名可显，不报错
    }
    Json out;
    if (!fmt::parse_json_text(text, out)) return Json::object();  // BOM 容错，坏表无名可显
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
  if (const std::string* zh = pick("zh")) return *zh;
  if (const std::string* en = pick("en")) return *en;
  return "";
}

}  // namespace u1c
