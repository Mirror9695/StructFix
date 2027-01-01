#include "AtlasEdgePad.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace structfix::atlas_edge_pad {

namespace {

constexpr uint32_t kInfDist = 0xFFFFFFFFu;

inline uint32_t packRgba(uint8_t const* p) {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}

inline void unpackRgba(uint32_t v, uint8_t* p) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void validateImage(Image const& img) {
    if (img.width == 0 || img.height == 0) {
        throw std::invalid_argument("atlas_edge_pad: empty image");
    }
    if (img.width > 16384 || img.height > 16384) {
        throw std::invalid_argument("atlas_edge_pad: image dimensions out of range");
    }
    uint64_t const expect = static_cast<uint64_t>(img.width) * img.height * 4u;
    if (img.rgba.size() != expect) {
        throw std::invalid_argument("atlas_edge_pad: rgba size mismatch");
    }
}

} // namespace

std::vector<Rect> detectTiles(Image const& source, uint32_t tileSize, uint8_t alphaMin) {
    validateImage(source);
    if (tileSize == 0) throw std::invalid_argument("atlas_edge_pad: tileSize must be > 0");

    uint32_t const cols = source.width / tileSize;
    uint32_t const rows = source.height / tileSize;
    std::vector<Rect> out;
    for (uint32_t cy = 0; cy < rows; ++cy) {
        for (uint32_t cx = 0; cx < cols; ++cx) {
            uint32_t const bx = cx * tileSize;
            uint32_t const by = cy * tileSize;
            bool valid = false;
            for (uint32_t y = by; y < by + tileSize && !valid; ++y) {
                size_t const row = static_cast<size_t>(y) * source.width * 4u + bx * 4u;
                for (uint32_t x = 0; x < tileSize; ++x) {
                    if (source.rgba[row + x * 4u + 3] >= alphaMin) {
                        valid = true;
                        break;
                    }
                }
            }
            if (valid) out.push_back(Rect{bx, by, tileSize, tileSize});
        }
    }
    return out;
}

std::vector<uint8_t> buildTileMask(Image const& source, Options const& opts) {
    validateImage(source);
    uint32_t const w = source.width;
    uint32_t const h = source.height;
    std::vector<uint8_t> mask(static_cast<size_t>(w) * h, 0);

    if (!opts.tileRects.empty()) {
        for (Rect const& r : opts.tileRects) {
            if (r.x >= w || r.y >= h || r.w == 0 || r.h == 0) continue;
            uint32_t const x1 = std::min(w, r.x + r.w);
            uint32_t const y1 = std::min(h, r.y + r.h);
            for (uint32_t y = r.y; y < y1; ++y) {
                uint8_t* row = mask.data() + static_cast<size_t>(y) * w + r.x;
                std::fill(row, row + (x1 - r.x), uint8_t{1});
            }
        }
    } else {
        if (opts.tileSize == 0) throw std::invalid_argument("atlas_edge_pad: tileSize must be > 0");
        uint32_t const ts = opts.tileSize;
        for (uint32_t by = 0; by < h; by += ts) {
            for (uint32_t bx = 0; bx < w; bx += ts) {
                uint32_t const y1 = std::min(h, by + ts);
                uint32_t const x1 = std::min(w, bx + ts);
                bool valid = false;
                for (uint32_t y = by; y < y1 && !valid; ++y) {
                    size_t const row = static_cast<size_t>(y) * w * 4u + bx * 4u;
                    for (uint32_t x = bx; x < x1; ++x) {
                        if (source.rgba[row + (x - bx) * 4u + 3] >= opts.alphaMin) {
                            valid = true;
                            break;
                        }
                    }
                }
                if (valid) {
                    for (uint32_t y = by; y < y1; ++y) {
                        uint8_t* row = mask.data() + static_cast<size_t>(y) * w + bx;
                        std::fill(row, row + (x1 - bx), uint8_t{1});
                    }
                }
            }
        }
    }
    return mask;
}

