// u1c 伞头 —— 资产面入口（u1c::init/version）：两条转换功能
//（STL 组装 / 3MF 迁移，见 converters.hpp；会话引擎见 engine.hpp）共享的
// 资产契约。仅此 + error.hpp/json.hpp/result.hpp 不依赖任何功能层——
// 单功能配置下恒可包含。
#pragma once

#include <string>

#include "u1c/result.hpp"
#include "u1c/version.hpp"

namespace u1c {

// 初始化资产根（仓库根：含 rules/ presets/ template/）与预设快照目录。
// presets_dir 为空 = 缺省 <asset_root>/presets/snapmaker；非空须为绝对
// 路径（machine/filament/process 的父目录，相对路径在首次装载时报
// ErrKind::InvalidArgument）。幂等；须先于其他调用（预设快照懒装载后
// 缓存，改指不重读）。静态初始化不做任何 IO——资产缺失在首次使用时报
// ErrKind::Init。
void init(const std::string& asset_root, const std::string& presets_dir = "");

}  // namespace u1c
