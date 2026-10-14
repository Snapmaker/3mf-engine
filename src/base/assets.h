// Asset root and lazy-loading cache (internal).
#pragma once

#include <cstdint>
#include <string>

namespace u1c::assets {

// Records the repo root (containing rules/ presets/ template/) and the preset
// snapshot directory. Idempotent; performs no IO; must run before the first
// preset loading (preset_reader builds its static cache once).
void init(const std::string& asset_root, const std::string& presets_dir);

// Returns the asset root; throws Error(Init) if not initialized
const std::string& root();

// Returns the preset snapshot directory (parent of machine/filament/process);
// when not given to init → <root>/presets/snapmaker. When given it must be
// absolute (relative → throws Error(InvalidArgument) on first loading);
// throws Error(Init) if not initialized
std::string presets_dir();

// Snapshot generation number: +1 whenever init re-points (either root or
// presets_dir changes) — preset_reader's static tables use it to detect
// staleness and rebuild (otherwise they silently keep the old snapshot after
// a root change)
std::uint64_t generation();

}  // namespace u1c::assets