Image downsampleLevel(Image const& l0, uint32_t level, bool preserveAlpha) {
    if (l0.empty() || level == 0) return l0;
    uint32_t const s = 1u << level;
    if (s > l0.width || s > l0.height) return Image{};
    uint32_t const w = l0.width / s;
    uint32_t const h = l0.height / s;
    Image out{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * h * 4u, 0)};
    uint64_t const count = static_cast<uint64_t>(s) * s;
    uint64_t const half  = count / 2u;
    for (uint32_t y = 0; y < h; ++y) {
        size_t const dr = static_cast<size_t>(y) * w * 4u;
        for (uint32_t x = 0; x < w; ++x) {
            size_t const doff = dr + static_cast<size_t>(x) * 4u;
            uint64_t sum[4]   = {0, 0, 0, 0};
            uint64_t wsum[3]  = {0, 0, 0};
            uint64_t wsumA    = 0;
            uint8_t  maxA     = 0;
            for (uint32_t dy = 0; dy < s; ++dy) {
                size_t const sr = static_cast<size_t>(y * s + dy) * l0.width * 4u + static_cast<size_t>(x * s) * 4u;
                for (uint32_t dx = 0; dx < s; ++dx) {
                    size_t const si = sr + static_cast<size_t>(dx) * 4u;
                    if (!preserveAlpha) {
                        sum[0] += l0.rgba[si + 0];
                        sum[1] += l0.rgba[si + 1];
                        sum[2] += l0.rgba[si + 2];
                        sum[3] += l0.rgba[si + 3];
                    } else {
                        uint32_t const a = l0.rgba[si + 3];
                        if (a != 0) {
                            wsum[0] += static_cast<uint64_t>(l0.rgba[si + 0]) * a;
                            wsum[1] += static_cast<uint64_t>(l0.rgba[si + 1]) * a;
                            wsum[2] += static_cast<uint64_t>(l0.rgba[si + 2]) * a;
                            wsumA += a;
                            if (a > maxA) maxA = static_cast<uint8_t>(a);
                        }
                    }
                }
            }
            if (preserveAlpha) {
                // Coverage-preserving alpha: a coarse texel stays visible when
                // any L0 texel in its footprint is opaque, so sparse cutouts
                // (redstone dust/torch) survive alpha-test at L2/L3 instead of
                // being diluted below the threshold and disappearing.
                out.rgba[doff + 3] = maxA;
                if (wsumA != 0) {
                    uint64_t const halfA = wsumA / 2u;
                    for (uint32_t c = 0; c < 3; ++c) {
                        out.rgba[doff + c] = static_cast<uint8_t>((wsum[c] + halfA) / wsumA);
                    }
                }
            } else {
                for (uint32_t c = 0; c < 4; ++c) {
                    out.rgba[doff + c] = static_cast<uint8_t>((sum[c] + half) / count);
                }
            }
        }
    }
    return out;
}

