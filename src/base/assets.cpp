#include "base/assets.h"

#include <atomic>
#include <clocale>
#include <mutex>

#include "u1c/error.hpp"
#include "u1c/version.hpp"

#ifndef U1C_VERSION_STRING
#define U1C_VERSION_STRING "0.0.0-dev"
#endif

namespace u1c {

std::string version() { return U1C_VERSION_STRING; }

// 公开 init（u1c/u1c.hpp 伞头门面）置于 assets 侧与 version 同层：只设资产根、
// 不依赖会话——单功能裁剪构建（无 engine 层）时宿主仍可链接。
void init(const std::string& asset_root, const std::string& presets_dir) {
  // 数字格式化全走 snprintf("%g"/"%.3f")：宿主环境 LC_NUMERIC 若为逗号小数点
  // （如 de_DE）会产出非法数值字面量——init 处钉死 C
  std::setlocale(LC_NUMERIC, "C");
  assets::init(asset_root, presets_dir);
}

namespace assets {

namespace {
std::mutex g_mu;
std::string g_root;
std::string g_presets_dir;  // 空 = 缺省 <root>/presets/snapmaker；须绝对路径
std::atomic<std::uint64_t> g_gen{0};  // 快照世代（同值重 init 不递增）
}  // namespace

// 绝对路径判定：盘符 / UNC / posix 根（跨平台手写，免 std::filesystem 差异）
bool is_absolute_path(const std::string& p) {
  if (p.empty()) return false;
  if (p[0] == '/' || p[0] == '\\') return true;
  return p.size() >= 2 && p[1] == ':' &&
         ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z'));
}

void init(const std::string& asset_root, const std::string& presets_dir) {
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_root != asset_root || g_presets_dir != presets_dir) g_gen.fetch_add(1);
  g_root = asset_root;
  g_presets_dir = presets_dir;
}

std::uint64_t generation() { return g_gen.load(); }

const std::string& root() {
  // 无锁快路径 + 加锁复查（init 只在进程早期调用）
  if (g_root.empty()) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_root.empty()) {
      throw Error(ErrKind::Init,
                  "u1c 未初始化：请先调用 u1c::init(asset_root)（Python 侧为 u1cext.init(仓库根)）");
    }
  }
  return g_root;
}

std::string presets_dir() {
  if (g_presets_dir.empty()) return root() + "/presets/snapmaker";
  if (!is_absolute_path(g_presets_dir))
    throw Error(ErrKind::InvalidArgument,
                "presets_dir 须为绝对路径，收到相对路径: " + g_presets_dir);
  return g_presets_dir;
}

}  // namespace assets
}  // namespace u1c
