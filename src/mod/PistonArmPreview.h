#pragma once
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/world/level/BlockPos.h"
#include <cstdint>
#include <unordered_set>
#include <vector>
class Block;
class BlockSource;

// ===========================================================================
// SELF-DRAWN PISTON ARM (vanilla piston + sticky piston)
// ===========================================================================
// WHY: the vanilla arm is a block entity; in F10 it goes through the terrain
// PSO chain (6164/5420) which carries no world-fixed light, so its brightness
// followed the camera pitch (and every "fix the shader" attempt either did
// nothing or crashed).  This module draws the arm itself with the opaque
// block material, fixed per-face brightness and the arm's own texture, so it
// looks exactly like the block next to it and never depends on the camera.
//
// GEOMETRY (Bedrock; 1 unit = 1/16 block = 1 px; local frame = piston cell
// CENTRE, local +Y = push direction, x/z = -8..+8):
//   16(x) x 4(y) x 16(z)  head plate      (the flat cap, 16x16 in section)
//    4(x) x 8(y) x  4(z)  thin rod        (hydraulic rod, 4x4 in section)
//    6(x) x 8(y) x  6(z)  thick column    (6x6 in section, holds the rod)
// From the outside (an UP-facing piston, seen from above) the stack is
//   16x4x16 plate  ->  4x8x4 rod  ->  6x8x6 column  ->  piston base.
// When retracted the rod is tucked INSIDE the column and the plate sits on
// the base cell; when extended the plate + rod slide out along +Y while the
// column follows up (12 px at full extension).
// Positions (y in px relative to the cell centre; retracted / extended):
//   column  -4..4  /  4..12     (ext 1: -4 + reach*0.75 - ext*4)
//   rod     -4..4  /  12..20    (ext 1: -4 + reach)
//   plate    4..8  /  20..24    (ext 1:  4 + reach)            reach = ext*16
// These numbers were tuned against the real game and
// are FINAL -- do not tweak without new in-game feedback.
// `ext` (0..1) comes from PistonBlockActor: mState 0 (retracted) forces 0,
// mState 2 (extended) forces 1, otherwise mProgress (0 / 0.5 / 1 steps).
//
// TEXTURE: textures/entity/pistonarm/pistonArm.png (128x32) for ordinary
// pistons and textures/entity/pistonarm/pistonArmSticky.png (same layout) for
// sticky pistons, NOT the piston block atlas tile (piston_top/piston_side is
// the handheld piston look).  The two sheets differ only in the head plate's
// slime tint; region positions below are the same for both.
// That sheet is a simple face atlas: red = top face, blue = bottom face,
// green = side faces.  Three regions (rectangles in texels):
//   region A (x 0..63, y 0..19)  = 16x4x16 PLATE (16 px wide strips):
//       top    red   x 16..31, y 0..15      bottom blue x 32..47, y 0..15
//       sides  y 16..19, 16 px each: +X/-X/+Z/-Z = x 0/16/32/48 .. +16
//   region B (x 64..79, y 4..11) = 4x8x4 ROD  (four 4x8 side strips):
//       +X/-X/+Z/-Z = x 64/68/72/76 .. +4   (no cap tiles on the sheet: the
//       rod's top/bottom reuse the column's red/blue tiles)
//   region C (x 64..87, y 18..31) = 6x8x6 COLUMN (6 px wide strips):
//       top    red   x 70..75, y 18..23     bottom blue x 76..81, y 18..23
//       sides  y 24..31, 6 px each: +X/-X/+Z/-Z = x 64/70/76/82 .. +6
// NOTE which region belongs to which part: A (16 px strips) = plate, C (6 px
// strips) = column.
// Per-face UV handling in emitFace(rot, mirror):
//   rot    = clockwise quarter turns (0..3) of the uv rect inside the face
//   mirror = horizontal flip of the rect before rot.  Every face EXCEPT the
//            bottom (-Y) is mirrored by the raw quad mapping; the bottom ones
//            are not.  With mirror on, a visible clockwise 90 deg = rot 3 and
//            counter-clockwise = rot 1 (the mirror reverses the turn sense);
//            180 deg is mirror-invariant (rot 2).
// Final per-face rot/mirror:
//   plate  : +X rot 3, -X rot 1, +Z/-Z & top/bottom rot 2; mirror on except bottom
//   rod    : +X rot 3, -X rot 1, +Z/-Z rot 2, top/bottom rot 0;   mirror on except bottom
//   column : +X rot 3 (mirror), -X rot 1 (mirror), +Z/-Z & top/bottom rot 2 (mirror)
//            (all four column sides + top are mirrored; bottom is not)
// LIGHTING -- same pipeline as blocks:
//   1. per-face fixed brightness baked into the vertex colour, keyed by the
//      face normal in the WORLD frame (facingMatrix * facingRollMatrix):
//      world up (+Y) 1.00 / +Z,-Z 0.82 / +X,-X 0.60 / down (-Y) 0.42.
//      A face always keeps "up bright / down dark" whatever the arm facing;
//   2. the same ActorShaderManager::setupShaderParameters(sky/block 15,
//      white, ignoreLighting=false, LightTexture, uvScale 1) the blocks get,
//      run ONCE PER FRAME before the arms (armFrameSetup).  The engine
//      TILE_LIGHT_COLOR / TILE_LIGHT_INTENSITY / OVERLAY_COLOR constants are
//      written through cached raw pointers (ArmConstSlots) and the F10
//      direction state is restored once after the whole batch
//      (restoreF10TileLightAfterArm -> MaxPreview's writeF10TileLightWImpl).
//   The arm's vertex normal stream follows the SAME `directionLight()` switch
//   as static blocks and moving-block proxies (0.6.37): OFF = constant (0,1,0)
//   normals (fixed face-brightness table only, the historical look); ON = real
//   WORLD face normals (rot3 applied, same normal that keys faceBrightness), so
//   normal-based directional light hits arms, blocks and MB proxies alike.
//
// DRAW PATH (batched): the BE pass collects every arm of the
// frame and calls drawPistonArmsBatch ONCE.  Arms are grouped by
// (facing, ext); each group builds one local template, bakes
// T(armCentre)·F(facing)·R(roll) into the vertices and submits ONE mesh +
// ONE renderMesh per group (80 arms -> a handful of draw calls).  The
// per-arm pre-work is cached: renderer /
// material / pistonArm texture (ArmRenderCache), constant slots, and the
// once-per-frame shader setup.  Piston bases are rendered normally.
// ===========================================================================

