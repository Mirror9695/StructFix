#pragma once

// StructFix self-owned terrain-atlas edge-bleed guard.
// This is the ONLY place in StructFix that hooks atlas.terrain uploads: it
// pads alpha=0 holes with the nearest visible edge colour and rebuilds the mip
// chain so structure-preview sampling never mixes in uninitialised hole RGB.
// Tile grid, UV coordinates, ImageResource structure and fluid blits are
// untouched.  Algorithm lives in AtlasEdgePad.{h,cpp} (also StructFix-owned).
//
// Future compatibility: if an external full-game atlas fix rewrites the atlas
// and global UVs so that no uninitialised holes remain, this guard can yield
// its hook and preview inset can drop to 0 without changing this module's API.

#include <cstdint>
#include <string>

namespace structfix::atlas_bleed_guard {

struct Status {
    int         paddedUploads   = 0;
    int         skippedUploads  = 0;
    uint32_t    lastWidth       = 0;
    uint32_t    lastHeight      = 0;
    uint32_t    lastLevels      = 0;
    uint32_t    lastTiles       = 0;
    uint32_t    lastFilledPx    = 0;
    uint32_t    lastUntouchedHoles = 0;
    uint64_t    lastElapsedMs   = 0;
    std::string lastError;
};

Status status();

} // namespace structfix::atlas_bleed_guard
