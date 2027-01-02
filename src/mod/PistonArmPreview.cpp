#include "mod/PistonArmPreview.h"
#include "mod/PistonArmSheetPad.h"
#include "mod/PreviewCommon.h"

#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/client/renderer/RenderMaterialGroup.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/blockactor/MovingBlockActorRenderer.h"
#include "mc/client/renderer/blockactor/BlockActorRenderDispatcher.h"
#include "mc/client/renderer/block/BlockTessellator.h"
#include "mc/client/renderer/block/BlockGraphics.h"
#include "mc/client/renderer/SupplementaryFieldAutoGenerationMode.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/actor/BlockActorRendererId.h"
#include "mc/world/level/block/actor/BlockActor.h"
#include "mc/world/level/block/actor/MovingBlockActor.h"
#include "mc/client/game/IClientInstance.h"
#include "mc/client/renderer/TextureGroup.h"
#include "mc/deps/core_graphics/TextureSetLayerType.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/deps/core/file/PathView.h"
#include "mc/deps/minecraft_renderer/renderer/Mesh.h"
#include "mc/deps/minecraft_renderer/constantbuffers/GlobalConstantBuffers.h"
#include "mc/deps/minecraft_renderer/constantbuffers/ActorConstants.h"
#include "mc/deps/minecraft_renderer/renderer/MeshData.h"
#include "mc/deps/minecraft_renderer/renderer/TexturePtr.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTextureData.h"
#include "mc/deps/minecraft_renderer/renderer/TextureLoadState.h"
#include "mc/deps/minecraft_renderer/resources/ClientTexture.h"
#include "mc/deps/minecraft_renderer/resources/ServerTexture.h"
#include "mc/deps/minecraft_renderer/resources/OffscreenCaptureDescription.h"
#include "mc/deps/renderer/Camera.h"
#include "mc/deps/renderer/MatrixStack.h"
#include "mc/world/level/block/BlockRenderLayer.h"
// v0.5.3-v19.4.56: block lighting parity -- the arm is drawn with the same
// setupShaderParameters call the block mesh uses (sky/block 15, light texture,
// uvScale 1) so it reads "lit" like the blocks instead of flat/unlit.
#include "mc/client/renderer/ActorShaderManager.h"
#include "mc/client/renderer/ptexture/LightTexture.h"
#include "mc/world/level/block/BrightnessPair.h"
#include "mc/world/level/BlockSource.h"
#include "mc/deps/core/math/Vec2.h"
#include "mc/deps/core/math/Vec4.h"
#include "ll/api/mod/NativeMod.h"
#include <fmt/format.h>

#include <windows.h>
#include <cstring>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace structfix::max_preview {

using ::structfix::preview::kFacingDir;

// defined in MaxPreview.cpp (writeF10TileLightW is static there)
bool verboseLogging();
void restoreF10TileLightAfterArm();

// ===========================================================================
// PISTON TIMELINE (world = event source, picture = our own clock)
// ===========================================================================
// Rendering-only smooth animation (OptiPiston-style): the world, block
// states and native progress stay untouched.
//
// One clock, one event source, one ownership test.  The preview NEVER draws
// the piston state "as it is now".  The WHOLE piston picture (arm ext, proxy
// moving block, hidden static cells) is evaluated at
//       tau = now          (now = engine tick + alpha; NO picture lag)
// and the native world is only an EVENT SOURCE:
//   * The ONLY event is a native flip to state 1 (Expanding) / 3
//     (Retracting) at the observed tick boundary B = round(now).  A flip
//     schedules a leg starting at B with length durationTicks * distance,
//     where the distance comes from OUR timeline only: in steady state the
//     previous leg ends exactly at B -> distance 1 -> leg length is the
//     player's durationTicks (4 gt setting = no pause between two legs,
//     seamless push/pull).
//   * Native progress and the native terminal states 2/0 are NOT events:
//     the native leg lasts 2 gt and reports "landed" 2 gt before our leg
//     ends (4 gt setting), so using that information would land the block
//     early.  They never snap, retime or release a leg.
//   * Ownership: a cell belongs to the proxy while `now < ownerUntil` (the
//     current leg's end, pushed to now + 2 while the engine still reports a
//     moving state 1/3; a not-yet-landed destination can extend it via
//     holdUntil).  An ordinary piston's retract leg moves no block -> owns
//     nothing.
//   * The moving block is captured per leg from the native moving_block BE
//     (payload + cell; several cells per piston for a pushed row) and the
//     proxy is drawn from that capture for the WHOLE leg at ext(now),
//     whether or not the native BE is still listed (it disappears 2 gt
//     after the flip).
//   * The arm, the proxy and the hidden cells read the SAME per-cell table
//     (CellState, built once per frame by buildCellStates), so they can
//     never disagree.
namespace {

// ---- engine tick clock (sampled once per frame; read by every piston) ------
std::atomic<double> g_engineVisualTime{0.0}; // tick + alpha (visual ticks)
std::atomic<bool>   g_engineClockOk{false};

// Visual time in TICKS (double).  Replaces the old wall-clock seconds;
// falls back to QPC * 20 when no level is available.
double nowTicks() {
    if (g_engineClockOk.load(std::memory_order_relaxed)) {
        return g_engineVisualTime.load(std::memory_order_relaxed);
    }
    static long long const freq = [] {
        LARGE_INTEGER f{};
        ::QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? f.QuadPart : 1;
    }();
    LARGE_INTEGER c{};
    ::QueryPerformanceCounter(&c);
    return (static_cast<double>(c.QuadPart) / static_cast<double>(freq)) * 20.0;
}

} // namespace

// Sample the engine tick clock (tick + alpha) once per
// preview frame.  tickCounter < 0 means "no level": fall back to the wall
// clock.  Called from drawOverlayImpl before any piston is observed.
void pistonVisualClockSample(long long tickCounter, float alpha) {
    if (tickCounter < 0) {
        g_engineClockOk.store(false, std::memory_order_relaxed);
        return;
    }
    double const a = (alpha > 0.0f && alpha < 1.0f) ? static_cast<double>(alpha) : 0.0;
    g_engineVisualTime.store(static_cast<double>(tickCounter) + a, std::memory_order_relaxed);
    g_engineClockOk.store(true, std::memory_order_relaxed);
}

bool pistonVisualClockFromEngine() {
    return g_engineClockOk.load(std::memory_order_relaxed);
}

// The frame's single clock sample (tick + alpha) taken by
// pistonVisualClockSample().  When no engine clock is available (no level)
// this returns the wall-clock fallback the same way nowTicks() does, so a
// caller reading it twice in one frame gets the same value (wall time moves
// between calls, but the frame is short and the fallback path is only used
// outside a level).
double pistonVisualClockCurrent() {
    if (g_engineClockOk.load(std::memory_order_relaxed)) {
        return g_engineVisualTime.load(std::memory_order_relaxed);
    }
    return nowTicks();
}

