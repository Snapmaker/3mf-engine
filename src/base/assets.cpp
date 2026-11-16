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

// The public init (u1c/u1c.hpp umbrella-header facade) sits on the assets
// side at the same layer as version: it only sets the asset root and has no
// session dependency — hosts can still link in single-feature trimmed builds
// (without the engine layer).
void init(const std::string& asset_root, const std::string& presets_dir) {
  // All number formatting goes through snprintf("%g"/"%.3f"): if the host
  // environment's LC_NUMERIC uses a comma decimal separator (e.g. de_DE) the
  // output would be illegal numeric literals — pin it to C at init
  std::setlocale(LC_NUMERIC, "C");
  assets::init(asset_root, presets_dir);
}

namespace assets {

namespace {
std::mutex g_mu;
std::string g_root;
std::string g_presets_dir;  // empty = default <root>/presets/snapmaker; must be absolute
std::atomic<std::uint64_t> g_gen{0};  // snapshot generation (re-init with same values does not increment)
}  // namespace

// Absolute-path check: drive letter / UNC / posix root (hand-written for
// portability, avoiding std::filesystem differences)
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

Result<std::string> root() {
  // Lock-free fast path + locked re-check (init is only called early in the process)
  if (g_root.empty()) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_root.empty()) {
      return fail(u1c::ErrorCode::NotInitialized,
                  "u1c not initialized: call u1c::init(asset_root) first (Python side: u1cext.init(repo root))");
    }
  }
  return g_root;
}

Result<std::string> presets_dir() {
  if (g_presets_dir.empty()) {
    auto path = root();
    if (!path) {
      return fail(path.error());
    }
    return path.value() + "/presets/snapmaker";
  }
  if (!is_absolute_path(g_presets_dir)) {
    return fail(u1c::ErrorCode::InvalidAssetConfiguration,
                "presets_dir must be an absolute path, got a relative path: " + g_presets_dir);
  }
  return g_presets_dir;
}

}  // namespace assets
}  // namespace u1c
