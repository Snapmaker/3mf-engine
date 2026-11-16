// u1c umbrella header — asset-side entry points (u1c::init/version): the asset contract
// shared by the two conversion features (STL assembly / 3MF migration, see
// converters.hpp; session engine in engine.hpp). Only this header +
// error.hpp/json.hpp/result.hpp depend on no feature layer — always includable under
// single-feature configurations.
#pragma once

#include <string>

#include "u1c/result.hpp"
#include "u1c/version.hpp"

namespace u1c {

// Initialize the asset root (repo root: containing rules/ presets/ template/) and the
// preset snapshot directory. Empty presets_dir = default <asset_root>/presets/snapmaker;
// non-empty must be an absolute path (the parent of machine/filament/process; a relative
// path fails with ErrorCode::InvalidAssetConfiguration on first load). Idempotent; must be called
// before any other call (preset snapshots are lazily loaded then cached; re-pointing
// does not reload). Static initialization does no IO — missing assets are reported as
// ErrKind::Init on first use.
void init(const std::string& asset_root, const std::string& presets_dir = "");

}  // namespace u1c