namespace {

// ---- timeline constants -----------------------------------------------------
// There is NO picture lag: tau == now (every evaluation uses the frame's
// single engine clock sample, tick + alpha).
constexpr double kNativeMovingStaleTicks = 4.0; // moving-state observation freshness
// How long the cells stay owned (hidden + proxy holds its end pose from the
// cache) PAST ownerUntil when the destination cell has not landed yet.  The
// real block normally lands ~2 gt after the flip, well before ownerUntil, so
// this is a bounded safety net for late landing / handover skew -- not the
// normal path.
constexpr double kHandoverGraceTicks     = 4.0;

// One leg of the timeline, in REAL tick units (engine tick boundaries):
//   value(t) = from + (to - from) * clamp((t - start) / len, 0, 1)
struct VisualLeg {
    double start = 0.0;
    double len   = 0.0;
    float  from  = 0.0f;
    float  to    = 0.0f;
    bool   valid = false;
};

struct PistonVisual {
    int    visualState = 0; // 0 retracted, 1 expanding, 2 extended, 3 retracting
    // true when the piston base is a sticky piston.  Only a
    // sticky piston PULLS a block on retract; an ordinary piston's retract leg
    // moves NO block at all (it must not own/hide cells nor draw a proxy).
    bool   sticky      = false;
    double segStart    = 0.0;
    double segLen      = 0.0;
    float  segFrom     = 0.0f;
    float  segTo       = 0.0f;
    int    legId       = 0; // increments whenever a leg starts (tags MB captures)
    // native observation (event source)
    int    lastNativeState    = 0;
    double lastSeen           = 0.0;
    bool   initialized        = false;
    double lastFlipTime       = 0.0; // boundary tick of the previous moving flip
    // Ownership deadline: the current leg's end, pushed ahead of now while the
    // engine still reports a moving state (1/3).  No learned flip period is
    // involved (that never fit alternating 2-piston circuits).
    double ownerUntil         = 0.0;
    // Landed-handover hold deadline (0 = none).  Armed by notePistonLandingAt()
    // when ownership is about to end and the destination cell still holds no
    // real block; segLiveForHide() then uses max(ownerUntil, holdUntil) and the
    // cache keeps drawing the end pose.  Cleared on landing, new flip, timeout.
    double holdUntil          = 0.0;
    // diagnostics for the landed probe: last leg / value that was reported
    int    lastLandedLeg      = -1000;
    bool   lastLandedVal      = false;
    // per-leg diagnostics (flip log only)
    int    restLegFrames      = 0;
    int    restMbNativeFrames = 0;
    int    restMbCacheFrames  = 0;
    int    restMbFrames       = 0;
    int    mbCellsSeen        = 0; // distinct moving cells captured during the leg
};

std::mutex g_visualMutex;
std::unordered_map<std::uint64_t, PistonVisual> g_pistonVisuals;
// Lock-free empty check for hot per-frame readers (e.g. hidden signature):
// zero when the map is empty, maintained under g_visualMutex.
std::atomic<unsigned> g_pistonVisualCount{0};
std::atomic<float> g_pistonDurationTicks{4.0f}; // game ticks (0 = disabled)

// Per-piston, per-cell moving-block capture.  A leg captures
// the payload + cell(s) from the native moving_block BE and the proxy is
// redrawn from it for the whole leg (independent of whether the native BE is
// still listed).  Keyed by (piston, cell) so chain pushes keep every cell.
struct MovingBlockEntry {
    ::Block const* wrappedBlock = nullptr;
    ::BlockPos     cellPos{};
    ::BlockPos     pistonPos{};
    int            pistonFacing = 1;
    bool           expanding    = true;
    int            legId        = 0;
};
std::unordered_map<std::uint64_t, std::unordered_map<std::uint64_t, MovingBlockEntry>> g_mbCache;

// Per-piston pushed-row metadata for the CURRENT leg.
//   length  = number of cells the piston pushes in this leg (>= 2 when known;
//             >= 1 after native captures; 0 before anything is known).
//   legId   = the leg the chain belongs to (a new leg resets it).
//   cells   = the chain's cell positions in ascending k order (cell k = piston
//             + (k+1)*F) -- authoritative for the hidden set and the proxy.
// The chain is fed by notePistonChainCells() (pre-build scan) and by the
// native moving-block captures; both are cross-checked here.
struct PistonChain {
    int                    legId  = -1;
    int                    length = 0;
    ::BlockPos             pistonPos{};
    int                    facing   = -1;
    bool                   expanding = true;
    // true when the piston base block is a sticky piston (only
    // a sticky piston PULLS a block on retract; an ordinary piston leaves the
    // block in front untouched -> no proxy MB on its retract leg).
    bool                   sticky   = false;
    std::vector<::BlockPos> cells; // k = 0 .. length-1
    // the cells that actually have something moving (a proxy
    // payload) -- the hidden set is built ONLY from these (OptiPiston model:
    // suppress only cells some moving block targets).  A retract leg of an
    // ordinary piston has an empty hideCells -> hides nothing -> the block in
    // front never vanishes.
    std::vector<::BlockPos> hideCells;
    // carried self-drawn piston arm. When the payload of a moving
    // block is ITSELF a piston base (a piston pushed by another piston), its
    // arm is not tied to a static cell: the arm slides with the moving block.
    // A piston carried by another piston does not drive its own leg, so the
    // carried arm keeps its state (ext / direction) while its position is
    // offset by the carrying cell's slide.
    struct CarriedArm {
        ::BlockPos carrierPiston{}; // the piston whose leg carries it (slot in g_pistonVisuals)
        ::BlockPos carrierCell{};   // the chain cell (world cell) carrying the piston base
        ::BlockPos armPistonPos{};  // the carried piston base position (in world coords)
        bool       sticky = false;
        int        facing = 1;      // carried piston's facing_direction
        float      ext    = 0.0f;   // carried arm ext (0..1), kept while carried
        bool       active = false;
    };
    std::vector<CarriedArm> carriedArms;
};
std::unordered_map<std::uint64_t, PistonChain> g_pistonChains;

std::uint64_t posKey(::BlockPos const& p) {
    // deterministic 64-bit key (the intN3 members x/y/z) -- same Xor key space
    // as PreviewCommon.h; never compare with a Biased key.
    return ::structfix::preview::packPosKeyXor(p.x, p.y, p.z);
}

float evalLeg(VisualLeg const& leg, double t) {
    if (leg.len <= 1e-6) return std::clamp(leg.to, 0.0f, 1.0f);
    double const k = std::clamp((t - leg.start) / leg.len, 0.0, 1.0);
    return static_cast<float>(leg.from + (leg.to - leg.from) * k);
}

// Visual value of the timeline at time t: the current leg, clamped to its
// endpoints (before segStart -> segFrom, after segEnd -> segTo).
float evalVisualExt(PistonVisual const& v, double t) {
    VisualLeg const cur{v.segStart, v.segLen, v.segFrom, v.segTo, true};
    return evalLeg(cur, t);
}

// Fallback when the smooth animation is disabled (duration == 0): the picture
// follows the native moving state directly (vanilla timing).
bool nativeMovingRecent(PistonVisual const& v, double now) {
    return v.initialized && (v.lastNativeState == 1 || v.lastNativeState == 3)
        && (now - v.lastSeen) < kNativeMovingStaleTicks;
}
// Ownership of the moving cells (hidden static cells + proxy draw).
//   * animation on:  now < max(ownerUntil, holdUntil), where ownerUntil is the
//     current leg's end -- pushed ahead of now while the engine still reports a
//     moving state (see observePistonLocked) -- and holdUntil is the bounded
//     landed-handover hold (armed only when ownership is about to end before
//     the destination cell holds a real block).
//   * an ORDINARY piston's retract leg moves no block -> owns nothing.
//   * animation off: native moving state (vanilla timing).
bool segLiveForHide(PistonVisual const& v, double now) {
    double const dur = static_cast<double>(g_pistonDurationTicks.load(std::memory_order_relaxed));
    if (dur <= 1e-6) return nativeMovingRecent(v, now); // animation disabled: vanilla timing
    if (v.visualState == 3 && !v.sticky) return false;   // ordinary retract: nothing moves
    double const deadline = std::max(v.ownerUntil, v.holdUntil);
    if (deadline <= 1e-9 || now >= deadline) return false;
    // the hidden cells follow the VISUAL leg, not the native
    // landing.  The engine lands the block 2 gt after the flip, but the leg
    // can run for durationTicks (4 gt setting), and events can interrupt it:
    // the cells being hidden is only meaningful while the leg still has
    // something to interpolate.  Release as soon as the leg has fully arrived
    // (evalVisualExt at its target), so a landed cell never stays hidden after
    // the visual has already reached its end pose.
    //
    // AFTER the leg has arrived the handover hold keeps the cell
    // owned until the real block has actually LANDED.  The engine places the
    // real block ~1.3 gt AFTER a 2 gt leg ends (log: landed=1 observed with
    // ownerRemain=-1.35 on average for dur=2).  The old `cur == target ->
    // release` check made the hold a no-op as soon as the leg ended, so with
    // dur=2 for ~1.3 gt neither the proxy (released) nor the real block (not
    // placed yet) was drawn -> "2~4gt 看不到方块 / 到位后像消失".  The hold is
    // armed (ownerUntil+4) only while the destination is NOT landed and is
    // cleared (notePistonLandingAt) the moment the real block appears, so a
    // landed cell is released immediately; the +4 is only a safety bound.
    if (now < v.segStart + v.segLen) {
        // leg still in flight: nothing extra to check (the visual is by
        // construction between from and to)
        float const target = (v.visualState == 1) ? 1.0f : (v.visualState == 3 ? 0.0f : evalVisualExt(v, now));
        float const cur    = evalVisualExt(v, now);
        return std::abs(cur - target) > 1e-4f;
    }
    // leg has arrived: the handover hold keeps the cell owned until the real
    // block has landed (the hold is cleared the moment it does).
    return v.holdUntil > 1e-9 && now < v.holdUntil;
}

// Remaining-distance re-timing (normal leg speed = one full unit per
// durationTicks): len = durationTicks * dist.  Returns 0 when the remaining
// distance is too small to be worth a leg (snap).
double scaledSegLenTicks(double durationTicks, float dist) {
    double const d   = static_cast<double>(std::clamp(dist, 0.0f, 1.0f));
    double const len = durationTicks * d;
    return len > 0.05 ? len : 0.0;
}

static std::atomic<int> g_segLogs{0};
void startSegment(PistonVisual& v, int visualState, float from, float to, double startTick, double lenTicks) {
    v.visualState = visualState;
    v.segStart    = startTick;
    v.segLen      = lenTicks;
    v.segFrom     = from;
    v.segTo       = to;
    ++v.legId;
    if (verboseLogging() && ::structfix::preview::diagLogCapped(g_segLogs, 30)) {
        try {
            if (auto mod = ::ll::mod::NativeMod::current()) {
                mod->getLogger().info(
                    "[StructFix][pistonArm] seg: t={:.3f}t vs={} from={:.3f} to={:.3f} len={:.3f}t",
                    startTick, visualState, from, to, lenTicks);
            }
        } catch (...) {}
    }
}

// Core observation logic (called with g_visualMutex held).  Updates the
// timeline from the native (state, progress) and returns the presented ext
// at tau = now.
float observePistonLocked(
    PistonVisual& v, int state, float nativeProgress, double now, double durationTicks,
    bool justReentered = false
) {
    double const tau          = now;
    bool const   stateChanged = (state != v.lastNativeState);
    bool const   hasAnim      = (durationTicks > 1e-6);

    if (!v.initialized) {
        v.initialized        = true;
        v.lastNativeState    = state;
        v.ownerUntil         = 0.0;
        v.holdUntil          = 0.0;
        v.lastLandedLeg      = -1000;
        v.lastLandedVal      = false;
        if (!hasAnim) {
            v.visualState = state;
            v.segFrom = v.segTo = (state == 0 ? 0.0f : state == 2 ? 1.0f : std::clamp(nativeProgress, 0.0f, 1.0f));
            v.segStart = tau;
            v.segLen   = 0.0;
            return v.segTo;
        }
        if (state == 0 || state == 2) {
            v.visualState = state;
            v.segFrom = v.segTo = (state == 2) ? 1.0f : 0.0f;
            v.segStart = tau;
            v.segLen   = 0.0;
        } else {
            // first sight MID-LEG.  Native progress is NOT
            // used (the native leg lasts 2 gt while ours lasts durationTicks,
            // so its progress would put our picture ahead).  Play a FULL leg
            // from the direction's start pose at normal speed, starting on
            // the next integer tick boundary.  If a real flip arrives earlier,
            // the next leg continues from OUR value (remaining distance at
            // normal speed), so it can never land early.
            int const   wantSeg = state; // 1 = expanding, 3 = retracting
            float const target  = (wantSeg == 1) ? 1.0f : 0.0f;
            float const from    = (wantSeg == 1) ? 0.0f : 1.0f;
            double const B      = std::round(now);
            // first sight MID-LEG: no placeholder leg is ever written -- the leg
            // is recorded directly, anchored at the integer tick B the flip was
            // seen on.  (Native progress is not used: the native leg lasts 2 gt
            // while ours lasts durationTicks.)
            v.visualState = wantSeg;
            v.segStart    = B;
            v.segLen      = durationTicks;
            v.segFrom     = from;
            v.segTo       = target;
            ++v.legId;
            v.ownerUntil  = B + durationTicks;
        }
        return evalVisualExt(v, tau);
    }

    if (!hasAnim) {
        // animation disabled -> native-derived (the picture IS the vanilla one)
        v.lastNativeState    = state;
        v.visualState        = state;
        v.segFrom = v.segTo  = (state == 0 ? 0.0f : state == 2 ? 1.0f : std::clamp(nativeProgress, 0.0f, 1.0f));
        v.segStart           = tau;
        v.segLen             = 0.0;
        v.ownerUntil         = 0.0;
        v.holdUntil          = 0.0;
        return v.segTo;
    }

    // STALE RESYNC (editor re-entry / missed flips).  The observer does not run
    // while the structure window is closed, so a piston may have moved or
    // landed unseen.  A terminal native state (0 retracted / 2 extended) that
    // disagrees with our visualState is NOT a flip: snap to it.  This fires
    // ONLY on a re-entry gap (`justReentered`, > 100 ms unseen) -- the native
    // terminal state is observed 2 gt after EVERY flip during normal running
    // and must stay a non-event there (otherwise the 4 gt leg is cut short).
    if (v.initialized && (state == 0 || state == 2) && justReentered) {
        float const target = (state == 2) ? 1.0f : 0.0f;
        float const curNow = evalVisualExt(v, tau);
        bool const needSnap = (std::abs(curNow - target) > 0.02f) || (v.visualState != state);
        if (needSnap) {
            v.visualState = state;
            v.segFrom     = target; // snap: no animation for a missed leg
            v.segTo       = target;
            v.segStart    = tau;
            v.segLen      = 0.0;
            v.ownerUntil  = 0.0;
            v.holdUntil   = 0.0;
            v.lastNativeState    = state;
            v.lastFlipTime = 0.0;
            static std::atomic<int> snapLogs{0};
            if (verboseLogging() && ::structfix::preview::diagLogCapped(snapLogs, 20)) {
                try {
                    if (auto mod = ::ll::mod::NativeMod::current()) {
                        mod->getLogger().info(
                            "[StructFix][pistonArm] snap: terminal nativeState={} cur={:.3f} -> {:.1f} (resync after missed legs)",
                            state, curNow, target);
                    }
                } catch (...) {}
            }
        }
        return evalVisualExt(v, tau);
    }
    // after a re-entry gap, a native MOVING state that does
    // not match our timeline (same state but stalled / wrong side) restarts a
    // full leg from the direction's start pose, exactly like first-sight
    // mid-leg (so the picture is never stuck mid-air).
    if (v.initialized && justReentered && (state == 1 || state == 3)) {
        float const target  = (state == 1) ? 1.0f : 0.0f;
        float const from    = (state == 1) ? 0.0f : 1.0f;
        float const curNow  = evalVisualExt(v, tau);
        // stale picture (wrong side / stuck mid-air) or the state simply
        // changed while we were away -> replay a full leg from the start pose.
        bool const wrongSide = std::abs(curNow - from) > 0.05f && std::abs(curNow - target) > 0.05f;
        if (stateChanged || wrongSide) {
            double const B = std::round(now);
            v.visualState = state;
            v.ownerUntil  = 0.0;
            v.holdUntil   = 0.0;
            v.lastNativeState    = state;
            v.lastFlipTime = 0.0;
            // write the leg directly (see the first-sight branch)
            v.segStart = B;
            v.segLen   = durationTicks;
            v.segFrom  = from;
            v.segTo    = target;
            v.visualState = state;
            ++v.legId;
            v.ownerUntil  = B + durationTicks;
            return evalVisualExt(v, tau);
        }
    }

    if (stateChanged && (state == 1 || state == 3)) {
        // ---- a new native leg starts (flip to Expanding / Retracting) ----
        // Only the FLIP is an event.  The flip happened at tick boundary
        // B = round(now) -- no flip grid / period is tracked (an alternating
        // 2-piston circuit never keeps a constant period).
        int const   wantSeg   = state; // 1 = to 1.0, 3 = to 0.0
        float const target    = (wantSeg == 1) ? 1.0f : 0.0f;
        double const durTicks = durationTicks;
        double const B        = std::round(now); // observed flip boundary (integer tick)
        // cur at the leg's own start boundary, taken ONLY from OUR timeline.
        // Steady state: the previous leg ends exactly at B -> cur = its target
        // -> dist = 1 -> len = durTicks (the player's setting), so legs butt
        // against each other with no pause.  A genuine interruption leaves a
        // residual -> the remaining distance is covered at normal speed
        // (OptiPiston carry tail).
        float const  curB     = evalVisualExt(v, B);
        float const  distB    = std::abs(target - curB);
        double const lenTicks = scaledSegLenTicks(durTicks, distB);
        double const d        = v.lastFlipTime > 0.0 ? B - v.lastFlipTime : -1.0; // TICKS
        // an interrupt can only happen at 2 gt after the animation
        // started.  The vanilla piston leg lasts 2 gt and the next event can
        // only fire at that tick boundary; if the leg ran past 2 gt without a
        // new event it must be allowed to complete its full duration.  So:
        //   * if the new flip arrived BEFORE segStart + 2 gt, it is not a
        //     legitimate interrupt (treat as noise: keep the leg as is);
        //   * if segStart + 2 gt <= B < segStart + duration, it IS an interrupt
        //     -> shorten the new leg to the remaining distance (already what
        //     lenTicks does) and log it;
        //   * if B >= segStart + duration the previous leg has fully arrived
        //     -> normal new leg (distB ~ 1, lenTicks = duration), no interrupt.
        double const interruptEarliest = v.segStart + 2.0;
        double const legEnd            = v.segStart + v.segLen;
        bool const  inWindow           = (B >= interruptEarliest - 1e-6) && (B < legEnd);
        bool const  isInterrupt        = (distB < 0.999f) && inWindow;
        if (distB < 0.999f && !inWindow) {
            // out-of-window residual: do NOT shorten the new leg to the
            // residual (that would violate "2 gt untouched -> full leg").
            // The leg already has durationTicks: keep distB-driven length only
            // when it is a legal interrupt.
        }
        double const usedLen = isInterrupt ? lenTicks : durTicks;
        if (isInterrupt) {
            static std::atomic<int> s_interruptLogs{0};
            if (verboseLogging() && ::structfix::preview::diagLogCapped(s_interruptLogs, 40)) {
                try {
                    if (auto mod = ::ll::mod::NativeMod::current()) {
                        mod->getLogger().info(
                            "[StructFix][pistonArm] seg: interrupted at t={:.3f}t vs={} cur={:.3f} -> target={:.1f} "
                            "dist={:.3f} len={:.2f}t (window 2gt..{:.1f}t)",
                            B, wantSeg, curB, target, distB, usedLen, legEnd);
                    }
                } catch (...) {}
            }
        }
        v.lastFlipTime = B;
        if (usedLen > 0.0) {
            // only a legal in-window interrupt shortens the new
            // leg to the remaining distance (usedLen = lenTicks); otherwise
            // the leg gets the full durationTicks (usedLen = durTicks).  No
            // residual-based shortening outside the 2gt window.
            startSegment(v, wantSeg, curB, target, B, usedLen);
        } else {
            // already at the target: just record the phase
            v.visualState = wantSeg;
            v.segStart    = B;
            v.segLen      = 0.0;
            v.segFrom     = target;
            v.segTo       = target;
            ++v.legId;
        }
        // Ownership deadline = our leg's end (a new leg supersedes any
        // landed-handover hold).  While the native state stays "moving" the
        // deadline is pushed ahead of now below.
        v.ownerUntil = (usedLen > 0.0) ? (B + usedLen) : B;
        v.holdUntil  = 0.0;
        // ---- flip diagnostics (one line per 400 ms; ms = ticks * 50) --------
        // `tau` = evalVisualExt(v, tau) AFTER the new leg was scheduled = the
        // new leg's own value (~0.0..0.1 right at the flip).
        static unsigned long long s_flipLastMs = 0;
        unsigned long long const flipNowMs = static_cast<unsigned long long>(::GetTickCount64());
        static int s_flipLogs = 0;
        if (verboseLogging() && (s_flipLastMs == 0 || flipNowMs - s_flipLastMs >= 400)) {
            s_flipLastMs = flipNowMs;
            ++s_flipLogs;
            try {
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    mod->getLogger().info(
                        "[StructFix][pistonArm] flip: n={} vs={} cur={:.3f} residual={:.3f} len={:.2f}t "
                        "obsOff={:.0f}ms dt={:.1f}ms dur={:.1f}ms own={:.2f}t clock={} tau={:.3f} "
                        "| legFrames={} mbNative={} mbCache={} mbFrames={} cells={}",
                        s_flipLogs, wantSeg, curB, distB, usedLen, (now - B) * 50.0, d * 50.0, durTicks * 50.0,
                        v.ownerUntil - B, pistonVisualClockFromEngine() ? "tick" : "wall", evalVisualExt(v, tau),
                        v.restLegFrames, v.restMbNativeFrames, v.restMbCacheFrames, v.restMbFrames,
                        (v.mbCellsSeen ? v.mbCellsSeen : 1));
                }
            } catch (...) {}
        }
        v.restLegFrames      = 0;
        v.restMbNativeFrames = 0;
        v.restMbCacheFrames  = 0;
        v.restMbFrames       = 0;
        v.mbCellsSeen        = 0;
    }
    // Terminal states 2 (Extended) / 0 (Retracted) are NOT events: the engine
    // reports them 2 gt after the flip while our leg runs for durationTicks
    // (4 gt setting) -- the leg runs to its own end and ownership is released
    // only when now passes ownerUntil.
    // While the native state still says "moving" (1/3), keep pushing the
    // ownership deadline ahead of now (now + 2): a stopped piston stops feeding
    // it and the deadline expires on its own after 2t.  This is what keeps the
    // cells owned for any circuit period (4t/8t/12t/16t) without estimating it.
    // ownership is driven by the VISUAL leg, not by the native
    // state.  The native moving state only lasts 2 gt, but our leg can run
    // durationTicks (4 gt) and can be interrupted/re-timed mid-flight; the
    // old `state == 1 || state == 3` gate stopped feeding ownerUntil after
    // 2 gt, so the hidden cells were released while the proxy was still
    // sliding (target cell's real block showed through = "early ghost").
    // Keep ownerUntil pinned to the leg's own end while the leg is in flight.
    {
        double const legEnd = v.segStart + v.segLen;
        if (v.segLen > 1e-9 && tau < legEnd && v.ownerUntil < legEnd) v.ownerUntil = legEnd;
    }
    v.lastNativeState    = state;
    return evalVisualExt(v, tau);
}

} // namespace

// Observation at the frame's single clock sample `now`.  The timeline advance
// happens here (once per frame per piston); hidden cells, arm and proxy of the
// frame all see the same value.
// carried piston cells of the current frame (set by the BE pass).
// A pushed piston's PistonArm BE can stay on the landing cell; the timeline
// must ignore it (the carried arm path paints that arm).
namespace {
std::vector<::BlockPos> g_carriedPistonCells;
}
void clearCarriedPistonCells() {
    std::lock_guard<std::mutex> lk(g_visualMutex);
    g_carriedPistonCells.clear();
}
void setCarriedPistonCells(std::vector<::BlockPos> const& cells) {
    std::lock_guard<std::mutex> lk(g_visualMutex);
    g_carriedPistonCells = cells;
}

float notePistonObservedAt(::BlockPos const& pistonPos, int state, float nativeProgress, double now) {
    double const durTicks = static_cast<double>(g_pistonDurationTicks.load(std::memory_order_relaxed)); // TICKS
    std::lock_guard<std::mutex> lk(g_visualMutex);
    // a pushed piston's PistonArm BE on its landing cell is NOT the
    // piston's own arm timeline -- the carried arm path draws it.  Return 0
    // (retracted) and do not touch the timeline.
    for (auto const& c : g_carriedPistonCells) {
        if (c.x == pistonPos.x && c.y == pistonPos.y && c.z == pistonPos.z) return 0.0f;
    }
    auto const ins = g_pistonVisuals.emplace(posKey(pistonPos), PistonVisual{});
    if (ins.second) g_pistonVisualCount.fetch_add(1, std::memory_order_relaxed);
    auto& v = ins.first->second;
    // the observer stops while the structure window is closed
    // (editor exit).  A gap of > 100 ms (2 ticks) means the world may have
    // flipped / landed unseen: the timeline must re-sync to the native state
    // instead of trusting its frozen leg.
    bool const justReentered = v.initialized && v.lastSeen > 0.0 && (now - v.lastSeen) > 2.0;
    v.lastSeen = now;
    float const ext = observePistonLocked(v, state, nativeProgress, now, durTicks, justReentered);
    // leg diagnostics: the piston BE is in the preview's component list this
    // frame (otherwise the re-collect path is used).
    if (state == 1 || state == 3) ++v.restLegFrames;
    // one-shot diagnostic (first 400 observations of an animating piston):
    // native state/progress vs the presented ext (at tau).
    static std::atomic<int> obsLogs{0};
    if ((state == 1 || state == 3) && verboseLogging() && ::structfix::preview::diagLogCapped(obsLogs, 120)) {
        try {
            if (auto mod = ::ll::mod::NativeMod::current()) {
                mod->getLogger().info(
                    "[StructFix][pistonArm] visual: pos=({},{},{}) nativeState={} nativeProg={:.2f} ext={:.3f} dur={:.1f}t",
                    pistonPos.x, pistonPos.y, pistonPos.z, state, nativeProgress, ext,
                    g_pistonDurationTicks.load(std::memory_order_relaxed));
            }
        } catch (...) {}
    }
    return ext;
}

// Read-only timeline snapshot at the frame's single clock sample `now`.
bool pistonVisualStateReadOnlyAt(::BlockPos const& pistonPos, double now, PistonVisualState& out) {
    std::lock_guard<std::mutex> lk(g_visualMutex);
    auto it = g_pistonVisuals.find(posKey(pistonPos));
    if (it == g_pistonVisuals.end() || !it->second.initialized) return false;
    auto const& v   = it->second;
    out.owner       = segLiveForHide(v, now);
    out.visualState = v.visualState;
    out.legId       = v.legId;
    out.ext         = evalVisualExt(v, now);
    out.ownerUntil  = v.ownerUntil;
    return true;
}

