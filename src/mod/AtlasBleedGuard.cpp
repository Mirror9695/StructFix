#include "AtlasBleedGuard.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "AtlasEdgePad.h"

#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"

#include "mc/client/renderer/TextureGroup.h"
#include "mc/deps/core/container/Blob.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/deps/core_graphics/ImageBuffer.h"
#include "mc/deps/core_graphics/ImageResource.h"
#include "mc/deps/core_graphics/enums/TextureFormat.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTexture.h"
#include "mc/deps/minecraft_renderer/renderer/TextureContainer.h"

namespace structfix::atlas_bleed_guard {

namespace {

constexpr char const* kTerrainAtlasKey = "atlas.terrain";

std::mutex g_statusMutex;
Status     g_status;
std::atomic<uint32_t> g_generation{0};
std::atomic<bool>     g_lastPadded{false};

ll::io::Logger& log() {
    return ll::mod::NativeMod::current()->getLogger();
}

bool isRgba8(::mce::TextureFormat fmt) {
    return fmt == ::mce::TextureFormat::R8g8b8a8Unorm || fmt == ::mce::TextureFormat::R8g8b8a8UnormSrgb;
}

// Replace the CPU mip buffers of an atlas.terrain upload with edge-bled ones.
// The tile grid and UV coordinates are untouched: only alpha=0 holes between
// tiles receive the nearest visible edge colour, and all mips are rebuilt from
// the padded L0 so bilinear/mip sampling never mixes in uninitialised hole RGB.
bool padContainer(::mce::TextureContainer& container, Status& out) {
    auto const& storage = container.mStorage;
    if (!storage || storage->getSize() == 0) {
        out.lastError = "null image resource";
        return false;
    }
    uint32_t const levels = storage->getSize();
    ::cg::ImageBuffer const* l0 = storage->getImage(0);
    if (l0 == nullptr) {
        out.lastError = "missing level 0";
        return false;
    }
    auto const& d0 = *l0->mImageDescription;
    if (!isRgba8(d0.mTextureFormat)) {
        out.lastError = "unsupported L0 format";
        return false;
    }
    uint32_t const w = d0.mWidth;
    uint32_t const h = d0.mHeight;
    uint64_t const need = static_cast<uint64_t>(w) * h * 4u;
    if (w == 0 || h == 0 || w > 4096 || h > 4096 || (w % 16) != 0 || (h % 16) != 0
        || l0->mStorage->size() < need) {
        out.lastError = "unexpected L0 dimensions or buffer size";
        return false;
    }

    uint8_t const* src = l0->mStorage->data();
    atlas_edge_pad::Image input{w, h, std::vector<uint8_t>(src, src + need)};

    atlas_edge_pad::Options opt;
    opt.tileSize             = 16;
    opt.maxSpreadPx          = 24;
    opt.mipLevels            = std::min<uint32_t>(levels, 4);
    // Vanilla mip behaviour: plain box average of RGBA, no coverage-preserving
    // alpha and no L3 detail softening. Only the alpha=0 hole tiles are filled
    // with the nearest visible edge colour (L0), so bilinear/mip sampling never
    // mixes in uninitialised hole RGB. Keeping vanilla alpha means thin cutouts
    // (redstone dust/torch/plants) still pop at coarse mips exactly as in the
    // vanilla game / 0.1.0, both in the world and in the preview.
    opt.preserveCutoutAlpha  = false;
    opt.coarseMipDetail      = 0.0f;
    auto const tiles = atlas_edge_pad::detectTiles(input, opt.tileSize, opt.alphaMin);
    if (tiles.empty()) {
        out.lastError = "no valid tiles detected";
        return false;
    }
    opt.tileRects = tiles;

    atlas_edge_pad::Result const res = atlas_edge_pad::padAtlas(input, opt);
    if (res.mips.empty() || res.stats.filledPixels == 0) {
        out.lastError = "padding produced no filled pixels";
        return false;
    }

    // Write back each rebuilt mip level.  Only mStorage (the pixel blob) is
    // replaced; description, hash and ImageResource structure stay intact.
    uint32_t written = 0;
    for (uint32_t level = 0; level < levels && level < res.mips.size(); ++level) {
        ::cg::ImageBuffer const* img = storage->getImage(level);
        if (img == nullptr) break;
        auto const& desc = *img->mImageDescription;
        if (!isRgba8(desc.mTextureFormat)) break;
        auto const& mip = res.mips[level];
        uint64_t const expect = static_cast<uint64_t>(mip.width) * mip.height * 4u;
        if (desc.mWidth != mip.width || desc.mHeight != mip.height
            || img->mStorage->size() < expect) {
            break;
        }
        auto* writable = const_cast<::cg::ImageBuffer*>(img);
        writable->mStorage = ::mce::Blob(mip.rgba.data(), static_cast<size_t>(mip.rgba.size()));
        ++written;
    }
    if (written == 0) {
        out.lastError = "failed to write back any mip level";
        return false;
    }

    out.lastWidth           = w;
    out.lastHeight          = h;
    out.lastLevels          = written;
    out.lastTiles           = static_cast<uint32_t>(tiles.size());
    out.lastFilledPx        = res.stats.filledPixels;
    out.lastUntouchedHoles  = res.stats.untouchedHolePixels;
    out.lastElapsedMs       = res.stats.elapsedMs;
    out.lastError.clear();
    return true;
}

using UploadAtlasContainerFn = ::BedrockTexture& (::mce::TextureGroup::*)(
    ::ResourceLocation const&,
    ::mce::TextureContainer&&,
    ::std::string_view
);

LL_AUTO_TYPE_INSTANCE_HOOK(
    TerrainAtlasBleedGuardHook,
    ::ll::memory::HookPriority::Normal,
    ::mce::TextureGroup,
    static_cast<UploadAtlasContainerFn>(&::mce::TextureGroup::uploadTexture),
    ::BedrockTexture&,
    ::ResourceLocation const& location,
    ::mce::TextureContainer&& container,
    ::std::string_view        identifier
) {
    std::string const name = location.mPath->value;
    if (name.find(kTerrainAtlasKey) == std::string::npos) {
        return origin(location, std::move(container), identifier);
    }
    Status st;
    bool const padded = padContainer(container, st);
    {
        std::lock_guard lock(g_statusMutex);
        int const totalPadded  = g_status.paddedUploads + (padded ? 1 : 0);
        int const totalSkipped = g_status.skippedUploads + (padded ? 0 : 1);
        g_status = st;
        g_status.paddedUploads  = totalPadded;
        g_status.skippedUploads = totalSkipped;
    }
    // Publish the new layer state BEFORE bumping the generation so consumers
    // that see the new generation also see the matching lastPadded value.
    g_lastPadded.store(padded, std::memory_order_release);
    g_generation.fetch_add(1, std::memory_order_acq_rel);
    try {
        if (padded) {
            log().info(
                "[StructFix][AtlasBleedGuard] padded atlas.terrain {}x{} levels={} tiles={} filled={} untouchedHoles={} {}ms",
                st.lastWidth, st.lastHeight, st.lastLevels, st.lastTiles, st.lastFilledPx,
                st.lastUntouchedHoles, st.lastElapsedMs
            );
        } else {
            log().warn("[StructFix][AtlasBleedGuard] skipped atlas.terrain padding: {}", st.lastError);
        }
    } catch (...) {
    }
    return origin(location, std::move(container), identifier);
}

} // namespace

Status status() {
    std::lock_guard lock(g_statusMutex);
    return g_status;
}

uint32_t generation() { return g_generation.load(std::memory_order_acquire); }

bool lastPadded() { return g_lastPadded.load(std::memory_order_acquire); }

} // namespace structfix::atlas_bleed_guard
