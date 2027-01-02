#pragma once

// StructFix private padded piston-arm sheets.
//
// The vanilla sheets textures/entity/pistonarm/pistonArm{,Sticky}.png (128x32)
// pack the 16 face rects EDGE TO EDGE (e.g. x16..32 touches x32..48), so any
// bilinear/mip sampling of a zero-inset UV bleeds across the rect boundary.
// The world shares those textures with a hard-coded UV table, so the layout
// can NOT be changed in place. Instead we register a SECOND texture under our
// own ResourceLocation (textures/structfix/pistonArm*Padded.png) in the same
// TextureGroup: a 128x128 re-layout of the same 16 rects with 4 px edge-colour
// padding around every rect and a full box-average mip chain. The vanilla
// upload itself stays byte-identical (world piston arms unaffected); only the
// self-drawn preview binds the padded sheet, which lets its UV inset drop to
// ZERO with no seams.

#include <cstdint>

namespace mce {
class TextureContainer;
class TextureGroup;
} // namespace mce

namespace structfix::arm_sheet_pad {

// Padded sheet geometry (power-of-two 128x128, 4 px padding per rect side).
constexpr int kSheetW    = 128;
constexpr int kSheetH    = 128;
constexpr int kPad       = 4;
constexpr int kRectCount = 16;
constexpr int kMipLevels = 8; // 128, 64, 32, 16, 8, 4, 2, 1

// Half-open rect in texel coordinates ([x0,x1) x [y0,y1)).
struct Rect {
    int x0, y0, x1, y1;
};

// The 16 face rects in the pairUV() call-site order of PistonArmPreview.cpp:
// 0..1 plate top/bottom, 2..5 plate +X/-X/+Z/-Z, 6..9 rod +X/-X/+Z/-Z,
// 10..11 column top/bottom, 12..15 column +X/-X/+Z/-Z.
Rect const& sourceRect(int i); // vanilla 128x32 layout (input pixels)
Rect const& paddedRect(int i); // padded 128x128 layout (content area, zero inset)

char const* vanillaPath(int texIndex); // 0 = pistonArm.png, 1 = pistonArmSticky.png
char const* paddedPath(int texIndex);  // textures/structfix/pistonArm{,Sticky}Padded.png

// Which vanilla sheet is uploading ("textures/entity/pistonarm/..."), or -1.
int vanillaIndex(char const* uploadPath);

// Called from the TextureGroup::uploadTexture hook BEFORE the vanilla sheet
// upload proceeds (so the source container is still intact): builds the
// padded copy and registers it under paddedPath() in the same TextureGroup.
// Failure paths are logged (capped) and leave the preview on the vanilla
// fallback (source rects + span/512 inset).
void onVanillaSheetUploaded(int texIndex, ::mce::TextureGroup& group, ::mce::TextureContainer const& uploaded);

// True only AFTER this module itself registered the padded sheet for
// texIndex in the current texture-group generation.  Consumers MUST gate
// every getTexture(paddedPath()) query behind this: for a never-registered
// path the engine returns a placeholder that can pass a naive "is real"
// check (purple-black caching, observed with custom resource packs whose
// entity sheets bypass our uploadTexture overload entirely).
bool paddedReady(int texIndex);

// Clears the ready flags (resource-pack reload: the texture group may drop
// our registered texture; the next vanilla upload re-registers it).
void resetPaddedReady();

} // namespace structfix::arm_sheet_pad