// Landed probe / handover hold, called once per frame per known piston from
// the pre-build sweep with the destination cell's state:
//   - logs every change of (legId, landed) as `mb landed:` (diagnostic);
//   - while the destination is NOT landed and now is in the tail of ownership
//     ([ownerUntil - 1t, ownerUntil + grace)) AND the current leg has a valid
//     proxy capture -> arms/extends holdUntil = ownerUntil + grace;
//   - clears the hold as soon as the block lands, the leg changes, or the
//     grace expires (never hides cells forever).
void notePistonLandingAt(::BlockPos const& pistonPos, bool destLanded, double now) {
    double const tau = now;
    std::lock_guard<std::mutex> lk(g_visualMutex);
    auto it = g_pistonVisuals.find(posKey(pistonPos));
    if (it == g_pistonVisuals.end() || !it->second.initialized) return;
    auto& v = it->second;
    bool const moving = (v.visualState == 1 || v.visualState == 3);
    bool       hasCurCapture = false;
    if (auto cit = g_mbCache.find(posKey(pistonPos)); cit != g_mbCache.end()) {
        for (auto const& [ck, e] : cit->second) {
            if (e.legId == v.legId && e.wrappedBlock && e.pistonFacing >= 0 && e.pistonFacing < 6) {
                hasCurCapture = true;
                break;
            }
        }
    }
    static std::atomic<int> s_landedLogs{0};
    if (v.legId != v.lastLandedLeg || destLanded != v.lastLandedVal) {
        v.lastLandedLeg = v.legId;
        v.lastLandedVal = destLanded;
        if (verboseLogging() && ::structfix::preview::diagLogCapped(s_landedLogs, 40)) {
            try {
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    mod->getLogger().info(
                        "[StructFix][pistonArm] mb landed: piston=({},{},{}) leg={} vstate={} landed={} "
                        "ownerRemain={:.2f}t capture={}",
                        pistonPos.x, pistonPos.y, pistonPos.z, v.legId, v.visualState, destLanded ? 1 : 0,
                        v.ownerUntil - tau, hasCurCapture ? 1 : 0);
                }
            } catch (...) {}
        }
    }
    if (!moving) {
        v.holdUntil = 0.0;
        return;
    }
    if (destLanded) {
        // when the destination cell is LANDED (the real block is
        // there, 2 gt after the flip), there is nothing to hold for: the
        // hidden/ownership set must be released when the VISUAL leg ends
        // (segLiveForHide: ownerUntil = leg end = the configured duration),
        // NOT pushed to ownerUntil + kHandoverGraceTicks.  Falling through to
        // the hold-arm block below did exactly that -- for a 2 gt configured
        // duration the target cell's real block was still hidden for
        // ownerUntil + 4 (4 gt) before it appeared ("the real block always
        // shows at 4 gt regardless of the configured duration").
        // segLiveForHide now honors the hold after the leg arrives, so
        // this early clear is the instant handover (proxy end pose -> real
        // block) for the normal case where the engine lands ~1.3 gt AFTER a
        // 2 gt leg ends.
        v.holdUntil = 0.0;
        return;
    }
    // Destination not landed yet: arm / keep the bounded handover hold.
    // the hold is now what bridges the post-leg gap (see segLiveForHide):
    // it may also START after ownerUntil expired - whenever the leg already
    // arrived (tau >= ownerUntil) and the destination still holds no real
    // block, keep the cell owned up to ownerUntil + grace.  Once the block
    // lands, the destLanded branch above clears the hold immediately.
    if (hasCurCapture && tau >= v.ownerUntil - 1.0 && tau < v.ownerUntil + kHandoverGraceTicks) {
        double const want = v.ownerUntil + kHandoverGraceTicks;
        if (v.holdUntil < want) {
            static std::atomic<int> holdArmLogs{0};
            if (verboseLogging() && ::structfix::preview::diagLogCapped(holdArmLogs, 40)) {
                try {
                    if (auto mod = ::ll::mod::NativeMod::current()) {
                        mod->getLogger().info(
                            "[StructFix][pistonArm] mb hold: piston=({},{},{}) armed=+{:.2f}t ownerRemain={:.2f}t",
                            pistonPos.x, pistonPos.y, pistonPos.z, kHandoverGraceTicks, v.ownerUntil - tau);
                    }
                } catch (...) {}
            }
            v.holdUntil = want;
        }
    } else if (v.holdUntil > 0.0 && tau >= v.ownerUntil + kHandoverGraceTicks) {
        v.holdUntil = 0.0;
        static std::atomic<int> holdExpireLogs{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(holdExpireLogs, 40)) {
            try {
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    mod->getLogger().info(
                        "[StructFix][pistonArm] mb hold: piston=({},{},{}) cleared=timeout",
                        pistonPos.x, pistonPos.y, pistonPos.z);
                }
            } catch (...) {}
        }
    }
}

void setPistonAnimDuration(float ticks) {
    // range 0..4 game ticks (0 = off)
    if (ticks < 0.0f) ticks = 0.0f;
    if (ticks > 4.0f) ticks = 4.0f;
    float const prev = g_pistonDurationTicks.exchange(ticks, std::memory_order_relaxed);
    if (prev != ticks) {
        std::lock_guard<std::mutex> lk(g_visualMutex);
        g_pistonVisuals.clear();
        g_pistonVisualCount.store(0, std::memory_order_relaxed);
        g_mbCache.clear();
        g_pistonChains.clear();
    }
}

float pistonAnimDuration() {
    return g_pistonDurationTicks.load(std::memory_order_relaxed);
}

void resetPistonVisuals() {
    std::lock_guard<std::mutex> lk(g_visualMutex);
    g_pistonVisuals.clear();
    g_pistonVisualCount.store(0, std::memory_order_relaxed);
    g_mbCache.clear();
    g_pistonChains.clear();
}

// Capture one moving block of a piston for the CURRENT leg (payload + cell +
// facing).  Invalid facings are rejected so a capture can never be drawn at
// slide=(0,0,0) (a full cube sitting on cellPos).
void noteMovingBlockSeen(
    ::BlockPos const& pistonPos, ::Block const* wrappedBlock, ::BlockPos const& cellPos, int pistonFacing,
    bool expanding
) {
    if (!wrappedBlock) return;
    if (pistonFacing < 0 || pistonFacing >= 6) return;
    std::lock_guard<std::mutex> lk(g_visualMutex);
    std::uint64_t const pk = posKey(pistonPos);
    int legId = 0;
    if (auto vit = g_pistonVisuals.find(pk); vit != g_pistonVisuals.end()) {
        legId = vit->second.legId;
        ++vit->second.restMbNativeFrames;
        ++vit->second.restMbFrames;
    }
    auto& cellMap = g_mbCache[pk];
    // chain-aware: same leg + same cell -> refresh; same leg + new cell ->
    // append (a pushed row has several cells); different leg -> start a new
    // leg (drop the previous leg's entries) and reset the chain metadata.
    bool resetForNewLeg = false;
    if (!cellMap.empty()) {
        int const curLeg = cellMap.begin()->second.legId;
        if (curLeg != legId) {
            resetForNewLeg = true;
        } else {
            bool const sameCell = cellMap.size() == 1 && cellMap.begin()->first == posKey(cellPos);
            static std::atomic<int> dupLogs{0};
            if (sameCell && verboseLogging() && ::structfix::preview::diagLogCapped(dupLogs, 40)) {
                try {
                    if (auto mod = ::ll::mod::NativeMod::current()) {
                        mod->getLogger().info(
                            "[StructFix][pistonArm] mb dup-cell: piston=({},{},{}) cell=({},{},{}) leg={} (same-leg refresh)",
                            pistonPos.x, pistonPos.y, pistonPos.z, cellPos.x, cellPos.y, cellPos.z, legId);
                    }
                } catch (...) {}
            }
        }
    }
    if (resetForNewLeg) {
        // a new leg starts from a clean map: exactly the current leg's cells
        cellMap.clear();
        if (auto cit = g_pistonChains.find(pk); cit != g_pistonChains.end() && cit->second.legId != legId) {
            cit->second = PistonChain{};
        }
    }
    bool const cellIsNew = (cellMap.find(posKey(cellPos)) == cellMap.end());
    auto& e        = cellMap[posKey(cellPos)];
    e.wrappedBlock = wrappedBlock;
    e.cellPos      = cellPos;
    e.pistonPos    = pistonPos;
    e.pistonFacing = pistonFacing;
    e.expanding    = expanding;
    e.legId        = legId;
    if (cellIsNew) {
        if (auto vit = g_pistonVisuals.find(pk); vit != g_pistonVisuals.end()) ++vit->second.mbCellsSeen;
    }
}

// Full-chain record for the current leg.
// `cells[k]` = cell of chain index k (k = 0 -> piston+F), `wrappedBlocks[k]`
// its payload; the vector may be shorter than the physical row when the scan
// could not resolve a payload for a cell (that cell stays in `cells`, its
// payload is null and it is not drawn).
bool notePistonChainCells(
    ::BlockPos const& pistonPos, int pistonFacing, std::vector<::BlockPos> const& cells,
    std::vector<::Block const*> const& wrappedBlocks, bool expanding
) {
    if (pistonFacing < 0 || pistonFacing >= 6) return false;
    if (cells.empty()) return false;
    std::lock_guard<std::mutex> lk(g_visualMutex);
    std::uint64_t const pk = posKey(pistonPos);
    auto vit = g_pistonVisuals.find(pk);
    if (vit == g_pistonVisuals.end() || !vit->second.initialized) return false;
    int const legId = vit->second.legId;
    // an ordinary piston's retract leg moves NO block -> no chain, no hide,
    // no proxy (defence in depth: the sweep already skips it)
    if (!expanding && !vit->second.sticky) {
        auto& ch = g_pistonChains[pk];
        ch = PistonChain{};
        ch.legId = legId;
        ch.pistonPos = pistonPos;
        ch.facing = pistonFacing;
        ch.sticky = false;
        return false;
    }
    auto&     chain = g_pistonChains[pk];
    if (chain.legId != legId) {
        chain.legId  = legId;
        chain.cells.clear();
        chain.length = 0;
    }
    chain.pistonPos = pistonPos;
    chain.facing    = pistonFacing;
    chain.expanding = expanding;
    chain.cells     = cells;
    chain.length    = static_cast<int>(cells.size());
    chain.hideCells.clear();
    // keep the proxy cache in sync: every chain cell with a payload becomes a
    // capture entry of this leg (the same map the native BE captures feed).
        auto& cellMap = g_mbCache[pk];
    if (!cellMap.empty() && cellMap.begin()->second.legId != legId) {
        // a new leg starts from a clean map (no previous-leg entries)
        cellMap.clear();
    }
    std::size_t const n = std::min(cells.size(), wrappedBlocks.size());
    for (std::size_t k = 0; k < n; ++k) {
        if (!wrappedBlocks[k]) continue;
        chain.hideCells.push_back(cells[k]);
        auto& e        = cellMap[posKey(cells[k])];
        e.wrappedBlock = wrappedBlocks[k];
        e.cellPos      = cells[k];
        e.pistonPos    = pistonPos;
        e.pistonFacing = pistonFacing;
        e.expanding    = expanding;
        e.legId        = legId;
    }
    (void)chain;
    // log once per (piston, leg): a leg is logged when its (legId, len,
    // sticky) differs from the last logged record of that piston.
    struct ChainLogRec { int legId = -1; int len = -1; bool sticky = false; };
    static std::unordered_map<std::uint64_t, ChainLogRec> s_chainLogged;
    auto const& rec = s_chainLogged[pk];
    if (rec.legId != legId || rec.len != chain.length || rec.sticky != chain.sticky) {
        s_chainLogged[pk] = ChainLogRec{legId, chain.length, chain.sticky};
        if (verboseLogging()) {
            try {
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    std::string cs;
                    for (auto const& c : cells) cs += fmt::format("({},{},{})", c.x, c.y, c.z);
                    mod->getLogger().info(
                        "[StructFix][pistonArm] mb chain: piston=({},{},{}) leg={} len={} sticky={} cells={}",
                        pistonPos.x, pistonPos.y, pistonPos.z, legId, chain.length, chain.sticky ? 1 : 0, cs);
                }
            } catch (...) {}
        }
    }
    return true;
}

namespace {
PreviewCellPredicate g_previewCellPredicate = nullptr;
// world lookup used to infer a carried piston's facing.
CarriedArmFacingLookup g_carriedFacingLookup{};
}
void setPreviewCellPredicate(PreviewCellPredicate fn) {
    g_previewCellPredicate = fn;
}
void setCarriedArmFacingLookup(CarriedArmFacingLookup lookup) {
    g_carriedFacingLookup = lookup;
}

// the MB face-patch master switch was removed together
// with the whole face-patch block -- pure tessellator output now.

void notePistonChainSticky(::BlockPos const& pistonPos, bool sticky, int legId, bool expanding) {
    std::lock_guard<std::mutex> lk(g_visualMutex);
    std::uint64_t const pk = posKey(pistonPos);
    auto vit = g_pistonVisuals.find(pk);
    if (vit == g_pistonVisuals.end() || !vit->second.initialized) return;
    vit->second.sticky = sticky;
    auto& chain = g_pistonChains[pk];
    chain.sticky = sticky;
    // a new leg starts with an EMPTY chain (reset here for every leg: expand,
    // sticky retract, ordinary retract alike)
    if (chain.legId != legId) {
        chain = PistonChain{};
        chain.legId = legId;
        chain.pistonPos = pistonPos;
        chain.sticky = sticky;
        chain.expanding = expanding;
    }
    if (!expanding && !sticky) {
        // ordinary piston retract: nothing moves, nothing may be hidden
        chain.cells.clear();
        chain.hideCells.clear();
        chain.length = 0;
    }
}

std::size_t pistonChainLength(::BlockPos const& pistonPos) {
    std::lock_guard<std::mutex> lk(g_visualMutex);
    auto cit = g_pistonChains.find(posKey(pistonPos));
    if (cit == g_pistonChains.end()) return 0;
    auto vit = g_pistonVisuals.find(posKey(pistonPos));
    if (vit == g_pistonVisuals.end() || cit->second.legId != vit->second.legId) return 0;
    return static_cast<std::size_t>(std::max(0, cit->second.length));
}

// Proxy moving blocks.  For every piston that still OWNS its cells
// (segLiveForHide) draw each of its captured moving blocks of the CURRENT leg
// at ext(now) whenever the native BE was not collected this frame.  The block
// is therefore drawn for the whole leg from the capture, even after the native
// moving_block BE has disappeared.
void fillMovingBlocksFromCache(std::vector<MovingBlockDrawInput>& blocks) {
    fillMovingBlocksFromCache(blocks, nowTicks());
}

// carried piston arms. A piston base that is itself the payload of
// another piston's moving block (a pushed/pulled piston) has no arm of its
// own in the moving block mesh: the vanilla arm renderer draws the block but
// the self-drawn arm of the carried piston would stay at the static cell
// (or simply be missing) while the block slides.  We re-emit the carried
// piston's own arm here, offset by the carrier's slide, using the carrier's
// visual ext (the arm length is the piston's own extension while it rides).
//   * one entry per (carrier cell) whose table payload is a piston base;
//   * the arm's facing comes from the payload block's state when it has one
//     (piston state data); otherwise default +Y (the only value a generic
//     wrapped piston exposes through the block registry).
//   * the carried piston's ext: when the carried piston is NOT the one
//     driving this leg, its arm stays where its own timeline left it.  The
//     observable value is the carrier's ext (the piston rides into place);
//     the arm plate must end up flush at the carried piston's destination, so
//     the drawn ext is the carrier's ext.  This matches the vanilla picture
//     where a pushed piston's arm travels rigidly with its base.

// Explicit visual-time variant: `now` is the frame's single clock sample
// (pistonVisualClockCurrent), so the cache re-injection uses the SAME
// ownership/ext the BE pass and the build used this frame.
// Per-cell state (built by buildCellStatesLocked, defined below).
struct CellState {
    ::BlockPos     cell{};       // the leg's landing cell (what the proxy anchors on)
    ::BlockPos     pistonPos{};
    int            facing = -1;
    int            legId  = 0;
    bool           expanding = true;
    int            k = 0;        // chain index: cell = piston + k*F
    float          ext = 0.0f;   // presented ext at tau for this leg
    bool           hide  = false; // static mesh must not draw this cell
    bool           proxy = false; // a proxy must be drawn for this cell
    ::Block const* payload = nullptr;
};
std::vector<CellState> buildCellStatesLocked(std::vector<std::uint64_t> const& pistonKeys, double now);

