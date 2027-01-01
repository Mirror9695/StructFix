#pragma once

// StructFix's self-contained terrain-atlas edge-bleed padding core.
// Pure RGBA8 pixel algorithm: no LeviLamina, no global state, no other mod.
//
// Input/output layout is straight 8-bit RGBA (R8G8B8A8_UNORM), top-down rows.
// Tile rectangles and UV coordinates are NEVER changed: only pixels outside
// valid tiles (the 16px alpha=0 holes left by Bedrock 26.30) are filled with
// the nearest visible edge color, then the full mip chain is rebuilt from that
// padded L0. This protects structure-preview sampling from uninitialised hole
// RGB leaking in through bilinear and mip filtering.

#include <cstdint>
#include <vector>

namespace structfix::atlas_edge_pad {

struct Image {
    uint32_t            width  = 0;
    uint32_t            height = 0;
    std::vector<uint8_t> rgba; // width * height * 4, RGBA8

    bool empty() const { return width == 0 || height == 0 || rgba.empty(); }
};

struct Rect {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t w = 0;
    uint32_t h = 0;
};

struct Options {
    // Tile grid pitch in pixels. Bedrock 26.30 terrain atlas uses 16x16 tiles
    // aligned to a 16px grid, with a minimum positive gap of 16px.
    uint32_t tileSize = 16;

    // Maximum Euclidean-ish spread of edge bleed into holes (in L0 pixels).
    // Measured hole width is 16px and the largest mip footprint is 8x8 (L3);
    // 24 leaves margin for sparse/transparent tile edges whose nearest visible
    // pixel sits several pixels inside the tile. Holes farther away stay untouched.
    int maxSpreadPx = 24;

    // Number of mip levels to rebuild, including L0. 4 matches terrain_texture.json.
    uint32_t mipLevels = 4;

    // Coverage-preserving mip alpha: each coarse texel takes the MAX alpha of
    // its footprint (and alpha-weighted RGB) instead of box-averaged alpha.
    // Alpha-test cutouts with sparse opaque pixels (redstone dust/wire ~79-92%
    // transparent, torches ~90%) would otherwise fall below the alpha-test
    // threshold at coarse mips and vanish at grazing preview angles, where the
    // 2D terrain atlas is sampled instead of the world's per-tile arrays.
    bool preserveCutoutAlpha = true;

    // Soften only the final (coarsest) mip level by blending its full-footprint
    // box average with the previous level's texel detail (0 = pure box average,
    // 1 = full previous-level detail). An orthographic preview has constant UV
    // derivatives across a quad and no L4 fallback, so reaching L3 is a hard
    // whole-face lod cliff; retaining ~60% of L2 detail pushes that cliff back
    // and halves the visual jump. L0..L2, UVs and tile layout stay untouched.
    float coarseMipDetail = 0.6f;

    // Explicit valid tile rectangles. When empty, tiles are detected from the
    // 16px grid: any cell containing a pixel with alpha >= alphaMin is valid.
    // Explicit rects are preferred in-game because they never misclassify a
    // fully transparent source texture as a hole.
    std::vector<Rect> tileRects;

    uint8_t alphaMin = 1;
};

struct Stats {
    uint32_t totalPixels        = 0;
    uint32_t validPixels        = 0;
    uint32_t holePixels         = 0;
    uint32_t filledPixels       = 0;
    uint32_t untouchedHolePixels = 0;
    int      maxFilledDistance  = 0; // chamfer distance (3 per orthogonal px)
    uint32_t mipLevelsBuilt     = 0;
    uint64_t elapsedMs          = 0;
};

struct Result {
    Image              l0;   // padded L0, identical to source inside valid tiles
    std::vector<Image> mips; // mips[0] == l0, mips[k] is 2^k downsampled
    Stats              stats;
};

// Detect valid tiles on a fixed grid: a cell is valid if any pixel in it has
// alpha >= alphaMin. Returns tileSize x tileSize rectangles.
std::vector<Rect> detectTiles(Image const& source, uint32_t tileSize = 16, uint8_t alphaMin = 1);

// Build a byte-exact occupancy mask (1 = valid tile pixel, 0 = hole).
std::vector<uint8_t> buildTileMask(Image const& source, Options const& opts);

// Fill holes with nearest visible edge color (Chamfer 3/4 multi-source Dijkstra
// with bucket queue), then rebuild the mip chain with direct 2^k box averaging.
// With opts.preserveCutoutAlpha (default), mips keep coverage-preserving alpha.
// Throws std::invalid_argument on malformed input.
Result padAtlas(Image const& source, Options const& opts = {});

// Direct 2^level x 2^level box downsample from an L0 image. Avoids cascaded
// integer rounding so every rebuilt mip level matches the ideal tile average
// with zero error. When preserveAlpha is true, alpha is the footprint MAX and
// RGB is alpha-weighted (cutout coverage preservation).
Image downsampleLevel(Image const& l0, uint32_t level, bool preserveAlpha = false);

} // namespace structfix::atlas_edge_pad