Result padAtlas(Image const& source, Options const& opts) {
    using Clock = std::chrono::steady_clock;
    auto const t0 = Clock::now();

    validateImage(source);
    if (opts.mipLevels == 0) throw std::invalid_argument("atlas_edge_pad: mipLevels must be > 0");
    if (opts.maxSpreadPx <= 0) throw std::invalid_argument("atlas_edge_pad: maxSpreadPx must be > 0");

    uint32_t const w = source.width;
    uint32_t const h = source.height;
    size_t const   n = static_cast<size_t>(w) * h;

    std::vector<uint8_t> const mask = buildTileMask(source, opts);
    Image padded = source;

    Stats st;
    st.totalPixels = static_cast<uint32_t>(n);
    for (uint8_t m : mask) {
        if (m) ++st.validPixels;
        else ++st.holePixels;
    }

    // Multi-source Chamfer 3/4 Dijkstra with bucket queue over the whole image.
    // Sources are visible (alpha >= alphaMin) valid-tile pixels. Propagating
    // through both tile and hole pixels lets sparse/transparent tiles (torches,
    // glass) reach their surrounding holes with the nearest visible color from
    // inside the tile, instead of copying an alpha=0 edge pixel.
    // Only hole pixels with dist <= maxD are written; tile pixels stay untouched.
    constexpr std::array<std::pair<int, int>, 8> kNeighbors{{
        {-1,  0}, {1,  0}, {0, -1}, {0,  1},
        {-1, -1}, {1, -1}, {-1, 1}, {1,  1}
    }};

    int const maxD      = opts.maxSpreadPx * 4;
    int const globalMaxD = maxD + 256; // headroom for propagation inside a tile
    std::vector<uint32_t> dist(n, kInfDist);
    std::vector<uint32_t> nearest(n, 0);
    std::vector<std::vector<uint32_t>> buckets(static_cast<size_t>(globalMaxD) + 1);

    auto idxOf = [w](uint32_t x, uint32_t y) -> uint32_t {
        return static_cast<uint32_t>(y) * w + x;
    };

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t const i = idxOf(x, y);
            if (!mask[i]) continue;
            if (source.rgba[static_cast<size_t>(i) * 4u + 3] < opts.alphaMin) continue;
            dist[i] = 0;
            nearest[i] = packRgba(source.rgba.data() + static_cast<size_t>(i) * 4u);
            buckets[0].push_back(i);
        }
    }

    for (int d = 0; d <= globalMaxD; ++d) {
        for (uint32_t cur : buckets[static_cast<size_t>(d)]) {
            if (dist[cur] != static_cast<uint32_t>(d)) continue; // stale entry
            uint32_t const cx = cur % w;
            uint32_t const cy = cur / w;
            for (auto [dx, dy] : kNeighbors) {
                int const nx = static_cast<int>(cx) + dx;
                int const ny = static_cast<int>(cy) + dy;
                if (nx < 0 || ny < 0 || nx >= static_cast<int>(w) || ny >= static_cast<int>(h)) continue;
                uint32_t const ni = idxOf(static_cast<uint32_t>(nx), static_cast<uint32_t>(ny));
                int const step = (dx != 0 && dy != 0) ? 4 : 3;
                int const nd = d + step;
                if (nd > globalMaxD || static_cast<uint32_t>(nd) >= dist[ni]) continue;
                dist[ni] = static_cast<uint32_t>(nd);
                nearest[ni] = nearest[cur];
                buckets[static_cast<size_t>(nd)].push_back(ni);
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        if (mask[i] || dist[i] > static_cast<uint32_t>(maxD)) continue;
        unpackRgba(nearest[i], padded.rgba.data() + i * 4u);
        ++st.filledPixels;
        if (static_cast<int>(dist[i]) > st.maxFilledDistance) {
            st.maxFilledDistance = static_cast<int>(dist[i]);
        }
    }
    st.untouchedHolePixels = st.holePixels - st.filledPixels;

    Result res;
    res.mips.reserve(opts.mipLevels);
    res.mips.push_back(padded);
    for (uint32_t level = 1; level < opts.mipLevels; ++level) {
        Image next = downsampleLevel(padded, level, opts.preserveCutoutAlpha);
        if (next.empty()) break;
        // Soften only the last level: blend the full 2^level average with the
        // highest-alpha texel of the matching 2x2 footprint in the previous
        // level. Cutouts keep their alpha coverage, opaque surfaces lose half
        // the L2->L3 blur jump, and the grazing-angle lod cliff moves back.
        if (level + 1 == opts.mipLevels && opts.coarseMipDetail > 0.0f && !res.mips.empty()) {
            Image const& prev = res.mips.back();
            if (prev.width == next.width * 2u && prev.height == next.height * 2u) {
                float const t = std::min(1.0f, opts.coarseMipDetail);
                for (uint32_t y = 0; y < next.height; ++y) {
                    size_t const dr = static_cast<size_t>(y) * next.width * 4u;
                    for (uint32_t x = 0; x < next.width; ++x) {
                        size_t const di = dr + static_cast<size_t>(x) * 4u;
                        size_t best = (static_cast<size_t>(y * 2u) * prev.width + x * 2u) * 4u;
                        for (uint32_t dy = 0; dy < 2u; ++dy) {
                            for (uint32_t dx = 0; dx < 2u; ++dx) {
                                size_t const si =
                                    (static_cast<size_t>(y * 2u + dy) * prev.width + x * 2u + dx) * 4u;
                                if (prev.rgba[si + 3] > prev.rgba[best + 3]) best = si;
                            }
                        }
                        for (uint32_t c = 0; c < 4u; ++c) {
                            next.rgba[di + c] = static_cast<uint8_t>(std::lround(
                                (1.0f - t) * static_cast<float>(next.rgba[di + c])
                                + t * static_cast<float>(prev.rgba[best + c])
                            ));
                        }
                    }
                }
            }
        }
        res.mips.push_back(std::move(next));
    }
    res.l0 = padded;
    st.mipLevelsBuilt = static_cast<uint32_t>(res.mips.size());
    st.elapsedMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()
    );
    res.stats = st;
    return res;
}

} // namespace structfix::atlas_edge_pad