void fillMovingBlocksFromCache(std::vector<MovingBlockDrawInput>& blocks, double now) {
    // read the per-cell table (buildCellStates): `cell.proxy` is the same bit
    // as `cell.hide`, so the proxy draw and the static-mesh suppression can
    // never disagree.
    std::lock_guard<std::mutex> lk(g_visualMutex);
    // keys of every piston that has a cache map / is known to the timeline
    std::vector<std::uint64_t> keys;
    keys.reserve(g_mbCache.size() + 8);
    for (auto& [pk, cellMap] : g_mbCache) {
        auto vit = g_pistonVisuals.find(pk);
        if (vit == g_pistonVisuals.end() || !vit->second.initialized) {
            cellMap.clear();
            continue;
        }
        keys.push_back(pk);
    }
    if (keys.empty()) return;
    auto const cells = buildCellStatesLocked(keys, now);
    for (auto const& cs : cells) {
        if (!cs.proxy || !cs.payload) continue;
        if (cs.facing < 0 || cs.facing >= 6) continue;
        // an ORDINARY piston's retract leg moves NO block: even if a
        // payload-carrying candidate slipped through (cache/scan residue), the
        // proxy must never be drawn for it -- this was the `ordinaryRetractProxy`
        // count in the audit (it should stay 0).  Check the timeline directly.
        {
            auto vit = g_pistonVisuals.find(posKey(cs.pistonPos));
            if (vit != g_pistonVisuals.end() && vit->second.initialized) {
                PistonVisualState vs{};
                vs.owner       = segLiveForHide(vit->second, now);
                vs.visualState = vit->second.visualState;
                vs.legId       = vit->second.legId;
                vs.ext         = evalVisualExt(vit->second, now);
                vs.ownerUntil  = vit->second.ownerUntil;
                if (isOrdinaryRetract(vs, vit->second.sticky)) continue;
            }
        }
        if (g_previewCellPredicate && !g_previewCellPredicate(cs.cell)) continue;
        bool seen = false;
        for (auto const& b : blocks) {
            if (b.cellPos.x == cs.cell.x && b.cellPos.y == cs.cell.y && b.cellPos.z == cs.cell.z) {
                seen = true;
                break;
            }
        }
        if (seen) continue;
        // world = piston + (k + ext - to) * F  (to = 1 expand / 0 retract)
        float const to   = cs.expanding ? 1.0f : 0.0f;
        int const   k    = cs.k;
        float const sk   = (k > 0) ? (static_cast<float>(k) + cs.ext - to) : (1.0f + cs.ext);
        ::Vec3 slide{0.0f, 0.0f, 0.0f};
        slide.x = kFacingDir[cs.facing][0] * sk + static_cast<float>(cs.pistonPos.x) - static_cast<float>(cs.cell.x);
        slide.y = kFacingDir[cs.facing][1] * sk + static_cast<float>(cs.pistonPos.y) - static_cast<float>(cs.cell.y);
        slide.z = kFacingDir[cs.facing][2] * sk + static_cast<float>(cs.pistonPos.z) - static_cast<float>(cs.cell.z);
        MovingBlockDrawInput mb;
        mb.wrappedBlock = cs.payload;
        mb.expanding    = cs.expanding;
        mb.cellPos      = cs.cell;
        mb.posX         = static_cast<float>(cs.cell.x) + 0.5f;
        mb.posY         = static_cast<float>(cs.cell.y) + 0.5f;
        mb.posZ         = static_cast<float>(cs.cell.z) + 0.5f;
        mb.slideX       = slide.x;
        mb.slideY       = slide.y;
        mb.slideZ       = slide.z;
        mb.progress     = cs.ext;
        mb.pistonPos    = cs.pistonPos;
        mb.pistonFacing = cs.facing;
        blocks.push_back(mb);
    }
    for (auto const& cs : cells) {
        if (!cs.proxy) continue;
        auto vit = g_pistonVisuals.find(posKey(cs.pistonPos));
        if (vit != g_pistonVisuals.end()) {
            ++vit->second.restMbCacheFrames;
            ++vit->second.restMbFrames;
        }
    }
}

// Frame-pinned entry points (single clock sample per frame; no lag).

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kPx = 1.0f / 16.0f;

// Fixed-face brightness table, keyed by the WORLD normal (after facing + roll)
// so "up bright / down dark" holds for every piston facing.  MEASURED
// (2027-01-02 F9 shots, two opposing test arms): the arm material receives NO
// directional term from the shader at all -- the same
// physical face of the two arms renders identical raw luminance (big-face
// 130.7 vs 130.7, tops 131.3 vs 131.5), i.e. flat.  The vanilla entity-VS
// shade term this path inherits only keys off N.y * TILE_LIGHT_COLOR.w, and
// side faces have N.y = 0, so side contrast must come entirely from this CPU
// table.  Values = the classic vanilla terrain table (the exact
// table the block path carries baked in its vertex colours, measured 1.0 /
// 0.800 / 0.600 on the same shots): +Y 1.0 | -Y 0.5 | +-X 0.6 | +-Z 0.8.
// (History: in-game-tuned 1.00/0.42/0.60/0.82 -> noon entity-VS table
// 1.0/0.45/0.625/0.825 with an ON handoff to the shader -> that handoff left
// arms completely flat in the ON mode, which read as "arm too bright, low
// contrast" -> classic table in both modes.)
float faceBrightness(glm::vec3 const& nWorld) {
    float const ny = nWorld.y;
    if (ny > 0.5f) return 1.0f;
    if (ny < -0.5f) return 0.5f;
    if (std::abs(nWorld.x) > 0.9f) return 0.6f;
    if (std::abs(nWorld.z) > 0.9f) return 0.8f;
    return 1.0f;
}

unsigned shadeColor(unsigned argb, float f) {
    auto ch = [&](int shift) {
        return static_cast<unsigned>(std::lround(((argb >> shift) & 255u) * f)) << shift;
    };
    return (argb & 0xff000000u) | ch(16) | ch(8) | ch(0);
}

// local +Y -> world facing (Bedrock facing_direction 0:-Y 1:+Y 2:+Z 3:-Z 4:+X 5:-X)
glm::mat4 facingMatrix(int facing) {
    switch (facing) {
    case 0: return glm::rotate(glm::mat4(1.0f), kPi, glm::vec3(1, 0, 0));
    case 1: return glm::mat4(1.0f);
    case 2: return glm::rotate(glm::mat4(1.0f), kPi * 0.5f, glm::vec3(1, 0, 0));
    case 3: return glm::rotate(glm::mat4(1.0f), -kPi * 0.5f, glm::vec3(1, 0, 0));
    case 4: return glm::rotate(glm::mat4(1.0f), -kPi * 0.5f, glm::vec3(0, 0, 1));
    case 5: return glm::rotate(glm::mat4(1.0f), kPi * 0.5f, glm::vec3(0, 0, 1));
    default: return glm::mat4(1.0f);
    }
}

// v0.5.3-v19.4.57 (user feedback on the arm orientation): the whole arm must
// be additionally rolled about its push axis per facing.  The local +Y axis
// is mapped to the world push direction by facingMatrix; rolling about the
// LOCAL +Y (= the push axis) before facingMatrix gives the world-equivalent
// rotation about the push axis.  Numbers are the user's: +X clockwise 90,
// -Y (facing 0) 180, -X counter-clockwise 90, +Z (facing 2) 180; +Y (1) and
// -Z (3) are unchanged.
glm::mat4 facingRollMatrix(int facing) {
    switch (facing) {
    case 4: return glm::rotate(glm::mat4(1.0f), -kPi * 0.5f, glm::vec3(0, 1, 0)); // +X: clockwise 90 about push axis
    case 0: return glm::rotate(glm::mat4(1.0f), kPi,            glm::vec3(0, 1, 0)); // -Y: 180
    case 5: return glm::rotate(glm::mat4(1.0f), kPi * 0.5f,     glm::vec3(0, 1, 0)); // -X: counter-clockwise 90
    case 2: return glm::rotate(glm::mat4(1.0f), kPi,            glm::vec3(0, 1, 0)); // +Z: 180
    default: return glm::mat4(1.0f);
    }
}

// Piston-arm dedicated texture: textures/entity/pistonarm/pistonArm.png
// (128x32).  v0.5.3-v19.4.45: earlier versions wrongly used the piston BLOCK
// tiles (piston_top / piston_side = the handheld piston item look).
// Layout measured from the sheet (texels):
//   [0..63]   x [0..19]   wood strip with iron bands -> 6x8x6 column sides
//   [64..79]  x [4..11]   small wood+iron cap        -> 4x8x4 rod
//   [64..87]  x [18..31]  head plank (24x14)         -> 16x4x16 plate
constexpr float kTexW = 128.0f;
constexpr float kTexH = 32.0f;

// Which UV table appendArmGeometry must use while building the CURRENT
// template (set right before buildTemplate; see drawPistonArmsBatch):
//   0 = vanilla 128x32 sheet + span/512 proportional inset (fallback, when
//       the padded sheet has not been registered yet);
//   1 = StructFix padded 128x128 sheet (arm_sheet_pad::paddedRect), zero UV
//       inset -- every rect sits in a 4 px edge-colour slot so bilinear and
//       mip sampling never bleed across rects.
int g_armUvMode = 0;


