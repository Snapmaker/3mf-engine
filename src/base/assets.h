// Asset root and lazy-loading cache (internal).
#pragma once

#include <cstdint>
#include <string>

#include "u1c/result.hpp"

namespace u1c::assets {

// Records the repo root (containing rules/ presets/ template/) and the preset
// snapshot directory. Idempotent; performs no IO; must run before the first
// preset loading (preset_reader builds its static cache once).
void init(const std::string& asset_root, const std::string& presets_dir);

// Returns the asset root; returns an Init failure if not initialized
Result<std::string> root();

// Returns the preset snapshot directory (parent of machine/filament/process);
// when not given to init → <root>/presets/snapmaker. When given it must be
// absolute (relative → returns InvalidArgument on first loading);
// returns an Init failure if not initialized
Result<std::string> presets_dir();

// Snapshot generation number: +1 whenever init re-points (either root or
// presets_dir changes) — preset_reader's static tables use it to detect
// staleness and rebuild (otherwise they silently keep the old snapshot after
// a root change)
std::uint64_t generation();

}  // namespace u1c::assets