namespace structfix::max_preview {

// 0.6.11: shared UV edge inset for tiled-atlas quads (static preview mesh,
// self-drawn moving blocks, self-drawn piston arms).
//  - uvEdgeInsetDiv: inset factor (span/512) -- the 0.6.9 sweet spot where a
//    full tile is clean yet more complete than span/256; 0.6.10 (span/1024)
//    showed seams.
//  - uvAtlasTexW/H: terrain-atlas pixel sizes (2048x1024, non-square).
float uvEdgeInsetDiv();
int  uvAtlasTexW();
int  uvAtlasTexH();

// 0.6.12: a self-drawn piston arm whose piston base is being carried by
// ANOTHER piston's moving block (a pushed/pulled piston).  Its arm must slide
// with that moving block.  Returned by collectCarriedPistonArms(): one entry
// per piston that currently has a proxy moving block whose wrapped payload is
// a piston base (`minecraft:piston` / `minecraft:sticky_piston`).  `progress`
// is the carrier's visual ext; `slide` is the carrier's world slide offset
// (same value the proxy block is drawn with), so the arm follows the block.
struct CarriedPistonArm {
    ::BlockPos pistonPos{};   // carried piston base position (world coords)
    int        facing = 1;    // carried piston's facing_direction
    bool       sticky = false;
    // A pushed/pulled piston is always retracted (an extended piston is
    // immovable), so the carried arm is drawn retracted and only slides with
    // the carrier.
    float      slideX = 0.0f, slideY = 0.0f, slideZ = 0.0f; // world slide from pistonPos
};

// 0.6.12: carried piston arms (a piston base being moved by another piston's
// moving block).  Fills `out` with one entry per carried piston at `nowTicks`.
void collectCarriedPistonArms(double nowTicks, std::vector<CarriedPistonArm>& out);

// 0.6.14: "the piston base is the information source" flavour of the carried
// arm.  A piston base block (minecraft:piston / minecraft:sticky_piston) that
// sits on a chain cell of another piston's CURRENT leg (i.e. the base itself
// is being pushed/pulled, even if the engine did not expose it as a wrapped
// payload) draws its own retracted arm in ITS OWN cell, oriented by ITS OWN
// facing_direction; the arm then slides with that cell.  The facing is read
// from the piston base block state, never guessed from neighbours.
// Fills `out` with one entry per such piston base (dedup by cell).
void collectPistonBaseArms(double nowTicks, std::vector<CarriedPistonArm>& out);

// 0.6.13: facing (0..5) of a carried piston base at `cell`, resolved from the
// world: an EXTENDED piston is immovable, so a piston being carried is always
// retracted and its arm cell (piston_arm_collision) is adjacent to its base.
// The scan looks at the 6 neighbours of `cell` (plus the cell itself) for an
// arm-collision block / a piston base whose arm cell is `cell`; returns -1
// when nothing is found.  `worldCell` lookup callbacks are passed by the
// caller (MaxPreview owns the BlockSource).
struct CarriedArmFacingLookup {
    // returns the block name at (x,y,z), or an empty string
    std::string (*nameAt)(void* ctx, int x, int y, int z) = nullptr;
    // 0.6.14: facing_direction (0..5) of the piston base at (x,y,z), or -1
    // when the block there is not a piston base.
    int (*facingAt)(void* ctx, int x, int y, int z) = nullptr;
    void* ctx = nullptr;
};
int resolveCarriedPistonFacing(::BlockPos const& cell, CarriedArmFacingLookup const& lookup);
// install the world lookup used by collectCarriedPistonArms (MaxPreview owns
// the BlockSource; called once at init).
void setCarriedArmFacingLookup(CarriedArmFacingLookup lookup);

// 0.6.30: cells of the carried (pushed/pulled) pistons for the current frame.
// A pushed piston's PistonArm BE can sit on its landing cell; notePistonObservedAt
// must ignore such a cell (the carried arm path is the only arm painter for a
// pushed piston).  set is called by the BE pass after the armBatch draw;
// clear() at the start of the BE pass.
void clearCarriedPistonCells();
void setCarriedPistonCells(std::vector<::BlockPos> const& cells);



struct PistonArmDrawInput {
    // World facing of the piston: 0:-Y 1:+Y 2:+Z 3:-Z 4:+X 5:-X (Bedrock
    // facing_direction).  local +Y is the push direction.
    int   facing       = 1;
    // true = sticky piston: drawn with textures/entity/pistonarm/pistonArmSticky.png
    // (the slime-covered arm sheet; the ordinary piston uses pistonArm.png).
    bool  sticky       = false;
    // 0 retracted, 1 extending, 2 extended, 3 retracting
    int   state        = 0;
    float progress     = 0.0f; // 0 .. 1 (mProgress)
    // CENTRE of the piston base cell in preview space (renderPos = cell min
    // corner, so the caller passes renderPos + 0.5); the mesh is built around
    // this centre so per-facing rotations pivot correctly.
    float posX = 0.0f, posY = 0.0f, posZ = 0.0f;
    // 0.6.12: this arm is the arm of a piston that is being CARRIED by another
    // piston's moving block (a pushed/pulled piston).  `posX/Y/Z` then already
    // includes the carrier's slide; the ext is the carried piston's own arm.
    bool  carried = false;
};

// MOVING BLOCK (piston moving_block BE) drawn by the preview's
// own block pipeline instead of the vanilla MovingBlockActorRenderer.
// The vanilla MB renderer tessellates the wrapped block with the entity-path
// PSO / depth state (moving glass does not depth-test against the self-drawn
// piston arms -> the arm shows through it; the vanilla structure preview /
// world behaves the same way).  We tessellate the wrapped block with the
// preview BlockTessellator and draw it with the static block material after
// the BE pass (opaque + translucent moving glass both depth-test/write like
// the static block layers).
struct MovingBlockDrawInput {
    ::Block const* wrappedBlock  = nullptr;
    bool           expanding     = true;
    // world cell the wrapped block is tessellated at (the moving_block BE cell)
    ::BlockPos     cellPos{};
    // CENTRE of that cell in preview space (renderPos + 0.5)
    float          posX = 0.0f, posY = 0.0f, posZ = 0.0f;
    // slide offset in blocks from the moving_block cell centre: the wrapped
    // block slides from cellPos along the piston facing by this offset
    // (expanding: progress * F ; retracting: (progress - 1) * F).
    float          slideX = 0.0f, slideY = 0.0f, slideZ = 0.0f;
    float          progress = 0.0f; // 0 .. 1 from the owning PistonBlockActor
    ::BlockPos     pistonPos{};     // owning piston base (diagnostic)
    int            pistonFacing = 1; // Bedrock facing_direction (diagnostic)
};

// Draw the collected moving blocks: tessellate each wrapped block once into
// the preview's block layers (opaque / alpha-test / blend) and submit ONE mesh
// per layer group via the static block material chain.  Called after the BE
// arm batch; no vanilla dispatcher.render for these BEs.
//
// `blendMode` splits the batch so a MOVING GLASS is drawn in
// the preview's translucent pass (same place/order as a static glass) instead
// of inside the opaque BE pass:
//    0 = non-blend layers only (opaque / alpha-test / double-sided)  -> BE pass
//    1 = blend layers only (glass / water-like wrapped blocks)       -> translucent pass
// Drawing moving glass in the BE pass z-fought with static glass and could
// show through the self-drawn piston arms; in the translucent pass it gets
// the same depth state as the static glass layers.
void drawMovingBlocksBatch(
    ::MinecraftUIRenderContext& context, ::ScreenContext& screen, std::vector<MovingBlockDrawInput> const& blocks,
    int blendMode = 0
);

// Batched draw -- the BE pass collects every piston arm of a frame into
// `arms` (from the PistonBlockActor of each minecraft:piston /
// minecraft:sticky_piston BE, at the timeline's ext) and calls this ONCE at
// the end of the pass.  One mesh + one renderMesh per (sticky, facing, ext)
// group.  The vanilla dispatcher.render is SKIPPED for those BEs in the caller.
void drawPistonArmsBatch(::MinecraftUIRenderContext& context, ::ScreenContext& screen, std::vector<PistonArmDrawInput> const& arms);

// ============================================================================
// SMOOTH PISTON ANIMATION (visual clock + timeline)
// ============================================================================
// The vanilla client advances a piston's mProgress in DISCRETE half steps
// (0.5, 1.0, 0.5, 0.0 -- one value per game tick at 20 tick/s); a 60 fps
// preview only ever samples 0.5 and 1.0, so a piston looks like it TELEPORTS
// and an OptiPiston-style smooth animation is impossible from mProgress alone.
// We keep rendering-only: the world, block states and native progress are
// untouched.  A VISUAL CLOCK (wall-clock time) + a per-piston TIMELINE
// interpolate each push/pull over a configurable duration (default 2 game
// ticks, OptiPiston's `piston.duration` equivalent).  The BE pass observes
// each piston's native mState/mProgress every frame and starts/ends a
// visual segment; the arm (drawPistonArmsBatch) and the moving block
// (drawMovingBlocksBatch) are drawn at the segment's visual progress.
//
// Config: config.json "pistonDuration" (game ticks, 0..4, default 2.0).
// Runtime: /structfix rule preview pistonduration <ticks>.
//
// PISTON TIMELINE: the whole piston picture (arm ext, proxy moving block,
// hidden cells) is evaluated at tau = now on a timeline anchored to the
// native integer tick grid; the world is only an event source.  The BE pass /
// pre-build sweep observe the native state and moving-block payloads BEFORE
// the static mesh build; rendering, hidden-cell ownership and proxy drawing
// all read the same timeline, so the preview never exposes the native landed
// block early and the arm can never disagree with the moving block.
//
// API:
//   notePistonObservedAt(pistonPos, state, progress, now) -- once per piston
//       per frame: advances the per-piston timeline from the native state and
//       returns the visual ext (0..1) to draw this frame.
//       state 0 = retracted, 1 = expanding, 2 = extended, 3 = retracting;
//       progress = native mProgress.  ONLY a flip to state 1/3 is an event;
//       native progress and terminal states 2/0 are ignored by the timeline
//       (the native leg is 2 gt, ours is durationTicks).
//   pistonVisualStateReadOnlyAt(pistonPos, now, out) -- PURE READ-ONLY
//       snapshot (owner / ext) for the MB pass.
//   setPistonAnimDuration(ticks) / pistonAnimDuration() -- OUR timeline's
//       ONE-WAY leg duration in game ticks (0..4; 0 disables the smooth
//       animation and every piston draws at its native progress again).
//       4 gt in a steady push/pull loop = legs butt together, no pause.
//   resetPistonVisuals() -- drop all timelines, MB cache and chain state
//       (world exit / pack reload).  A duration change clears only the
//       timelines and MB cache.
// Observed at an explicit visual time (the frame's single clock sample,
// pistonVisualClockCurrent) instead of re-reading the clock.
float notePistonObservedAt(::BlockPos const& pistonPos, int state, float nativeProgress, double nowTicks);

// Full read-only timeline snapshot for one piston (one call, one lock, used
// by the MB pass and the landed-state probe).
//   owner       = the moving cells (piston+F / piston+2F) are currently owned
//                 by the proxy: now < ownerUntil, OR the landed-handover hold
//                 (now < holdUntil) armed when ownership ended before the
//                 destination cell held a real block.
//   visualState = direction of the current / just-ended leg: 1 expanding
//                 (destination piston+2F), 3 retracting (destination piston+F).
//   ext         = presented ext (MB progress / arm length) of the current leg.
struct PistonVisualState {
    bool   owner       = false;
    int    visualState = 0;
    int    legId       = 0;
    float  ext         = 0.0f;
    double ownerUntil  = 0.0;
};
bool pistonVisualStateReadOnlyAt(::BlockPos const& pistonPos, double nowTicks, PistonVisualState& out);

// Per-cell landing probe, called every frame from the pre-build sweep.
// destLanded = the current leg's destination cell holds a real block (not
// air, not a moving_block placeholder).  If ownership ends before the block
// has landed, the cells stay hidden (and the proxy keeps drawing its end pose
// from cache) for a bounded grace window; the hold is cleared as soon as the
// block lands, the leg changes, or the grace expires.
void notePistonLandingAt(::BlockPos const& pistonPos, bool destLanded, double nowTicks);
void  setPistonAnimDuration(float ticks);
float pistonAnimDuration();
void  resetPistonVisuals();

// 0.6.34: unified directional-light switch for the preview.
// OFF = static block mesh normals are the constant (0,1,0) and the moving-block
// proxy supplies no real face normals (the old look: fixed per-face brightness
// table only).  ON = both use REAL face normals (the tessellator's own), so a
// normal-based directional light in the block material hits static blocks and
// moving blocks identically.  config.json "directionLight"; switching it
// rebuilds the static mesh and redraws moving blocks (no restart).
// Backend (atomics + rebuild signals) lives in MaxPreview.cpp; this is the
// single query both the static mesh build and the MB draw read.
bool directionLight();
void setDirectionLight(bool on);

// Moving-block cross-frame cache (anti-flicker).  The engine rebuilds the
// moving_block BE mid-move and the BE list briefly drops it, so the block
// vanished for a frame.  noteMovingBlockSeen() records the MB of a piston;
// fillMovingBlocksFromCache() re-injects it for every piston whose visual
// segment is still in flight but whose MB was missing this frame.
// CHAIN-AWARE: a piston pushing a whole row has several moving cells per leg
// (piston+F, piston+2F, ...), so the capture map holds EVERY cell of the
// current leg: same leg + new cell appends, same leg + same cell updates,
// different leg starts a new leg (dropping the previous leg's entries).
void noteMovingBlockSeen(
    ::BlockPos const& pistonPos, ::Block const* wrappedBlock, ::BlockPos const& cellPos, int pistonFacing,
    bool expanding
);

// Record the whole pushed row of the piston's current leg (cells piston+F ..
// piston+nF, ascending k; entry k has cellPos == piston + (k+1)*F).  `k` is
// the cell's chain index starting at 0 for piston+F.  Invalid facings /
// payloads and entries older than the current leg are ignored.  The chain is
// authoritative for the cache: it replaces the leg's entries (native-captured
// cells of the same leg are kept as fallback when the scan is incomplete).
// Returns true when the chain was stored (changed).
bool notePistonChainCells(
    ::BlockPos const& pistonPos, int pistonFacing, std::vector<::BlockPos> const& cells,
    std::vector<::Block const*> const& wrappedBlocks, bool expanding
);
// Number of cells the current leg currently owns (chain length; 0 = none).
std::size_t pistonChainLength(::BlockPos const& pistonPos);
// Record whether the piston base is a sticky piston for the CURRENT leg
// (ordinary pistons do NOT pull a block on retract -> their retract leg must
// draw no proxy MB; only sticky pistons pull).  A new leg resets the stored
// chain; an ordinary piston's retract leg clears it (nothing moves there).
void notePistonChainSticky(::BlockPos const& pistonPos, bool sticky, int legId, bool expanding);
// Area filter for proxies.  MaxPreview owns the structure box; it installs a
// predicate so the piston module never draws a proxy for a cell outside the
// preview area ("off-region mb").  nullptr = no filter.
using PreviewCellPredicate = bool (*)(::BlockPos const&);
void setPreviewCellPredicate(PreviewCellPredicate fn);
void fillMovingBlocksFromCache(std::vector<MovingBlockDrawInput>& blocks);
// Same, evaluated at an explicit visual time `nowTicks` (the frame's single
// clock sample; see pistonVisualClockCurrent).
void fillMovingBlocksFromCache(std::vector<MovingBlockDrawInput>& blocks, double nowTicks);

// The clock is ENGINE time -- game ticks + render alpha (OptiPiston's
// "visualTime = tick - 1 + alpha") instead of a QPC wall clock.
// Sample the engine tick clock once per frame (tickCounter =
// Level::getCurrentTick().tickID, alpha = client.getFrameAlpha()).  Called at
// the top of the preview frame before any piston is observed.  Returns the
// visual time in ticks (tick + alpha); falls back to the wall clock (tick 0,
// alpha 0) when no level is available.
void pistonVisualClockSample(long long tickCounter, float alpha);
// True when the last sample came from the engine tick clock (not the wall fallback).
bool pistonVisualClockFromEngine();
// The clock sample taken by pistonVisualClockSample() for the current frame
// (tick + alpha).  Every piston decision of the frame -- hidden
// cells, arm, proxy MB, landed probe -- must read THIS value instead of
// re-sampling, so build / BE pass / MB pass can never straddle a tick
// boundary and disagree about ownership within one frame.
double pistonVisualClockCurrent();

// Hash of the set of pistons that currently own cells, evaluated at the
// frame's single clock sample `now` (pistonVisualClockCurrent) -- the
// preview's rebuild trigger.
std::uint64_t pistonAnimatingSignatureAt(double nowTicks);
// The HIDDEN SET the mesh must hide at `nowTicks` -- "cells covered by a
// proxy moving block".  Pure read of the per-cell table (buildCellStates):
//   expanding (any piston)        : the leg's moving cells;
//   sticky retract                : the landing cell;
//   ordinary retract              : nothing (nothing moves);
//   chain not scanned yet         : native captures of the leg in the cache;
//   no data at all                : piston+F, piston+2F (conservative fallback).
// The preview recomputes it every frame at the frame clock sample.
std::size_t collectHiddenCellsFastAt(
    std::vector<std::uint64_t> const& pistonKeys, double nowTicks, std::unordered_set<std::uint64_t>& out
);
// ONE authoritative "ordinary piston retract leg" test.  A non-sticky
// piston's retract leg moves no block: it owns nothing, hides nothing and
// draws no proxy.  Used by every consumer of ownership.
bool isOrdinaryRetract(PistonVisualState const& vs, bool sticky);

// Resource-pack reload / world re-entry.  Drops the cached
// piston-arm textures (pistonArm.png / pistonArmSticky.png) and the cached
// material / renderer so the next arm draw re-resolves them from the CURRENT
// texture group.  Without this a texture resolved before a pack was applied
// (or unloaded on level exit) stays pinned as the old/placeholder handle.
void invalidatePistonArmResources();

} // namespace structfix::max_preview