// v0.5.3-v19.4.57: local copy of the safe-memory probe (MaxPreview.cpp has
// its own static readableWindow with the same logic); used to validate the
// constant-buffer descriptors before poking the tile-light slots.
size_t readableWindowLocal(unsigned char const* p, size_t cap, bool writable = false) {
    if (!p) return 0;
    ::MEMORY_BASIC_INFORMATION mbi{};
    if (!::VirtualQuery(p, &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if (writable) {
        constexpr DWORD kWriteBits = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (!(mbi.Protect & kWriteBits)) return 0;
    }
    auto* end = static_cast<unsigned char*>(mbi.BaseAddress) + mbi.RegionSize;
    return std::min<size_t>(cap, static_cast<size_t>(end - p));
}

std::mutex g_armMutex;

// v0.5.3-v19.5.11 (optimisation step 2): per-arm pre-work caching.
// Step-1 measurement (v19.5.10): renderMesh costs ~0.006 ms/arm while the
// pre-work costs ~1.07 ms/arm -> ~85 ms/frame for 80 arms.  The pre-work
// repeated these engine queries for every single arm every frame:
//   * TextureGroup::getTexture("pistonArm.png")  (per arm, per frame)
//   * getBlockEntityRenderDispatcher().mRenderers[...] lookup
//   * mBlockMaterials[...].get() material ptr fetch
// Cache them once; only re-query when the cached handle is null (texture /
// material failed to load yet) so the first frames still fill the cache.
struct ArmRenderCache {
    ::MovingBlockActorRenderer* moving = nullptr;
    // stored in std::optional so the cached objects are only created by copy
    // from a real engine value (MaterialPtr / TexturePtr have no exported
    // default ctor, so they must not be value-initialised anywhere).
    std::optional<::mce::MaterialPtr> materialPtr{};
    // v0.5.3-v19.6.2: one entry per arm texture: [0] pistonArm.png (normal
    // piston), [1] pistonArmSticky.png (sticky piston).
    std::optional<::mce::TexturePtr>  armTex[2]{};
    bool                              armsResolved[2]{false, false};
    // Which sheet armTex[texIndex] holds: 0 = vanilla 128x32 (span/512 inset
    // fallback), 1 = StructFix padded 128x128 (zero inset), -1 = unresolved.
    // Invalidated together with armTex (pack reload); mode 0 keeps an
    // opportunistic upgrade path to mode 1 once the padded sheet appears.
    int                               sheetMode[2]{-1, -1};
    // textureVariant[0] = normal arm texture, [1] = sticky arm texture;
    // built lazily and invalidated together with armTex (pack reload).
    std::optional<std::variant<std::monostate, ::mce::TexturePtr, ::mce::ClientTexture, ::mce::ServerTexture>> textureVariant[2]{};
};
ArmRenderCache g_armCache;

// Build the arm geometry for extension `ext` (0..1 blocks) and facing.
// Local frame: origin = the piston cell CENTER, +Y = push direction, units =
// pixels (16 per block), x/z centred on 0 (span -8..8).
//
// Bedrock piston arm (user-confirmed, see 活塞臂示意图.png):
//   16(x) x 4(y) x 16(z)  head plate   (topmost when extended)
//    4(x) x 8(y) x  4(z)  rod          (4x4 hydraulic rod)
//    6(x) x 8(y) x  6(z)  thick column (6x6 column, nested)
//
// Extended: plate on top, the 4x8x4 rod comes out under the plate and its
// lower half sits in the 6x8x6 column, which rests on the piston base.
// Retracted: the 16x4x16 plate lies directly on the piston base cell; inside
// the base cell the 6x8x6 column nests inside the 16x16 base and the 4x8x4
// rod nests inside the 6x8x6 column (top view: 16x16 base > 6x6 > 4x4).  From
// outside only the plate (and the piston base block) is visible.
//
// Parameterisation (pixels, +Y = out of the base, base cell y [-8, +8]):
//   plate : retracted y [8, 12]  (lies on the base cell top face y=8)
//           extended  y [24, 28]  (one cell further out)
//   column: always inside the base cell, y [-8, 0]  (fixed, nested)
//   rod   : retracted y [-8, 0] (hidden inside the column)
//           extended  y [0, 16]  (pushed out from the column's top)
// v0.5.3-v19.5.12: emit the arm geometry for one arm into `data`.  `offset` is
// the arm's centre in the mesh's local space (0 for the single-arm mesh; the
// arm position for a batched mesh).  Everything else (boxes, atlas rects,
// rot/mirror, world-normal brightness) is the final v19.4.5x/v19.5.x rules.
void appendArmGeometry(::mce::MeshData& data, int facing, float ext, glm::vec3 const& offset) {
    struct Box { glm::vec3 lo, hi; };
    std::vector<Box> boxes;

    // v0.5.3-v19.4.50: per user feedback, ONLY the extended 6x8x6 column moves
    // DOWN 4 px (y 8..16 -> 4..12); rod and plate stay at the v19.4.49
    // (v19.4.47) positions, retracted unchanged.
    float const reach = ext * 16.0f;
    // 6x8x6 thick column: retracted y -4..4, extended y 4..12.
    float const yCol = -4.0f + reach * 0.75f - ext * 4.0f;
    boxes.push_back({{-3.0f, yCol, -3.0f}, {3.0f, yCol + 8.0f, 3.0f}});
    // 4x8x4 rod: retracted y -4..4, extended y 12..20.
    float const yRod = -4.0f + reach;
    boxes.push_back({{-2.0f, yRod, -2.0f}, {2.0f, yRod + 8.0f, 2.0f}});
    // 16x4x16 plate: retracted y 4..8, extended y 20..24.
    float const yPlate = 4.0f + reach;
    boxes.push_back({{-8.0f, yPlate, -8.0f}, {8.0f, yPlate + 4.0f, 8.0f}});

    // v0.5.3-v19.5.8: the face-brightness table is keyed by the WORLD face
    // normal (facingMatrix * facingRollMatrix), so it must be rotated by the
    // same transform as the vertices.
    glm::mat3 const rot3(glm::mat3(facingMatrix(facing) * facingRollMatrix(facing)));
    unsigned const  white = 0xffffffffu;

    // v0.5.3-v19.4.51: the pistonArm.png sheet is a simple face atlas (user's
    // spec): red = top face, blue = bottom face, green = side faces (bright
    // green / dark green alternate per side).  Rectangles measured from the
    // sheet (texels, 128x32) -- see the full table in PistonArmPreview.h:
    //   region A (x 0..63,  y 0..19)  -> 16x4x16 PLATE   (16 px strips; red
    //       x16..31 y0..15, blue x32..47 y0..15, sides y16..19 at x 0/16/32/48)
    //   region B (x 64..79, y 4..11)  -> 4x8x4 ROD       (four 4x8 sides at
    //       x 64/68/72/76; caps reuse the column's red/blue)
    //   region C (x 64..87, y 18..31) -> 6x8x6 COLUMN    (6 px strips; red
    //       x70..75 y18..23, blue x76..81 y18..23, sides y24..31 at x 64/70/76/82)
    // v19.4.51 had A and C on the wrong parts (A = plate, C = column is right).
    // emitFace: uvRect = (uMin, vMin, uMax, vMax) normalised atlas rect,
    // `rot` = clockwise quarter-turns (0..3) and `mirror` = mirror the rect
    // horizontally (applied BEFORE rot).
    //
    // v0.5.3-v19.4.54 (user: "现在所有除了底面的贴图都是镜像的"): the quad corner
    // order emitted here maps the rect's u axis to the face's e1w axis, which
    // runs the opposite way to the vanilla block face mapping -> every face
    // rendered mirror-image.  `mirror` flips u for all faces so the atlas reads
    // the same way as on a normal block face; the bottom faces (-Y) are the
    // ones the user reported as already correct, so they get mirror = false.
    // With mirror enabled the same `rot` turns the visible image the OPPOSITE
    // way compared with the unmirrored basis (180 deg is mirror-invariant).
    auto emitFace = [&](Box const& b, glm::vec3 const& nLocal, glm::vec3 const& e1, glm::vec3 const& e2,
                        glm::vec2 const& uvMin, glm::vec2 const& uvMax, int rot, bool mirror) {
        // the rects already carry their edge handling from pairUV() below:
        // padded sheet (mode 1) = exact rect bounds, zero inset; vanilla
        // fallback (mode 0) = span/512 proportional inset per side.
        glm::vec2 const insMin = uvMin;
        glm::vec2 const insMax = uvMax;
        glm::vec3 const c  = (b.lo + b.hi) * 0.5f;
        float const     ln = 0.5f * glm::dot(glm::abs(nLocal), (b.hi - b.lo));
        float const     l1 = 0.5f * glm::dot(glm::abs(e1), (b.hi - b.lo));
        float const     l2 = 0.5f * glm::dot(glm::abs(e2), (b.hi - b.lo));
        glm::vec3 const fc  = c + nLocal * ln;
        glm::vec3 const h2  = e2 * l2;
        glm::vec3 const e1w = (glm::dot(glm::cross(e1, e2), nLocal) < 0.0f) ? -e1 : e1;
        glm::vec3 const h1w = e1w * l1;
        glm::vec3 const q[4] = {
            (fc - h1w - h2) * kPx, (fc + h1w - h2) * kPx, (fc + h1w + h2) * kPx, (fc - h1w + h2) * kPx
        };
        // v0.5.3-v19.5.8: brightness from the WORLD normal (facingMatrix AND
        // facingRollMatrix -- the roll is part of the draw transform, so the
        // local face that visually points up gets the "up" brightness).
        glm::vec3 const nW  = glm::normalize(rot3 * nLocal);
        unsigned const  col = shadeColor(white, faceBrightness(nW));
        // corner index k = 0:(left,top) 1:(right,top) 2:(right,bottom) 3:(left,bottom)
        // (vertex-space columns before rot).  Mirror swaps the left/right of the
        // RECT (not the vertex), i.e. flips `right`.  Then the rect corner that
        // lands on vertex k is (k + rot) mod 4.
        for (int k = 0; k < 4; ++k) {
            int const src = (k + rot) & 3;
            bool      right = (src == 1 || src == 2);
            bool const down = (src == 2 || src == 3);
            if (mirror) right = !right;
            glm::vec2 const uv{
                right ? insMax.x : insMin.x,
                down ? insMax.y : insMin.y
            };
            data.mPositions->push_back(q[k] + offset);
            data.mColors->push_back(col);
            // Real world normal.  (The old directionLight-off flattened
            // up-normal branch is gone; the vertex colour carries the whole
            // classic face table either way.)
            data.mNormals->push_back(glm::vec4{nW, 0.0f});
            data.mTextureUVs[0]->emplace_back(uv.x, uv.y);
            data.mTextureUVs[1]->emplace_back(0.0f, 0.0f);
            data.mTextureUVs[2]->emplace_back(0.0f, 0.0f);
        }
    };

    // --- per-region UV rectangles ---------------------------------------------
    // Names follow the PARTS: `col*` = the 16 px strips of region A which
    // belong to the 16x4x16 PLATE (box 2); `plt*` = the 6 px strips of
    // region C which belong to the 6x8x6 COLUMN (box 0); `rod*` = region B.
    // (An old naming mix-up from when A/C were swapped; the values below are
    // the corrected bindings.)
    // region A (16 px strips) -> 16x4x16 plate: red/blue 16x16 at x16..31 /
    // x32..47 y0..15; sides four 16x4 strips y16..19 in order +X,-X,+Z,-Z.
    // UV mode 1 (StructFix padded sheet): rects come from
    // arm_sheet_pad::paddedRect() in the 128x128 padded layout and the inset
    // is ZERO -- each rect sits in its own 4 px edge-colour slot, so bilinear
    // and mip sampling can never bleed across rects.
    // UV mode 0 (vanilla 128x32 sheet fallback): rects come from
    // arm_sheet_pad::sourceRect() with the same proportional span/512 inset
    // the static preview uses (the previous 1/512-texel fixed inset left this
    // sheet visually sharper than adjacent inset blocks, acting as a ruler
    // that exposed their trimmed edges).
    auto pairUV = [&](int idx) -> std::pair<glm::vec2, glm::vec2> {
        if (g_armUvMode == 1) {
            auto const& r = ::structfix::arm_sheet_pad::paddedRect(idx);
            return {
                {static_cast<float>(r.x0) / ::structfix::arm_sheet_pad::kSheetW,
                 static_cast<float>(r.y0) / ::structfix::arm_sheet_pad::kSheetH},
                {static_cast<float>(r.x1) / ::structfix::arm_sheet_pad::kSheetW,
                 static_cast<float>(r.y1) / ::structfix::arm_sheet_pad::kSheetH}
            };
        }
        auto const& r = ::structfix::arm_sheet_pad::sourceRect(idx);
        glm::vec2   mn{static_cast<float>(r.x0) / kTexW, static_cast<float>(r.y0) / kTexH};
        glm::vec2   mx{static_cast<float>(r.x1) / kTexW, static_cast<float>(r.y1) / kTexH};
        // FIXED span/512: the vanilla arm sheet has NO padding, so this inset
        // must NOT follow the terrain-atlas divisor (which drops to 0 when the
        // engine/AtlasPad padded atlas is active -- that coupling was exactly
        // what exposed the arm seams).  Once the padded sheet is registered
        // the preview switches to mode 1 with zero inset instead.
        constexpr float kVanillaInsetDiv = 512.0f;
        float const     eu               = (mx.x - mn.x) / kVanillaInsetDiv;
        float const     ev               = (mx.y - mn.y) / kVanillaInsetDiv;
        mn = glm::vec2{mn.x + eu, mn.y + ev};
        mx = glm::vec2{mx.x - eu, mx.y - ev};
        return {mn, mx};
    };
    auto const [colTopMin, colTopMax] = pairUV(0);
    auto const [colBotMin, colBotMax] = pairUV(1);
    auto const [colSXpMin, colSXpMax] = pairUV(2);
    auto const [colSXnMin, colSXnMax] = pairUV(3);
    auto const [colSZpMin, colSZpMax] = pairUV(4);
    auto const [colSZnMin, colSZnMax] = pairUV(5);
    // region B: 4x8x4 rod.  four 4x8 strips at x 64..79, y 4..11.
    auto const [rodSXpMin, rodSXpMax] = pairUV(6);
    auto const [rodSXnMin, rodSXnMax] = pairUV(7);
    auto const [rodSZpMin, rodSZpMax] = pairUV(8);
    auto const [rodSZnMin, rodSZnMax] = pairUV(9);
    // region C (6 px strips) -> 6x8x6 column: red/blue 6x6 at x70..75 /
    // x76..81 y18..23; sides four 6x8 strips y24..31 in order +X,-X,+Z,-Z.
    auto const [pltTopMin, pltTopMax] = pairUV(10);
    auto const [pltBotMin, pltBotMax] = pairUV(11);
    auto const [pltSXpMin, pltSXpMax] = pairUV(12);
    auto const [pltSXnMin, pltSXnMax] = pairUV(13);
    auto const [pltSZpMin, pltSZpMax] = pairUV(14);
    auto const [pltSZnMin, pltSZnMax] = pairUV(15);

    // v0.5.3-v19.4.52: ids 1 and 2 swapped (user: "粗柱和头板互换了") --
    // boxes[0] was drawn with the plate's region C texels and boxes[2] with
    // the column's region A texels.  Also the rod side rotations reported by
    // the user: z-facing faces are upside-down (rot 2), x-facing faces are
    // turned 90 deg clockwise (rot 1).
    // v0.5.3-v19.4.55: after v19.4.54 the user reported A (plate) and C
    // (column) x-facing sides are upside down, and B (rod) -X side is upside
    // down.  Upside down = 180 deg -> + 2 mod 4 on those rot values (180 deg is
    // mirror-invariant so the mirrored basis does not change it).
    //   A/C: +X 1 -> 3, -X 3 -> 1 ;  B: -X 3 -> 1
    // box 0: 6x8x6 column -> region C (6 px strips).
    {
        auto const& b = boxes[0];
        emitFace(b, {1, 0, 0},  {0, 1, 0}, {0, 0, 1}, pltSXpMin, pltSXpMax, 3, true);   // +X : rotated 180 vs v19.4.54
        emitFace(b, {-1, 0, 0}, {0, 1, 0}, {0, 0, 1}, pltSXnMin, pltSXnMax, 1, true);   // -X : rotated 180 vs v19.4.54
        emitFace(b, {0, 1, 0},  {1, 0, 0}, {0, 0, 1}, pltTopMin, pltTopMax, 2, true);
        emitFace(b, {0, -1, 0}, {1, 0, 0}, {0, 0, 1}, pltBotMin, pltBotMax, 2, false);  // bottom: not mirrored
        emitFace(b, {0, 0, 1},  {1, 0, 0}, {0, 1, 0}, pltSZpMin, pltSZpMax, 2, true);
        emitFace(b, {0, 0, -1}, {1, 0, 0}, {0, 1, 0}, pltSZnMin, pltSZnMax, 2, true);
    }
    // box 1: 4x8x4 rod -> region B.
    {
        auto const& b = boxes[1];
        emitFace(b, {1, 0, 0},  {0, 1, 0}, {0, 0, 1}, rodSXpMin, rodSXpMax, 3, true);   // +X : unchanged (ok in v19.4.54)
        emitFace(b, {-1, 0, 0}, {0, 1, 0}, {0, 0, 1}, rodSXnMin, rodSXnMax, 1, true);   // -X : rotated 180 vs v19.4.54
        emitFace(b, {0, 1, 0},  {1, 0, 0}, {0, 0, 1}, colTopMin, colTopMax, 0, true);
        emitFace(b, {0, -1, 0}, {1, 0, 0}, {0, 0, 1}, colBotMin, colBotMax, 0, false);
        emitFace(b, {0, 0, 1},  {1, 0, 0}, {0, 1, 0}, rodSZpMin, rodSZpMax, 2, true);
        emitFace(b, {0, 0, -1}, {1, 0, 0}, {0, 1, 0}, rodSZnMin, rodSZnMax, 2, true);
    }
    // box 2: 16x4x16 plate -> region A (16 px strips).
    {
        auto const& b = boxes[2];
        emitFace(b, {1, 0, 0},  {0, 1, 0}, {0, 0, 1}, colSXpMin, colSXpMax, 3, true);   // +X : rotated 180 vs v19.4.54
        emitFace(b, {-1, 0, 0}, {0, 1, 0}, {0, 0, 1}, colSXnMin, colSXnMax, 1, true);   // -X : rotated 180 vs v19.4.54
        emitFace(b, {0, 1, 0},  {1, 0, 0}, {0, 0, 1}, colTopMin, colTopMax, 2, true);
        emitFace(b, {0, -1, 0}, {1, 0, 0}, {0, 0, 1}, colBotMin, colBotMax, 2, false);
        emitFace(b, {0, 0, 1},  {1, 0, 0}, {0, 1, 0}, colSZpMin, colSZpMax, 2, true);
        emitFace(b, {0, 0, -1}, {1, 0, 0}, {0, 1, 0}, colSZnMin, colSZnMax, 2, true);
    }

    auto& en = *data.mFieldEnabled;
    en.fill(false);
    en[0] = en[1] = en[4] = en[5] = true;
}


// v0.5.3-v19.5.12: shared render-state prep for the arm path (per-arm and
// batched).  Resolves the material / texture once, the three constant slots
// once, and runs the once-per-frame setupShaderParameters + constant write.
struct ArmConstSlots {
    float* tileLight = nullptr;
    float* tileIntensity = nullptr;
    float* overlay = nullptr;
    unsigned char* tileLightDesc = nullptr;
    unsigned char* tileIntensityDesc = nullptr;
    unsigned char* overlayDesc = nullptr;
    void resolve(::ScreenContext& screen) {
        if (tileLight && tileIntensity && overlay) return;
        *this = ArmConstSlots{};
        if (::mce::ActorConstants* eb0 = &screen.constantBuffers.entityConstantBuffer.get()) {
            auto res = [](::mce::ShaderConstantFloat4* c, float** slotOut, unsigned char** descOut) {
                if (!c) return;
                auto* d = reinterpret_cast<unsigned char*>(c);
                if (readableWindowLocal(d, 0x60) < 0x60) return;
                void* slot = nullptr;
                std::memcpy(&slot, d + 0x40, sizeof(slot));
                if (!slot || readableWindowLocal(static_cast<unsigned char*>(slot), 16, true) < 16) return;
                *slotOut = static_cast<float*>(slot);
                *descOut = d;
            };
            res(eb0->TILE_LIGHT_COLOR, &tileLight, &tileLightDesc);
            res(eb0->OVERLAY_COLOR, &overlay, &overlayDesc);
            if (eb0->TILE_LIGHT_INTENSITY) {
                auto* d2 = reinterpret_cast<unsigned char*>(eb0->TILE_LIGHT_INTENSITY);
                if (readableWindowLocal(d2, 0x60) >= 0x60) {
                    void* islot = nullptr;
                    std::memcpy(&islot, d2 + 0x40, sizeof(islot));
                    if (islot && readableWindowLocal(static_cast<unsigned char*>(islot), 8, true) >= 8) {
                        tileIntensity = static_cast<float*>(islot);
                        tileIntensityDesc = d2;
                    }
                }
            }
        }
    }
    void setConsts() const {
        if (tileLight) {
            tileLight[0] = 1.0f; tileLight[1] = 1.0f; tileLight[2] = 1.0f; tileLight[3] = 1.0f;
            if (tileLightDesc) tileLightDesc[0x31] = 1;
        }
        if (tileIntensity) {
            tileIntensity[0] = 1.0f; tileIntensity[1] = 1.0f;
            if (tileIntensityDesc) tileIntensityDesc[0x31] = 1;
        }
        if (overlay) {
            overlay[0] = 0.0f; overlay[1] = 0.0f; overlay[2] = 0.0f; overlay[3] = 0.0f;
            if (overlayDesc) overlayDesc[0x31] = 1;
        }
    }
};
ArmConstSlots g_constSlots;

// Once per frame (30 ms gap rule): setupShaderParameters + constants.  Returns
// true when it ran the full setup (first arm of a frame).
bool armFrameSetup(::MinecraftUIRenderContext& context, ::ScreenContext& screen) {
    g_constSlots.resolve(screen);
    static DWORD lastSetupTick = 0;
    DWORD const  now = ::GetTickCount();
    if (lastSetupTick == 0 || DWORD(now - lastSetupTick) > 30u) {
        lastSetupTick = now;
        if (::BlockSource* region = context.mClient.getRegion()) {
            if (::LightTexture* lightTex = context.mClient.getLightTexture()) {
                ::BrightnessPair bright;
                bright.sky->mValue   = 15;
                bright.block->mValue = 15;
                ::ActorShaderManager::setupShaderParameters(
                    screen, *region, bright, glm::vec4{1, 1, 1, 1}, 1.0f, false, *lightTex,
                    ::Vec2{1.0f, 1.0f}, ::Vec4{0, 0, 1, 1}
                );
            }
        }
        g_constSlots.setConsts();
        return true;
    }
    g_constSlots.setConsts();
    return false;
}

using ArmTexVariant = std::variant<std::monostate, ::mce::TexturePtr, ::mce::ClientTexture, ::mce::ServerTexture>;

// v0.5.3-v19.6.2: is the cached texture handle actually uploaded, or is it
// still the missing/placeholder texture (pink/black) because the texture
// group had not finished loading when it was first queried?  A placeholder
// handle is NOT cached: the next frame re-queries getTexture() so the real
// image replaces it as soon as the group finishes loading.
bool texturePtrIsReal(::mce::TexturePtr const& tp) {
    if (!tp.mClientTexture) return false;
    try {
        auto const& d = *tp.mClientTexture;
        if (d.mIsMissingTexture == ::IsMissingTexture::Yes) return false;
        if (d.mTextureLoadState == ::TextureLoadState::UnloadedBit) return false;
        return true;
    } catch (...) {
        return false;
    }
}

// Resolve material + BOTH arm textures (cached per texture).  Returns false
// when the material or the requested texture is not available yet.
//   texIndex 0 = textures/entity/pistonarm/pistonArm.png        (normal arm)
//   texIndex 1 = textures/entity/pistonarm/pistonArmSticky.png  (sticky arm)
// A texture that is missing/unloaded is not cached; the caller falls back to
// the block atlas for that arm until the real texture appears.
bool armResources(
    ::MinecraftUIRenderContext& context, ::mce::MaterialPtr const*& materialOut, ArmTexVariant const*& texOut,
    int texIndex
) {
    ::IClientInstance& client = context.mClient;
    if (!g_armCache.moving) {
        g_armCache.moving = static_cast<::MovingBlockActorRenderer*>(
            client.getBlockEntityRenderDispatcher().mRenderers.get()[::BlockActorRendererId::MovingBlock].get()
        );
    }
    ::MovingBlockActorRenderer* moving = g_armCache.moving;
    if (!moving) return false;
    if (!g_armCache.materialPtr) {
        ::mce::MaterialPtr tmp = moving->mBlockMaterials[static_cast<int>(::BlockRenderLayer::RenderlayerOpaque)].get();
        if (!tmp.mRenderMaterialInfoPtr) {
            tmp = moving->mBlockMaterials[static_cast<int>(::BlockRenderLayer::RenderlayerBlend)].get();
        }
        if (tmp.mRenderMaterialInfoPtr) g_armCache.materialPtr.emplace(std::move(tmp));
    }
    if (!g_armCache.materialPtr) return false;
    if (texIndex < 0 || texIndex > 1) texIndex = 0;
    if (!g_armCache.armsResolved[texIndex]) {
        try {
            auto tg = client.getTextureGroup();
            if (tg) {
                // TexturePtr has no exported default ctor -- keep the candidate
                // in std::optional instead.
                std::optional<::mce::TexturePtr> resolved{};
                int                              mode = -1;
                // Preferred: StructFix padded sheet (zero-inset sampling).
                // GATED by paddedReady(): only a sheet WE registered counts.
                // For a never-registered path getTexture() can hand back a
                // placeholder that passes texturePtrIsReal() (purple-black
                // caching; observed with custom resource packs whose entity
                // sheets bypass our uploadTexture overload entirely).
                if (::structfix::arm_sheet_pad::paddedReady(texIndex)) {
                    ::Core::PathView const pv(::structfix::arm_sheet_pad::paddedPath(texIndex));
                    ::ResourceLocation const loc(pv);
                    ::mce::TexturePtr paddedTex =
                        tg->getTexture(loc, false, std::nullopt, ::cg::TextureSetLayerType::Color);
                    if (texturePtrIsReal(paddedTex)) {
                        resolved.emplace(std::move(paddedTex));
                        mode = 1;
                    }
                }
                // Fallback: vanilla sheet + span/512 inset (never worse than
                // the pre-padded behaviour).
                if (mode < 0) {
                    ::Core::PathView const pv(::structfix::arm_sheet_pad::vanillaPath(texIndex));
                    ::ResourceLocation const loc(pv);
                    ::mce::TexturePtr vanillaTex =
                        tg->getTexture(loc, false, std::nullopt, ::cg::TextureSetLayerType::Color);
                    if (texturePtrIsReal(vanillaTex)) {
                        resolved.emplace(std::move(vanillaTex));
                        mode = 0;
                    }
                }
                if (mode >= 0) {
                    g_armCache.armTex[texIndex].emplace(std::move(*resolved));
                    g_armCache.armsResolved[texIndex] = true;
                    g_armCache.sheetMode[texIndex]    = mode;
                    g_armCache.textureVariant[texIndex].reset();
                    try {
                        if (auto mod = ::ll::mod::NativeMod::current()) {
                            mod->getLogger().info(
                                "[StructFix][pistonArm] texture resolved: {} (index {}, sheet mode {})",
                                mode == 1 ? ::structfix::arm_sheet_pad::paddedPath(texIndex)
                                          : ::structfix::arm_sheet_pad::vanillaPath(texIndex),
                                texIndex, mode
                            );
                        }
                    } catch (...) {}
                } else {
                    static std::atomic<int> placeholderLogged[2]{0, 0};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(placeholderLogged[texIndex], 4)) {
                        try {
                            if (auto mod = ::ll::mod::NativeMod::current()) {
                                mod->getLogger().info(
                                    "[StructFix][pistonArm] texture {} not ready yet (placeholder) -> fallback atlas this frame",
                                    ::structfix::arm_sheet_pad::vanillaPath(texIndex));
                            }
                        } catch (...) {}
                    }
                }
            }
        } catch (...) {
        }
    } else if (g_armCache.sheetMode[texIndex] == 0) {
        // Vanilla fallback active: opportunistically upgrade to the padded
        // sheet.  GATED by paddedReady() -- without the gate the engine's
        // missing-texture placeholder for our private path passes the naive
        // is-real check and gets cached as purple-black.
        if (::structfix::arm_sheet_pad::paddedReady(texIndex)) {
            try {
                if (auto tg = client.getTextureGroup()) {
                    ::Core::PathView const pv(::structfix::arm_sheet_pad::paddedPath(texIndex));
                    ::ResourceLocation const loc(pv);
                    ::mce::TexturePtr paddedTex =
                        tg->getTexture(loc, false, std::nullopt, ::cg::TextureSetLayerType::Color);
                    if (texturePtrIsReal(paddedTex)) {
                        g_armCache.armTex[texIndex].emplace(std::move(paddedTex));
                        g_armCache.sheetMode[texIndex] = 1;
                        g_armCache.textureVariant[texIndex].reset();
                        try {
                            if (auto mod = ::ll::mod::NativeMod::current()) {
                                mod->getLogger().info(
                                    "[StructFix][pistonArm] upgraded to padded sheet (index {})", texIndex);
                            }
                        } catch (...) {}
                    }
                }
            } catch (...) {
            }
        }
    }
    if (!(g_armCache.armsResolved[texIndex] && g_armCache.textureVariant[texIndex]
          && g_armCache.textureVariant[texIndex]->index() == 1)) {
        g_armCache.textureVariant[texIndex].emplace(ArmTexVariant{
            g_armCache.armsResolved[texIndex] ? *g_armCache.armTex[texIndex] : moving->mAtlasTexture.get()});
    }
    materialOut = &*g_armCache.materialPtr;
    texOut = &*g_armCache.textureVariant[texIndex];
    return true;
}

// Drop the cached arm resources so the next draw re-resolves them from the
// current texture group (resource-pack reload / world re-entry).
void invalidateArmResourcesLocked() {
    g_armCache.moving = nullptr;
    g_armCache.materialPtr.reset();
    // Resource reload may drop our registered padded sheets from the texture
    // group; require a fresh registration (vanilla upload re-fires the hook
    // for the default pack) before binding the padded path again.
    ::structfix::arm_sheet_pad::resetPaddedReady();
    for (int i = 0; i < 2; ++i) {
        g_armCache.armTex[i].reset();
        g_armCache.armsResolved[i] = false;
        g_armCache.sheetMode[i]    = -1;
        g_armCache.textureVariant[i].reset();
    }
}

} // namespace

