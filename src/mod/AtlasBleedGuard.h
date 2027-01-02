#pragma once

// StructFix self-owned terrain-atlas edge-bleed guard.
// This is the ONLY place in StructFix that hooks atlas.terrain uploads: it
// pads alpha=0 holes in L0 with the nearest visible edge colour so preview
// bilinear sampling never mixes in uninitialised hole RGB. Higher mip levels,
// tile grid, UV coordinates, ImageResource structure and fluid blits are
// untouched (vanilla mip chain kept). Algorithm lives in AtlasEdgePad.{h,cpp}.
//
// Self-check contract: if the engine or an external full-game atlas fix builds
// atlas.terrain with TextureAtlas::PaddingMode=0 (engine edge-colour padding),
// this module observes that mode, yields its upload hook and lets the preview
// inset drop to 0 without changing this module's API.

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

// Monotonic counter bumped on every atlas.terrain upload observed (padded or
// skipped).  Consumers (MaxPreview UV layer choice / atlas size cache) compare
// it to detect a resource-pack or server-resource-pack atlas replacement.
uint32_t generation();
// Whether the most recent atlas.terrain upload was padded successfully.
// false before the first upload and after any skipped/failed upload -> the
// caller falls back to the span-only UV inset layer (span/256).
bool lastPadded();
// True when atlas.terrain's TextureAtlas was built with PaddingMode=0
// (engine-supplied padded atlas, e.g. by AtlasPad). Our upload hook yields
// and the preview UV inset drops to 0 when this is true.
bool enginePaddedAtlas();

} // namespace structfix::atlas_bleed_guard
