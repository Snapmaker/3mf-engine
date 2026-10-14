// 资产根与懒装载缓存（internal）。
#pragma once

#include <cstdint>
#include <string>

namespace u1c::assets {

// 记录仓库根（含 rules/ presets/ template/）与预设快照目录。幂等；不做
// 任何 IO；须先于首次预设装载（preset_reader 静态缓存一次构建）。
void init(const std::string& asset_root, const std::string& presets_dir);

// 取资产根；未初始化抛 Error(Init)
const std::string& root();

// 取预设快照目录（machine/filament/process 的父目录）；init 未给 →
// <root>/presets/snapmaker。给了须为绝对路径（相对 → 首次装载抛
// Error(InvalidArgument)）；未初始化抛 Error(Init)
std::string presets_dir();

// 快照世代号：init 重指（root/presets_dir 任一变化）时 +1——preset_reader
// 各静态表据此检测失效并重建（否则换根后静默沿用旧快照）
std::uint64_t generation();

}  // namespace u1c::assets