// ===========================================================================
// v0.5.3-v19.5.12: BATCHED ARM DRAW
// ===========================================================================
// The BE pass collects every piston arm of the frame and calls this once.
// All arms of the same (facing, ext) share identical geometry (72 vertices,
// 18 quads); they only differ by their position.  So the frame's arms are
// grouped by (facing, ext), the group's local template is baked once, and
// every arm of the group appends the template with its position added to the
// vertices.  One mesh + ONE renderMesh per group instead of one per arm.
// Lighting (material, pistonArm texture, engine tile-light constants, the
// per-frame setupShaderParameters) is identical to the per-arm path.

void drawPistonArmsBatch(::MinecraftUIRenderContext& context, ::ScreenContext& screen, std::vector<PistonArmDrawInput> const& arms) {
    if (arms.empty()) return;
    std::lock_guard<std::mutex> lk(g_armMutex);
    try {
        // --- 1. classify each arm by (facing, ext, sticky) -----------------
        // v0.5.3-v19.6.2: sticky pistons use pistonArmSticky.png (a different
        // sheet), so the sticky flag is part of the batch key: one group per
        // (texture, facing, ext) and one renderMesh per group with its own
        // texture.
        struct Key { int facing; int extMilli; int sticky; };
        std::vector<Key> keys;
        keys.reserve(arms.size());
        struct ArmP { int facing; float ext; int sticky; float x, y, z; };
        std::vector<ArmP> pts;
        pts.reserve(arms.size());
        for (auto const& a : arms) {
            // v0.5.3-v19.8: `progress` is already the VISUAL ext (0..1) from
            // the piston timeline -- do NOT clamp it to 0/1 by state (the
            // visual segment runs while the native state is still Expanding/
            // Retracting or already Expanded/Retracted).
            float ext = std::clamp(a.progress, 0.0f, 1.0f);
            int const em = static_cast<int>(std::lround(ext * 1000.0f));
            int const stickyIdx = a.sticky ? 1 : 0;
            keys.push_back(Key{a.facing, em, stickyIdx});
            pts.push_back(ArmP{a.facing, ext, stickyIdx, a.posX, a.posY, a.posZ});
        }
        // group indices by key
        std::vector<int> order(arms.size());
        for (int i = 0; i < (int)order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            if (keys[a].sticky != keys[b].sticky) return keys[a].sticky < keys[b].sticky;
            if (keys[a].facing != keys[b].facing) return keys[a].facing < keys[b].facing;
            return keys[a].extMilli < keys[b].extMilli;
        });

        ::mce::MaterialPtr const* materialPtr = nullptr;
        ArmTexVariant const*      textureFor[2] = {nullptr, nullptr};
        for (int ti = 0; ti < 2; ++ti) {
            if (!armResources(context, materialPtr, textureFor[ti], ti)) return;
        }
        ::mce::MaterialPtr const& material = *materialPtr;
        armFrameSetup(context, screen);

        ::MatrixStack* wStack = &*screen.camera.worldMatrixStack;
        if (!wStack || wStack->stack->empty()) return;
        glm::mat4 const base = *wStack->getTop()._m;
        Matrix& topMat = wStack->stack->back();
        topMat._m  = base;
        wStack->_isDirty = true;
        struct TopRestore {
            ::MatrixStack* s; glm::mat4 m;
            ~TopRestore() { if (s && !s->stack->empty()) { s->stack->back()._m = m; s->_isDirty = true; } }
        } topRestore{wStack, base};

        // --- 2. per group: build template, then emit all arms in ONE mesh --
        // Template cache: last built (facing, extMilli, uvMode) -> local
        // vertices.  uvMode is part of the key because the padded sheet and
        // the vanilla fallback use different rect tables.
        struct Template { int facing = -1; int extMilli = -1; int uvMode = -1;
            std::vector<::glm::vec3> pos; std::vector<::glm::vec4> nrm; std::vector<uint> col; std::vector<::glm::vec2> uv0, uv1; };
        static Template tmpl;
        auto buildTemplate = [&](int facing, float ext) {
            // scratch MeshData: one Tessellator, begun with fixed capacity; the
            // mesh is never uploaded (only its vertex streams are read back).
            ::Tessellator tb(screen.tessellator.mBufferResourceService);
            tb.begin({}, ::mce::PrimitiveMode::QuadList, 72, false);
            auto& td = static_cast<::mce::MeshData&>(tb.mMeshData);
            td.mPositions->clear(); td.mColors->clear(); td.mNormals->clear();
            td.mTextureUVs[0]->clear(); td.mTextureUVs[1]->clear(); td.mTextureUVs[2]->clear();
            appendArmGeometry(td, facing, ext, glm::vec3{0.0f});
            tmpl.pos = *td.mPositions; tmpl.nrm = *td.mNormals; tmpl.col = *td.mColors;
            tmpl.uv0 = *td.mTextureUVs[0]; tmpl.uv1 = *td.mTextureUVs[1];
            tmpl.facing = facing; tmpl.extMilli = static_cast<int>(std::lround(ext * 1000.0f));
            tmpl.uvMode = g_armUvMode;
        };

        int g = 0;
        int const total = (int)order.size();
        while (g < total) {
            int const first = order[g];
            int const fac = keys[first].facing;
            int const em  = keys[first].extMilli;
            int const stickyIdx = keys[first].sticky;
            float const ext = pts[first].ext;
            int ge = g;
            while (ge + 1 < total && keys[order[ge + 1]].facing == fac && keys[order[ge + 1]].extMilli == em
                   && keys[order[ge + 1]].sticky == stickyIdx)
                ++ge;
            int const nArms = ge - g + 1;

            int const modeForGroup =
                g_armCache.sheetMode[stickyIdx] < 0 ? 0 : g_armCache.sheetMode[stickyIdx];
            if (tmpl.facing != fac || tmpl.extMilli != em || tmpl.uvMode != modeForGroup) {
                g_armUvMode = modeForGroup;
                buildTemplate(fac, ext);
            }
            std::size_t const nLocal = tmpl.pos.size();
            if (nLocal == 0) { g = ge + 1; continue; }
            // appendArmGeometry emits the arm in its LOCAL frame (+Y = push
            // direction); the single-arm draw applies facingMatrix * roll via
            // the matrix stack.  Here the rotation is baked into the vertices.
            glm::mat3 const facRot(glm::mat3(facingMatrix(fac) * facingRollMatrix(fac)));

            unsigned const nVerts = static_cast<unsigned>(nLocal * (std::size_t)nArms);
            ::Tessellator batch(screen.tessellator.mBufferResourceService);
            batch.begin({}, ::mce::PrimitiveMode::QuadList, static_cast<int>(nVerts), false);
            auto& data = static_cast<::mce::MeshData&>(batch.mMeshData);
            data.mPositions->clear(); data.mColors->clear(); data.mNormals->clear();
            data.mTextureUVs[0]->clear(); data.mTextureUVs[1]->clear(); data.mTextureUVs[2]->clear();
            data.mPositions->reserve(nVerts);
            data.mColors->reserve(nVerts);
            data.mNormals->reserve(nVerts);
            data.mTextureUVs[0]->reserve(nVerts);
            data.mTextureUVs[1]->reserve(nVerts);
            data.mTextureUVs[2]->reserve(nVerts);
            for (int k = g; k <= ge; ++k) {
                ArmP const& ap = pts[order[k]];
                glm::vec3 const off{ap.x, ap.y, ap.z};
                for (std::size_t i = 0; i < nLocal; ++i) {
                    data.mPositions->push_back(off + (facRot * tmpl.pos[i]));
                }
                data.mColors->insert(data.mColors->end(), tmpl.col.begin(), tmpl.col.end());
                data.mNormals->insert(data.mNormals->end(), tmpl.nrm.begin(), tmpl.nrm.end());
                data.mTextureUVs[0]->insert(data.mTextureUVs[0]->end(), tmpl.uv0.begin(), tmpl.uv0.end());
                data.mTextureUVs[1]->insert(data.mTextureUVs[1]->end(), tmpl.uv1.begin(), tmpl.uv1.end());
                data.mTextureUVs[2]->resize(data.mTextureUVs[2]->size() + nLocal, ::glm::vec2{0.0f, 0.0f});
            }
            auto& en = *data.mFieldEnabled;
            en.fill(false);
            en[0] = en[1] = en[4] = en[5] = true;
            static_cast<unsigned&>(batch.mCount) = nVerts;
            std::optional<::mce::Mesh> merged;
            merged.emplace(batch.end(::Tessellator::UploadMode::Buffered, "StructFix piston arms batch", ::SupplementaryFieldAutoGenerationMode{}));
            if (merged && merged->isValid()) {
                static std::atomic<int> batchLogCount{0};
                if (verboseLogging() && ::structfix::preview::diagLogCapped(batchLogCount, 6)) {
                    try {
                        if (auto mod = ::ll::mod::NativeMod::current()) {
                            mod->getLogger().info(
                                "[StructFix][pistonArm] batch group facing={} ext={:.2f} sticky={} arms={} verts={} (1 renderMesh for the group)",
                                fac, ext, stickyIdx ? 1 : 0, nArms, nVerts);
                        }
                    } catch (...) {}
                }
                // local template positions are already rotated by facing+roll
                // inside appendArmGeometry (rot3 is baked into the per-face
                // brightness), and the template coordinates ARE the arm's local
                // space around its centre; the world transform is just the
                // arm centre translation.  So the mesh is drawn with the
                // caller's matrix (base) and the positions are preview-space.
                merged->renderMesh(screen, material, *textureFor[stickyIdx], 0, static_cast<uint>(nVerts), ::OffscreenCaptureDescription{}, nullptr);
            }
            g = ge + 1;
        }
        ::structfix::max_preview::restoreF10TileLightAfterArm();
    } catch (...) {
    }
}

