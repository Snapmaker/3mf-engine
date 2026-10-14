// 3mf(zip) 全解压 → 内存条目表 → 全量重打包。
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c {

// 入口名常量
inline constexpr const char* PROJECT_SETTINGS = "Metadata/project_settings.config";
inline constexpr const char* MODEL_SETTINGS = "Metadata/model_settings.config";
inline constexpr const char* SLICE_INFO = "Metadata/slice_info.config";
inline constexpr const char* SPACE_INFO = "Metadata/space_info.json";
inline constexpr const char* MODEL = "3D/3dmodel.model";

class ThreemfDoc {
 public:
  // 目录语义的有序条目表（保插入序 = zip 内条目序）
  std::vector<std::pair<std::string, std::string>> entries;

  // 全解包读取，不校验 project_settings（通用 3MF/纯模型包读取入口；
  // 失败文案与 load 同源）。load = load_raw + 可编辑工程门槛。
  static Result<ThreemfDoc> load_raw(const std::string& path);
  static Result<ThreemfDoc> load(const std::string& path);  // 失败 → err（Threemf/Io）
  // 内存打包：3mf 档案字节流（公开交付形态 conv::ThreemfBuffer 的 data 即此物）
  Result<std::vector<uint8_t>> pack() const;  // 失败 → err（Io）
  Result<void> save(const std::string& path) const;  // pack + mkdir parents + 写文件；失败 → err（Io）

  bool has(const std::string& name) const;
  const std::string* get_text(const std::string& name) const;  // 无 → nullptr
  void set_text(std::string name, std::string data);
  void set_json(std::string name, const Json& value);          // json.dumps(indent=2)
  void remove(const std::string& name);

  Result<Json> get_json(const std::string& name) const;  // 失败 → err（Threemf）：missing / not valid JSON
};

}  // namespace u1c
