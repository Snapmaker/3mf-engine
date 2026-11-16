#include "components/preset_reader/override_fields.h"

#include <map>

#include "base/assets.h"
#include "u1c/error.hpp"
#include "u1c/json.hpp"
#include "util/fmt.h"
#include "util/fsio.h"
#include "util/text.h"

namespace u1c {

namespace {

struct Table {
  std::map<std::string, OverrideField> fields;  // key order deterministic (table written with sort_keys)
};

Result<Table> load_table() {
  auto root = assets::root();
  if (!root) {
    return fail(root.error());
  }
  const std::string p = root.value() + "/rules/orca_override_fields.json";
  std::string text;
  if (!fsio::read_file(p, text)) {
    return fail(fsio::exists(p) ? ErrorCode::RequiredAssetReadFailed : ErrorCode::RequiredAssetMissing,
                "unable to read override fields table: " + text::py_path_str(p));
  }
  Json raw;
  // BOM-tolerant parsing (same policy as the preset reader): a regenerated JSON with utf-8-sig must not be rejected wholesale
  if (!fmt::parse_json_text(text, raw)) {
    return fail(u1c::ErrorCode::RequiredAssetInvalid,
                "override fields table is not valid JSON: " + text::py_path_str(p));
  }
  if (!raw.is_object()) {
    return fail(u1c::ErrorCode::RequiredAssetInvalid,
                "override fields table must be a JSON object: " + text::py_path_str(p));
  }

  Table t;
  for (auto it = raw.begin(); it != raw.end(); ++it) {
    if (it.key() == "meta" || !it->is_object()) continue;
    OverrideField f;
    if (it->contains("min") && it->at("min").is_number()) {
      f.min = it->at("min").get<double>();
    }
    if (it->contains("max") && it->at("max").is_number()) {
      f.max = it->at("max").get<double>();
    }
    if (const Json* ty = it->contains("type") ? &it->at("type") : nullptr; ty && ty->is_string())
      f.type = ty->get_ref<const std::string&>();
    if (const Json* u = it->contains("unit") ? &it->at("unit") : nullptr; u && u->is_string())
      f.unit = u->get_ref<const std::string&>();
    if (const Json* ev = it->contains("enum_values") ? &it->at("enum_values") : nullptr;
        ev && ev->is_array())
      for (const Json& v : *ev)
        if (v.is_string()) f.enum_values.push_back(v.get_ref<const std::string&>());
    if (const Json* r = it->contains("role") ? &it->at("role") : nullptr;
        r && r->is_string())
      f.role = r->get_ref<const std::string&>();
    if (const Json* fv = it->contains("flow_variant") ? &it->at("flow_variant") : nullptr;
        fv && fv->is_string())
      f.flow_variant = fv->get_ref<const std::string&>();
    t.fields[it.key()] = std::move(f);
  }
  // meta.key_count guards against truncation (the generator writes the key count; a mismatch = corrupted file/version mismatch)
  const Json* meta = raw.contains("meta") && raw.at("meta").is_object() ? &raw.at("meta") : nullptr;
  if (meta && meta->contains("key_count") && (*meta)["key_count"].is_number_integer()) {
    long long expect = (*meta)["key_count"].get<long long>();
    if (expect != static_cast<long long>(t.fields.size())) {
      return fail(u1c::ErrorCode::RequiredAssetInvalid,
                  "override fields table truncated (meta.key_count " + std::to_string(expect) +
                      " != " + std::to_string(t.fields.size()) + " entries): " + text::py_path_str(p));
    }
  }
  return t;
}

const Result<Table>& table() {
  static const Result<Table> t = load_table();  // static local: thread-safe, built once
  return t;
}

}  // namespace

Result<std::optional<OverrideField>> override_field(const std::string& key) {
  const Result<Table>& r = table();
  if (!r) return fail(r.error());
  auto it = r.value().fields.find(key);
  if (it == r.value().fields.end()) return std::optional<OverrideField>{};
  return std::optional<OverrideField>{it->second};
}

bool is_process_flow_variant(const std::string& key) {
  const Result<Table>& r = table();
  if (!r) return false;
  auto it = r.value().fields.find(key);
  return it != r.value().fields.end() && it->second.flow_variant == "process";
}

}  // namespace u1c