// ===========================================================================
// v0.5.3-v19.7: MOVING BLOCK batch (piston moving_block BE)
// ===========================================================================
// The vanilla MovingBlockActorRenderer tessellates the wrapped block with the
// entity-path PSO / depth state; its moving glass does not depth-test against
// the self-drawn piston arms (the vanilla structure preview and world show the
// same see-through).  We instead tessellate each wrapped block with the
// preview's BlockTessellator (same block geometry / atlas UV / face-culling as
// the static block layers), add every quad of the frame to ONE Tessellator per
// render layer, and submit it with the same block material + atlas texture +
// renderMesh call as the static block mesh -- depth test and depth write are
// the static block material's own, so a moving glass blocks / is blocked by
// the arm exactly like a static glass would.
//
// Called AFTER drawPistonArmsBatch, so within the BE pass the order is
//   opaque block mesh -> piston arms -> moving-block mesh -> actors
//   -> translucent block mesh -> bbox -> gizmo.
// Moving blocks are not in the static block mesh (the world has
// minecraft:moving_block cells there, which tessellate to nothing), only in
// the BE component list; the BE pass already filters them into `blocks`.
void drawMovingBlocksBatch(
    ::MinecraftUIRenderContext& context, ::ScreenContext& screen, std::vector<MovingBlockDrawInput> const& blocks,
    int blendMode
) {
    if (blocks.empty()) return;
    // a layer is "blend" when it is a translucent layer
    // (glass, water, ...).  blendMode == 0 draws only non-blend layers (the
    // opaque BE pass); == 1 only blend layers (the preview's translucent pass,
    // after the static glass/water).
    auto isBlendLayer = [](int idx) -> bool {
        auto const l = static_cast<::BlockRenderLayer>(idx);
        return l == ::BlockRenderLayer::RenderlayerBlend || l == ::BlockRenderLayer::RenderlayerDeferredWater
            || l == ::BlockRenderLayer::RenderlayerRayTracedWater;
    };
    std::lock_guard<std::mutex> lk(g_armMutex);
    try {
        ::IClientInstance& client = context.mClient;
        ::BlockSource*     region = client.getRegion();
        if (!region) return;
        ::MovingBlockActorRenderer* moving = static_cast<::MovingBlockActorRenderer*>(
            client.getBlockEntityRenderDispatcher().mRenderers.get()[::BlockActorRendererId::MovingBlock].get()
        );
        if (!moving) return;

        struct MbLayer {
            ::BlockRenderLayer layer = ::BlockRenderLayer::RenderlayerOpaque;
            std::unique_ptr<::Tessellator> tess;
            unsigned verts = 0;

        };
        std::map<int, MbLayer> layers;

        ::BlockTessellator* tess = nullptr;
        try {
            tess = &static_cast<::BlockTessellator&>(moving->mBlockTessellator);
        } catch (...) {
            tess = nullptr;
        }
        if (!tess) return;

        // One Tessellator per block render layer (opaque / alpha-test / blend /
        // double-sided ...).  mesh.end() is uploaded per layer at the end.
        auto layerFor = [&](::BlockRenderLayer layer) -> MbLayer& {
            int const idx = static_cast<int>(layer);
            auto      it  = layers.find(idx);
            if (it != layers.end()) return it->second;
            MbLayer m;
            m.layer = layer;
            m.tess  = std::make_unique<::Tessellator>(screen.tessellator.mBufferResourceService);
            m.tess->begin({}, ::mce::PrimitiveMode::QuadList, 4096, false);
            static_cast<bool&>(m.tess->mApplyTransform) = false;
            layers.emplace(idx, std::move(m));
            return layers.find(idx)->second;
        };

        // The wrapped block is tessellated at the moving_block cell.  Note the
        // BlockTessellator samples the world at the cell for neighbour culling
        // (AO / face culling); the moving_block cell itself would report air
        // there, so the 6 faces are emitted as a floating block (same as the
        // vanilla MB renderer which tessellates it standalone too).
        for (auto const& mb : blocks) {
            if (!mb.wrappedBlock) continue;
            auto const& bt    = mb.wrappedBlock->getBlockType();
            auto        layer = bt.getRenderLayer(*mb.wrappedBlock, *region, mb.cellPos);
            MbLayer&    ml    = layerFor(layer);
            auto&       data  = static_cast<::mce::MeshData&>(ml.tess->mMeshData);
            auto&       poss  = *data.mPositions;
            size_t const from = poss.size();
            auto&       current = static_cast<int&>(tess->mRenderingLayer);
            int         was     = current;
            current             = static_cast<int>(layer);
            auto& shapeSet      = static_cast<bool&>(tess->mCurrentShapeSet);
            shapeSet            = false;
            // v19.8.58: a moving block must be tessellated WITHOUT neighbour
            // face culling.  The wrapped block sits at a cell that (in the real
            // world source) is another moving_block placeholder or air; when two
            // moving blocks touch (glass next to honey_block), the neighbour cell
            // reads as a moving_block placeholder which the tessellator's
            // occluder treats as occluding -> the honey's face towards the glass
            // was culled while both were sliding.  Clear the occluder flag
            // around the tessellation.
            bool const wasUseOccluder = static_cast<bool&>(tess->mUseOccluder);
            static_cast<bool&>(tess->mUseOccluder) = false;
            try {
                tess->tessellateInWorld(*ml.tess, *mb.wrappedBlock, mb.cellPos, false);
            } catch (...) {
            }
            static_cast<bool&>(tess->mUseOccluder) = wasUseOccluder;
            shapeSet = false;
            current  = was;
            // Position quads: BlockTessellator emits in world coordinates
            // around mb.cellPos (the moving_block BE's own cell).  Re-centre
            // to that cell's CENTRE in preview space (posX/Y/Z) and ADD the
            // slide offset (getDrawPos - cellCentre) so the wrapped block
            // slides while the piston progresses instead of staying put.
            ::Vec3 const pivot{
                static_cast<float>(mb.cellPos.x), static_cast<float>(mb.cellPos.y), static_cast<float>(mb.cellPos.z)};
            // Face brightness: the same fixed top/side/bottom factors the
            // preview's static block quads get from shadeQuad (top 1.0,
            // bottom 0.74, E/W 0.82, N/S 0.92) keyed by the quad's own
            // outward normal (the tessellator winds quads with it).  Without
            // this the moving block would be flat-lit and stand out from the
            // static blocks next to it.
            auto& cols = *data.mColors;
            size_t const to0 = poss.size();
            for (size_t i = from; i < to0; ++i) {
                glm::vec3 const p{poss[i].x - pivot.x, poss[i].y - pivot.y, poss[i].z - pivot.z};
                poss[i] = glm::vec3{
                    p.x - 0.5f + mb.posX + mb.slideX, p.y - 0.5f + mb.posY + mb.slideY,
                    p.z - 0.5f + mb.posZ + mb.slideZ
                };
            }
            // the whole moving-block FACE PATCH block (missing-face
            // backfill + transparent interface patch) was
            // removed -- it never fixed the glass interface problem and
            // introduced a z-fight on one glass face.  Pure tessellator
            // output now.
            // apply the same span/512 edge inset the static preview
            // mesh uses (clampAtlasUVs) to EVERY moving-block quad -- the
            // tessellated wrapped-block faces as well as the patch faces
            // above -- so the self-drawn moving blocks get the same clean
            // edges (the tessellated UVs were never inset before).
            // The patch faces were appended AFTER to0, so the loop covers the
            // whole block range (from .. poss.size()).
            {
                size_t const toAll = poss.size();
                auto& uv0 = *data.mTextureUVs[0];
                auto& uv1 = *data.mTextureUVs[1];
                bool const hasMarker = uv1.size() == uv0.size();
                for (size_t q = from; q + 4 <= toAll && q + 4 <= uv0.size(); q += 4) {
                    if (hasMarker && std::abs(uv1[q].y - 0.00023f) < 1e-6f) continue;
                    float uMin = uv0[q].x, uMax = uv0[q].x, vMin = uv0[q].y, vMax = uv0[q].y;
                    for (size_t k = 1; k < 4; ++k) {
                        uMin = std::min(uMin, uv0[q + k].x);
                        uMax = std::max(uMax, uv0[q + k].x);
                        vMin = std::min(vMin, uv0[q + k].y);
                        vMax = std::max(vMax, uv0[q + k].y);
                    }
                    float const su = uMax - uMin;
                    float const sv = vMax - vMin;
                    if (!(su > 0.0f) || !(sv > 0.0f)) continue;
                    // Same whole-texel rule as clampAtlasUVs: only regular
                    // whole-tile quads are inset; irregular ones keep the
                    // float-noise epsilon guard.
                    float const tuF = su * static_cast<float>(uvAtlasTexW());
                    float const tvF = sv * static_cast<float>(uvAtlasTexH());
                    int const   tu  = static_cast<int>(std::lround(tuF));
                    int const   tv  = static_cast<int>(std::lround(tvF));
                    bool const wholeTexel = tu >= 1 && tv >= 1
                        && std::abs(tuF - static_cast<float>(tu)) <= 0.02f
                        && std::abs(tvF - static_cast<float>(tv)) <= 0.02f;
                    float const div  = uvEdgeInsetDiv();
                    float const eu   = div > 0.0f ? su / div : 0.0f;
                    float const ev   = div > 0.0f ? sv / div : 0.0f;
                    // irregular: span * 1e-5 guard instead of the real inset
                    float const gu = wholeTexel ? eu : su * 1e-5f;
                    float const gv = wholeTexel ? ev : sv * 1e-5f;
                    for (size_t k = 0; k < 4; ++k) {
                        uv0[q + k].x = std::clamp(uv0[q + k].x, uMin + gu, uMax - gu);
                        uv0[q + k].y = std::clamp(uv0[q + k].y, vMin + gv, vMax - gv);
                    }
                }
            }
            size_t const to = poss.size();
            // (The old directionLight-off flatten-to-up branch for moving-block
            // proxies is gone with the switch itself; vertex colours carry the
            // whole classic face table.)
            if (cols.size() == to) {
                for (size_t q = from; q + 4 <= to; q += 4) {
                    glm::vec3 n = glm::cross(poss[q + 1] - poss[q], poss[q + 2] - poss[q]);
                    if (glm::dot(n, n) < 1e-10f) n = glm::cross(poss[q + 2] - poss[q], poss[q + 3] - poss[q]);
                    float const len = glm::length(n);
                    float       factor = 1.0f;
                    if (len > 1e-6f) {
                        n /= len;
                        if (n.y > 0.5f) factor = 1.0f;
                        else if (n.y < -0.5f) factor = 0.74f;
                        else if (std::abs(n.x) > 0.9f) factor = 0.82f;
                        else if (std::abs(n.z) > 0.9f) factor = 0.92f;
                    }
                    for (size_t k = 0; k < 4; ++k) {
                        auto& c = cols[q + k];
                        auto ch = [&](int shift) {
                            return static_cast<unsigned>(std::lround(((c >> shift) & 255u) * factor)) << shift;
                        };
                        c = ch(0) | ch(8) | ch(16) | (c & 0xff000000u);
                    }
                }
            }
            ml.verts = static_cast<unsigned>(poss.size());
        }

        if (layers.empty()) return;
        // Static-block lighting state (the same TILE_LIGHT_COLOR / INTENSITY /
        // overlay the static block mesh has right before drawBlockEntities).
        std::variant<std::monostate, ::mce::TexturePtr, ::mce::ClientTexture, ::mce::ServerTexture> texture{
            moving->mAtlasTexture.get()};

        bool const wantBlend  = (blendMode == 1);
        bool const wantOpaque = (blendMode == 0);
        for (auto& [idx, ml] : layers) {
            if (!ml.tess || ml.verts == 0) continue;
            bool const isBlend = isBlendLayer(idx);
            if (isBlend && !wantBlend) continue;
            if (!isBlend && !wantOpaque) continue;
            auto& data = static_cast<::mce::MeshData&>(ml.tess->mMeshData);
            auto& en   = *data.mFieldEnabled;
            // needs POSITION(0), NORMAL(1), COLOR(4), UV0(5) - same as the arm
            // meshes and the static block layers' MeshData requirements.
            en.fill(false);
            en[0] = en[1] = en[4] = en[5] = true;
            static_cast<unsigned&>(ml.tess->mCount) = ml.verts;
            std::optional<::mce::Mesh> mesh;
            mesh.emplace(ml.tess->end(
                ::Tessellator::UploadMode::Buffered, "StructFix moving blocks", ::SupplementaryFieldAutoGenerationMode{}
            ));
            if (!mesh || !mesh->isValid()) continue;
            ::mce::MaterialPtr material = moving->mBlockMaterials[idx].get();
            if (!material.mRenderMaterialInfoPtr) {
                material = moving->mBlockMaterials[static_cast<int>(::BlockRenderLayer::RenderlayerBlend)].get();
            }
            if (!material.mRenderMaterialInfoPtr) continue;
            mesh->renderMesh(screen, material, texture, 0, ml.verts, ::OffscreenCaptureDescription{}, nullptr);
            static std::atomic<int> logCount{0};
            if (verboseLogging() && ::structfix::preview::diagLogCapped(logCount, 4)) {
                try {
                    if (auto mod = ::ll::mod::NativeMod::current()) {
                        mod->getLogger().info(
                            "[StructFix][pistonArm] moving blocks layer={} blocks={} verts={} (1 renderMesh for the layer)",
                            idx, blocks.size(), ml.verts);
                    }
                } catch (...) {}
            }
        }
        ::structfix::max_preview::restoreF10TileLightAfterArm();
    } catch (...) {
    }
}

void invalidatePistonArmResources() {
    std::lock_guard<std::mutex> lk(g_armMutex);
    invalidateArmResourcesLocked();
}

// ===========================================================================
// FRAME-PINNED DECISIONS (single clock per frame)
// ===========================================================================
// drawOverlayImpl samples the engine clock ONCE per frame (tick + alpha) and
// every piston decision of that frame must be evaluated at that sample.  The
// build (hidden cells), the BE pass (arm / proxy MB) and fillMovingBlocksFromCache
// used to re-read nowTicks() independently, so a frame that straddled a tick
// boundary could see ownership flip between them (static mesh shows a cell
// while the BE pass still draws the proxy on top of it, or vice versa).
// These overloads take `now` explicitly; they are pure reads.
namespace {

struct PistonKeyPos {
    ::BlockPos pos{};
    bool       ok = false;
};

} // namespace

std::uint64_t pistonAnimatingSignatureAt(double now) {
    // No piston timelines: return the empty-set FNV offset basis without
    // even taking g_visualMutex (the common case when no piston is in the box).
    if (g_pistonVisualCount.load(std::memory_order_relaxed) == 0) return 1469598103934665603ull;
    std::lock_guard<std::mutex> lk(g_visualMutex);
    std::uint64_t h = 1469598103934665603ull;
    for (auto const& [key, v] : g_pistonVisuals) {
        if (!v.initialized) continue;
        if (!segLiveForHide(v, now)) continue;
        h ^= key;
        h *= 1099511628211ull;
    }
    return h;
}

// ===========================================================================
// PER-CELL TABLE (CellState) -- OptiPiston's PushTimeline + MeshView in
// miniature.  One authoritative table, built ONCE per frame from the timeline
// maps, and read by every consumer:
//   * hidden set (collectHiddenCellsFastAt)   -> cell.hide
//   * proxy draw (fillMovingBlocksFromCache)  -> cell.proxy + cell.ext
//   * the arm / ext consumers                 -> the same ext (evalVisualExt)
// "The static mesh must not draw the cell" and "the proxy must draw the cell"
// are the SAME bit, so hidden == proxy by construction.
// ===========================================================================

// Build the frame's per-cell table for the given pistons at the frame's single
// clock sample `now`.  Only cells that SOMEONE must draw are emitted (hide ==
// proxy == true); cells nobody draws are not in the table.
// caller MUST hold g_visualMutex (so callers that already lock -- e.g.
// fillMovingBlocksFromCache -- can call it without re-locking).
std::vector<CellState> buildCellStatesLocked(std::vector<std::uint64_t> const& pistonKeys, double now) {
    std::vector<CellState> out;
    for (std::uint64_t const pk : pistonKeys) {
        auto it = g_pistonVisuals.find(pk);
        if (it == g_pistonVisuals.end() || !it->second.initialized) continue;
        auto& v2 = it->second;
        auto cit = g_pistonChains.find(pk);
        if (cit != g_pistonChains.end() && cit->second.legId != v2.legId) {
            cit->second = PistonChain{};
            cit->second.legId = v2.legId;
        }
        if (v2.visualState == 3 && !v2.sticky) {
            // an ordinary piston's retract leg moves no block -> owns nothing
            if (cit != g_pistonChains.end()) {
                cit->second.cells.clear();
                cit->second.hideCells.clear();
                cit->second.length = 0;
            }
            if (auto mit = g_mbCache.find(pk); mit != g_mbCache.end()) {
                for (auto itc = mit->second.begin(); itc != mit->second.end();) {
                    if (itc->second.legId == v2.legId) itc = mit->second.erase(itc);
                    else ++itc;
                }
            }
            continue;
        }
        // between a flip and the first capture of the NEW leg, g_mbCache still
        // holds the PREVIOUS leg's entries: drop them here, so the transient
        // `cands.empty()` falls through to the k=1..2 fallback instead of
        // leaking an old-leg proxy/hide cell into the new leg.
        if (auto mit = g_mbCache.find(pk); mit != g_mbCache.end() && !mit->second.empty()) {
            int const cacheLeg = mit->second.begin()->second.legId;
            if (cacheLeg != v2.legId) mit->second.clear();
        }
        if (!segLiveForHide(v2, now)) continue;
        int const px = static_cast<int>((pk >> 42) & 0x1FFFFFu) << 11 >> 11;
        int const py = static_cast<int>((pk >> 21) & 0x1FFFFFu) << 11 >> 11;
        int const pz = static_cast<int>(pk & 0x1FFFFFu) << 11 >> 11;
        // ---- collect this leg's candidate cells (cache cells + chain cells) ----
        struct Cand {
            ::BlockPos cell{};
            int facing = -1;
            ::Block const* payload = nullptr;
        };
        std::vector<Cand> cands;
        if (auto mit = g_mbCache.find(pk); mit != g_mbCache.end() && !mit->second.empty()) {
            for (auto const& [ck, e] : mit->second) {
                if (e.legId != v2.legId) continue;
                if (e.pistonFacing < 0 || e.pistonFacing >= 6) continue;
                cands.push_back(Cand{e.cellPos, e.pistonFacing, e.wrappedBlock});
            }
        }
        if (cit != g_pistonChains.end() && cit->second.legId == v2.legId && !cit->second.hideCells.empty()) {
            for (auto const& c : cit->second.hideCells) {
                bool dup = false;
                for (auto const& h : cands) {
                    if (h.cell.x == c.x && h.cell.y == c.y && h.cell.z == c.z) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) cands.push_back(Cand{c, cit->second.facing >= 0 ? cit->second.facing : -1, nullptr});
            }
        }
        // a PISTON BASE sitting on one of this leg's chain cells
        // (a carried piston) must ALSO be hidden from the static mesh so the
        // sliding proxy does not show the target cell's real block underneath.
        // The chain's hideCells only lists cells with a resolved payload; the
        // carried piston base block is a real block (not a moving_block
        // placeholder), so it can fall out of that list when the native capture
        // was skipped (staleDir).  Add it here using the chain's own cell list
        // and the piston base's own facing_direction (read from the world via
        // the installed lookup) -- not a neighbour guess.
        if (cit != g_pistonChains.end() && cit->second.legId == v2.legId && !cit->second.cells.empty()
            && g_carriedFacingLookup.nameAt && g_carriedFacingLookup.ctx) {
            for (auto const& c : cit->second.cells) {
                bool dup = false;
                for (auto const& h : cands) {
                    if (h.cell.x == c.x && h.cell.y == c.y && h.cell.z == c.z) {
                        dup = true;
                        break;
                    }
                }
                if (dup) continue;
                std::string const cn = g_carriedFacingLookup.nameAt(g_carriedFacingLookup.ctx, c.x, c.y, c.z);
                bool const isPistonBase = (cn == "minecraft:piston" || cn == "minecraft:sticky_piston");
                if (!isPistonBase) continue;
                cands.push_back(Cand{c, cit->second.facing >= 0 ? cit->second.facing : -1, nullptr});
            }
        }
        // the ARM COLLISION BLOCK HIDING was
        // REMOVED.  The static mesh never draws piston_arm_collision /
        // sticky_piston_arm_collision at all (MaxPreview skips that name
        // unconditionally), so hiding it here only inflated the hidden-set
        // audit and was redundant.  The arms are painted only by the self-drawn
        // arm batch / carried arm path.
        if (cands.empty()) {
            // fallback: k=1..2 from the chain / capture facing when known
            int bfd = -1;
            if (cit != g_pistonChains.end() && cit->second.facing >= 0 && cit->second.facing < 6) {
                bfd = cit->second.facing;
            } else if (auto mit = g_mbCache.find(pk); mit != g_mbCache.end()) {
                for (auto const& [ck, e] : mit->second) {
                    if (e.legId == v2.legId && e.pistonFacing >= 0 && e.pistonFacing < 6) {
                        bfd = e.pistonFacing;
                        break;
                    }
                }
            }
            if (bfd < 0 || bfd >= 6) continue;
            for (int k = 1; k <= 2; ++k) {
                ::BlockPos const c{px + kFacingDir[bfd][0] * k, py + kFacingDir[bfd][1] * k,
                                   pz + kFacingDir[bfd][2] * k};
                cands.push_back(Cand{c, bfd, nullptr});
            }
        }
        // ---- cell selection ----
        // A sticky piston's RETRACT leg can report TWO cells for the ONE block
        // being pulled: the chain scan says the landing cell (piston+F, min k)
        // and the native MovingBlock BE says the origin cell (piston+2F).
        // Only the landing cell may be drawn/hidden -> keep k = min on retract.
        // An EXPAND leg's cells are ALL genuinely moving blocks (a pushed row)
        // -> no filter there.
        bool const legExpandingAll = (v2.visualState != 3);
        auto cellKOf = [&](::BlockPos const& c, int facing) -> int {
            int const d[3] = {c.x - px, c.y - py, c.z - pz};
            int const f[3] = {kFacingDir[facing][0], kFacingDir[facing][1], kFacingDir[facing][2]};
            int axis = -1, v = 0;
            for (int i = 0; i < 3; ++i) {
                if (f[i] != 0) {
                    if (axis >= 0) return 0;
                    axis = i;
                    v    = d[i] * f[i];
                }
            }
            if (axis < 0 || v <= 0) return 0;
            for (int i = 0; i < 3; ++i) {
                if (i != axis && d[i] != 0) return 0;
            }
            return v;
        };
        // targetK: RETRACT-only filter (landing cell = min k); expand legs keep
        // every candidate cell.
        int targetK = 0;
        if (!legExpandingAll) {
            for (auto const& c : cands) {
                if (c.facing < 0 || c.facing >= 6) continue;
                int const kk = cellKOf(c.cell, c.facing);
                if (kk <= 0) continue;
                targetK = (targetK == 0) ? kk : std::min(targetK, kk);
            }
        }
        float const ext = evalVisualExt(v2, now);
        for (auto const& c : cands) {
            int const kk = (c.facing >= 0 && c.facing < 6) ? cellKOf(c.cell, c.facing) : 0;
            if (targetK > 0 && kk != targetK) continue;
            CellState cs;
            cs.cell     = c.cell;
            cs.pistonPos = ::BlockPos{px, py, pz};
            cs.facing   = c.facing;
            cs.legId    = v2.legId;
            cs.expanding = legExpandingAll;
            cs.k        = kk;
            cs.ext      = ext;
            cs.hide     = true;
            cs.proxy    = true;
            cs.payload  = c.payload;
            out.push_back(cs);
        }
    }
    return out;
}

