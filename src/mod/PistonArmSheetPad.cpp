#include "mod/PistonArmSheetPad.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "mod/AtlasEdgePad.h" // atlas_edge_pad::Image / downsampleLevel (pure C++ core)

#include "ll/api/mod/NativeMod.h"

#include "mc/client/renderer/TextureGroup.h"
#include "mc/deps/core/container/Blob.h"
#include "mc/deps/core/file/PathView.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/deps/core_graphics/ImageBuffer.h"
#include "mc/deps/core_graphics/ImageResource.h"
#include "mc/deps/core_graphics/enums/TextureFormat.h"
#include "mc/deps/minecraft_renderer/renderer/TextureContainer.h"

namespace structfix::arm_sheet_pad {

namespace {

// Source rects exactly as measured from the vanilla 128x32 sheets (identical
// layout for pistonArm.png and pistonArmSticky.png); order matches the pairUV
// call sites in PistonArmPreview.cpp.
constexpr Rect kSourceRects[kRectCount] = {
    {16, 0,  32, 16}, // 0  plate top    (16x16)
    {32, 0,  48, 16}, // 1  plate bottom (16x16)
    {0,  16, 16, 20}, // 2  plate +X     (16x4)
    {16, 16, 32, 20}, // 3  plate -X
    {32, 16, 48, 20}, // 4  plate +Z
    {48, 16, 64, 20}, // 5  plate -Z
    {64, 4,  68, 12}, // 6  rod +X       (4x8)
    {68, 4,  72, 12}, // 7  rod -X
    {72, 4,  76, 12}, // 8  rod +Z
    {76, 4,  80, 12}, // 9  rod -Z
    {70, 18, 76, 24}, // 10 column top  (6x6)
    {76, 18, 82, 24}, // 11 column bottom
    {64, 24, 70, 32}, // 12 column +X   (6x8)
    {70, 24, 76, 32}, // 13 column -X
    {76, 24, 82, 32}, // 14 column +Z
    {82, 24, 88, 32}, // 15 column -Z
};

// Padded layout: every rect gets its own slot with kPad px of edge-colour
// padding on all sides. Slots never touch each other (>= 4 px apart) and stay
// inside the 128x128 sheet, so with zero UV inset bilinear/mip sampling can
// never cross into a neighbouring rect.
constexpr Rect kPaddedRects[kRectCount] = {
    {8,  8,  24,  24},  // 0  plate top    (slot 4..28 x 4..28)
    {36, 8,  52,  24},  // 1  plate bottom (slot 32..56 x 4..28)
    {8,  94, 24,  98},  // 2  plate +X     (slot 4..28 x 90..102)
    {36, 94, 52,  98},  // 3  plate -X     (slot 32..56 x 90..102)
    {64, 94, 80,  98},  // 4  plate +Z     (slot 60..84 x 90..102)
    {92, 94, 108, 98},  // 5  plate -Z     (slot 88..112 x 90..102)
    {8,  36, 12,  44},  // 6  rod +X       (slot 4..16 x 32..48)
    {24, 36, 28,  44},  // 7  rod -X       (slot 20..32 x 32..48)
    {40, 36, 44,  44},  // 8  rod +Z       (slot 36..48 x 32..48)
    {56, 36, 60,  44},  // 9  rod -Z       (slot 52..64 x 32..48)
    {8,  56, 14,  62},  // 10 column top  (slot 4..18 x 52..66)
    {26, 56, 32,  62},  // 11 column bottom (slot 22..36 x 52..66)
    {8,  74, 14,  82},  // 12 column +X   (slot 4..18 x 70..86)
    {26, 74, 32,  82},  // 13 column -X   (slot 22..36 x 70..86)
    {44, 74, 50,  82},  // 14 column +Z   (slot 40..54 x 70..86)
    {62, 74, 68,  82},  // 15 column -Z   (slot 58..72 x 70..86)
};

ll::io::Logger& log() {
    return ll::mod::NativeMod::current()->getLogger();
}

bool isRgba8(::mce::TextureFormat fmt) {
    return fmt == ::mce::TextureFormat::R8g8b8a8Unorm || fmt == ::mce::TextureFormat::R8g8b8a8UnormSrgb;
}

uint8_t const* pixelAt(std::vector<uint8_t> const& img, int w, int x, int y) {
    return img.data() + (static_cast<size_t>(y) * w + x) * 4u;
}

// Edge colour for a padding pixel: clamp to the source rect, then walk toward
// the rect centre while the nearest pixel is fully transparent (the vanilla
// arm sheets are opaque, this is only a safety net).
void sampleEdgeColor(std::vector<uint8_t> const& src, Rect const& r, int x, int y, uint8_t* out) {
    int sx = std::clamp(x, r.x0, r.x1 - 1);
    int sy = std::clamp(y, r.y0, r.y1 - 1);
    int const cxm = (r.x0 + r.x1 - 1) / 2;
    int const cym = (r.y0 + r.y1 - 1) / 2;
    int const maxStep = (r.x1 - r.x0) + (r.y1 - r.y0);
    for (int step = 0;; ++step) {
        uint8_t const* p = pixelAt(src, 128, sx, sy);
        if (p[3] != 0) {
            out[0] = p[0];
            out[1] = p[1];
            out[2] = p[2];
            out[3] = 255;
            return;
        }
        if (step >= maxStep) break;
        if (sx != cxm) {
            sx += (cxm > sx) ? 1 : -1;
        } else if (sy != cym) {
            sy += (cym > sy) ? 1 : -1;
        } else {
            break;
        }
    }
    out[0] = out[1] = out[2] = 0;
    out[3] = 0;
}

void failLog(char const* what, char const* path, std::atomic<int>& counter) {
    static constexpr int kMaxLogs = 4;
    int expected = counter.load(std::memory_order_relaxed);
    if (expected >= kMaxLogs) return;
    if (!counter.compare_exchange_strong(expected, expected + 1, std::memory_order_relaxed)) return;
    try {
        log().warn("[StructFix][armSheet] pad failed ({}): {}", path, what);
    } catch (...) {
    }
}

// Shared "we registered the padded sheet" flags.  Set only by a successful
// uploadTexture of our private path inside onVanillaSheetUploaded; cleared on
// resource-pack reload.  Everything outside this translation unit MUST gate
// getTexture(paddedPath()) behind paddedReady(): for a never-registered path
// the engine hands back a placeholder that can pass a naive is-real check
// (purple-black caching, observed with custom resource packs whose entity
// sheets bypass our uploadTexture overload entirely).
std::atomic<bool> g_paddedReady[2]{false, false};

} // namespace

Rect const& sourceRect(int i) { return kSourceRects[i]; }
Rect const& paddedRect(int i) { return kPaddedRects[i]; }

char const* vanillaPath(int texIndex) {
    return texIndex == 1 ? "textures/entity/pistonarm/pistonArmSticky.png"
                         : "textures/entity/pistonarm/pistonArm.png";
}

char const* paddedPath(int texIndex) {
    return texIndex == 1 ? "textures/structfix/pistonArmStickyPadded.png"
                         : "textures/structfix/pistonArmPadded.png";
}

int vanillaIndex(char const* uploadPath) {
    if (uploadPath == nullptr) return -1;
    std::string_view const n{uploadPath};
    if (n == "textures/entity/pistonarm/pistonArm.png") return 0;
    if (n == "textures/entity/pistonarm/pistonArmSticky.png") return 1;
    return -1;
}

void onVanillaSheetUploaded(int texIndex, ::mce::TextureGroup& group, ::mce::TextureContainer const& uploaded) {
    static std::atomic<int> s_failLog{0};
    try {
        auto const& storage = uploaded.mStorage;
        ::cg::ImageBuffer const* l0 =
            (storage && storage->getSize() > 0) ? storage->getImage(0) : nullptr;
        if (l0 == nullptr || l0->mStorage->size() < 128ull * 32ull * 4ull) {
            failLog("missing/short L0", paddedPath(texIndex), s_failLog);
            return;
        }
        auto const& d = *l0->mImageDescription;
        if (d.mWidth != 128 || d.mHeight != 32 || !isRgba8(d.mTextureFormat)) {
            failLog("unexpected L0 description", paddedPath(texIndex), s_failLog);
            return;
        }

        std::vector<uint8_t> src{
            l0->mStorage->data(), l0->mStorage->data() + static_cast<size_t>(128 * 32 * 4)
        };
        std::vector<uint8_t> out(static_cast<size_t>(kSheetW * kSheetH * 4), 0);
        for (int i = 0; i < kRectCount; ++i) {
            Rect const& s = kSourceRects[i];
            Rect const& r = kPaddedRects[i];
            int const w = r.x1 - r.x0;
            int const h = r.y1 - r.y0;
            if ((s.x1 - s.x0) != w || (s.y1 - s.y0) != h) {
                throw std::runtime_error("rect table size mismatch");
            }
            // 1) content copy (byte-identical pixels)
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    std::memcpy(
                        out.data() + (static_cast<size_t>(r.y0 + y) * kSheetW + r.x0 + x) * 4u,
                        pixelAt(src, 128, s.x0 + x, s.y0 + y),
                        4
                    );
                }
            }
            // 2) edge-colour padding ring around the rect
            for (int y = r.y0 - kPad; y < r.y1 + kPad; ++y) {
                if (y < 0 || y >= kSheetH) continue;
                for (int x = r.x0 - kPad; x < r.x1 + kPad; ++x) {
                    if (x < 0 || x >= kSheetW) continue;
                    if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) continue;
                    uint8_t c[4];
                    sampleEdgeColor(src, s, x, y, c);
                    std::memcpy(out.data() + (static_cast<size_t>(y) * kSheetW + x) * 4u, c, 4);
                }
            }
        }

        // Upload path: the multi-level TextureContainer ctor and the
        // ImageBuffer(ImageDescription) ctor are MCNAPI (not linkable), so we
        // use the exported MCAPI pair instead:
        //   * ImageBuffer(ImageBuffer const&)  -- copy the vanilla L0 buffer,
        //     retarget it to the padded 128x128 size and swap the pixel blob;
        //   * TextureGroup::uploadTexture(loc, cg::ImageBuffer) -- single-level
        //     registration.  Whether the engine generates the mip chain for a
        //     single-level upload is verified in BeDD; the 4 px edge-colour
        //     padding protects L0 bilinear sampling either way (and box
        //     averaging of a padded sheet can never mix rects together).
        atlas_edge_pad::Image paddedL0{kSheetW, kSheetH, std::move(out)};
        ::cg::ImageBuffer paddedBuf{*l0}; // exported copy ctor, then retarget
        paddedBuf.mImageDescription->mWidth  = static_cast<uint32_t>(kSheetW);
        paddedBuf.mImageDescription->mHeight = static_cast<uint32_t>(kSheetH);
        paddedBuf.mStorage =
            ::mce::Blob(paddedL0.rgba.data(), static_cast<size_t>(paddedL0.rgba.size()));

        ::ResourceLocation const loc{::Core::PathView{paddedPath(texIndex)}};
        // Re-enters the uploadTexture hook; the padded path matches no filter
        // there, so this goes straight to the engine upload.
        group.uploadTexture(loc, std::move(paddedBuf));
        if (texIndex >= 0 && texIndex <= 1) {
            g_paddedReady[texIndex].store(true, std::memory_order_release);
        }
        log().info(
            "[StructFix][armSheet] padded {} -> {}x{} (vanilla sheet untouched)",
            paddedPath(texIndex), kSheetW, kSheetH
        );
    } catch (std::exception const& e) {
        failLog(e.what(), paddedPath(texIndex), s_failLog);
    } catch (...) {
        failLog("unknown exception", paddedPath(texIndex), s_failLog);
    }
}

bool paddedReady(int texIndex) {
    if (texIndex < 0 || texIndex > 1) return false;
    return g_paddedReady[texIndex].load(std::memory_order_acquire);
}

void resetPaddedReady() {
    for (auto& f : g_paddedReady) f.store(false, std::memory_order_release);
}

} // namespace structfix::arm_sheet_pad