// locking wrapper for callers that do not already hold g_visualMutex
std::vector<CellState> buildCellStates(std::vector<std::uint64_t> const& pistonKeys, double now) {
    std::lock_guard<std::mutex> lk(g_visualMutex);
    return buildCellStatesLocked(pistonKeys, now);
}

// Single source of truth for the "ordinary piston retract leg" rule (an
// ordinary piston's retract leg moves no block: owns nothing, hides nothing,
// draws no proxy).  Callers pass a snapshot filled by pistonVisualStateReadOnlyAt
// (it returns false for a piston without a timeline).
bool isOrdinaryRetract(PistonVisualState const& vs, bool sticky) {
    return vs.visualState == 3 && !sticky;
}

// Hidden-set oracle: WITHOUT touching the world, reads the per-cell table
// (buildCellStates) -- the hidden set is EXACTLY the cells with cell.hide
// (cell.hide == cell.proxy by construction), so the static mesh and the proxy
// draw the same cells in the same frame.
std::size_t collectHiddenCellsFastAt(
    std::vector<std::uint64_t> const& pistonKeys, double now, std::unordered_set<std::uint64_t>& out
) {
    std::size_t added = 0;
    auto const cells = buildCellStates(pistonKeys, now);
    for (auto const& cs : cells) {
        if (!cs.hide) continue;
        if (out.insert(::structfix::preview::packPosKeyXor(cs.cell.x, cs.cell.y, cs.cell.z)).second) ++added;
    }
    return added;
}

// uvEdgeInsetDiv / uvAtlasTexW / uvAtlasTexH are defined in MaxPreview.cpp
// inside the same namespace.  Terrain-atlas quads and moving-block tessellation
// apply the dynamic inset (AtlasPad padded atlas -> 0, hole-fill -> span/512,
// skipped -> span/256); AtlasBleedGuard separately pads the 16px terrain-atlas
// holes.  The standalone piston-arm sheet no longer follows that divisor: it
// binds the private padded sheet (PistonArmSheetPad, 4 px edge-colour slots,
// ZERO inset) and only falls back to the vanilla sheet + span/512 inset while
// the padded texture has not been registered yet.


void collectCarriedPistonArms(double now, std::vector<CarriedPistonArm>& out) {
    std::lock_guard<std::mutex> lk(g_visualMutex);
    std::vector<std::uint64_t> keys;
    keys.reserve(g_mbCache.size() + 8);
    for (auto& [pk, cellMap] : g_mbCache) {
        auto vit = g_pistonVisuals.find(pk);
        if (vit == g_pistonVisuals.end() || !vit->second.initialized) continue;
        keys.push_back(pk);
    }
    if (keys.empty()) return;
    auto const cells = buildCellStatesLocked(keys, now);
    for (auto const& cs : cells) {
        if (!cs.proxy || !cs.payload) continue;
        if (cs.facing < 0 || cs.facing >= 6) continue;
        if (g_previewCellPredicate && !g_previewCellPredicate(cs.cell)) continue;
        std::string const name = cs.payload->getTypeName();
        bool const isPiston = (name == "minecraft:piston" || name == "minecraft:sticky_piston");
        if (!isPiston) continue;
        // a pushed/pulled piston is ALWAYS retracted (an extended
        // piston is immovable per vanilla rules), so the carried arm is drawn
        // retracted (ext = 0, constant) and only slides with the carrier.
        // NEVER derive the arm's ext from the carrier's progress: that is what
        // made the carried arm play an extend animation while moving.
        float const to = cs.expanding ? 1.0f : 0.0f;
        // cs.k is 0 when cellKOf could not place the cell on the
        // push axis.  Only use the geometric derivation when the cell really
        // IS on the axis AND in front of the piston (same rule as cellKOf);
        // otherwise keep the old 1+ext fallback. An earlier version derived k
        // from dot unconditionally, which could pick a wrong k for an off-axis cell
        // and put the carried arm at a wrong slide -> the carried piston
        // looked like it vanished for a few frames.)
        int k = cs.k;
        if (k <= 0) {
            int const d[3] = {cs.cell.x - cs.pistonPos.x, cs.cell.y - cs.pistonPos.y, cs.cell.z - cs.pistonPos.z};
            int const f[3] = {kFacingDir[cs.facing][0], kFacingDir[cs.facing][1], kFacingDir[cs.facing][2]};
            int axis = -1;
            bool ok = true;
            int v = 0;
            for (int i = 0; i < 3; ++i) {
                if (f[i] != 0) {
                    if (axis >= 0) { ok = false; break; }
                    axis = i;
                    v = d[i] * f[i];
                }
            }
            if (ok && axis >= 0 && v > 0) {
                for (int i = 0; i < 3; ++i) {
                    if (i != axis && d[i] != 0) { ok = false; break; }
                }
            } else {
                ok = false;
            }
            k = ok ? v : 1;
        }
        float const sk = static_cast<float>(k) + cs.ext - to;
        ::Vec3 slide{0.0f, 0.0f, 0.0f};
        slide.x = kFacingDir[cs.facing][0] * sk + static_cast<float>(cs.pistonPos.x) - static_cast<float>(cs.cell.x);
        slide.y = kFacingDir[cs.facing][1] * sk + static_cast<float>(cs.pistonPos.y) - static_cast<float>(cs.cell.y);
        slide.z = kFacingDir[cs.facing][2] * sk + static_cast<float>(cs.pistonPos.z) - static_cast<float>(cs.cell.z);
        CarriedPistonArm ca;
        ca.pistonPos = cs.cell;
        // the carried piston's OWN base block (payload) is a piston:
        // `cs.payload` is that block instance (it carries its facing_direction
        // state, unlike an arm-collision neighbour guess).  Only when the
        // payload has no state (null) do we fall back to the old neighbour
        // scan.  A piston that is moving is ALWAYS retracted (an extended
        // piston is immovable), so ext stays 0.
        ca.facing    = -1;
        // (1) the piston base block in the WORLD at this cell (its own state)
        if (g_carriedFacingLookup.facingAt && g_carriedFacingLookup.ctx) {
            ca.facing = g_carriedFacingLookup.facingAt(
                g_carriedFacingLookup.ctx, cs.cell.x, cs.cell.y, cs.cell.z);
        }
        // (2) the wrapped payload's own state (when the base is already a
        //     moving_block payload carrying its state)
        if ((ca.facing < 0 || ca.facing >= 6) && cs.payload) {
            try {
                if (auto st = cs.payload->getState<int>(::VanillaStates::FacingDirection())) ca.facing = *st;
            } catch (...) {}
        }
        // (3) legacy neighbour scan as the last resort
        if (ca.facing < 0 || ca.facing >= 6) ca.facing = resolveCarriedPistonFacing(cs.cell, g_carriedFacingLookup);
        if (ca.facing < 0 || ca.facing >= 6) ca.facing = 1;
        ca.sticky    = (name == "minecraft:sticky_piston");
        ca.slideX    = slide.x;
        ca.slideY    = slide.y;
        ca.slideZ    = slide.z;
        // deduplicate by (cell, slide) -- a piston may surface in several table
        // rows (chain + capture); only the first wins.
        bool dup = false;
        for (auto const& e : out) {
            if (e.pistonPos.x == ca.pistonPos.x && e.pistonPos.y == ca.pistonPos.y && e.pistonPos.z == ca.pistonPos.z) {
                dup = true;
                break;
            }
        }
        if (!dup) out.push_back(ca);
    }
}

// infer a carried piston's facing from the world. A piston being
// pushed/pulled is always retracted, so its arm cell (piston_arm_collision)
// sits right next to its base in the direction it faces; when the base is
// already a genuine piston block in the world, read the state directly.
// Otherwise check the 6 neighbours for an arm-collision block, and finally
// any neighbour that is itself a piston whose arm cell is `cell` (this base
// was that piston's push target) -> that neighbour's facing.
int resolveCarriedPistonFacing(::BlockPos const& cell, CarriedArmFacingLookup const& lookup) {
    if (!lookup.nameAt || !lookup.ctx) return -1;
    auto isArm = [](std::string const& n) {
        return n == "minecraft:piston_arm_collision" || n == "minecraft:pistonarmcollision"
            || n == "minecraft:sticky_piston_arm_collision" || n == "minecraft:sticky_pistonarmcollision";
    };
    for (int f = 0; f < 6; ++f) {
        std::string const n = lookup.nameAt(lookup.ctx, cell.x + kFacingDir[f][0], cell.y + kFacingDir[f][1], cell.z + kFacingDir[f][2]);
        if (isArm(n)) return f;
    }
    // fallback: a neighbour piston whose arm cell is this cell -> it faces us,
    // i.e. its facing is the direction from the neighbour to this cell (which
    // is -kFacingDir[f]).
    for (int f = 0; f < 6; ++f) {
        std::string const n = lookup.nameAt(lookup.ctx, cell.x + kFacingDir[f][0], cell.y + kFacingDir[f][1], cell.z + kFacingDir[f][2]);
        if (n != "minecraft:piston" && n != "minecraft:sticky_piston") continue;
        return f ^ 1; // -kFacingDir[f] (pairs: 0<->1, 2<->3, 4<->5)
    }
    return -1;
}


// "the piston BASE is the information source" -- a piston base block
// (minecraft:piston / minecraft:sticky_piston) that sits on a chain cell of
// another piston's CURRENT leg (the base itself is being pushed/pulled) draws
// its OWN retracted arm in its own cell, oriented by ITS OWN facing_direction
// state (read from the WORLD block through `lookup.facingAt`), sliding with
// that cell.  No neighbour guessing.  A piston that is moving is always
// retracted -> ext = 0.  Dedup by cell against `out` (an entry already made
// by collectCarriedPistonArms wins: its payload carries state too).
void collectPistonBaseArms(double now, std::vector<CarriedPistonArm>& out) {
    if (!g_carriedFacingLookup.facingAt || !g_carriedFacingLookup.nameAt || !g_carriedFacingLookup.ctx) return;
    // Per-carrier chain cells: a piston base sitting on a chain cell of ITS
    // current leg is itself being moved (it is the base, not a wrapped payload
    // necessarily).  g_pistonChains holds the leg's cells (k = 0..length-1).
    struct Item {
        ::BlockPos cell{};
        ::BlockPos carrier{};
        int        carrierFacing = 1;
        int        k = 0;
        float      ext = 0.0f;
        bool       expanding = true;
    };
    std::vector<Item> items;
    {
        std::lock_guard<std::mutex> lk(g_visualMutex);
        for (auto const& [pk, chain] : g_pistonChains) {
            auto vit = g_pistonVisuals.find(pk);
            if (vit == g_pistonVisuals.end() || !vit->second.initialized) continue;
            auto const& v = vit->second;
            if (chain.legId != v.legId) continue;
            if (!segLiveForHide(v, now)) continue;
            if (chain.facing < 0 || chain.facing >= 6) continue;
            for (std::size_t i = 0; i < chain.cells.size(); ++i) {
                Item it;
                it.cell          = chain.cells[i];
                it.carrier       = chain.pistonPos;
                it.carrierFacing = chain.facing;
                it.k             = static_cast<int>(i) + 1;
                it.ext           = evalVisualExt(v, now);
                it.expanding     = (v.visualState != 3);
                items.push_back(it);
            }
        }
    }
    for (auto const& it : items) {
        if (g_previewCellPredicate && !g_previewCellPredicate(it.cell)) continue;
        std::string const name = g_carriedFacingLookup.nameAt(
            g_carriedFacingLookup.ctx, it.cell.x, it.cell.y, it.cell.z);
        bool const isPiston = (name == "minecraft:piston" || name == "minecraft:sticky_piston");
        if (!isPiston) continue;
        // the piston BASE's own state is the facing authority
        int const f = g_carriedFacingLookup.facingAt(g_carriedFacingLookup.ctx, it.cell.x, it.cell.y, it.cell.z);
        if (f < 0 || f >= 6) continue;
        bool dup = false;
        for (auto const& ex : out) {
            if (ex.pistonPos.x == it.cell.x && ex.pistonPos.y == it.cell.y && ex.pistonPos.z == it.cell.z) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        float const to = it.expanding ? 1.0f : 0.0f;
        // same k<=0 derivation as collectCarriedPistonArms.
        int kk = it.k;
        if (kk <= 0) {
            int const d[3] = {it.cell.x - it.carrier.x, it.cell.y - it.carrier.y, it.cell.z - it.carrier.z};
            int const dot = d[0] * kFacingDir[it.carrierFacing][0] + d[1] * kFacingDir[it.carrierFacing][1]
                + d[2] * kFacingDir[it.carrierFacing][2];
            kk = (dot > 0) ? dot : 1;
        }
        float const sk = static_cast<float>(kk) + it.ext - to;
        CarriedPistonArm ca;
        ca.pistonPos = it.cell;
        ca.facing    = f;
        ca.sticky    = (name == "minecraft:sticky_piston");
        ca.slideX    = kFacingDir[it.carrierFacing][0] * sk + static_cast<float>(it.carrier.x) - static_cast<float>(it.cell.x);
        ca.slideY    = kFacingDir[it.carrierFacing][1] * sk + static_cast<float>(it.carrier.y) - static_cast<float>(it.cell.y);
        ca.slideZ    = kFacingDir[it.carrierFacing][2] * sk + static_cast<float>(it.carrier.z) - static_cast<float>(it.cell.z);
        out.push_back(ca);
    }
}

} // namespace structfix::max_preview
