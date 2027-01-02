#include "mod/MaxPreview.h"
#include "mod/AtlasBleedGuard.h"
#include "mod/PistonArmPreview.h"
#include "mod/PreviewCommon.h"
#include "mod/SilenceManager.h"
#include "mod/preview/PreviewHooks.h"
#include "mod/preview/ShotCapture.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include <fmt/format.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <nlohmann/json.hpp>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/client/ClientJoinLevelEvent.h"
#include "ll/api/event/input/KeyInputEvent.h"
#include "ll/api/event/input/MouseInputEvent.h"
#include "ll/api/event/render/UIRenderEvent.h"
#include "ll/api/input/KeyRegistry.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"
#include "ll/api/service/Bedrock.h"
#include "ll/api/service/TargetedBedrock.h"

#include "mc/entity/components/ArmorStandPoseIndexComponent.h"
#include "mc/entity/components/ArmorStandVariableIndexComponent.h"

#include "mc/client/game/IClientInstance.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/controls/UIControl.h"
#include "mc/client/gui/controls/VisualTree.h"
#include "mc/client/gui/controls/renderers/StructureVolumeRenderer.h"
#include "mc/client/gui/screens/FocusManager.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/gui/screens/ScreenController.h"
#include "mc/client/gui/screens/controllers/StructureEditorScreenController.h"
#include "mc/world/level/levelgen/structure/BoundingBox.h"
#include "mc/world/level/levelgen/structure/StructureSettings.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/client/renderer/ActorShaderManager.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/RenderMaterialGroup.h"
#include "mc/deps/core/renderer/RenderMaterialInfo.h"
#include "mc/deps/minecraft_renderer/renderer/RenderMaterial.h"
#include "mc/client/renderer/SupplementaryFieldAutoGenerationMode.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/actor/ActorRenderDispatcher.h"
#include "mc/client/renderer/block/BlockGraphics.h"
#include "mc/client/renderer/block/BlockTessellator.h"
#include "mc/client/renderer/texture/TextureUVCoordinateSet.h"
#include "mc/client/renderer/blockactor/BlockActorRenderDispatcher.h"
#include "mc/client/renderer/blockactor/MovingBlockActorRenderer.h"
#include "mc/world/level/block/actor/MovingBlockActor.h"
#include "mc/client/renderer/ptexture/LightTexture.h"
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/core/file/PathView.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/deps/core/math/Vec2.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/deps/core/math/Vec4.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/core_graphics/enums/PrimitiveMode.h"
#include "mc/deps/input/MouseAction.h"
#include "mc/deps/input/RectangleArea.h"
#include "mc/deps/minecraft_renderer/constantbuffers/GlobalConstantBuffers.h"
#include "mc/deps/minecraft_renderer/framebuilder/dragon/RenderMetadata.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTextureData.h"
#include "mc/deps/minecraft_renderer/renderer/MaterialPtr.h"
#include "mc/deps/minecraft_renderer/renderer/Mesh.h"
#include "mc/common/client/renderer/helpers/MeshHelpers.h"
#include "mc/deps/minecraft_renderer/renderer/MeshData.h"
#include "mc/deps/minecraft_renderer/renderer/TexturePtr.h"
#include "mc/deps/minecraft_renderer/resources/ClientTexture.h"
#include "mc/deps/minecraft_renderer/resources/OffscreenCaptureDescription.h"
#include "mc/deps/minecraft_renderer/resources/ServerTexture.h"
#include "mc/deps/renderer/Camera.h"
#include "mc/deps/renderer/MatrixStack.h"
#include "mc/deps/renderer/hal/TextureDescription.h"
#include "mc/deps/renderer/hal/base/ShaderConstantBase.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/client/multiplayer/ClientLevel.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockRenderLayer.h"
#include "mc/world/level/block/BrightnessPair.h"
#include "mc/world/level/block/VanillaStates.h"
#include "mc/world/level/block/actor/BlockActor.h"
#include "mc/world/level/block/actor/PistonBlockActor.h"
#include "mc/world/level/block/actor/StructureBlockActor.h"
#include "mc/world/level/levelgen/structure/StructureEditorData.h"
#include "mc/world/level/block/actor/component/IVanillaRenderBlockActorComponent.h"
#include "mc/resources/ResourcePackManager.h"
#include "mc/world/phys/AABB.h"

// rpcndr.h (pulled in by the Windows headers above) defines `small` as a
// macro; ll/api/data/SmallVector.h uses `small` as an identifier, so the
// entity-rendering headers that include it must be included with the macro
// neutralised.
#pragma push_macro("small")
#undef small
#include "mc/client/renderer/actor/ActorRenderer.h"
#include "mc/client/model/models/Model.h"
#include "mc/client/model/models/DataDrivenGeometry.h"
#include "mc/client/model/geom/ModelPart.h"
#include "mc/client/model/geom/Cube.h"
#include "mc/client/renderer/blockactor/BlockActorRenderer.h"
#include "mc/client/renderer/blockactor/PistonBlockActorRenderer.h"
#include "mc/client/renderer/blockactor/ChestRenderer.h"
#pragma pop_macro("small")

namespace structfix::max_preview {

// Shared UV inset divisor, read by PistonArmPreview.cpp.
//
// Edge-seam fallback (decided per atlas.terrain generation by uvEdgeInsetDiv()):
//   L1 engine/AtlasPad padded atlas (TextureAtlas::PaddingMode=0): inset 0;
//      AtlasBleedGuard observes the mode and yields its upload hook.
//   L2 AtlasBleedGuard padded L0 holes only (L1+ vanilla mip):
//      span/512, the fixed inset used since 0.1.0 (baseline preview behaviour).
//   L3 span-only fallback (an observed atlas.terrain upload was skipped by
//      AtlasBleedGuard, e.g. a server resource pack replaces the atlas with a
//      non-16px/other-format one): span/256, the conservative value verified
//      stable in <= 0.1.1 when UV inset alone was the only seam guard.
// The same divisor is applied proportionally to the standalone 128x32 piston
// arm sheet so its edge completeness matches adjacent preview blocks.
[[maybe_unused]] constexpr float kUvEdgeInsetDivAtlasPad = 0.0f;
constexpr float kUvEdgeInsetDivHoleFill = 512.0f;
constexpr float kUvEdgeInsetDivSpanOnly = 256.0f;
float uvEdgeInsetDiv();

int psoSwappedCount();

// Shared with preview/PreviewHooks.cpp (hooks live in their own translation unit).
std::atomic<bool> g_open{false};
std::atomic<bool> g_inPreviewPass{false};
// the editor ScreenView that is currently on screen.  Only
// used by the F10 input interception (onMouse) to mirror the pointer position
// into the view when the mouse events are cancelled, because the cancelled
// event no longer updates ScreenView::mPointerLocationPrevious itself.
std::atomic<::ScreenView*> g_f10InputView{nullptr};
// The structure-editor ScreenView (set/cleared by BeforeUIRenderEvent).  Also
// read by WorldRenderSkipHook in PreviewHooks.cpp to tell the editor screen
// from the play screen while F10 is open (v0.5.3-v19).
::ScreenView* g_currentScreenView = nullptr;
// bounding-box wireframe in F10 full-screen (default OFF since v15.5;
// /structfix rule preview bboxf10 on|off toggles it).
std::atomic<bool> g_bboxInF10{false};
// Runtime switch for the self-drawn preview (/structfix rule preview on|off,
// default ON).  When OFF the window hands rendering back to the vanilla
// StructureVolumeRenderer (origin) and F10 / mouse control are ignored.
std::atomic<bool> g_previewEnabled{true};
// shading-relevant mesh version.  g_dirLightEpoch was once bumped by the
// direction-light switch; that switch is gone (2027-01-02: measured that the
// engine bakes the classic face table into cached chunk colours regardless,
// so both modes rendered identically and the toggle was a visual no-op).
// It is still bumped on every AO ("smooth lighting") change so the rebuild
// test and the MB draw/hash key notice a switch without touching the mesh
// otherwise.
std::atomic<unsigned> g_dirLightEpoch{0};
// per-vertex ambient occlusion for the static mesh ("smooth lighting").
// Baked into vertex colours at build time; toggling it bumps the SAME
// g_dirLightEpoch (the epoch now means "shading-relevant mesh version"),
// which forces the full rebuild the AO bake needs.
std::atomic<bool> g_smoothLight{true};
void logLine(std::string const& text);
// True while the F10 block-entity pass draws (declared here so the inline
// helpers above the anon namespace can use it; defined below).
extern std::atomic<bool> g_f10BePassActive;
void writeF10TileLightW();
void restoreF10TileLightAfterArm();

// v7: block-change dirty flag.  The BlockChangedEvent listener in
// StructFixMod.cpp calls max_preview::noteBlockChanged(x,y,z) for every
// change; nothing is stored unless the position is inside the previewed box.
std::atomic<bool> g_boxDirty{false};
std::atomic<int>  g_boxDirtyX{0}, g_boxDirtyY{0}, g_boxDirtyZ{0};
std::atomic<int>  g_dirtyEventSeen{0}, g_dirtyEventInBox{0};
// process-wide latch proving the BlockChangedEvent listener is wired.
// Unlike g_dirtyEventSeen this is never cleared by bench windows, so a single
// block change anywhere in the world permanently retires the v7 1s refresh.
std::atomic<bool> g_dirtyListenerHeard{false};

// The currently previewed box, published for the block-change listener.
std::atomic<bool> g_boxActive{false};
std::atomic<int>  g_boxMinX{0}, g_boxMinY{0}, g_boxMinZ{0}, g_boxMaxX{0}, g_boxMaxY{0}, g_boxMaxZ{0};

// Detailed preview diagnostics (mesh build/upload, per-cell liquid dumps,
// PSO swaps, tile-light writes, drag deltas, ...) are emitted only during the
// first kVerboseWindowMs after the mod starts, then go quiet. This keeps the
// log readable during normal play while still capturing everything a short
// test session after launch needs.
constexpr unsigned long long kVerboseWindowMs = 180000; // 3 minutes
unsigned long long           g_logBaselineMs = 0;
bool                         g_logBaselineSet = false;

bool verboseLogging() {
    if (!g_logBaselineSet) {
        g_logBaselineMs  = static_cast<unsigned long long>(::GetTickCount64());
        g_logBaselineSet = true;
    }
    return static_cast<unsigned long long>(::GetTickCount64()) - g_logBaselineMs < kVerboseWindowMs;
}

void logLine(std::string const& text) {
    try {
        if (!verboseLogging()) return;
        if (auto mod = ::ll::mod::NativeMod::current()) {
            mod->getLogger().info("[StructFix][maxPreview] {}", text);
        }
    } catch (...) {
    }
}

namespace {

// Rebuild sequence shared by "build committed" and the fixed per-rebuild
// stage lines (build start / tessellator primed / tessellation loop done /
// mesh built / mesh uploaded / block entities drawn / drawing mesh).
// Those lines are low-signal once the first builds are known good; emit the
// whole set on the first 4 builds and every 20th thereafter (same cadence as
// "build committed") so a complete diagnostic snapshot is still available
// without ~9 lines per edit.
std::atomic<int> g_buildCount{0};
bool buildDiagLog() {
    int const n = g_buildCount.load(std::memory_order_relaxed);
    return n <= 4 || n % 20 == 0;
}

constexpr int    kToggleKeyCode = 0x79; // F10
constexpr int    kEscapeKeyCode = 0x1B; // ESC (v35: exit full-screen preview)
constexpr int    kShotKeyCode   = 0x78; // F9 (v0.5.3 transparent PNG screenshot)
constexpr double kMaxBlocks     = 120000.0;
constexpr float  kPreviewNear   = 0.25f;
constexpr float  kPreviewFar    = 0.75f;

unsigned long long nowMs() { return static_cast<unsigned long long>(::GetTickCount64()); }

// v9: stage timings use QPC microseconds.  GetTickCount64 has a ~15.6 ms tick,
// so the old bench "max=16ms" only measured the timer granularity; QPC shows
// the real per-stage cost.
struct TimingSample { unsigned long long t0, t1; };
std::vector<TimingSample> g_timingBuild, g_timingUpload, g_timingDraw;

// Per-frame breakdown of the draw callback, sampled ONLY while a bench window
// is active (zero baseline noise).  One row per drawOverlayImpl call; each
// StageScope adds its QPC microseconds to the current row.
enum BenchStage : int {
    kBsSetup,       // snapshot, backdrop, UI flush, camera key
    kBsObserve,     // piston + external-piston observation
    kBsHidden,      // hidden signature + refreshHiddenCache
    kBsBuild,       // buildInto (only on rebuild frames)
    kBsUpload,      // uploadSortedMesh (only when mesh invalid/rotated)
    kBsBbox,        // buildBoxMesh (cached)
    kBsPreDraw,     // light setup, gizmo ensure, matrices
    kBsMeshOpaque,  // opaque block layers
    kBsBE,          // drawBlockEntities
    kBsActors,      // drawEntityPass
    kBsWire,        // bounding-box wireframe
    kBsMeshBlend,   // translucent block layers + blend MB
    kBsGizmo,       // orientation gizmo + log tail
    kBsCount
};
constexpr char const* kBenchStageNames[kBsCount] = {
    "setup", "observe", "hidden", "build", "upload", "bbox", "predraw",
    "meshOpaque", "blockEnt", "actors", "wire", "meshBlend", "gizmo"
};
std::vector<std::array<unsigned long long, kBsCount>> g_timingStages;

// Sub-breakdown inside drawBlockEntities (same bench-window gating).
enum BeStage : int { kBeFetch, kBeLoop, kBeGapScan, kBeRest, kBeCount };
constexpr char const* kBeStageNames[kBeCount] = {"fetch", "loop", "gapScan", "rest"};
std::vector<std::array<unsigned long long, kBeCount>> g_timingBeStages;
unsigned long long nowUs() {
    static long long const freq = [] {
        LARGE_INTEGER f{};
        ::QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? f.QuadPart : 1;
    }();
    LARGE_INTEGER c{};
    ::QueryPerformanceCounter(&c);
    return static_cast<unsigned long long>((c.QuadPart * 1000000ll) / freq);
}
void logBenchReport(char const* tag);

// Active benchmark sampling: `/structfix bench [seconds]` (manual) plus an
// automatic window on large structures (no command can be typed while the
// structure editor / F10 preview is open).  The command thread only posts the
// requested duration; clearing samples and printing summaries both happen on
// the render thread, so the timing vectors are never shared across threads.
std::atomic<int>                g_benchRequestedSec{0};
std::atomic<unsigned long long> g_benchUntilMs{0};
std::atomic<unsigned long long> g_benchAutoUntilMs{0};
std::atomic<int>                g_autoBenchCells{0};
std::atomic<int>                g_autoBenchQuads{0};
constexpr size_t                kAutoBenchMinCells  = 512;   // >= 8x8x8
constexpr unsigned long long    kAutoBenchWindowMs  = 10000; // one 10s report per window

bool benchActive() {
    return g_benchUntilMs.load(std::memory_order_relaxed) != 0
        || g_benchAutoUntilMs.load(std::memory_order_relaxed) != 0;
}

void clearBenchSamples() {
    g_timingBuild.clear();
    g_timingUpload.clear();
    g_timingDraw.clear();
    g_timingStages.clear();
    g_timingBeStages.clear();
}

struct StageScope {
    int                idx;
    unsigned long long t0;
    bool               on;
    explicit StageScope(int i) : idx(i), t0(0), on(false) {
        if (benchActive()) {
            t0 = nowUs();
            on = true;
        }
    }
    void finish() {
        if (on && !g_timingStages.empty())
            g_timingStages.back()[static_cast<size_t>(idx)] += (nowUs() - t0);
        on = false;
    }
    ~StageScope() { finish(); }
};

void pollBenchWindow() {
    int const req = g_benchRequestedSec.exchange(0, std::memory_order_relaxed);
    if (req > 0) {
        g_benchAutoUntilMs.store(0, std::memory_order_relaxed);
        clearBenchSamples();
        g_dirtyEventSeen.store(0, std::memory_order_relaxed);
        g_dirtyEventInBox.store(0, std::memory_order_relaxed);
        g_benchUntilMs.store(nowMs() + static_cast<unsigned long long>(req) * 1000ull, std::memory_order_relaxed);
        logLine(fmt::format("bench [manual] sampling {}s started", req));
    }
    unsigned long long const now = nowMs();
    unsigned long long const until = g_benchUntilMs.load(std::memory_order_relaxed);
    if (until != 0 && now >= until) {
        g_benchUntilMs.store(0, std::memory_order_relaxed);
        logBenchReport("manual");
    }
    unsigned long long const aUntil = g_benchAutoUntilMs.load(std::memory_order_relaxed);
    if (aUntil != 0 && now >= aUntil) {
        g_benchAutoUntilMs.store(0, std::memory_order_relaxed);
        logBenchReport("auto");
    }
}

void noteTiming(std::vector<TimingSample>& v, unsigned long long t0) {
    pollBenchWindow();
    v.push_back({t0, nowUs()});
    size_t const cap = benchActive() ? 2048 : 256;
    if (v.size() > cap) v.erase(v.begin());
}


std::atomic<unsigned long long> g_lastEditorSeenMs{0};
void drawOverlay(::MinecraftUIRenderContext& context, ::RectangleArea const& rect, bool useFrozenSnapshot);
void renderPreviewPass(
    ::MinecraftUIRenderContext& ctx, ::ScreenView* view, ::RectangleArea const& rect, bool useFrozenSnapshot
);

// State shared between BeforeUIRenderEvent, StructureVolumeRenderer::$render
// (the small preview window's own render slot) and the mouse handler.
// v0.5.3-v18.2: g_lastWindowRect is written by the render thread (window
// pass) and read by the input-event thread (mouseInWindow), plus cleared from
// overlay close paths.  A plain 4-float struct could be read torn (new x0 with
// old x1).  Store the four scalars as atomics; helper below snapshots with
// acquire/release ordering.
struct WindowRectAtomic {
    std::atomic<float> x0{0.0f}, x1{0.0f}, y0{0.0f}, y1{0.0f};
    void store(::RectangleArea const& r) {
        x0.store(r._x0, std::memory_order_release);
        x1.store(r._x1, std::memory_order_release);
        y0.store(r._y0, std::memory_order_release);
        y1.store(r._y1, std::memory_order_release);
    }
    void storeEmpty() {
        x0.store(0.0f, std::memory_order_release);
        x1.store(0.0f, std::memory_order_release);
        y0.store(0.0f, std::memory_order_release);
        y1.store(0.0f, std::memory_order_release);
    }
    ::RectangleArea load() const {
        ::RectangleArea r{};
        r._x0 = x0.load(std::memory_order_acquire);
        r._x1 = x1.load(std::memory_order_acquire);
        r._y0 = y0.load(std::memory_order_acquire);
        r._y1 = y1.load(std::memory_order_acquire);
        return r;
    }
};
WindowRectAtomic g_lastWindowRect;
std::atomic<bool>               g_slotDrawnForFrame{false};

// Lifecycle diagnostics for the frame-based editor state machine (no
// ScreenController probe hooks: a cached ScreenView pointer crashed on exit).
std::atomic<void*> g_lcController{nullptr};
std::atomic<int>  g_lcInvalidRectStrikes{0};

void lifecycleLog(std::string const& text) {
    try {
        if (auto mod = ::ll::mod::NativeMod::current()) {
            mod->getLogger().info("[StructFix][lifecycle] {}", text);
        }
    } catch (...) {
    }
}


// ---------------------------------------------------------------------------
// Entity lighting direction correction (F10 overlay only)
// ---------------------------------------------------------------------------
// Disassembled 1.26.60 entity vertex shader (Entity.material.bin, vs_4_0):
//   cb0[18..21] (u_modelViewProj) * POSITION -> SV_POSITION
//   cb0[2..5]   (u_model)         * NORMAL   -> N
//   mad r0.y, r0.y, cb0[56].w, 1.0            // light direction
//   shade = -0.1*N.x^2 + 0.275*N.y + 0.1*N.z^2 + 0.45 + 0.35*cb0[1].w
// Our UI model maps world +Y to screen -Y, so N.y inverts. Two independent
// switches fix it without touching geometry: TileLightColor.w = -1, or the Y
// row of u_model negated. We cover both across all frame-in-flight buffers.
size_t readableWindow(unsigned char const* p, size_t cap, bool writable = false) {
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

glm::mat4 g_f10Model{1.0f};
float     g_modelBuildScale = 0.0f;
float     g_modelBuildDepth = 0.0f;


// Locate the exact TILE_LIGHT_COLOR float4 using the engine's own byteOffset,
// then negate its W (light direction) with an O(1) write per entity.
// ---------------------------------------------------------------------------
// 0.4.7 F10 entity / block-entity lighting: cached TILE_LIGHT_COLOR.w = -1
//
// Entity VS:
//   N  = normalize(Bones * u_model * NORMAL)
//   shade = 0.45 - 0.1*N.x^2 + 0.1*N.z^2 + 0.35*OverlayColor.w
//         + 0.275*(1 + N.y*TileLightColor.w)
// In F10 `u_model` is the camera-aligned `model`, so N.y is SCREEN-down and
// TileLightColor.w = +1 puts the light below the model. Negating w to -1 puts
// the light overhead again (empirically verified for both entities and block
// entities). The previous implementation called readableWindow() (VirtualQuery)
// inside every hot detour, which caused severe F10 stutter. Here the validated
// float4 slot + descriptor pointer are cached once per F10 open, so every hot
// write is just two plain memory stores, with zero syscalls.
//
// A separate diagnostic probe dumps the WORLD / WORLDVIEWPROJ descriptor slots
// once per F10 session to determine why writing WORLD = identity did not affect
// the VS normal transform (needed for a future world-fixed lighting fix).
// ---------------------------------------------------------------------------
static float*         g_f10TileLightSlot = nullptr;
static unsigned char* g_f10TileLightDesc = nullptr;
// v8.2: TILE_LIGHT_INTENSITY scalar (uintensity.x) is forced to 0 while preview
// is active so a draw that still runs the vanilla Entity VS gets a flat shade
// (0.275*(1 + N.y*w) * 0) instead of the screen-aligned upside-down light.
static float*         g_f10TileLightIntSlot = nullptr;
static unsigned char* g_f10TileLightIntDesc = nullptr;
static float          g_f10TileLightIntOrig = 1.0f;
static std::atomic<int> g_f10TileLightWrites{0};
// one-shot proof-of-value log for the F10 (g_open) write path.
// The n<3 log above is consumed by the small window before F10 is opened, so
// the F10 slot value was never observable in a log.  Log the first F10 write
// of every F10-open session with the value read back AFTER the write, so the
// "rgb really carries the direction L in F10" claim can be checked per run.
static std::atomic<bool> g_f10DirSessionDone{false};
static float          g_f10TileLightOrig[4] = {0.f, 0.f, 0.f, 1.f};
// the last values writeF10TileLightWImpl wrote (the F10
// direction L with w=-1, plus the intensity 0).  restoreF10TileLightAfterArm()
// re-writes exactly those values after every self-drawn arm; it used to call
// writeF10TileLightWImpl() which recomputed L (sqrt/normalise) from
// g_f10Model on every arm (80x/frame).  Cache the result here so the restore
// is a plain 4-float copy; the full function still refreshes the cache
// whenever it actually runs (once per frame, before the block pass, after
// the BE pass, ...).
static float          g_f10TileLightLastW[4] = {1.f, 1.f, 1.f, -1.f};
static bool           g_f10TileLightLastValid = false;
// while the F10 block-entity pass is drawing, the BE renderer
// overwrites TILE_LIGHT_COLOR with the engine light colour (+1) mid-draw
// (v19.4.6 proof).  Re-assert the engine colour (orig rgb, w=-1) after EVERY
// setupShaderParameters / setEntityConstants call during that window, and
// switch to it right before the pass; writeF10TileLightW() restores the F10
// direction L after the pass.
// (definition below, outside the anonymous namespace: see the extern
// declaration near the top of structfix::max_preview).
// =====================================================================
// F10 BLOCK-ENTITY LIGHTING — SUMMARY OF v19.4.1 ~ v19.4.25 (read first)
// =====================================================================
// Goal: in F10 the block entities (bed/chest/piston arm/...) must be lit like
// the entities already are: light fixed to the preview world's +Y (or a
// constant per face), NOT rotating with the camera pitch/yaw/zoom.
//
// --- Measurements (do not redo these) ---
//  * TILE_LIGHT_COLOR is shared. The vanilla Entity VS (VS len 6756 / 7820)
//    computes  shade = 0.45 - 0.1*Nx^2 + 0.1*Nz^2 + 0.35*OverlayColor.w
//                     + 0.275*(1 + N.y*TileLightColor.w)
//    and outputs  colour = vertexColor * shade * TileLightColor.rgb.
//    In the F10 preview, camera rotation is baked into the model matrix, so
//    N is a SCREEN-SPACE normal (N.y = world +Y mapped to screen -Y; it is
//    sin(pitch)-dependent and its sign flips at pitch 0).  Therefore
//    N.y*w with w=-1 = "light fixed to the screen RIGHT", flips sign with
//    pitch and keeps the BOTTOM face brightest.
//  * Our F10 twin (g_f10EntityVS* / F10-xyz table) instead reads
//    TileLightColor.xyz as the light direction L (= preview world +Y in
//    shading space, written by writeF10TileLightW) and does dot(N, L):
//    light from above, independent of the camera.  WIN twin (window mode,
//    g_customEntityVS*) keeps the vanilla N.y*w term and the engine rgb.
//  * Values observed: the engine rgb is (1,1,1) or (0.988..) depending on
//    the moment; TILE_LIGHT_INTENSITY.x is 1 for vanilla, our preview holds
//    it at 0 as a flat-light fallback for un-twinned draws.
//
// --- Experiments tried and their verdicts (BE pass, F10) ---
//  v19.4.1  rgb forced (1,1,1)                  : still pitch-dependent
//  v19.4.2  mIgnoresLighting=false               : still
//  v19.4.3  + mForceLightingOn=false             : still
//  v19.4.4  OVERLAY_COLOR.w=1                    : still
//  v19.4.5  setupShaderParameters uvScale=(0,0)  : still
//  v19.4.6  hook9/10 uvScale=(0,0)+proof         : still; proof showed the
//           engine re-writes TILE_LIGHT (w=+1, rgb=0.988) INSIDE the BE draw.
//  v19.4.8  rgb == engine colour (1,1,1), w=-1  : pitch interval INVERTED
//           and top dark / bottom bright -> a sign-flipping component.
//  v19.4.9  rgb=(1, L.y, 1) with L.y=sin(pitch) : side faces back to
//           v19.4.7 look, bottom still brightest, "light fixed on screen
//           right".  The Y of rgb is used as a COLOUR multiplier.
//  v19.4.10 TILE_LIGHT_INTENSITY.x=0             : no change.
//  v19.4.12..22  BE draw probes: the BE dispatcher.render binds
//           (a) Entity PSOs (vsLen 7820/6756 with PS 6800/5292/6624/6756)
//               -- these are hits from the WIN table (table=WIN-vanilla,
//               f10=false in the logs!), i.e. the BE pass used the WIN twin
//               whose light term is the screen-space N.y*w;
//           (b) terrain/UI chain (6536/5416, 6164/4616, 3200/3868, ...).
//  v19.4.23/24  BE pass rgb=(1,1,1) or pure white, w=-1, int=0 (no L):
//           "screen-right light" + top varying with pitch STILL there
//           (the screen-space N.y*w of the WIN twin was left untouched).
//
// --- Result of v19.4.25 (current) ---
//  BE pass writes L (rgb = direction, w=-1) like the entity pass does, and
//  re-writes it right after every BE draw (the engine resets the slot).
//  User's observation: NO screen-right light any more, top and bottom faces
//  are stable, side faces are normal when facing the camera but get darker
//  when rotated in EITHER direction (symmetric).  This is exactly the look
//  before v19.4.x, i.e. the BE pass now really goes through the F10-xyz
//  twin (dot(N, L) with a world-fixed L) -- the symmetric darkening is the
//  normal behaviour of that formula for side faces, NOT a bug to "restore"
//  the old screen-right light.  v19.4.25 is kept as the new rollback point.
//
// --- Rules that must keep holding ---
//  * rgb is a COLOUR for the vanilla/WIN VS and a DIRECTION for the F10-xyz
//    twin.  Never write a direction into rgb in window mode (v13/v15/v18
//    gave blue-black), nor while a vanilla Entity draw can run (F10-xyz
//    twin only via g_patchedPSOF10).
//  * The engine resets TILE_LIGHT during every BE draw -> re-assert after
//    each BE draw and in the 3 setupShaderParameters/setEntityConstants
//    hooks (they dispatch on g_f10BePassActive).
//  * g_beLightMode switches the BE-pass light: 0=(1,1,1,w=-1) [v19.4.24],
//    1=(1,1,w=+1) [w-sign control], 2=L direction, w=-1 [v19.4.25, current].
//  * Next candidate if symmetric darkening is unwanted: relax the dot(N,L)
//    term for BE faces (e.g. bias the F10 twin's shade for BE or use |N.L|)
//    -- requires a separate BE-specific twin, do NOT reuse the window one.
// =====================================================================
static constexpr int g_beLightMode = 2;

inline void writeF10BeTileLight() {
    float* s = g_f10TileLightSlot;
    if (!s) return;
    if (!g_open.load(std::memory_order_relaxed) && !g_inPreviewPass.load(std::memory_order_relaxed)) return;
    float const wTarget = (g_beLightMode == 1) ? 1.0f : -1.0f;
    float r0 = 1.0f, r1 = 1.0f, r2 = 1.0f;
    if (g_beLightMode == 2) {
        // L = normalize(g_f10Model[1] / (scale, scale, -depth)) : preview world +Y
        // in the same shading space the F10-xyz twin uses (see writeF10TileLightW).
        float lx = g_f10Model[1][0];
        float ly = g_f10Model[1][1];
        float lz = g_f10Model[1][2];
        float const sx = g_modelBuildScale > 1e-6f ? g_modelBuildScale : 1.0f;
        float const sz = -g_modelBuildDepth > 1e-6f ? -g_modelBuildDepth : 1.0f;
        r0 = lx / sx;
        r1 = ly / sx;
        r2 = lz / sz;
        float const len = std::sqrt(r0 * r0 + r1 * r1 + r2 * r2);
        if (len > 1e-6f) { r0 /= len; r1 /= len; r2 /= len; }
        else             { r0 = 0.0f; r1 = 1.0f; r2 = 0.0f; }
        // the old norm computed the length from the
        // un-normalised (lx,ly,lz) while the direction was normalised by
        // (sx,sx,sz) -> |L| came out ~|sz/sx| (~0.3), so dot(N,L) was far too
        // weak and every non-top/bottom face looked dark.  L is now unit.
    } else if (g_f10TileLightIntSlot) {
        if (g_f10TileLightIntSlot[0] != 1.0f) {
            g_f10TileLightIntSlot[0] = 1.0f;
            if (g_f10TileLightIntDesc) g_f10TileLightIntDesc[0x31] = 1;
        }
    }
    if (s[3] != wTarget || s[0] != r0 || s[1] != r1 || s[2] != r2) {
        s[0] = r0;
        s[1] = r1;
        s[2] = r2;
        s[3] = wTarget;
        if (g_f10TileLightDesc) g_f10TileLightDesc[0x31] = 1;
    }
}

inline bool previewLightActive() {
    return g_open.load(std::memory_order_relaxed) || g_inPreviewPass.load(std::memory_order_relaxed);
}

bool bindF10TileLightSlot(::ScreenContext& screen) {
    if (!previewLightActive()) return false;
    if (g_f10TileLightSlot) return true;
    try {
        auto* obj = screen.constantBuffers.entityConstantBuffer->TILE_LIGHT_COLOR;
        if (!obj) return false;
        auto* d = reinterpret_cast<unsigned char*>(obj);
        if (readableWindow(d, 0x60) < 0x60) return false;
        void* slot = nullptr;
        std::memcpy(&slot, d + 0x40, sizeof(slot));
        if (!slot || readableWindow(static_cast<unsigned char*>(slot), 16, true) < 16) return false;
        g_f10TileLightDesc = d;
        g_f10TileLightSlot = static_cast<float*>(slot);
        // v0.5.3-v15: only capture the engine's original rgb if the slot looks
        // like a tile-light COLOUR (all channels > 0.5), not like a direction
        // vector left over from a previous preview pass (e.g. (0,1,0)).  A
        // direction captured as "orig" would be restored after every pass and
        // darken every vanilla draw that multiplies by rgb -> blue-black.
        {
            float const c0 = g_f10TileLightSlot[0];
            float const c1 = g_f10TileLightSlot[1];
            float const c2 = g_f10TileLightSlot[2];
            bool const looksDirection = (std::min)({c0, c1, c2}) < 0.25f;
            if (!looksDirection) {
                for (int k = 0; k < 4; ++k) g_f10TileLightOrig[k] = g_f10TileLightSlot[k];
            }
        }
        // v8.2: TILE_LIGHT_INTENSITY descriptor sits right after TILE_LIGHT_COLOR
        // in the same entity constant buffer (see global desc dump: 0x0d0/0x0d8/0x0e0).
        try {
            auto* iobj = screen.constantBuffers.entityConstantBuffer->TILE_LIGHT_INTENSITY;
            if (iobj) {
                auto* di = reinterpret_cast<unsigned char*>(iobj);
                if (readableWindow(di, 0x60) >= 0x60) {
                    void* islot = nullptr;
                    std::memcpy(&islot, di + 0x40, sizeof(islot));
                    if (islot && readableWindow(static_cast<unsigned char*>(islot), 16, true) >= 16) {
                        g_f10TileLightIntDesc = di;
                        g_f10TileLightIntSlot = static_cast<float*>(islot);
                        g_f10TileLightIntOrig = g_f10TileLightIntSlot[0];
                    }
                }
            }
        } catch (...) {
        }
        static std::atomic<int> boundLogged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(boundLogged, 4))
            logLine(fmt::format(
                "f10 tile light bound: desc={} slot={} byteOffset={} w={:.3f} intSlot={} orig=({:.3f},{:.3f},{:.3f})",
                static_cast<void*>(d), slot, *reinterpret_cast<uint32_t const*>(d + 0x2C), g_f10TileLightSlot[3],
                static_cast<void*>(g_f10TileLightIntSlot),
                g_f10TileLightOrig[0], g_f10TileLightOrig[1], g_f10TileLightOrig[2]
            ));
        return true;
    } catch (...) {
        return false;
    }
}

// (BE pass re-asserts the F10 direction right after each draw; definition below.)
inline void writeF10TileLightWImpl() {
    float* s = g_f10TileLightSlot;
    if (!s || !previewLightActive()) return;
    // =====================================================================
    // [v0.5.3-v17] F10 RENDER PATH — key notes, do not break:
    //
    //  What F10 does (g_open == true):
    //   1. Every preview entity draw runs our F10 twin VS
    //      (g_patchedPSOF10; see doSetPipelineState, useF10Table = g_open).
    //   2. That VS computes the lighting normal in the preview's shading
    //      space from the vertex normal; for SKINNED (posed) entities it
    //      strips scale/shear off the bone matrix with a Gram-Schmidt
    //      orthonormalisation first (v0.5.3-v12 for F10; v0.5.3-v18.2 also for
    //      the window twin) so a tilted armor-stand arm keeps its lit side
    //      correct instead of flipping dark.
    //   3. The light direction is the structure's +Y axis expressed in the
    //      preview shading space — written into TILE_LIGHT_COLOR.xyz here.
    //      That is the value the F10 twin reads as L (it normalises it).
    //      Calculation: L = normalize(g_f10Model[1] / (scale, scale, -depth))
    //      where g_f10Model is the camera-aligned orthographic preview matrix
    //      (set in drawOverlayImpl).  Result: light from the preview world's
    //      top, independent of camera yaw/pitch/zoom and of the entity's own
    //      facing.
    //   4. shade = 0.45 - 0.1*N.x^2 + 0.1*N.z^2 + 0.35*OverlayColor.w
    //             + 0.275*(1 + dot(N, L))   (the vanilla formula).
    //
    //  Why this cannot be moved to window mode as-is:
    //   - TILE_LIGHT_COLOR.rgb is a COLOUR for the vanilla Entity VS and a
    //     DIRECTION for our F10 twin.  Writing a direction there while any
    //     vanilla Entity VS draw still runs (window pass, world behind the
    //     editor) multiplies those draws by ~(0,0,0.5) -> blue-black (seen in
    //     v13 and v15).  So F10-only ordering is mandatory: write the
    //     direction only while g_open; window keeps the engine colour.
    //   - window mode therefore uses the WIN twin (g_patchedPSO) with the
    //     vanilla term N.y*w and w=-1; w is re-asserted here by the
    //     permanent setEntityConstants hook after every engine reset.
    //
    //  Related invariants (acceptance test = v16/v17 F10 look):
    //   - w = -1 signals "preview light active" to the twins;
    //     TILE_LIGHT_INTENSITY.x = 0 (below) stays as the flat-light fallback
    //     for any draw that misses the twin tables.
    //   - g_f10Model, g_modelBuildScale and g_modelBuildDepth must all be
    //     refreshed in the SAME drawOverlayImpl frame BEFORE writeF10TileLightW
    //     is called, otherwise L points at a stale camera orientation.
    //   - The entity VS bytes (including the v12/v18.2 rotation-only normal
    //     fix, now on BOTH F10 and window SKINNED paths) are compiled from
    //     _probe/custom_entity_vs.hlsl into src/mod/custom_entity_vs_bytes.h;
    //     regenerate the header and rebuild after any HLSL edit.
    // =====================================================================
    // TILE_LIGHT_COLOR is shared by the preview and the vanilla entity VS:
    //   vanilla VS:  OUT_SHADE = vertexColor * shade * TILE_LIGHT_COLOR.rgb
    //                shaded with N.y * TILE_LIGHT_COLOR.w
    //   custom VS:   OUT_SHADE = vertexColor * shade   (uses L from rgb or u_model)
    //
    // v33 writes it by mode:
    //
    //  F10 full-screen (g_open) -- ORIGINAL v20 route
    //    Write the structure's +Y axis, expressed in the shading space, into
    //    rgb and set w = -1.  The F10 twin VS reads rgb as the light direction
    //    L (dot(N, L) -> 0.275 scale), reproducing the original F10 look:
    //    lighting fixed to the preview structure's world top, independent of
    //    camera yaw/pitch and of each block's own facing.
    //    Derivation: the CPU preview matrix `model` (g_f10Model) is
    //      model[col] = (scale*axis[col].right, scale*axis[col].down, -depth*axis[col].toward)
    //    so column 1 (structure +Y) = (scale*u.right, scale*u.down, -depth*u.toward).
    //    |row0| = scale and |row2| = -depth, therefore
    //      L = normalize(col1.x/scale, col1.y/scale, col1.z/(-depth))
    //    which is the orthonormal +Y axis in screen space (depth is negative
    //    in this orthographic preview: -depth = |depth|).
    //
    //  window / afterui (g_inPreviewPass) -- v27 fix, kept as-is
    //    rgb MUST stay the engine's original tile-light colour; only w = -1
    //    is written.  Why: some draws still go through PSOs that were not
    //    swapped to a twin (vanilla Entity VS).  Those compute
    //    OUT_SHADE = color * shade * rgb, so a direction vector in rgb would
    //    multiply them by ~(0, 0, 0.5) -> red/green vanish -> dark blue-black
    //    silhouettes ("blue-black cast").  The window twin VS never reads rgb:
    //    it uses the vanilla-style term L = (0, w<0 ? -1 : 1, 0) (i.e. N.y*w).
    // =====================================================================
    // v8: while the editor is open (window or F10) every entity draw uses the
    // F10 light twin which reads rgb as the light direction; so write L here
    // in both cases.  Outside the editor the window pass keeps rgb at the
    // engine colour.
    // READ src/mod/PreviewLight.inc BEFORE touching anything here: rgb is a
    // colour multiplier for vanilla VS and a direction vector for the F10 twin;
    // writing direction into rgb while window mode can draw → blue-black.
    //
    // v8.4: F10 full-screen (g_open) uses the original v20 route: rgb = world +Y
    // light direction in the preview's shading space, w = -1.  The F10 twin
    // reads TileLightColor.xyz as L -> light from the preview world's top.
    // Window mode NEVER writes a direction into rgb (rgb stays the engine's
    // light colour, only w=-1 and TILE_LIGHT_INTENSITY=0 are written)  -  the
    // window twin uses the vanilla-style light term (N.y * w), so it is stable
    // and never flips; no other shader ever sees a direction vector there.
    // v0.5.3-v17: window mode NEVER writes a direction into rgb (v13/v15 showed
    // that any vanilla Entity VS draw still running during the preview reads
    // rgb as a colour multiplier and turns blue-black).  Window mode stays on
    // the v12/v14 split: rgb keeps the engine's light colour, only w=-1 and
    // TILE_LIGHT_INTENSITY=0 are written.
    bool const f10Mode = g_open.load(std::memory_order_relaxed);
    // Both modes use this same function; the split below is the v8.4 rule:
    //   f10Mode -> write L = preview world +Y into rgb, w = -1 (F10 twin reads it)
    //   window  -> rgb keeps the engine light colour; only w = -1 is written
    //              (window twin computes N.y*w, so no direction vector ever
    //              reaches a vanilla Entity VS draw -> no blue-black)
    // v18 tried to route window armor stands through the F10 direction path
    // (writing a direction into rgb) and they went blue-black just like
    // v13/v15 - reverted in v18.1; v18.2 fixed the armor-stand flash in the VS
    // (rotation-extracted normal) instead, without touching rgb.
    bool const  useDirection = f10Mode;
    float       lx = 0.0f, ly = 0.0f, lz = 0.0f;
    if (useDirection) {
        lx = g_f10Model[1][0];
        ly = g_f10Model[1][1];
        lz = g_f10Model[1][2];
        float const sx = g_modelBuildScale > 1e-6f ? g_modelBuildScale : 1.0f;
        float const sz = -g_modelBuildDepth > 1e-6f ? -g_modelBuildDepth : 1.0f;
        lx /= sx;
        ly /= sx;
        lz /= sz;
        float const len = std::sqrt(lx * lx + ly * ly + lz * lz);
        if (len > 1e-6f) { lx /= len; ly /= len; lz /= len; }
        else             { lx = 0.0f;  ly = 1.0f;  lz = 0.0f; } // v8: never point the light down
    }
    float const r0 = useDirection ? lx : g_f10TileLightOrig[0];
    float const r1 = useDirection ? ly : g_f10TileLightOrig[1];
    float const r2 = useDirection ? lz : g_f10TileLightOrig[2];
    float const wTarget = -1.0f;
    if (s[3] != wTarget || s[0] != r0 || s[1] != r1 || s[2] != r2) {
        s[0] = r0;
        s[1] = r1;
        s[2] = r2;
        s[3] = wTarget;
        if (g_f10TileLightDesc) g_f10TileLightDesc[0x31] = 1;
    }
    // remember what was written so the per-arm restore is a
    // plain copy (no sqrt/normalise per arm).
    g_f10TileLightLastW[0] = r0;
    g_f10TileLightLastW[1] = r1;
    g_f10TileLightLastW[2] = r2;
    g_f10TileLightLastW[3] = wTarget;
    g_f10TileLightLastValid = true;
    // v8.2: keep TILE_LIGHT_INTENSITY at 0 while preview is active, so a draw
    // that still uses the vanilla Entity VS never shows the screen-aligned
    // upside-down light (N.y*w).  The engine resets it to 1 before each draw;
    // our hook runs right after and re-asserts 0.  Our custom VS ignores it.
    if (g_f10TileLightIntSlot && g_f10TileLightIntSlot[0] != 0.0f) {
        g_f10TileLightIntSlot[0] = 0.0f;
        if (g_f10TileLightIntDesc) g_f10TileLightIntDesc[0x31] = 1;
    }
    int const n = g_f10TileLightWrites.fetch_add(1, std::memory_order_relaxed);
    if (n < 3) {
        if (useDirection)
            logLine(fmt::format("f10 tile light [{}]: L=({:.3f},{:.3f},{:.3f}) w=-1.000", n, lx, ly, lz));
        else
            logLine(fmt::format(
                "f10 tile light [{}]: w={:.0f}, rgb kept = ({:.3f},{:.3f},{:.3f})", n, wTarget, r0, r1, r2
            ));
    }
    // once per F10 session, read the slot back after the write and
    // log what the F10 twin will actually see.  (The entity-colors log right
    // after writeF10TileLightW can show the pre-flush values, so this is the
    // authoritative check that F10 writes the direction vector into rgb.)
    if (useDirection && !g_f10DirSessionDone.load(std::memory_order_relaxed)) {
        g_f10DirSessionDone.store(true, std::memory_order_relaxed);
        logLine(fmt::format(
            "f10 tile light [F10 proof]: L=({:.3f},{:.3f},{:.3f}) slot_after=({:.3f},{:.3f},{:.3f},{:.3f}) table=F10-xyz",
            lx, ly, lz, s[0], s[1], s[2], s[3]));
    }
}


void clearF10TileLightCache() {
    // do NOT re-arm the F10 proof log here.  This function runs at
    // the end of every preview pass (every frame), which reset the flag and
    // made [F10 proof] print on every write (>5000 lines per F10 session,
    // v19.2).  It is re-armed once when F10 opens (toggleOverlay).
    if (g_f10TileLightSlot) {
        for (int k = 0; k < 4; ++k) g_f10TileLightSlot[k] = g_f10TileLightOrig[k];
        if (g_f10TileLightDesc) g_f10TileLightDesc[0x31] = 1;
    }
    if (g_f10TileLightIntSlot) {
        g_f10TileLightIntSlot[0] = g_f10TileLightIntOrig;
        if (g_f10TileLightIntDesc) g_f10TileLightIntDesc[0x31] = 1;
    }
    g_f10TileLightSlot = nullptr;
    g_f10TileLightDesc = nullptr;
    g_f10TileLightIntSlot = nullptr;
    g_f10TileLightIntDesc = nullptr;
}

// LeviLamina's LL_STATIC_HOOK declares an inline static _AutoHookCount member that is only
// touched by HookRegistrar; clang flags it as unused for manually registered hooks.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"

// Zero-syscall detours: only installed while F10 is open, only touch the cached
// slot, and restore it after each original setup function resets it to +1.
std::atomic<bool> g_actorLightHookInstalled{false};

LL_STATIC_HOOK(
    PreviewActorLightFlipHook,
    ::ll::memory::HookPriority::Normal,
    &::ActorShaderManager::setEntityConstants,
    void,
    ::mce::ActorConstants& constants,
    ::mce::RenderContext&  renderContext,
    ::mce::Color const&    tileLightColor,
    ::Vec2 const&          tileLightColorUV,
    ::glm::vec4 const&     blockLightColor,
    ::mce::Color const&    overlay,
    ::mce::Color const&    changeColor,
    ::mce::Color const&    changeColor2,
    ::mce::Color const&    glintColor,
    ::Vec2 const&          glintUVScale,
    ::Vec4 const&          uvAnim,
    float                  uvOffset1,
    float                  uvOffset2,
    float                  uvRot1,
    float                  uvRot2
) {
    origin(
        constants, renderContext, tileLightColor, tileLightColorUV, blockLightColor, overlay, changeColor, changeColor2, glintColor,
        glintUVScale, uvAnim, uvOffset1, uvOffset2, uvRot1, uvRot2
    );
    // during the F10 BE pass re-apply our (1, L.y, 1) light
    // AFTER every engine setup call (the engine resets the light colour /
    // intensity there; v19.4.6 proof showed w=+1 and rgb=0.988 after origin).
    if (g_open.load(std::memory_order_relaxed) && g_f10BePassActive.load(std::memory_order_relaxed)) {
        writeF10BeTileLight();
    } else {
        writeF10TileLightWImpl();
    }
}

// Block-entity renderers (piston arms etc.) reset TILE_LIGHT_COLOR.w to +1
// through these two world-block setupShaderParameters overloads. Only these
// simple-ABI overloads are hooked (the Brightness / std::optional overloads
// disagree with the binary ABI and crashed on world entry).
LL_STATIC_HOOK(
    F10BlockLightSetup9Hook,
    ::ll::memory::HookPriority::Normal,
    static_cast<void (*)(
        ::ScreenContext&, ::BlockSource&, ::BrightnessPair const&, ::glm::vec4 const&, float, bool, ::LightTexture&, ::Vec2 const&,
        ::Vec4 const&
    )>(&::ActorShaderManager::setupShaderParameters),
    void,
    ::ScreenContext&        screenContext,
    ::BlockSource&          source,
    ::BrightnessPair const& lightColorUV,
    ::glm::vec4 const&      blockLightColor,
    float                   br,
    bool                    ignoreLighting,
    ::LightTexture&         lightTexture,
    ::Vec2 const&           uvScale,
    ::Vec4 const&           uvAnim
) {
    (void)uvScale;
    origin(screenContext, source, lightColorUV, blockLightColor, br, ignoreLighting, lightTexture, uvScale, uvAnim);
    if (g_open.load(std::memory_order_relaxed) && g_f10BePassActive.load(std::memory_order_relaxed)) {
        writeF10BeTileLight();
    } else {
        writeF10TileLightWImpl();
    }
}

LL_STATIC_HOOK(
    F10BlockLightSetup10Hook,
    ::ll::memory::HookPriority::Normal,
    static_cast<void (*)(
        ::ScreenContext&, ::BlockSource&, ::BlockPos const&, float, bool, ::LightTexture&,
        ::std::weak_ptr<::LightPropagation::LightVolumeManager> const&, ::Vec2 const&, ::Vec4 const&, ::shaderpacking::BlockLightingFlags
    )>(&::ActorShaderManager::setupShaderParameters),
    void,
    ::ScreenContext&                                               screenContext,
    ::BlockSource&                                                 source,
    ::BlockPos const&                                              pos,
    float                                                          a,
    bool                                                           ignoreLighting,
    ::LightTexture&                                                lightTexture,
    ::std::weak_ptr<::LightPropagation::LightVolumeManager> const& lightVolumeManager,
    ::Vec2 const&                                                  uvScale,
    ::Vec4 const&                                                  uvAnim,
    ::shaderpacking::BlockLightingFlags                            flags
) {
    (void)uvScale;
    origin(screenContext, source, pos, a, ignoreLighting, lightTexture, lightVolumeManager, uvScale, uvAnim, flags);
    if (g_open.load(std::memory_order_relaxed) && g_f10BePassActive.load(std::memory_order_relaxed)) {
        writeF10BeTileLight();
    } else {
        writeF10TileLightWImpl();
    }
}

#pragma clang diagnostic pop

void setActorLightFlipHook(bool enable) {
    bool expected = !enable;
    if (!g_actorLightHookInstalled.compare_exchange_strong(expected, enable)) return;
    int rc = 0;
    if (enable) {
        rc = PreviewActorLightFlipHook::hook() | F10BlockLightSetup9Hook::hook() | F10BlockLightSetup10Hook::hook();
    } else {
        // Evaluate all three unhooks (no short-circuit), then OR the failures.
        bool const a = !PreviewActorLightFlipHook::unhook();
        bool const b = !F10BlockLightSetup9Hook::unhook();
        bool const c = !F10BlockLightSetup10Hook::unhook();
        rc = (a ? 1 : 0) | (b ? 1 : 0) | (c ? 1 : 0);
    }
    if (rc != 0) {
        g_actorLightHookInstalled.store(!enable);
        logLine(fmt::format("actor light flip hook failed: enable={} rc={}", enable, rc));
    } else {
        logLine(fmt::format("actor light flip hook: {}", enable ? "installed" : "removed"));
    }
}

// ---------------------------------------------------------------------------
// Self-computed preview region
// ---------------------------------------------------------------------------
// Instead of calling StructureVolumeRenderer::origin() to learn mLastArea and
// borrow its temporary preview BlockSource, read the structure block position
// and the live editor data straight from the screen controller. The preview
// area is then computed here and all blocks/entities are read from the stable
// world BlockSource. This removes the 120ms warm-up, the one-time ~190ms
// origin() stall and any dependency on the renderer's private fields.
struct EditorInfo {
    bool               valid          = false;
    // the editor controller's own mStructureEditorData address
    // (the object the editor UI edits); used by the client-side Save-mode
    // rotation clamp.
    void const*        edData         = nullptr;
    ::BlockPos         pos{};
    ::BlockPos         size{};
    ::BlockPos         offset{};
    ::BlockPos         bbMin{};
    ::BlockPos         bbMax{};
    bool               hasBB          = false;
    int                rotation       = 0;
    int                mirror         = 0;
    int                type           = 0;
    bool               ignoreEntities = false;
    bool               ignoreBlocks   = false;
    bool               showBB         = true;  // v11: StructureEditorData.mShowBoundingBox (preview + world outline toggle)
    unsigned long long stampMs        = 0;
};

std::mutex g_editorMutex;
EditorInfo g_editorInfo;

void captureEditorInfo(::StructureEditorScreenController& c) {
    EditorInfo info{};
    try {
        info.pos = c.mBlockPos.get();
        auto& ed = c.mStructureEditorData.get();
        info.edData = &ed;
        auto& s  = ed.mSettings.get();
        info.size           = s.mStructureSize.get();
        info.offset         = s.mStructureOffset.get();
        info.rotation       = static_cast<int>(s.mRotation);
        info.mirror         = static_cast<int>(s.mMirror);
        info.type           = static_cast<int>(ed.mType);
        info.ignoreEntities = s.mIgnoreEntities;
        info.ignoreBlocks   = s.mIgnoreBlocks;
        info.showBB         = ed.mShowBoundingBox;
        try {
            ::BoundingBox bb = s.getTransformedBoundBox();
            info.bbMin = bb.min;
            info.bbMax = bb.max;
            info.hasBB = true;
        } catch (...) {
        }
        info.stampMs = nowMs();
        info.valid   = true;
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_editorInfo = info;
    } catch (...) {
    }
}

// The controller's own vtable thunks are not exported, so read it from the
// ScreenView we already receive in the UI render events: mController is the
// live StructureEditorScreenController for the structure_editor screen.
bool clampSaveModeRotation(::StructureEditorScreenController& c);

void captureEditorInfoFromView(::ScreenView& view) {
    try {
        auto const& tree = view.mVisualTree;
        if (!tree) return;
        if (tree->mRootControlName.get().find("structure_editor") == std::string::npos) return;
        auto* ctrl = view.mController.get();
        if (!ctrl) return;
        void* const prevCtrl = g_lcController.exchange(ctrl, std::memory_order_relaxed);
        if (prevCtrl != ctrl) {
            lifecycleLog(fmt::format(
                "editor view controller: this={} prev={} root='{}'", static_cast<void*>(ctrl), prevCtrl,
                tree->mRootControlName.get()));
        }
        auto* editor = static_cast<::StructureEditorScreenController*>(ctrl);
        // Save mode has no rotation -- clamp the load rotation /
        // mirror back to none BEFORE the snapshot is captured from the editor.
        clampSaveModeRotation(*editor);
        captureEditorInfo(*editor);
    } catch (...) {
    }
}

// ---------------------------------------------------------------------------
// Preview snapshot
// ---------------------------------------------------------------------------

struct Snapshot {
    ::BlockSource*     region       = nullptr;
    ::BlockSource*     worldRegion  = nullptr; // real-world BlockSource for data source
    ::AABB             area{};
    ::Vec2             rotation{};
    unsigned long long lastRenderMs = 0;
    unsigned long long serial       = 0; // changes when region/area change
    bool               hasArea      = false;
    bool               showBB       = true;  // v11: editor "Show Bounding Box" toggle (mShowBoundingBox)
    glm::vec3          origin{0.0f};        // v11: structure origin corner in preview space (area.min - center)
};

std::mutex    g_snapMutex;
Snapshot      g_snap;
Snapshot      g_frozenSnap; // captured once on F10; never updated while the overlay is open
float         g_liqTileU0 = 0, g_liqTileV0 = 0, g_liqTileU1 = 0, g_liqTileV1 = 0; // fallback snow tile
constexpr char const* kFluidTileKey[5] = {
    "", "still_water_grey", "flowing_water_grey", "still_lava", "flowing_lava",
};
// (u0, v0, u1, v1) of each animated atlas tile inside the terrain atlas.
std::array<glm::vec4, 5> g_fluidTileUV{};
bool                     g_fluidTileUVLoaded = false;

// shared edge-inset factor for EVERY quad that samples a tiled atlas
// (static preview mesh, self-drawn moving blocks, self-drawn piston arms).
// In-game sweep: span/256 clean, span/512 clean and more complete,
// span/1024 shows constant-colour seams -> span/512 is the largest
// inset that still hides the bilinear cross-tile bleed, i.e. the best value.
// Atlas pixel dimensions; other translation units read these through
// uvAtlasTexW() / uvAtlasTexH() (defined at the end of this namespace).
int g_atlasTexW = 0;
int g_atlasTexH = 0;

// DIAGNOSTIC: enumerate the common material group looking for a NEAREST
// sampled material, and dump the block material's sampler state bytes so we can
// see the filter enums.  Runs once.
void diagMaterialSamplers() {
    try {
        auto& group = ::mce::RenderMaterialGroup::common();
        static bool done = false;
        if (!::structfix::preview::diagLogOnce(done)) return;
        std::string hits;
        int shown = 0;
        auto const& matMap = *group.mMaterials;
        for (auto const& [name, info] : matMap) {
            std::string const n = name.getString();
            ++shown;
            if (n.find("nearest") != std::string::npos || n.find("point") != std::string::npos
                || n.find("pixel") != std::string::npos) {
                hits += n;
                hits += ' ';
            }
        }
        logLine(fmt::format("[uvdiag] materials total={} nearest_like=[{}]", shown, hits));
    } catch (...) {
    }
}

bool          g_liqTileReady = false;

std::uint64_t g_lastAreaHash = 0;
::BlockSource* g_lastRegion  = nullptr;

std::uint64_t hashArea(::AABB const& area) {
    std::uint64_t h   = 1469598103934665603ull;
    auto          mix = [&h](float v) {
        auto b = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::llround(v * 16.0f)));
        h ^= b;
        h *= 1099511628211ull;
    };
    mix(area.min.x);
    mix(area.min.y);
    mix(area.min.z);
    mix(area.max.x);
    mix(area.max.y);
    mix(area.max.z);
    return h;
}

// Vanilla's preview area starts at pos + offset, and its EXTENTS come from the
// rotation/mirror-transformed bound box (rot=1/3 swap X and Z).
// Verified against the vanilla source preview's mLastArea (v29 source-preview
// run, pos=(17,87,39) size=(14,13,4) offset=(0,1,0)):
//   rot=0 bb=(-6,-5,-1)..(7,7,2)  -> 14x13x4  -> (17,88,39)..(31,101,43)
//   rot=1 bb=(-2,-5,-6)..(1,7,7)  ->  4x13x14 -> (17,88,39)..(21,101,53)
//   rot=2 bb=(-7,-5,-2)..(6,7,1)  -> 14x13x4  -> (17,88,39)..(31,101,43)
//   rot=3 bb=(-1,-5,-7)..(2,7,6)  ->  4x13x14 -> (17,88,39)..(21,101,53)
// i.e. bb.min is NOT added to the origin, and the rotated block count is
// (bb.max - bb.min + 1) per axis because BoundingBox bounds are inclusive.
// Using the raw size left the preview range stale on 90/270 deg; omitting the
// +1 made every axis one block short.
// client-side "Save mode has no rotation" clamp.
// The load-mode rotation is only sent to the server when the editor sends an
// update (its Load button).  Switching the editor to Save mode locally does
// NOT reset the rotation: the editor data still carries the load rotation, so
// the preview (and a later Save) keep the rotated bounds.  Save mode edits have
// no rotation, so while the editor shows type == Save the rotation/mirror are
// clamped back to none in the controller's editor data.  That is the same
// object the editor's Save reads / the UI re-binds from, so the preview and the
// vanilla preview bounds follow; the server's copy is refreshed the next time
// the editor sends an update (Save / Load) or the block is reopened.
bool clampSaveModeRotation(::StructureEditorScreenController& c) {
    try {
        auto& ed = c.mStructureEditorData.get();
        if (static_cast<int>(ed.mType) != 1 /*StructureBlockType::Save*/) return false;
        auto& st = ed.mSettings.get();
        if (static_cast<int>(st.mRotation) == 0 && static_cast<int>(st.mMirror) == 0) return false;
        st.mRotation = ::Rotation::None;
        st.mMirror   = ::Mirror::None;
        logLine("save-mode rotation clamp: rot/mirror reset to none (editor type=Save)");
        return true;
    } catch (...) {
        return false;
    }
}

bool updateSnapshot(::IClientInstance& client) {
    EditorInfo info{};
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        info = g_editorInfo;
    }
    if (!info.valid) return false;
    auto* region = client.getRegion();
    if (!region) return false;

    ::Vec3 ext{
        static_cast<float>(info.size.x),
        static_cast<float>(info.size.y),
        static_cast<float>(info.size.z),
    };
    if (info.hasBB) {
        int const bx = info.bbMax.x - info.bbMin.x + 1;
        int const by = info.bbMax.y - info.bbMin.y + 1;
        int const bz = info.bbMax.z - info.bbMin.z + 1;
        if (bx > 0 && by > 0 && bz > 0) {
            ext = ::Vec3{static_cast<float>(bx), static_cast<float>(by), static_cast<float>(bz)};
        }
    }
    ::AABB area{};
    area.min = ::Vec3{
        static_cast<float>(info.pos.x + info.offset.x),
        static_cast<float>(info.pos.y + info.offset.y),
        static_cast<float>(info.pos.z + info.offset.z),
    };
    area.max = ::Vec3{
        area.min.x + ext.x,
        area.min.y + ext.y,
        area.min.z + ext.z,
    };
    auto h = hashArea(area);
    // Include editor-only settings so the persistent window pass rebuilds when
    // rotation / mirror / ignore flags change without the area moving.
    auto const mixInt = [&h](int v) {
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(v));
        h *= 1099511628211ull;
    };
    mixInt(info.rotation);
    mixInt(info.mirror);
    mixInt(info.type);
    mixInt(info.ignoreEntities ? 1 : 0);
    mixInt(info.ignoreBlocks ? 1 : 0);
    mixInt(info.showBB ? 1 : 0);
    std::lock_guard<std::mutex> lock(g_snapMutex);
    if (h != g_lastAreaHash || region != g_lastRegion) {
        g_lastAreaHash = h;
        g_lastRegion   = region;
        ++g_snap.serial;
        logLine(fmt::format(
            "self area: pos=({},{},{}) size=({},{},{}) offset=({},{},{}) rot={} mirror={} type={} "
            "bb={}({},{},{})..({},{},{}) area=({:.1f},{:.1f},{:.1f})..({:.1f},{:.1f},{:.1f})",
            info.pos.x, info.pos.y, info.pos.z, info.size.x, info.size.y, info.size.z, info.offset.x, info.offset.y,
            info.offset.z, info.rotation, info.mirror, info.type, info.hasBB, info.bbMin.x, info.bbMin.y, info.bbMin.z,
            info.bbMax.x, info.bbMax.y, info.bbMax.z, area.min.x, area.min.y, area.min.z, area.max.x, area.max.y,
            area.max.z));
    }
    g_snap.region       = region;
    g_snap.area         = area;
    g_snap.rotation     = ::Vec2{};
    g_snap.hasArea      = true;
    g_snap.showBB       = info.showBB;
    g_snap.origin       = glm::vec3{area.min.x, area.min.y, area.min.z};
    g_snap.lastRenderMs = nowMs();
    return true;
}

// The frame-based editor state machine is the only signal for editor
// enter/leave (ScreenController probe hooks were unsafe on world exit).

// The structure preview window's own render slot. origin() is never called:
// the vanilla StructureVolumeRenderer is skipped entirely (heartbeat only), so
// no vanilla 3D geometry or depth is left in the window. The self-written
// preview is drawn right here, using the owner control's absolute layout
// rectangle (mCachedPosition + mSize, in the same ScreenView UI coordinate
// space as ScreenView::mSize and mPointerLocationPrevious).
// getFullClippingRectangle() is the whole ScreenView at $render entry because
// the `renderer` control has clips=false / scissor=false, so it must NOT be used
// as the small-window rect. During F10 (g_open) the BeforeUIRenderEvent pass
// owns the frame (full-screen) and this hook only keeps the heartbeat.
LL_AUTO_TYPE_INSTANCE_HOOK(
    MaxPreviewSnapshotHook,
    ::ll::memory::HookPriority::Normal,
    ::StructureVolumeRenderer,
    &::StructureVolumeRenderer::$render,
    void,
    ::MinecraftUIRenderContext& renderContext,
    ::IClientInstance&          client,
    ::UIControl&                owner,
    int                         pass
) {
    if (!g_previewEnabled.load(std::memory_order_relaxed)) {
        // /structfix rule preview off hands the window back to the vanilla
        // renderer untouched (its own rotation state is left alone).
        origin(renderContext, client, owner, pass);
        return;
    }
    (void)client;
    (void)pass;
    g_lastEditorSeenMs.store(nowMs());

    ::RectangleArea rect{};
    bool            haveOwnerRect = false;
    try {
        auto const cp = owner.mCachedPosition.get();
        auto const sz = owner.mSize.get();
        if (std::isfinite(cp.x) && std::isfinite(cp.y) && std::isfinite(sz.x) && std::isfinite(sz.y)
            && sz.x >= 8.0f && sz.y >= 8.0f) {
            rect._x0 = cp.x;
            rect._y0 = cp.y;
            rect._x1 = cp.x + sz.x;
            rect._y1 = cp.y + sz.y;
            haveOwnerRect = true;
        }
    } catch (...) {
    }
    // v15.13: window mode NEVER falls back to the full ScreenView clipping
    // rectangle. The old fallback drew a full-screen-sized model for a frame
    // when the exit animation shrank the control layout below validity (ESC
    // with screen animations). getFullClippingRectangle() is only valid for
    // the F10 full-screen pass (useFrozenSnapshot=true), handled in
    // BeforeUIRenderEvent.
    if (!haveOwnerRect) {
        int const n = g_lcInvalidRectStrikes.fetch_add(1, std::memory_order_relaxed);
        if (n < 12) {
            lifecycleLog(fmt::format("window render: owner rect invalid -> frame skipped (strike={})", n + 1));
        }
        return;
    }
    if (g_open.load()) return; // F10 full-screen owns this frame
    if (rect._x1 - rect._x0 < 8.0f || rect._y1 - rect._y0 < 8.0f) return;
    // Cache only a validated window rectangle for mouse hit testing.
    g_lastWindowRect.store(rect);
    if (g_slotDrawnForFrame.exchange(true)) return;
    renderPreviewPass(renderContext, g_currentScreenView, rect, false);
}

// ---------------------------------------------------------------------------
// View state and overlay open flag
// ---------------------------------------------------------------------------

std::atomic<bool>  g_dragging{false};
std::atomic<int>   g_dragButton{0}; // 0 none, 1 left (v34: window drag ownership)
// Default preview camera (initial value and the reset-on-exit target):
// restored to the historic yaw 215 / pitch 30 (v15.7-15.9 used the front view
// or vanilla (95,10) test values).  Dragging / F10 camera still work on top.
constexpr float kDefaultYaw   = 215.0f;
constexpr float kDefaultPitch = 30.0f;
constexpr float kDefaultZoom  = 1.0f;
std::atomic<float> g_yaw{kDefaultYaw};
std::atomic<float> g_pitch{kDefaultPitch};
std::atomic<float> g_zoom{kDefaultZoom};

std::atomic<unsigned long long> g_lastReplacedMs{0};
std::atomic<bool> g_sawStructureEditor{false};
// v15.10: true while the structure editor screen is on screen (window mode).
// When the screen disappears (ESC / X / Done), reset the preview camera.
std::atomic<bool> g_editorScreenActive{false};
// v15.10: /structfix rule preview resetview on|off (default ON, runtime only).
std::atomic<bool> g_resetViewOnExit{true};

std::atomic<int>   g_activeViewPreset{-1}; // index into kViewPresets; -1 = free view
// Resolved landing angle of the active preset (KeepYaw resolved at enter
// time).  Blender semantics: a same-key press while the view still sits on
// this landing flips to the opposite side of the same axis (like pressing
// Numpad-7 twice for Top->Bottom); a key whose view has been rotated away
// (by F) re-enters the preset instead.
std::atomic<float> g_activePresetYaw{kDefaultYaw};
std::atomic<float> g_activePresetPitch{kDefaultPitch};

// View transition animation.  UI-thread-only state: the key, mouse and
// BeforeUIRender events all arrive on the client thread (same assumption the
// drag state above already relies on).  ease-out cubic; yaw travels the
// shortest arc (e.g. 350 -> 10 turns 20 degrees, not 340).
struct ViewAnimState {
    bool               active    = false;
    float              fromYaw   = 0.0f;
    float              fromPitch = 0.0f;
    float              toYaw     = 0.0f;
    float              toPitch   = 0.0f;
    unsigned long long t0Ms      = 0;
};
ViewAnimState              g_viewAnim;
constexpr unsigned long long kViewAnimMs = 150;

float normYaw(float yaw) {
    float y = std::fmod(yaw + 360.0f, 360.0f);
    if (y < 0.0f) y += 360.0f;
    return y;
}

// Logical (discrete) view = the animation's destination while in flight, else
// the live angles.  Accumulating operations (F chains, KeepYaw, same-key
// flip checks) must base on this so mid-flight presses never inherit
// fractional interpolated angles.
float logicalYaw() {
    return g_viewAnim.active ? normYaw(g_viewAnim.toYaw)
                             : normYaw(g_yaw.load(std::memory_order_relaxed));
}
float logicalPitch() {
    return g_viewAnim.active ? g_viewAnim.toPitch
                             : g_pitch.load(std::memory_order_relaxed);
}

void cancelViewAnim() { g_viewAnim.active = false; }

void startViewAnim(float toYaw, float toPitch) {
    float const fromYaw   = g_yaw.load(std::memory_order_relaxed);
    float const fromPitch = g_pitch.load(std::memory_order_relaxed);
    float       dy        = normYaw(toYaw) - normYaw(fromYaw);
    if (dy > 180.0f) dy -= 360.0f;
    else if (dy < -180.0f) dy += 360.0f;
    float const dp = std::clamp(toPitch, -90.0f, 90.0f) - fromPitch;
    g_viewAnim.fromYaw   = fromYaw;
    g_viewAnim.fromPitch = fromPitch;
    g_viewAnim.toYaw     = fromYaw + dy; // shortest arc, un-normalized target
    g_viewAnim.toPitch   = std::clamp(toPitch, -90.0f, 90.0f);
    if (std::fabs(dy) < 0.01f && std::fabs(dp) < 0.01f) {
        // No meaningful travel: land immediately instead of a 150ms no-op.
        g_yaw.store(normYaw(toYaw), std::memory_order_relaxed);
        g_pitch.store(g_viewAnim.toPitch, std::memory_order_relaxed);
        g_viewAnim.active = false;
        return;
    }
    g_viewAnim.t0Ms   = nowMs();
    g_viewAnim.active = true;
}

void advanceViewAnimation() {
    if (!g_viewAnim.active) return;
    float const t = static_cast<float>(
        static_cast<double>(nowMs() - g_viewAnim.t0Ms) / static_cast<double>(kViewAnimMs)
    );
    if (t >= 1.0f) {
        g_yaw.store(normYaw(g_viewAnim.toYaw), std::memory_order_relaxed);
        g_pitch.store(g_viewAnim.toPitch, std::memory_order_relaxed);
        g_viewAnim.active = false;
        return;
    }
    float const e = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t); // ease-out cubic
    g_yaw.store(g_viewAnim.fromYaw + (g_viewAnim.toYaw - g_viewAnim.fromYaw) * e,
                std::memory_order_relaxed);
    g_pitch.store(g_viewAnim.fromPitch + (g_viewAnim.toPitch - g_viewAnim.fromPitch) * e,
                  std::memory_order_relaxed);
}

void resetPreviewView(char const* reason) {
    // Cancel first, even when the reset itself is disabled: a stale active
    // animation would otherwise snap the view to its old target on the next
    // editor entry (advanceViewAnimation would land it long after t>=1).
    cancelViewAnim();
    if (!g_resetViewOnExit.load(std::memory_order_relaxed)) return;
    g_yaw.store(kDefaultYaw, std::memory_order_relaxed);
    g_pitch.store(kDefaultPitch, std::memory_order_relaxed);
    g_zoom.store(kDefaultZoom, std::memory_order_relaxed);
    g_activeViewPreset.store(-1, std::memory_order_relaxed);
    logLine(fmt::format("view reset on structure-screen exit ({}) -> yaw={:.1f} pitch={:.1f} zoom={:.2f}",
                        reason, kDefaultYaw, kDefaultPitch, kDefaultZoom));
}

// ---------------------------------------------------------------------------
// View preset hotkeys (1-6 / 0) and face flip (F).
//
// Angles follow the eyeDir() convention: yaw 0 = viewed from +Z (south),
// 90 = +X (east), 180 = -Z (north), 270 = -X (west); pitch +90 = top,
// -90 = bottom.  kViewKeepYaw keeps the current yaw for top/bottom so the
// in-picture compass direction does not jump.  Semantics follow Blender's
// viewpoint keys: a view key aligns to its axis; pressing the SAME key again
// while on that axis flips to the opposite side (Top -> Bottom, South ->
// North, like Blender's repeat/Ctrl-Numpad behavior).  The default iso view
// (0) has no opposite, so pressing 0 again is a no-op.  F is a plain +90 yaw
// orbit step (four presses = full turn); when the landing angle is a cardinal
// preset at pitch 0 it is claimed as the active preset - the view has aligned
// itself to that axis.  All preset/flip transitions play a short ease-out
// animation advanced from BeforeUIRenderEvent each frame; dragging or a new
// key press mid-flight takes over immediately.  Dragging also drops the
// preset state (like Blender's orbit making the view "User").
// Digit/flip keys are ignored while keyboard focus sits on a text edit
// control of the editor screen, so naming a structure keeps typing digits.
// ---------------------------------------------------------------------------
constexpr float kViewKeepYaw = -1000.0f;
struct ViewPresetSpec {
    int         keyCode; // Win32 virtual key
    float       yaw;
    float       pitch;
    char const* label;
};
constexpr ViewPresetSpec kViewPresets[] = {
    {0x31, 0.0f,           0.0f,   "south"},   // 1
    {0x32, 90.0f,          0.0f,   "east"},    // 2
    {0x33, 180.0f,         0.0f,   "north"},   // 3
    {0x34, 270.0f,         0.0f,   "west"},    // 4
    {0x35, kViewKeepYaw,   90.0f,  "top"},     // 5
    {0x36, kViewKeepYaw,  -90.0f,  "bottom"},  // 6
    {0x30, kDefaultYaw, kDefaultPitch, "default"}, // 0 back to the iso default
};
constexpr int kViewFlipKeyCode = 0x46; // F

// Called whenever the user rotates the view by hand: like Blender's orbit
// making the view "User", the axis-aligned preset state is dropped.  Both
// drag paths rotate first and call this after, so cancelling the animation
// here hands control over from wherever the interpolation currently sits.
void markFreeView() {
    cancelViewAnim();
    g_activeViewPreset.store(-1, std::memory_order_relaxed);
}

// True when the view still sits on preset idx's landing angle, so a same-key
// press means "flip to the opposite side of this axis".  F moves yaw without
// touching preset state; once the view has been rotated off the landing the
// same key must re-enter the preset instead.  KeepYaw presets (top/bottom)
// only pin pitch - a rotated top view is still "at top".
bool presetTargetHeld(int idx) {
    if (std::fabs(g_activePresetPitch.load(std::memory_order_relaxed) - logicalPitch())
        >= 0.01f) return false;
    if (kViewPresets[idx].yaw == kViewKeepYaw) return true;
    float d = std::fabs(normYaw(g_activePresetYaw.load(std::memory_order_relaxed)) - logicalYaw());
    if (d > 180.0f) d = 360.0f - d;
    return d < 0.01f;
}

void applyViewPreset(int idx) {
    int const cur = g_activeViewPreset.load(std::memory_order_relaxed);
    if (cur == idx && presetTargetHeld(idx)) {
        // Blender semantics: pressing the same viewpoint key while already on
        // that axis flips to the opposite side of the same axis (Top ->
        // Bottom, South -> North, ...).  The default iso view has no
        // opposite; pressing 0 again is a no-op.
        constexpr int kOpposite[7] = {2, 3, 0, 1, 5, 4, -1};
        int const opp = kOpposite[idx];
        if (opp < 0) return;
        applyViewPreset(opp); // re-enters through the normal path below
        return;
    }
    ViewPresetSpec const& p = kViewPresets[idx];
    float yaw = p.yaw;
    if (yaw == kViewKeepYaw) yaw = logicalYaw();
    // Preset state flips at once (with the resolved landing angle); the
    // animation below is purely visual, so a same-key press mid-flight still
    // sees the view "on target" and correctly flips to the opposite side.
    g_activeViewPreset.store(idx, std::memory_order_relaxed);
    g_activePresetYaw.store(normYaw(yaw), std::memory_order_relaxed);
    g_activePresetPitch.store(std::clamp(p.pitch, -90.0f, 90.0f), std::memory_order_relaxed);
    // Zoom is intentionally NOT touched by presets (user request 2027-01-02):
    // 0-6 only align the view angle, the current wheel zoom stays.
    startViewAnim(yaw, p.pitch);
    logLine(fmt::format("[ViewHotkey] preset {} {} -> yaw={:.1f} pitch={:.1f}",
                        idx, p.label, g_yaw.load(), g_pitch.load()));
}

// F rotates the view 90 degrees around the vertical axis (four presses return
// to the start, chaining south -> east -> north -> west).  When the landing
// angle matches a cardinal preset at pitch 0, that preset is claimed so the
// Blender-style same-key toggle keeps working; at any other pitch the view
// simply keeps its current preset state (top/bottom) or stays free.  Mid-
// flight presses accumulate from the logical destination angle, so repeated
// taps always land on clean 90-degree multiples.
void flipViewFace() {
    float const fromYaw   = logicalYaw();
    float const pitch     = logicalPitch();
    float const targetYaw = normYaw(fromYaw + 90.0f);
    int         claim     = -1;
    if (pitch == 0.0f) { // exact: preset cardinals and animation endpoints store 0.0f
        for (int i = 0; i < 4; ++i) {
            if (std::fabs(normYaw(kViewPresets[i].yaw) - targetYaw) < 0.01f) {
                claim = i;
                break;
            }
        }
    }
    if (claim >= 0) {
        // F lands exactly on the claimed preset's canonical angle: claim it
        // (with its landing) so a same-key press flips to the opposite side.
        g_activeViewPreset.store(claim, std::memory_order_relaxed);
        g_activePresetYaw.store(targetYaw, std::memory_order_relaxed);
        g_activePresetPitch.store(pitch, std::memory_order_relaxed);
    }
    startViewAnim(targetYaw, pitch);
    logLine(fmt::format("[ViewHotkey] flip90 -> yaw={:.1f} pitch={:.1f} preset={}",
                        targetYaw, pitch, claim));
}

// True when the editor screen's keyboard focus sits on a control whose name
// looks like a text edit box (heuristic; names are logged capped for tuning).
bool textEditHasFocus() {
    ::ScreenView* view = g_currentScreenView;
    if (!view) return false;
    // F10 full-screen overlay: the editor's text boxes are hidden behind the
    // overlay, so the keyboard always drives the 3D view.
    if (g_open.load(std::memory_order_relaxed)) return false;
    // Primary signal: vanilla StructureEditorScreenController sets
    // mTextBoxEditing while any of its text boxes (name / size / offset / ...)
    // owns the keyboard.  The FocusManager name heuristic below misses them.
    try {
        void* const ctrl = view->mController.get();
        if (ctrl && ctrl == g_lcController.load(std::memory_order_relaxed)) {
            bool const editing = static_cast<::StructureEditorScreenController*>(ctrl)->mTextBoxEditing;
            static std::atomic<int> sEditLog{0};
            static bool             sWasEditing = false;
            if (editing != sWasEditing) {
                sWasEditing = editing;
                if (::structfix::preview::diagLogCapped(sEditLog, 32)) {
                    logLine(fmt::format("[ViewHotkey] textBoxEditing={}", editing ? 1 : 0));
                }
            }
            if (editing) return true;
        }
    } catch (...) {
    }
    try {
        auto focused = view->mFocusManager->mFocusedControl.lock();
        if (!focused) return false;
        std::string const& name = focused->mName.get();
        if (name.empty()) return false;
        static std::atomic<int> sLogged{0};
        if (::structfix::preview::diagLogCapped(sLogged, 16)) {
            logLine(fmt::format("[ViewHotkey] focused control: '{}'", name));
        }
        std::string lower;
        lower.reserve(name.size());
        for (char c : name) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        return lower.find("text") != std::string::npos || lower.find("edit") != std::string::npos
            || lower.find("input") != std::string::npos;
    } catch (...) {
        return false;
    }
}

// Returns true when the key was consumed (caller cancels the event).
bool handleViewHotkey(int keyCode) {
    if (keyCode == kViewFlipKeyCode) {
        if (textEditHasFocus()) return false;
        flipViewFace();
        return true;
    }
    int idx = -1;
    for (int i = 0; i < static_cast<int>(std::size(kViewPresets)); ++i) {
        if (kViewPresets[i].keyCode == keyCode) {
            idx = i;
            break;
        }
    }
    if (idx < 0) return false;
    if (!g_previewEnabled.load(std::memory_order_relaxed)) return false;
    if (textEditHasFocus()) return false;
    applyViewPreset(idx);
    return true;
}
glm::vec2                       g_prevPointer{};
bool                            g_prevPointerValid = false;
// F10 drag state.  In F10 the vanilla mouse event is
// cancelled, so the ScreenView pointer is no longer a trustworthy source:
// only an absolute ActionMove carries the real cursor position, while
// ActionMoveRelative / wheel / button events can arrive with x/y that are
// NOT an absolute pointer position (0,0 or a raw delta).  F10 rotation is
// therefore driven right here on ActionMove, and updateDrag() (window mode
// only) never reads the mirror in F10.
glm::vec2                       g_f10Pointer{};
bool                            g_f10PointerValid = false;

// Pointer-driven rotation: read the screen's pointer each rendered frame while
// the left button is held (MouseInputEvent move deltas proved unreliable here).
void updateDrag(::ScreenView& view) {
    if (::structfix::max_preview::shotActive()) {
        g_prevPointerValid = false;
        return;
    }
    if (g_open.load(std::memory_order_relaxed)) {
        // F10 handles its own drag per ActionMove event (onMouse); the
        // mirrored ScreenView pointer is only informational there.
        g_prevPointerValid = false;
        return;
    }
    if (!g_dragging.load()) {
        g_prevPointerValid = false;
        return;
    }
    glm::vec2 pointer = view.mPointerLocationPrevious.get();
    if (!std::isfinite(pointer.x) || !std::isfinite(pointer.y)) return;
    if (g_prevPointerValid) {
        float const dx = pointer.x - g_prevPointer.x;
        float const dy = pointer.y - g_prevPointer.y;
        if (dx != 0.0f || dy != 0.0f) {
            // Keep yaw wrapped into [0, 360) so long drags cannot grow the
            // value unbounded (observed hitting 578/718 deg in the field).
            float yaw = std::fmod(g_yaw.load() - dx * 0.4f, 360.0f);
            if (yaw < 0.0f) yaw += 360.0f;
            g_yaw.store(yaw);
            g_pitch.store(std::clamp(g_pitch.load() + dy * 0.3f, -90.0f, 90.0f));
            markFreeView();
        }
    }
    g_prevPointer      = pointer;
    g_prevPointerValid = true;
}

// One mesh per block render layer: each layer is drawn with the matching
// vanilla terrain material (opaque / alpha test / blend, ...). The old
// single-mesh approach used the blend material for everything, so alpha-test
// texels (torch flames, redstone dust, ...) wrote depth and rgb over what was
// behind them.
struct LayerGeom {
    ::BlockRenderLayer               layer = ::BlockRenderLayer::RenderlayerOpaque;
    ::mce::PrimitiveMode             mode{};
    std::vector<glm::vec3>           positions;
    std::vector<glm::vec4>           normals;
    std::vector<glm::vec4>           tangents;
    std::vector<unsigned>            colors;
    std::vector<unsigned>            mers;
    std::vector<ushort>              bones;
    std::vector<ushort>              pbr;
    std::vector<glm::vec2>           uvs[3];
    std::vector<uchar>               geo;
    std::array<bool, 15>             enabled{};
    std::pair<glm::vec3, glm::vec3>  aabb{};
    std::pair<glm::vec2, glm::vec2>  uvAabb{};

    float                      meshYaw    = std::numeric_limits<float>::quiet_NaN();
    float                      meshPitch  = std::numeric_limits<float>::quiet_NaN();
    // v9: camera-independent quad cache.  Quad centres are computed once when
    // the geometry is built (nQuads == positions.size()/4); a camera move then
    // only recomputes dot(centre, eye), sorts indices and picks vertices - the
    // vertex data itself is never recomputed or re-tessellated.
    std::vector<glm::vec3>     quadCenters;
    std::vector<std::uint32_t> activeQuads;
    std::optional<::mce::Mesh> mesh;
    unsigned                   vertices   = 0;
    bool                       meshLogged = false;
};

struct Built {
    unsigned long long     serial         = 0;
    unsigned long long     builtMs        = 0;
    // v9: quantised camera key (yaw/pitch/zoom at 0.01 degree / 0.001 zoom).
    // The geometry is camera independent; a camera move must NOT rebuild the
    // mesh (only the quad sort/upload is redone in drawOverlayImpl).
    unsigned long long     camKey         = 0;
    bool                   valid          = false;
    bool                   drawLogged     = false;
    bool                   actorsLogged   = false;
    bool                   entitiesLogged = false;
    glm::vec3              center{0.0f}; // subtracted from block coords to center the model
    glm::vec3              lightOrigin{0.0f}; // world coords of the built geometry's origin (min corner)
    std::vector<LayerGeom> layers;

    glm::vec3 size{0.0f};

    // Bounding-box wireframe: per-face 3D band prisms (w=1/64, outward
    // depth=1/128), built once per built geometry (buildBoxMesh) even for an
    // all-air range.  Drawn after the block layers with depth test enabled so
    // parts hidden behind blocks stay hidden.  Colors: X axis red, Y axis
    // green, Z axis blue (the three edges meeting at the structure origin),
    // the other 9 edges white.
    bool                   boxTried       = false;
    bool                   boxOk          = false;
    unsigned               boxVertices    = 0;
    std::optional<::mce::Mesh> boxMesh;
    glm::vec3              boxMin{0.0f};   // preview-space AABB (centred)
    glm::vec3              boxMax{0.0f};
    glm::vec3              boxOrigin{0.0f}; // structure origin corner (preview space)
    // signature of the visually-animating piston set the last
    // build used to hide the moving-block covered cells.
    std::uint64_t          hiddenSig = 0;
    // directional-light epoch the layers' normals were built with
    // (0 = static (0,1,0) normals, >0 = real face normals).  A mismatch with
    // the current epoch forces a rebuild.
    unsigned               dirLightEpoch = 0;
};

std::mutex             g_builtMutex;
std::unique_ptr<Built> g_built;
// moving blocks with a BLEND layer (moving glass) that the
// BE pass collected; drawn in the translucent pass (drawMeshLayer(true)) after
// the static glass/water so they share its depth state and order.
std::vector<::structfix::max_preview::MovingBlockDrawInput> g_mbBlendPending;

// ---------------------------------------------------------------------------
// Camera math
// ---------------------------------------------------------------------------

struct Eye {
    float x = 0, y = 0, z = 0;
};

Eye eyeDir(float yawDeg, float pitchDeg) {
    constexpr float toRadians = 3.14159265f / 180.0f;
    float const     yaw       = yawDeg * toRadians;
    float const     pitch     = pitchDeg * toRadians;
    return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
}

struct Projected {
    float right = 0, down = 0, toward = 0;
};

// v15.11: screen-right comes from yaw alone (right = (cos yaw, 0, -sin yaw)),
// which is normalize(cross(worldUp, e)) with the cos(pitch) factor cancelled.
// The old cross-product form degenerated to a zero vector near pitch +/-90,
// which made top/bottom views collapse; this basis stays valid all the way to
// straight up / straight down.  up = cross(e, right).
Projected projectPoint(Eye e, float yawDeg, float x, float y, float z) {
    constexpr float toRadians = 3.14159265f / 180.0f;
    float const     yaw       = yawDeg * toRadians;
    float const     rx        = std::cos(yaw), rz = -std::sin(yaw);
    float const     ux = e.y * rz, uy = e.z * rx - e.x * rz, uz = -e.y * rx;
    return {x * rx + z * rz, -(x * ux + y * uy + z * uz), x * e.x + y * e.y + z * e.z};
}

float fitScale(glm::vec3 const& size, float width, float height) {
    float diagonal = std::sqrt(size.x * size.x + size.y * size.y + size.z * size.z);
    return diagonal > 0.0f ? std::min(width, height) * 0.92f / diagonal : 1.0f;
}

// ---------------------------------------------------------------------------
// Mesh building from the preview region
// ---------------------------------------------------------------------------

// Preview-owned face shading.  MEASURED (2027-01-02, F9 shots with the two
// piston-arm test structures): the cached chunk geometry ALREADY carries
// vanilla's classic baked face shade in its vertex colours -- ON-mode blocks
// measure exactly top 1.0 / north-south 0.800 / east-west 0.600 on every test
// block (concrete and both piston bases), in BOTH directionLight modes.  Any
// CPU table on top of that double-shades: with the old noon table in the OFF
// mode, side faces rendered at 0.8 * 0.825 = 0.66 (37% darker than ON).
// So this function is a hard 1.0 in both modes; the baked classic table is
// the shading.  (History: vanilla 1.0/.5/.6/.8 -> lifted floor 1.0/.68/.76/.88
// -> 1.0/.74/.82/.92 -> noon table 1.0/.45/.625/.825 with ON handoff to the
// shader -> flat 1.0 after the double-shade measurement.)
float faceBrightnessFactor(glm::vec3 const&) {
    return 1.0f;
}

void shadeQuad(std::vector<glm::vec3> const& positions, std::vector<unsigned>& colors, size_t q) {
    glm::vec3 const p0 = positions[q], p1 = positions[q + 1], p2 = positions[q + 2], p3 = positions[q + 3];
    glm::vec3       n  = glm::cross(p1 - p0, p2 - p0);
    if (glm::dot(n, n) < 1e-10f) n = glm::cross(p2 - p0, p3 - p0);
    float len    = glm::length(n);
    float factor = 1.0f;
    if (len > 1e-6f) {
        n /= len;
        factor = faceBrightnessFactor(n);
    }
    for (size_t k = 0; k < 4; ++k) {
        auto& c       = colors[q + k];
        auto  channel = [&](int shift) {
            return static_cast<unsigned>(std::lround(((c >> shift) & 255u) * factor)) << shift;
        };
        c = channel(0) | channel(8) | channel(16) | (c & 0xff000000u);
    }
}

// ---------------------------------------------------------------------------
// Shape-aware face culling helpers
// ---------------------------------------------------------------------------

using ::structfix::preview::kFacingDir;
using ::structfix::preview::kSideOffset;

struct FaceRect {
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
};

struct SideCover {
    bool                  full = false;
    std::vector<FaceRect> rects;
};

struct BlockCover {
    bool                     computed   = false;
    bool                     seeThrough = false; // its own layer is see-through
    bool                     fastFull   = false; // opaque full cube: covers all sides
    ::BlockType const*       type       = nullptr;
    std::array<SideCover, 6> sides;
};

// Layers whose texture is (partly) transparent: glass, water, ice, honey,
// leaves (cutout), torches/plants/redstone (alpha test), portals, ...
bool isSeeThroughLayer(::BlockRenderLayer layer) {
    switch (layer) {
    case ::BlockRenderLayer::RenderlayerDoubleSided:
    case ::BlockRenderLayer::RenderlayerRayTracedWater:
    case ::BlockRenderLayer::RenderlayerDeferredWater:
    case ::BlockRenderLayer::RenderlayerBlend:
    case ::BlockRenderLayer::RenderlayerBlendToOpaque:
    case ::BlockRenderLayer::RenderlayerAlphatestToOpaque:
    case ::BlockRenderLayer::RenderlayerAlphatest:
    case ::BlockRenderLayer::RenderlayerAlphatestSingleSide:
    case ::BlockRenderLayer::RenderlayerAlphatestSingleSideToOpaque:
    case ::BlockRenderLayer::RenderlayerEndportal:
    case ::BlockRenderLayer::RenderlayerLight:
        return true;
    default:
        return false;
    }
}

void sideAxes(int side, int& axis, int& ua, int& va) {
    axis = side / 2;
    if (axis == 0) {
        ua = 1;
        va = 2;
    } else if (axis == 1) {
        ua = 0;
        va = 2;
    } else {
        ua = 0;
        va = 1;
    }
}

// True when quad q lies flat on `side` of the cell; returns its 2D bounds
// relative to the cell corner (0..1 across the cell face).
bool quadOnSide(std::vector<glm::vec3> const& pos, size_t q, int cx, int cy, int cz, int side, float& u0, float& v0, float& u1, float& v1) {
    int axis, ua, va;
    sideAxes(side, axis, ua, va);
    int const cell[3]{cx, cy, cz};
    float const plane = static_cast<float>(cell[axis] + (side % 2 ? 1 : 0));
    for (size_t k = 0; k < 4; ++k) {
        glm::vec3 const& p = pos[q + k];
        float const      c = axis == 0 ? p.x : axis == 1 ? p.y : p.z;
        if (std::abs(c - plane) > 1e-3f) return false;
    }
    u0 = v0 = std::numeric_limits<float>::max();
    u1 = v1 = -std::numeric_limits<float>::max();
    for (size_t k = 0; k < 4; ++k) {
        glm::vec3 const& p = pos[q + k];
        float const      u = (ua == 0 ? p.x : ua == 1 ? p.y : p.z) - static_cast<float>(cell[ua]);
        float const      v = (va == 0 ? p.x : va == 1 ? p.y : p.z) - static_cast<float>(cell[va]);
        u0 = std::min(u0, u);
        u1 = std::max(u1, u);
        v0 = std::min(v0, v);
        v1 = std::max(v1, v);
    }
    return u1 - u0 > 1e-4f && v1 - v0 > 1e-4f;
}

// True when the quad is an axis-aligned rectangle on that face; only those
// can be clipped and subdivided reliably.
bool isAxisRect(std::vector<glm::vec3> const& pos, size_t q, int cx, int cy, int cz, int side, float& u0, float& v0, float& u1, float& v1) {
    if (!quadOnSide(pos, q, cx, cy, cz, side, u0, v0, u1, v1)) return false;
    int axis, ua, va;
    sideAxes(side, axis, ua, va);
    int const cell[3]{cx, cy, cz};
    bool      seen[4]{false, false, false, false};
    for (size_t k = 0; k < 4; ++k) {
        glm::vec3 const& p = pos[q + k];
        float const      u = (ua == 0 ? p.x : ua == 1 ? p.y : p.z) - static_cast<float>(cell[ua]);
        float const      v = (va == 0 ? p.x : va == 1 ? p.y : p.z) - static_cast<float>(cell[va]);
        bool const       hiU = std::abs(u - u1) < 1e-3f, loU = std::abs(u - u0) < 1e-3f;
        bool const       hiV = std::abs(v - v1) < 1e-3f, loV = std::abs(v - v0) < 1e-3f;
        if ((!hiU && !loU) || (!hiV && !loV)) return false;
        int const idx = (hiU ? 1 : 0) | (hiV ? 2 : 0);
        if (seen[idx]) return false;
        seen[idx] = true;
    }
    return seen[0] && seen[1] && seen[2] && seen[3];
}

inline bool isPistonBaseName(::std::string const& name) {
    return name == "minecraft:piston" || name == "minecraft:sticky_piston";
}

inline bool isBedBlockName(::std::string const& name) {
    return name == "minecraft:bed" || (name.size() >= 4 && name.compare(name.size() - 4, 4, "_bed") == 0);
}

inline bool isDoorBlockName(::std::string const& name) {
    return name == "minecraft:door" || (name.size() >= 5 && name.compare(name.size() - 5, 5, "_door") == 0);
}

inline bool isPistonArmCollisionName(::std::string const& name) {
    return name == "minecraft:piston_arm_collision" || name == "minecraft:pistonarmcollision"
        || name == "minecraft:sticky_piston_arm_collision" || name == "minecraft:sticky_pistonarmcollision";
}

// Blocks that never RECEIVE preview AO (their faces keep the plain
// face-brightness gradient).  Vanilla gates AO receiving by MODEL, not by
// cube-ness (Java: the model JSON "ambientocclusion" field, default true):
//  - torch family and cross-model plants hard-code false
//    (template_torch / cross.json; Java 14w28a "torches no longer receive
//    ambient occlusion");
//  - the flat redstone components (repeater / comparator, every power
//    state) show no AO in the 1.26.60 world reference -- consistent with
//    Bedrock's opaque-unit-cube AO rule for data-driven blocks (1.16.100+,
//    MCPE-190531 lineage).
// Everything else keeps receiving AO: stairs, slabs, redstone dust, rails,
// pressure plates, ... (Java default-true models; Bedrock restored smooth
// lighting on partial blocks in 1.21.120).  Casting is unaffected: the
// occluder query is full opaque cubes only, which none of these are.
inline bool aoNoReceiveName(::std::string const& typeName) {
    // strip the namespace prefix if present
    ::std::string const name =
        typeName.rfind("minecraft:", 0) == 0 ? typeName.substr(10) : typeName;
    auto has    = [&name](char const* sub) { return name.find(sub) != ::std::string::npos; };
    auto endsOf = [&name](char const* suf) {
        size_t const n = ::std::char_traits<char>::length(suf);
        return name.size() >= n && name.compare(name.size() - n, n, suf) == 0;
    };
    // flat redstone components: repeater / comparator in every power state
    if (has("repeater") || has("comparator")) return true;
    // torchflower is a cross-model flower (no AO), but torchflower_crop is
    // a crop model (default AO) -- check before the torch family rule.
    if (has("torchflower")) return name == "torchflower";
    // torch family: torch, redstone_torch, unlit_redstone_torch,
    // soul_torch, underwater_torch, colored_torch_*
    if (has("torch")) return true;
    // cross-model plants (vanilla cross.json: ambientocclusion false);
    // exact-or-suffix compare so e.g. large_fern also matches "fern"
    static constexpr char const* kCross[] = {
        "dandelion", "poppy",       "blue_orchid",    "allium",        "azure_bluet",
        "red_tulip", "orange_tulip", "white_tulip",   "pink_tulip",    "oxeye_daisy",
        "cornflower", "lily_of_the_valley", "wither_rose", "short_grass", "grass",
        "tallgrass", "tall_grass",  "fern",           "large_fern",    "deadbush",
        "red_mushroom", "brown_mushroom", "sugar_cane", "reeds",         "sweet_berry_bush",
        "crimson_roots", "warped_roots", "nether_sprouts", "mangrove_propagule",
        "open_eyeblossom", "closed_eyeblossom", "seagrass",
    };
    for (char const* k : kCross) {
        if (endsOf(k)) return true;
    }
    if (endsOf("_sapling")) return true; // all saplings incl. bamboo_sapling
    return false;
}

inline bool inCellBox(::BlockPos const& p, ::BlockPos const& lo, ::BlockPos const& hi) {
    return p.x >= lo.x && p.x <= hi.x && p.y >= lo.y && p.y <= hi.y && p.z >= lo.z && p.z <= hi.z;
}

// The block-entity pass queries a 1-cell shell outside the structure AABB so an
// outside piston base whose arm reaches in can still be rendered. Return true
// only when that base actually pushes an extended arm into [lo, hi].
bool outsidePistonArmReachesIn(
    ::BlockSource& region, ::BlockPos const& bp, ::Block const& blk, ::BlockPos const& lo, ::BlockPos const& hi
) {
    if (!isPistonBaseName(blk.getTypeName())) return false;
    int bfd = -1;
    if (auto st = blk.getState<int>(::VanillaStates::FacingDirection())) bfd = *st;
    if (bfd < 0 || bfd > 5) return false;
    ::BlockPos const armPos{
        bp.x + kFacingDir[bfd][0], bp.y + kFacingDir[bfd][1], bp.z + kFacingDir[bfd][2]
    };
    if (!inCellBox(armPos, lo, hi)) return false;
    // Either the actor state says the arm is out, or the arm collision cell is
    // actually present; retracted pistons have neither inside the structure.
    bool const armBlock = isPistonArmCollisionName(region.getBlock(armPos).getTypeName());
    if (auto const* actor = region.getBlockEntity(bp)) {
        if (actor->getType() != ::BlockActorType::PistonArm) return false;
        return armBlock || static_cast<::PistonBlockActor const*>(actor)->mState != ::PistonState::Retracted;
    }
    return armBlock;
}

struct SubRect {
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
};

// Piston positions found by the last build (box + 1-cell shell).  The
// per-frame observation sweep below runs BEFORE the mesh build so the timeline
// (legs, hidden-cell ownership, MB captures) is already current when buildInto
// decides what to hide and when the BE pass draws the arms / proxy blocks.
std::vector<::BlockPos> g_knownPistonPositions;
// The hidden-cell set of the LAST build (packed cell keys).  The BE pass
// checks its proxy moving blocks against it: a proxy whose cell is NOT hidden
// in the static mesh means "hidden" and "proxy" disagree -> logged as
// `handover: proxyInHidden=1` (the single-owner audit).
std::unordered_set<std::uint64_t> g_frameHiddenCells;
// The hidden set is rebuilt EVERY frame from the per-cell table (see
// refreshHiddenCache), DECOUPLED from buildInto, so the BE pass and the build
// share the same set even when no rebuild happened; it is published
// persistently (not only when a build succeeds); and when the fresh set
// differs from the one the current mesh was built with, a rebuild is
// requested immediately (see drawOverlayImpl).
std::unordered_set<std::uint64_t> g_hiddenCache;
long long                         g_hiddenCacheTick = -1;
// set (in the BE pass) when the current mesh was built with a hidden set that
// no longer matches g_hiddenCache -> drawOverlayImpl forces a rebuild.
std::atomic<bool> g_hiddenMeshStale{false};

// preview area bounds (world cells, inclusive) published for
// the piston module: proxies are only drawn for cells INSIDE the structure
// box.  A world piston outside the box (or its cached proxies) must not
// inject an "off-region mb" into the preview.
std::atomic<int> g_areaMinX{0}, g_areaMinY{0}, g_areaMinZ{0};
std::atomic<int> g_areaMaxX{-1}, g_areaMaxY{-1}, g_areaMaxZ{-1};
bool previewCellInArea(::BlockPos const& c) {
    int const x0 = g_areaMinX.load(std::memory_order_relaxed);
    int const y0 = g_areaMinY.load(std::memory_order_relaxed);
    int const z0 = g_areaMinZ.load(std::memory_order_relaxed);
    int const x1 = g_areaMaxX.load(std::memory_order_relaxed);
    int const y1 = g_areaMaxY.load(std::memory_order_relaxed);
    int const z1 = g_areaMaxZ.load(std::memory_order_relaxed);
    if (x1 < x0 || y1 < y0 || z1 < z0) return true; // no area published yet -> keep old behaviour
    return c.x >= x0 && c.x <= x1 && c.y >= y0 && c.y <= y1 && c.z >= z0 && c.z <= z1;
}
// installed once: the piston module asks this for proxy area filtering
static bool previewCellPredicateInstalled_ = [] {
    ::structfix::max_preview::setPreviewCellPredicate(&previewCellInArea);
    return true;
}();

// World lookup for the carried-piston facing inference (see
// resolveCarriedPistonFacing).  The context is the BlockSource passed for
// each collectCarriedPistonArms call (per frame, BE pass).
static std::string carriedFacingNameAt(void* ctx, int x, int y, int z) {
    auto* region = static_cast<::BlockSource*>(ctx);
    if (!region) return {};
    try {
        return region->getBlock(::BlockPos{x, y, z}).getTypeName();
    } catch (...) {
        return {};
    }
}
// facing_direction of the piston base block at (x,y,z), or -1 when
// the block there is not a piston base (the base's own state is the facing
// authority for a carried arm).
static int carriedFacingAt(void* ctx, int x, int y, int z) {
    auto* region = static_cast<::BlockSource*>(ctx);
    if (!region) return -1;
    try {
        ::Block const& b = region->getBlock(::BlockPos{x, y, z});
        if (!isPistonBaseName(b.getTypeName())) return -1;
        if (auto st = b.getState<int>(::VanillaStates::FacingDirection())) return *st;
    } catch (...) {
    }
    return -1;
}

// external pistons reverse-looked-up from moving_block BEs each
// frame (see observeExternalPistonsBeforeBuild).
std::vector<::BlockPos> g_externalPistonPositions;

// Refresh g_hiddenCache for the frame's single clock sample.  The hidden set
// is rebuilt on EVERY frame from the per-cell table (buildCellStates) -- a
// pure in-memory read (no world walk), cheap enough to run every frame.  The
// result is published as g_frameHiddenCells for the BE pass, the
// neighbour-culling skip and the audit.
void refreshHiddenCache(::BlockSource& region, double frameNow) {
    g_hiddenCacheTick = static_cast<long long>(std::floor(frameNow));
    // No pistons and both published caches already empty: skip the clear and
    // unordered_set copy-assignment on every frame of ordinary editing.
    if (g_knownPistonPositions.empty() && g_externalPistonPositions.empty()
        && g_hiddenCache.empty() && g_frameHiddenCells.empty()) return;
    g_hiddenCache.clear();
    if (!g_knownPistonPositions.empty() || !g_externalPistonPositions.empty()) {
        std::vector<std::uint64_t> keys;
        keys.reserve(g_knownPistonPositions.size() + g_externalPistonPositions.size());
        for (auto const& p : g_knownPistonPositions) {
            keys.push_back(::structfix::preview::packPosKeyXor(p.x, p.y, p.z));
        }
        for (auto const& p : g_externalPistonPositions) {
            keys.push_back(::structfix::preview::packPosKeyXor(p.x, p.y, p.z));
        }
        try {
            ::structfix::max_preview::collectHiddenCellsFastAt(keys, frameNow, g_hiddenCache);
        } catch (...) {}
    }
    (void)region;
    g_frameHiddenCells = g_hiddenCache;
}

void observePistonsBeforeBuild(::BlockSource& region) {
    // hot-reload "pistonDuration" from config.json. It used to be read
    // only once at mod load, so editing the config while the game is running
    // had no effect (the timeline kept the old duration).  Check the file
    // (cheap stat) at most once per second and apply on change.
    {
        static unsigned long long sCfgLastMs = 0;
        unsigned long long const t = static_cast<unsigned long long>(::GetTickCount64());
        if (t - sCfgLastMs >= 1000) {
            sCfgLastMs = t;
            try {
                auto const& cfgPath = ::structfix::SilenceManager::getInstance().configPath();
                if (!cfgPath.empty()) {
                    std::ifstream in(cfgPath, std::ios::binary);
                    if (in) {
                        std::ostringstream ss;
                        ss << in.rdbuf();
                        auto const cfg = ::structfix::preview::readPreviewConfig(ss.str());
                        if (cfg.pistonDuration
                            && std::fabs(*cfg.pistonDuration - ::structfix::max_preview::pistonAnimDuration()) > 1e-4f) {
                            ::structfix::max_preview::setPistonAnimDuration(*cfg.pistonDuration);
                        }
                        if (cfg.smoothLight && *cfg.smoothLight != ::structfix::max_preview::smoothLight()) {
                            ::structfix::max_preview::setSmoothLight(*cfg.smoothLight);
                        }
                        if (cfg.shotSupersample
                            && *cfg.shotSupersample != ::structfix::max_preview::shotSupersample()) {
                            ::structfix::max_preview::setShotSupersample(*cfg.shotSupersample);
                        }
                    }
                }
            } catch (...) {}
        }
    }
    // install the world lookup BEFORE the observation, because
    // buildCellStatesLocked (the per-frame hidden set built right after this
    // sweep) now reads the piston base's own state through it.  It used to be
    // set only in the BE pass -- too late for the hidden-set refresh.
    try {
        ::structfix::max_preview::CarriedArmFacingLookup lk;
        lk.nameAt   = &carriedFacingNameAt;
        lk.facingAt = &carriedFacingAt;
        lk.ctx      = &region;
        ::structfix::max_preview::setCarriedArmFacingLookup(lk);
    } catch (...) {}
    if (g_knownPistonPositions.empty()) return;
    // one clock sample for the whole sweep (and the frame): the observation,
    // the landed probe and every later read of this frame (build hidden cells,
    // BE pass, cache re-injection) all use this value.
    double const frameNow = ::structfix::max_preview::pistonVisualClockCurrent();
    for (auto const& p : g_knownPistonPositions) {
        try {
            ::Block const& blk = region.getBlock(p);
            if (!isPistonBaseName(blk.getTypeName())) continue;
            if (auto const* actor = region.getBlockEntity(p)) {
                if (actor->getType() == ::BlockActorType::PistonArm) {
                    auto const* piston = static_cast<::PistonBlockActor const*>(actor);
                    int const   st     = static_cast<int>(static_cast<signed char>(piston->mState));
                    float const prog   = static_cast<float>(piston->mProgress);
                    (void)::structfix::max_preview::notePistonObservedAt(p, st, prog, frameNow);
                }
            }
            // per-cell landing probe for the current leg's
            // destination cell (expanding -> piston+2F, retracting -> piston+F).
            // The block there is "landed" when it is neither air nor a
            // moving_block placeholder.  notePistonLanding() logs the
            // transition and arms the bounded handover hold when ownership
            // is about to end before the block landed.
            ::structfix::max_preview::PistonVisualState vs{};
            if (::structfix::max_preview::pistonVisualStateReadOnlyAt(p, frameNow, vs)
                && (vs.visualState == 1 || vs.visualState == 3)) {
                // PULL vs PUSH.  Only a STICKY piston pulls a
                // block back on retract; a normal piston just retracts its arm
                // and leaves the block in front of it untouched.  So:
                //   expanding (1): a block lands at piston+2F (any piston);
                //   retracting (3): a block lands at piston+F ONLY for a sticky
                //                   piston.  For a normal piston nothing lands,
                //                   the probe reports landed=false (no false
                //                   landing / hold for a non-existent pull).
                bool const pistonSticky = (blk.getTypeName() == "minecraft:sticky_piston");
                int bfd = -1;
                if (auto fs = blk.getState<int>(::VanillaStates::FacingDirection())) bfd = *fs;
                if (bfd >= 0 && bfd < 6) {
                    bool landed = false;
                    if (vs.visualState == 1 || pistonSticky) {
                        int const k = (vs.visualState == 1) ? 2 : 1;
                        ::BlockPos const dest{
                            p.x + kFacingDir[bfd][0] * k, p.y + kFacingDir[bfd][1] * k,
                            p.z + kFacingDir[bfd][2] * k
                        };
                        ::Block const& db = region.getBlock(dest);
                        bool const isPlaceholder = db.getTypeName().find("moving_block") != std::string::npos;
                        landed                   = !db.isAir() && !isPlaceholder;
                    }
                    ::structfix::max_preview::notePistonLandingAt(p, landed, frameNow);
                    // sticky flag for the chain (retract leg of
                    // an ordinary piston moves NO block -> no proxy pull-back).
                    ::structfix::max_preview::notePistonChainSticky(p, pistonSticky, vs.legId, vs.visualState == 1);

                    // CHAIN SCAN -- learn the whole pushed row of
                    // this leg (piston+F .. piston+nF, n <= 14).  The engine only
                    // keeps a moving_block BE for the moving cell next to the
                    // piston and briefly at the landing cell; the rest of the row
                    // turns into real blocks (2 gt after the flip) and loses its
                    // BE, so the row is walked in the world: a cell is part of the
                    // push while it holds a moving_block placeholder or a real
                    // block (not air, not a piston base).  The scan only runs
                    // while the piston owns its cells, and only when the pushed
                    // direction has not reached an air/piston cell yet.
                    // an ORDINARY piston's retract leg moves no
                    // block -> nothing to scan (a scan would record the real block
                    // in front as a "payload" and pull it back as a proxy).
                    bool const normalRetractLeg = (vs.visualState == 3 && !pistonSticky);
                    // b: log the scan gate decision BEFORE the
                    // skip so "never scanned" is distinguishable from "scanned
                    // and found nothing".  (2 s throttled per piston.)
                    {
                        static unsigned long long sGate2Last[4096] = {};
                        std::uint64_t const gk2 = ((static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) * 73856093ull)
                            ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.y)) * 19349663ull)
                            ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.z)) * 83492791ull)) % 4096u;
                        unsigned long long const tms2 = nowMs();
                        if (sGate2Last[gk2] == 0 || tms2 - sGate2Last[gk2] >= 2000) {
                            sGate2Last[gk2] = tms2;
                            try {
                                if (auto mod = ::ll::mod::NativeMod::current()) {
                                    mod->getLogger().info(
                                        "[StructFix][maxPreview] chain decision: piston=({},{},{}) vs={} sticky={} "
                                        "normalRetract={} owner={} bfd={} action={}",
                                        p.x, p.y, p.z, vs.visualState, pistonSticky ? 1 : 0,
                                        normalRetractLeg ? 1 : 0, vs.owner ? 1 : 0, bfd,
                                        normalRetractLeg ? "skip-normalRetract" : "scan");
                                }
                            } catch (...) {}
                        }
                    }
                    // the chain scan used to be gated on
                    // `vs.owner` as well.  `owner` is false for an ordinary
                    // piston's RETRACT leg and also flips off for a frame at
                    // the expand->retract boundary; on a row push (57/62) that
                    // meant the scan never ran at all (no `mb chain`, no
                    // chain scan log), the chain metadata stayed EMPTY and the
                    // hidden set fell back to k=1..2 while the BE pass drew 3
                    // proxies -> only part of the row was hidden.  The scan
                    // only needs the piston to be MOVING (vs 1 or 3) and not in
                    // the ordinary-retract leg; whether the cells are OWNED is
                    // decided later per frame by collectHiddenCellsFastAt().
                    if (!normalRetractLeg) {
                        // gate diagnostics (2 s throttled):
                        // how often the scan was skipped and why.
                        static unsigned long long sGateLast[4096] = {};
                        static int sGateOwner0 = 0;
                        std::uint64_t const gk = (static_cast<std::uint64_t>(std::uint32_t(p.x)) * 73856093ull
                                                    ^ static_cast<std::uint64_t>(std::uint32_t(p.y)) * 19349663ull
                                                    ^ static_cast<std::uint64_t>(std::uint32_t(p.z)) * 83492791ull) % 4096u;
                        if (!vs.owner) {
                            ++sGateOwner0;
                            unsigned long long const tms = nowMs();
                            if (sGateLast[gk] == 0 || tms - sGateLast[gk] >= 2000) {
                                sGateLast[gk] = tms;
                                try {
                                    if (auto mod = ::ll::mod::NativeMod::current()) {
                                        mod->getLogger().info(
                                            "[StructFix][maxPreview] chain gate: piston=({},{},{}) skipped owner=0 vs={} "
                                            "owner0Count={}",
                                            p.x, p.y, p.z, vs.visualState, sGateOwner0);
                                    }
                                } catch (...) {}
                                sGateOwner0 = 0;
                            }
                        }
                        std::vector<::BlockPos>        chainCells;
                        std::vector<::Block const*>    chainBlocks;
                        chainCells.reserve(8);
                        chainBlocks.reserve(8);
                        // the hidden set must
                        // be ONLY the cells that actually have something moving
                        // (a proxy): the chain cells that carry a payload.  Old
                        // code hid k=1..n blindly, so an ORDINARY piston's retract
                        // leg (no pulled block) still hid the cell in front and the
                        // block vanished.  The walk still collects the row; the hide
                        // set uses the payload cells (`hideCells`) only.
                        int firstK = 1;
                        for (int kk = firstK; kk <= 14; ++kk) {
                            ::BlockPos const c{
                                p.x + kFacingDir[bfd][0] * kk, p.y + kFacingDir[bfd][1] * kk,
                                p.z + kFacingDir[bfd][2] * kk
                            };
                            ::Block const& cb     = region.getBlock(c);
                            std::string const name = cb.getTypeName();
                            if (cb.isAir()) break;
                            if (name.find("piston_arm") != std::string::npos) break;
                            // a PISTON BASE on the pushed row is a
                            // carried piston: an extended piston is immovable,
                            // so a base here is always retracted and moves as
                            // itself.  Record it as a chain cell (payload = the
                            // base block, its own state is the facing source)
                            // and STOP: the rest of the row behind a carried
                            // piston is a separate unit (a pushed row of
                            // pistons would need its own analysis).
                            if (isPistonBaseName(name)) {
                                chainCells.push_back(c);
                                chainBlocks.push_back(&cb);
                                break;
                            }
                            bool const isPlaceholder = name.find("moving_block") != std::string::npos;
                            if (isPlaceholder) {
                                // payload comes from the MovingBlock BE (may be
                                // missing -> null payload, cell still in the row)
                                ::Block const* payload = nullptr;
                                if (auto* mbc = region.getBlockEntity(c)) {
                                    if (mbc->getType() == ::BlockActorType::MovingBlock) {
                                        auto* mba = static_cast<::MovingBlockActor const*>(mbc);
                                        if (mba->mPistonBlockPos.get().x == p.x && mba->mPistonBlockPos.get().y == p.y
                                            && mba->mPistonBlockPos.get().z == p.z) {
                                            payload = mba->mWrappedBlock;
                                        }
                                    }
                                }
                                chainCells.push_back(c);
                                chainBlocks.push_back(payload);
                                continue;
                            }
                            // a real block: part of the pushed row until an air
                            // or piston cell closes the row
                            chainCells.push_back(c);
                            chainBlocks.push_back(&cb);
                        }
                        if (!chainCells.empty()) {
                            ::structfix::max_preview::notePistonChainCells(
                                p, bfd, chainCells, chainBlocks, vs.visualState == 1);
                            // diagnostic -- what the scan saw.
                            // The header claim above is that the row is a run of
                            // real blocks; the log below only fires when the
                            // length CHANGES, so a scan that always yields 1 was
                            // invisible.  Print (once per piston per 2 s) the
                            // scan length and the first cell's block name so a
                            // "len=1 forever" scan can be told apart from a
                            // scan that never ran (owner/gating).
                            static unsigned long long sScanLast[4096] = {};
                            std::uint64_t const kIdx = (static_cast<std::uint64_t>(std::uint32_t(p.x)) * 73856093ull
                                                        ^ static_cast<std::uint64_t>(std::uint32_t(p.y)) * 19349663ull
                                                        ^ static_cast<std::uint64_t>(std::uint32_t(p.z)) * 83492791ull) % 4096u;
                            unsigned long long const nowScanMs = nowMs();
                            if (sScanLast[kIdx] == 0 || nowScanMs - sScanLast[kIdx] >= 2000) {
                                sScanLast[kIdx] = nowScanMs;
                                try {
                                    if (auto mod = ::ll::mod::NativeMod::current()) {
                                        mod->getLogger().info(
                                            "[StructFix][maxPreview] chain scan: piston=({},{},{}) vs={} bfd={} len={} "
                                            "first={} payloads={}",
                                            p.x, p.y, p.z, vs.visualState, bfd, static_cast<int>(chainCells.size()),
                                            chainCells.empty() ? std::string("-")
                                                               : region.getBlock(chainCells[0]).getTypeName(),
                                            static_cast<int>(std::count_if(
                                                chainBlocks.begin(), chainBlocks.end(),
                                                [](::Block const* b) { return b != nullptr; })));
                                    }
                                } catch (...) {}
                            }
                            // the retract leg of a normal piston
                            // carries no pulled block; its landing probe is false
                            // (see the PULL vs PUSH comment above).
                        }
                    }
                }
            }
        } catch (...) {
        }
    }
}

// a piston whose base sits outside the preview observation shell
// has no PistonArm BE in the AABB+-1 component list, so the in-box observation
// loop never saw its flip.  Its moving_block BEs, however, ARE in that list
// and carry `mPistonBlockPos`.  Reverse-look up the external PistonBlockActor
// BEFORE the mesh build and feed the SAME visual timeline as an in-box piston
// (smooth vs.ext, hidden cells, anti-flicker cache).  Only the visible MB cells
// whose trajectory crosses the structure AABB are registered -- off-box columns
// are never drawn.
void observeExternalPistonsBeforeBuild(::BlockSource& region, double frameNow) {
    g_externalPistonPositions.clear();
    int const minX = g_areaMinX.load(std::memory_order_relaxed) - 1;
    int const minY = g_areaMinY.load(std::memory_order_relaxed) - 1;
    int const minZ = g_areaMinZ.load(std::memory_order_relaxed) - 1;
    int const maxX = g_areaMaxX.load(std::memory_order_relaxed) + 1;
    int const maxY = g_areaMaxY.load(std::memory_order_relaxed) + 1;
    int const maxZ = g_areaMaxZ.load(std::memory_order_relaxed) + 1;
    if (maxX < minX || maxY < minY || maxZ < minZ) return;
    ::AABB const query{
        ::Vec3{static_cast<float>(minX), static_cast<float>(minY), static_cast<float>(minZ)},
        ::Vec3{static_cast<float>(maxX) + 1.0f, static_cast<float>(maxY) + 1.0f, static_cast<float>(maxZ) + 1.0f},
    };
    std::vector<::gsl::not_null<::IVanillaRenderBlockActorComponent*>> comps;
    try {
        region.fetchRenderBlockActorComponents(query, comps, true);
    } catch (...) {
        return;
    }
    if (comps.empty()) return;
    std::unordered_set<std::uint64_t> knownKeys;
    knownKeys.reserve(g_knownPistonPositions.size());
    for (auto const& p : g_knownPistonPositions) {
        knownKeys.insert(::structfix::preview::packPosKeyXor(p.x, p.y, p.z));
    }

    struct ExtMb {
        ::BlockPos     cell{};
        ::Block const* payload = nullptr;
        int            k       = 0; // signed distance from piston along facing
    };
    std::unordered_map<std::uint64_t, std::pair<::BlockPos, std::vector<ExtMb>>> byPiston;
    for (auto const& compPtr : comps) {
        auto* component = &*compPtr;
        if (!component) continue;
        try {
            bool isMb = false;
            try {
                isMb = (component->getBlockActorType() == ::BlockActorType::MovingBlock);
            } catch (...) {
            }
            if (!isMb) continue;
            ::BlockPos const cell = component->getBlockActorPosition();
            if (cell.x < minX || cell.x > maxX || cell.y < minY || cell.y > maxY || cell.z < minZ || cell.z > maxZ)
                continue;
            ::BlockActor* mbc = nullptr;
            try {
                mbc = &component->getBlockActor();
            } catch (...) {
                mbc = region.getBlockEntity(cell);
            }
            if (!mbc || mbc->getType() != ::BlockActorType::MovingBlock) mbc = region.getBlockEntity(cell);
            if (!mbc || mbc->getType() != ::BlockActorType::MovingBlock) continue;
            auto const* mba = static_cast<::MovingBlockActor const*>(mbc);
            ::BlockPos const pistonPos = mba->mPistonBlockPos.get();
            std::uint64_t const pk = ::structfix::preview::packPosKeyXor(pistonPos.x, pistonPos.y, pistonPos.z);
            if (knownKeys.count(pk)) continue; // in-box piston: already observed
            auto& entry = byPiston[pk];
            entry.first = pistonPos;
            entry.second.push_back(ExtMb{cell, mba->mWrappedBlock, 0});
        } catch (...) {
        }
    }
    for (auto& [pk, entry] : byPiston) {
        ::BlockPos const& pistonPos = entry.first;
        try {
            ::Block const& pbase = region.getBlock(pistonPos);
            if (!isPistonBaseName(pbase.getTypeName())) continue;
            auto const* pactor = region.getBlockEntity(pistonPos);
            if (!pactor || pactor->getType() != ::BlockActorType::PistonArm) continue;
            auto const* pPiston = static_cast<::PistonBlockActor const*>(pactor);
            int const   st      = static_cast<int>(static_cast<signed char>(pPiston->mState));
            float const prog    = static_cast<float>(pPiston->mProgress);
            bool const  sticky  = static_cast<bool>(pPiston->mSticky);
            (void)::structfix::max_preview::notePistonObservedAt(pistonPos, st, prog, frameNow);
            ::structfix::max_preview::PistonVisualState vs{};
            if (!::structfix::max_preview::pistonVisualStateReadOnlyAt(pistonPos, frameNow, vs)) continue;
            int facing = -1;
            if (auto fs = pbase.getState<int>(::VanillaStates::FacingDirection())) facing = *fs;
            if (facing < 0 || facing >= 6) continue;
            bool const expanding = (vs.visualState == 1);
            ::structfix::max_preview::notePistonChainSticky(pistonPos, sticky, vs.legId, expanding);
            if (st == 1 || st == 3) {
                auto& mbs = entry.second;
                for (auto& m : mbs) {
                    m.k = (m.cell.x - pistonPos.x) * kFacingDir[facing][0]
                        + (m.cell.y - pistonPos.y) * kFacingDir[facing][1]
                        + (m.cell.z - pistonPos.z) * kFacingDir[facing][2];
                }
                std::sort(mbs.begin(), mbs.end(), [](ExtMb const& a, ExtMb const& b) { return a.k < b.k; });
                std::vector<::BlockPos>     cells;
                std::vector<::Block const*> blocks;
                cells.reserve(mbs.size());
                blocks.reserve(mbs.size());
                for (auto const& m : mbs) {
                    // Keep every shell cell in the chain/hidden set; the proxy
                    // predicate (previewCellInArea) still restricts DRAWING to
                    // cells that actually cross the structure AABB.
                    if (m.k > 0 && m.payload && !m.payload->isAir()) {
                        cells.push_back(m.cell);
                        blocks.push_back(m.payload);
                    }
                }
                if (!cells.empty()) {
                    ::structfix::max_preview::notePistonChainCells(
                        pistonPos, facing, cells, blocks, expanding
                    );
                }
            }
            g_externalPistonPositions.push_back(pistonPos);
        } catch (...) {
        }
    }
    static std::atomic<int> extFrames{0}, extPistonSeen{0};
    extFrames.fetch_add(1, std::memory_order_relaxed);
    extPistonSeen.fetch_add(static_cast<int>(g_externalPistonPositions.size()), std::memory_order_relaxed);
    if (verboseLogging()) {
        static unsigned long long lastMs = 0;
        unsigned long long const   ms    = nowMs();
        if (ms - lastMs >= 1000) {
            int const f = extFrames.exchange(0, std::memory_order_relaxed);
            int const p = extPistonSeen.exchange(0, std::memory_order_relaxed);
            if (f > 0 || p > 0) {
                lastMs = ms;
                logLine(fmt::format("mb external-timeline: frames={} piston-seen={} active={}",
                                    f, p, static_cast<int>(g_externalPistonPositions.size())));
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 8x8x8 chunk quad cache for dirty incremental rebuilds.
// Each chunk stores its per-layer quad streams in WORLD coordinates (un-centered,
// un-flattened), so a dirty block only re-tessellates its own chunk plus chunks
// touched by the 1-cell neighbourhood (face culling / liquid corner heights).
// The cache is render-thread-only; bounds, serial and dirLightEpoch changes
// invalidate it and fall back to a full rebuild.
// ---------------------------------------------------------------------------
constexpr int kChunkSize = 8;
struct ChunkGeomCache {
    bool valid = false;
    int  minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0;
    unsigned dirLightEpoch = 0;
    int  nx = 0, ny = 0, nz = 0;
    struct Chunk {
        bool        valid = false;
        size_t      nonAir = 0, skipped = 0, culledFaces = 0, partialFaces = 0, addedQuads = 0;
        std::vector<LayerGeom> layers; // world coordinates, raw normals
    };
    std::vector<Chunk>      chunks;
    std::vector<LayerGeom>  shell;      // out-of-AABB halves / bases, world coordinates
    std::vector<::BlockPos> pistons;    // full shell piston-base sweep (for incremental reuse)
};
ChunkGeomCache g_chunkCache;

// BlockChangedEvent listener -> render thread handover of dirty cells.  A single
// g_boxDirtyX/Y/Z triple cannot represent multiple edits in one frame, which a
// full rebuild hid but an incremental rebuild would miss.
std::mutex              g_dirtyCellsMutex;
std::vector<::BlockPos> g_pendingDirtyCells;
bool                    g_dirtyOverflow = false;

// Builds all quads of the preview area into `out`; returns false when there is
// nothing to draw or the region is unusable. Never locks g_builtMutex.
bool buildInto(
    ::ScreenContext& screen, Snapshot const& snap, Built& out,
    bool incremental = false, std::vector<::BlockPos> const& dirtyCells = {}
) {
    ::BlockSource* region = snap.region;
    if (!region || !snap.hasArea) {
        logLine(fmt::format("build skipped: region={} hasArea={}", static_cast<void*>(region), snap.hasArea));
        return false;
    }

    auto const& area = snap.area;
    int const   minX = static_cast<int>(std::floor(area.min.x + 1e-3f));
    int const   minY = static_cast<int>(std::floor(area.min.y + 1e-3f));
    int const   minZ = static_cast<int>(std::floor(area.min.z + 1e-3f));
    int const   maxX = static_cast<int>(std::ceil(area.max.x - 1e-3f)) - 1;
    int const   maxY = static_cast<int>(std::ceil(area.max.y - 1e-3f)) - 1;
    int const   maxZ = static_cast<int>(std::ceil(area.max.z - 1e-3f)) - 1;
    if (maxX < minX || maxY < minY || maxZ < minZ) {
        logLine(fmt::format("build skipped: empty cell range ({},{},{})..({},{},{})", minX, minY, minZ, maxX, maxY, maxZ));
        return false;
    }

    auto const   started = nowMs();
    glm::vec3    size{static_cast<float>(maxX - minX + 1), static_cast<float>(maxY - minY + 1), static_cast<float>(maxZ - minZ + 1)};
    glm::vec3    origin{static_cast<float>(minX) + size.x * 0.5f, static_cast<float>(minY) + size.y * 0.5f, static_cast<float>(minZ) + size.z * 0.5f};
    size_t const cells = static_cast<size_t>(size.x) * static_cast<size_t>(size.y) * static_cast<size_t>(size.z);
    if (buildDiagLog()) logLine(fmt::format("build start area=({},{},{})..({},{},{}) size=({},{},{}) cells={}", minX, minY, minZ, maxX, maxY, maxZ, size.x,
                        size.y, size.z, cells));

    std::unique_ptr<::BlockTessellator> tess;
    try {
        tess = std::make_unique<::BlockTessellator>(region);
        if (auto stone = ::Block::tryGetFromRegistry(::HashedString{"minecraft:stone"})) {
            ::Tessellator primer(screen.tessellator.mBufferResourceService);
            primer.begin({}, ::mce::PrimitiveMode::QuadList, 64, false);
            tess->appendTessellatedBlock(primer, *stone);
            if (buildDiagLog()) logLine("tessellator primed");
        } else {
            logLine("tessellator created; stone lookup failed");
        }
    } catch (std::exception const& e) {
        logLine(fmt::format("BlockTessellator setup failed: {}", e.what()));
        return false;
    } catch (...) {
        logLine("BlockTessellator setup failed (unknown)");
        return false;
    }

    // One Tessellator per render layer. Layers without geometry never appear.
    size_t chunkCells = cells; // updated per chunk by the loop
    std::map<int, std::unique_ptr<::Tessellator>> batches;
    auto getBatch = [&](::BlockRenderLayer layer) -> ::Tessellator& {
        int const idx = static_cast<int>(layer);
        auto      it  = batches.find(idx);
        if (it != batches.end()) return *it->second;
        auto batch = std::make_unique<::Tessellator>(screen.tessellator.mBufferResourceService);
        // Pre-size from the CURRENT chunk volume, not the whole structure,
        // so 8x8x8 incremental tessellation does not allocate a full-structure
        // buffer per layer per chunk (8 vertices/cell ~= 2 quads/cell).
        int  reserve = static_cast<int>(std::min<size_t>(chunkCells * 8 + 256, 1u << 19));
        batch->begin({}, ::mce::PrimitiveMode::QuadList, reserve, false);
        auto& ref = *batch;
        batches.emplace(idx, std::move(batch));
        return ref;
    };

    // ---- liquid (water / lava) mesh helpers --------------------------------
    // BlockTessellator::tessellateInWorld only gives liquid blocks a plain
    // full cube and ignores liquid_depth (the vanilla liquid tessellator is
    // not part of the public SDK), so liquids are meshed by hand following
    // the vanilla surface-height rules:
    //   - surface(depth) = (8 - depth)/9 for depth 0..7 (source 8/9, flowing
    //     depth 7 = 1/9); falling liquid (depth >= 8) stands like a source;
    //   - each top corner is the weighted mean of the own cell, the two axis
    //     neighbours, and the diagonal cell (only when an axis neighbour holds
    //     this liquid): heights >= 0.8 weigh 10, heights in [0, 0.8) weigh 1,
    //     solid non-liquid cells are ignored (-1), open cells pull it down (0);
    //   - if any of those neighbours holds the same liquid with the same liquid
    //     above it, that corner is raised to the full block (1.0).
    enum class LiqKind : int { None = 0, Water = 1, Lava = 2 };
    struct LiqCell {
        LiqKind kind  = LiqKind::None;
        int     depth = 0;
        bool    solid = false;
    };
    auto liquidKindOf = [](::Block const& b) -> LiqKind {
        if (b.isAir()) return LiqKind::None;
        auto const& n = b.getTypeName();
        if (n == "minecraft:water") return LiqKind::Water;
        if (n == "minecraft:lava") return LiqKind::Lava;
        return LiqKind::None;
    };
    auto liquidSurface = [](int depth) -> float {
        if (depth >= 8) depth = 0; // falling liquid stands full like a source
        return 1.0f - static_cast<float>(std::clamp(depth, 0, 7) + 1) / 9.0f;
    };
    auto liquidDepthOf = [](::Block const& b) -> int {
        try {
            if (auto st = b.getState<int>(::VanillaStates::LiquidDepth())) return *st;
        } catch (...) {
        }
        return 0;
    };
    // Extended out-of-area probe: liquid surface geometry (cornerHeight,
    // liquidHeightAt), horizontal flow vectors, and landing/side/bottom face
    // rules all depend on neighbouring blocks. Clamping queries to the
    // structure bounding box made boundary cells see empty air instead of the
    // real world blocks around them, distorting horizontal water geometry
    // (e.g. the bottom-row waterfall landing at (28,87,31) with minY=87 saw
    // glass below as air). snap.region is the live world BlockSource; read a
    // 2-block margin around the structure (guarded by try/catch). Surface
    // heights follow flow rules: a cell only needs the 4 neighbours around it
    // (a diagonal needs both axis neighbours), so two blocks beyond the AABB
    // is sufficient for a boundary cell (e.g. (28,88,34) touching glass at
    // maxZ+1).
    constexpr int kAreaMargin = 2;
    auto inProbeRange = [&](::BlockPos const& p) -> bool {
        return p.x >= minX - kAreaMargin && p.x <= maxX + kAreaMargin
            && p.y >= minY - kAreaMargin && p.y <= maxY + kAreaMargin
            && p.z >= minZ - kAreaMargin && p.z <= maxZ + kAreaMargin;
    };
    // Blocks that do NOT hold the adjacent liquid surface up ("不支撑").
    // User's model (2026-12-24): a full block's side HOLDS the water up
    // ("支撑", like surface tension). Most blocks support; a minority do not
    // and pull the corner down (their 0.0 enters the corner average). A corner
    // touching two non-supporting blocks gets two 0.0 terms (per-axis, like
    // vanilla calculateAverageHeight -- no de-duplication).
    //
    // Confirmed in game (2026-12-24 / 2026-12-25):
    //   SUPPORT ("支撑"):     full solid cubes, glass (incl. stained/pane),
    //                        soul_sand, buttons
    //   DOES NOT SUPPORT:    air, stairs, slime, honey_block, slabs, trapdoors
    //                        (both open AND closed -- no activation state difference,
    //                        confirmed 2026-12-25), walls, fences, fence gates,
    //                        doors, carpets, rails, pressure plates, pistons
    //                        (piston/sticky_piston/moving_block), signs
    //                        (standing/wall, every wood type).
    //
    // This list is the AUTHORITATIVE record of what was verified in game: a
    // block listed here is forced to NOT support, regardless of its geometry.
    // For blocks NOT in the list we fall back to a geometry test (see
    // blockShapeSupportsSurface below): a block supports when its collision
    // shape is a full cube (covers the whole cell at full height). This way the
    // verified list stays byte-for-byte respected while new/unlisted blocks
    // (signs were the previous blind spot) get judged by what they actually are.
    //
    // Matching by Bedrock block id (minecraft:<name>), suffix families cover
    // every wood/stone variant.
    auto blockDoesNotSupportSurface = [](::Block const& b) -> bool {
        std::string const name = std::string(b.getTypeName());
        if (b.isAir() || name == "minecraft:air" || name == "minecraft:cave_air" || name == "minecraft:void_air"
            || name == "minecraft:structure_void") {
            return true;
        }
        // Verified in game (2026-12-24): pistons do NOT support; buttons DO
        // support (removed from this list); the extended piston ARM
        // (pistonArmCollision) does NOT support either.
        if (name == "minecraft:slime" || name == "minecraft:honey_block"
            || name == "minecraft:piston" || name == "minecraft:sticky_piston"
            || name == "minecraft:pistonarmcollision" || name == "minecraft:sticky_pistonarmcollision"
            || name == "minecraft:piston_arm_collision" || name == "minecraft:sticky_piston_arm_collision"
            || name == "minecraft:moving_block") {
            return true;
        }
        static char const* const kSuffix[] = {
            "_stairs", "_slab", "_trapdoor", "_wall", "_fence", "_fence_gate", "_door",
            "_carpet", "_pressure_plate",
            // Signs (standing/wall, every wood type) do not hold the surface.
            // Verified in game 2026-12-25 (a sign next to water did not lift it).
            "_sign",
            // Banners (standing/wall) are thin attached blocks like signs.
            "_banner",
        };
        for (auto const* sfx : kSuffix) {
            std::string const s{sfx};
            if (name.size() > s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0) return true;
        }
        static char const* const kExact[] = {
            "minecraft:rail", "minecraft:golden_rail", "minecraft:detector_rail", "minecraft:activator_rail",
            "minecraft:carpet", "minecraft:moss_carpet", "minecraft:tuff_carpet",
            // Signs (base ids, without the wood prefix).
            "minecraft:sign", "minecraft:standing_sign", "minecraft:wall_sign",
            "minecraft:standing_banner", "minecraft:wall_banner",
            // Thin / attached / decorative blocks that leave the corner at air.
            "minecraft:lever", "minecraft:torch", "minecraft:redstone_torch", "minecraft:unlit_redstone_torch",
            "minecraft:soul_torch", "minecraft:flower_pot",
            "minecraft:ladder", "minecraft:vine",
            "minecraft:sapling", "minecraft:red_flower", "minecraft:yellow_flower",
            "minecraft:skull", "minecraft:lightning_rod",
        };
        for (auto const* e : kExact) {
            if (name == e) return true;
        }
        return false;
    };
    // True when the block is NOT on the verified list but its geometry is NOT a
    // full cube -> judge it as "does not support" (it leaves the corner at air,
    // like the listed thin blocks). A full cube (covers the whole cell at full
    // height) supports. Only the LISTED blocks are forced either way; this is
    // consulted for everything else.
    //
    // Geometry test: take the block's collision shape AABBs in block-local
    // coordinates (0..1 per axis). It "supports" when the union covers the full
    // 1x1 horizontal face at full height: i.e. some box has min.y <= 0.001 and
    // max.y >= 0.999 (full height) and spans the cell horizontally. Anything
    // else (thin plate, half-height slab, post, or empty) does not hold the
    // surface -> same as the listed non-supporting blocks.
    auto blockGeometrySupportsSurface = [](::Block const& b, ::BlockSource const& src, ::BlockPos const& pos) -> bool {
        try {
            std::vector<::AABB> boxes;
            boxes.reserve(4);
            b.getBlockType().addAABBs(b, src, pos, nullptr, boxes);
            for (auto const& a : boxes) {
                float const dx = a.max.x - a.min.x;
                float const dy = a.max.y - a.min.y;
                float const dz = a.max.z - a.min.z;
                if (dy >= 0.999f && dx >= 0.999f && dz >= 0.999f) return true;
            }
            return false;
        } catch (...) {
            return true; // unreadable -> keep the old default (supports)
        }
    };
    // Blocks that ARE verified to SUPPORT the liquid surface even though their
    // geometry looks partial/thin (so the geometry fallback would wrongly call
    // them non-supporting). Checked BEFORE geometry; the non-supporting list
    // still has priority over this one (a block in neither list uses geometry).
    //  - buttons (stone/wood/polished_blackstone/...): game-verified to hold the
    //    surface up (2026-12-24 "buttons DO support"), yet their collision shape
    //    is a thin plate -> geometry would say "does not support". Buttons are
    //    the same kind of exception as slime/honey (full shape but no support).
    auto blockForceSupportsSurface = [](::Block const& b) -> bool {
        std::string const name = std::string(b.getTypeName());
        static char const* const kSuffix[] = {"_button", "_buttons"};
        for (auto const* sfx : kSuffix) {
            std::string const s{sfx};
            if (name.size() > s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0) return true;
        }
        static char const* const kExact[] = {"minecraft:button"};
        for (auto const* e : kExact) {
            if (name == e) return true;
        }
        return false;
    };
    // Combined rule: the verified lists win (non-support list first, then the
    // force-support list for thin-but-supporting blocks like buttons); anything
    // in neither list falls back to geometry (full cube -> supports).
    auto blockSupportsSurface = [&](::Block const& b, ::BlockSource const& src, ::BlockPos const& pos) -> bool {
        if (blockDoesNotSupportSurface(b)) return false;
        if (blockForceSupportsSurface(b)) return true;
        return blockGeometrySupportsSurface(b, src, pos);
    };
    auto cellAt = [&](::BlockPos const& p) -> LiqCell {
        // Beyond the probe margin there is no readable world data: report the
        // support sentinel (solid=true -> -1.0, SKIPPED by cornerHeight) rather
        // than the neutral {} (solid=false -> 0.0) term, which would pull the
        // corner down as if that neighbour were open air. In practice a liquid
        // cell only queries its 4 neighbours + diagonal, all inside the margin.
        if (!inProbeRange(p)) return {LiqKind::None, 0, true};
        try {
            ::Block const& b = region->getBlock(p);
            if (LiqKind k = liquidKindOf(b); k != LiqKind::None) return {k, liquidDepthOf(b), false};
            ::Block const& l = region->getBlock(p, 1);
            if (LiqKind k = liquidKindOf(l); k != LiqKind::None) return {k, 0, false}; // waterlogged: source
            // Verified list first (authoritative), geometry for everything
            // else: a listed non-supporting block (air, stairs, slime, signs,
            // ...) puts 0.0 into the average and pulls the corner down; an
            // unlisted block is judged by its collision shape (full cube ->
            // supports, thin/partial -> does not).
            bool const supports = blockSupportsSurface(b, *region, p);
            return {LiqKind::None, 0, supports};
        } catch (...) {
            return {};
        }
    };
    // Any block with a see-through render layer (glass, slime, honey, ice,
    // water, leaves, ...) is translucent: you can see a liquid face through
    // it, so it must never cull or clip that liquid face -- even if the block
    // carries mIsOpaqueFullBlock or its tessellator emits full cell-side quads.
    auto isTranslucentAt = [&](::BlockPos const& p) -> bool {
        if (!inProbeRange(p)) return false;
        try {
            ::Block const& b  = region->getBlock(p);
            auto const&    bt = b.getBlockType();
            if (isSeeThroughLayer(bt.getRenderLayer(b, *region, p))) return true;
            int const extra = bt.getExtraRenderLayers();
            for (int l = 0; l < static_cast<int>(::BlockRenderLayer::RenderlayerCount); ++l) {
                if ((extra >> l & 1) && isSeeThroughLayer(static_cast<::BlockRenderLayer>(l))) return true;
            }
            auto const name = b.getTypeName();
            if (name == "minecraft:slime" || name == "minecraft:honey_block" || name == "minecraft:ice"
                || name == "minecraft:frosted_ice" || name == "minecraft:blue_ice") {
                return true;
            }
            return false;
        } catch (...) {
            return false;
        }
    };
    // Only a full cube that is opaque in EVERY render layer may hide a liquid
    // face. Partial opaque shapes (stairs, slabs, ...) are handled separately
    // through their 2D cover rectangles.
    auto isOpaqueCoverAt = [&](::BlockPos const& p) -> bool {
        if (!inProbeRange(p)) return false;
        try {
            auto const& bt = region->getBlock(p).getBlockType();
            return static_cast<bool const&>(bt.mIsOpaqueFullBlock) && !isTranslucentAt(p);
        } catch (...) {
            return false;
        }
    };
    // Vanilla LiquidBlockRenderer::getHeight / calculateAverageHeight, in the
    // user's "撑起" (hold the surface up) wording:
    //   same liquid (with the same liquid above) -> 1.0
    //   same liquid here                         -> surface(depth)
    //   non-liquid, SUPPORTS the surface ("支撑") -> -1.0 (sentinel: SKIPPED by
    //       calculateAverageHeight, not a term in the average). The corner then
    //       averages over fewer terms and stays high -- a full block's side
    //       "holds the water up" like surface tension.
    //   non-liquid, does NOT support (air/glass) -> 0.0 (enters the average and
    //       pulls the corner down).
    //   Whether a non-liquid neighbour supports: blockSupportsSurface() --
    //   the verified in-game list (blockDoesNotSupportSurface) wins, otherwise
    //   the collision shape decides (full cube -> supports, partial -> not).
    auto liquidHeightAt = [&](::BlockPos const& p, LiqKind kind) -> float {
        LiqCell const c = cellAt(p);
        if (c.kind != kind) return c.solid ? -1.0f : 0.0f;
        if (cellAt(::BlockPos{p.x, p.y + 1, p.z}).kind == kind) return 1.0f;
        return liquidSurface(c.depth);
    };
    auto cornerHeight = [&](::BlockPos const& p, LiqKind kind, int cx, int cz) -> float {
        int const dx = cx ? 1 : -1;
        int const dz = cz ? 1 : -1;
        float const own = liquidHeightAt(p, kind);
        float const hx  = liquidHeightAt(::BlockPos{p.x + dx, p.y, p.z}, kind);
        float const hz  = liquidHeightAt(::BlockPos{p.x, p.y, p.z + dz}, kind);
        // Full-height adjacent column short-circuits the corner to 1.0.
        if (hx >= 1.0f || hz >= 1.0f) return 1.0f;
        float sum = 0.0f, weight = 0.0f;
        // Vanilla addWeightedHeight has only two tiers for the values that
        // enter the average: >= 0.8 -> weight 10, >= 0 -> weight 1. Negative
        // values (solid sentinel -1) are skipped entirely -- adding a -0.8 tier
        // on top of the >=0 branches made EVERY non-source corner droop.
        auto addWeighted = [&](float h) {
            if (h >= 0.8f) {
                sum += h * 10.0f;
                weight += 10.0f;
            } else if (h >= 0.0f) {
                sum += h;
                weight += 1.0f;
            }
        };
        // The diagonal cell only takes part when an axis neighbour carries
        // liquid on this corner (near-zero axis heights do not trigger it).
        if (hx > 0.0f || hz > 0.0f) {
            float const diag = liquidHeightAt(::BlockPos{p.x + dx, p.y, p.z + dz}, kind);
            if (diag >= 1.0f) return 1.0f;
            addWeighted(diag);
        }
        addWeighted(own);
        addWeighted(hx);
        addWeighted(hz);
        return weight > 0.0f ? sum / weight : liquidSurface(0);
    };
    // Neutral near-white atlas tile used as the remap target for fluid UVs.
    if (!g_liqTileReady) {
        g_liqTileReady = true;
        try {
            auto const t = ::BlockGraphics::getTextureUVCoordinateSet(std::string{"snow"}, 0, 0);
            g_liqTileU0  = t._u0;
            g_liqTileV0  = t._v0;
            g_liqTileU1  = t._u1;
            g_liqTileV1  = t._v1;
        } catch (...) {
        }
        logLine(fmt::format(
            "liquid tile remap target: snow uv=({},{})..({},{})", g_liqTileU0, g_liqTileV0, g_liqTileU1, g_liqTileV1
        ));
    }

    size_t nonAir       = 0;
    size_t skipped      = 0;
    size_t culledFaces  = 0; // quads fully hidden and collapsed
    std::set<std::array<std::array<int, 3>, 4>> g_seenQuads; // duplicate-quad guard
    size_t partialFaces = 0; // quads clipped to their uncovered part
    size_t addedQuads   = 0; // extra quads created by clipping

    // Per-neighbor coverage: which parts of B's cell sides are actually
    // covered by B's geometry. Opaque full cubes cover all six sides; other
    // blocks (glass, slabs, stairs, fences, ...) are tessellated once and
    // their quads flat on a cell side define the covered 2D rectangles.
    std::unordered_map<std::uint64_t, BlockCover> coverCache;
    coverCache.reserve(std::min<size_t>(cells * 2 + 16, 262144));

    auto computeCover = [&](::BlockPos const& bp, BlockCover& info) {
        info.computed = true;
        ::Block const& b   = region->getBlock(bp);
        auto const&    bt  = b.getBlockType();
        auto           own = bt.getRenderLayer(b, *region, bp);
        info.type          = &bt;
        info.seeThrough    = isSeeThroughLayer(own);
        if (!info.seeThrough && static_cast<bool const&>(bt.mIsOpaqueFullBlock)) {
            info.fastFull = true;
            for (auto& s : info.sides) {
                s.full = true;
                s.rects.push_back(FaceRect{0.0f, 0.0f, 1.0f, 1.0f});
            }
            return;
        }
        int const c[3]{bp.x, bp.y, bp.z};
        auto      visitLayer = [&](::BlockRenderLayer layer) {
            if (isSeeThroughLayer(layer) != info.seeThrough) return;
            ::Tessellator scratch(screen.tessellator.mBufferResourceService);
            scratch.begin({}, ::mce::PrimitiveMode::QuadList, 128, false);
            static_cast<bool&>(scratch.mApplyTransform) = false;
            auto& current = static_cast<int&>(tess->mRenderingLayer);
            int   was     = current;
            current       = static_cast<int>(layer);
            static_cast<bool&>(tess->mCurrentShapeSet) = false;
            tess->tessellateInWorld(scratch, b, bp, false);
            static_cast<bool&>(tess->mCurrentShapeSet) = false;
            current = was;
            auto& data   = static_cast<::mce::MeshData&>(scratch.mMeshData);
            auto& sposs  = *data.mPositions;
            for (size_t q = 0; q + 4 <= sposs.size(); q += 4) {
                for (int s = 0; s < 6; ++s) {
                    float u0, v0, u1, v1;
                    if (!quadOnSide(sposs, q, c[0], c[1], c[2], s, u0, v0, u1, v1)) continue;
                    FaceRect r{std::max(0.0f, u0), std::max(0.0f, v0), std::min(1.0f, u1), std::min(1.0f, v1)};
                    if (r.u1 - r.u0 < 1e-4f || r.v1 - r.v0 < 1e-4f) continue;
                    auto& sc = info.sides[s];
                    sc.rects.push_back(r);
                    if (r.u0 <= 0.01f && r.v0 <= 0.01f && r.u1 >= 0.99f && r.v1 >= 0.99f) sc.full = true;
                    break;
                }
            }
        };
        visitLayer(own);
        int extra = bt.getExtraRenderLayers();
        for (int l = 0; l < static_cast<int>(::BlockRenderLayer::RenderlayerCount); ++l) {
            if ((extra >> l & 1) && l != static_cast<int>(own)) visitLayer(static_cast<::BlockRenderLayer>(l));
        }
    };

    // Lava is opaque (non see-through layer) but NOT a full block: its top
    // sits at (8-depth)/9 with sloped corners. Handing a lava cell to
    // computeCover() would tessellate it with the vanilla tessellator, which
    // returns a full cube and would mark all six sides fully covered — hiding
    // the upper part of any neighbouring block's face above the lava surface.
    // Build the cover from the same liquid heights as the hand-built liquid
    // mesh instead: side faces are covered only up to the sloped surface
    // (approximated with narrow vertical strips so the existing rect clipping
    // can cut neighbouring faces accurately).
    //
    auto computeLiquidCover = [&](::BlockPos const& bp, BlockCover& info) {
        info.computed = true;
        ::Block const& b = region->getBlock(bp);
        auto const& bt = b.getBlockType();
        info.type = &bt;
        info.seeThrough = isSeeThroughLayer(bt.getRenderLayer(b, *region, bp));
        LiqKind const kind = liquidKindOf(b);
        if (kind == LiqKind::None) {
            computeCover(bp, info);
            return;
        }
        float const H[4] = {
            cornerHeight(bp, kind, 0, 0), cornerHeight(bp, kind, 1, 0), cornerHeight(bp, kind, 1, 1), cornerHeight(bp, kind, 0, 1),
        };
        // Edge heights at the horizontal coordinate 0 -> 1 on each side.
        float const eh[6][2] = {
            {H[0], H[3]}, {H[1], H[2]}, {0.0f, 0.0f}, {0.0f, 0.0f}, {H[0], H[1]}, {H[3], H[2]},
        };
        constexpr int kStrips = 8;
        for (int s = 0; s < 6; ++s) {
            auto& sc = info.sides[s];
            if (s == 2) {
                ::BlockPos const below{bp.x, bp.y - 1, bp.z};
                if (cellAt(below).kind != kind && !isOpaqueCoverAt(below)) {
                    sc.full = true;
                    sc.rects.push_back(FaceRect{0.0f, 0.0f, 1.0f, 1.0f});
                }
                continue;
            }
            if (s == 3) {
                if (H[0] >= 0.999f && H[1] >= 0.999f && H[2] >= 0.999f && H[3] >= 0.999f) {
                    sc.full = true;
                    sc.rects.push_back(FaceRect{0.0f, 0.0f, 1.0f, 1.0f});
                }
                continue;
            }
            float const h0 = std::clamp(eh[s][0], 0.0f, 1.0f);
            float const h1 = std::clamp(eh[s][1], 0.0f, 1.0f);
            if (h0 < 0.001f && h1 < 0.001f) continue;
            if (h0 >= 0.999f && h1 >= 0.999f) {
                sc.full = true;
                sc.rects.push_back(FaceRect{0.0f, 0.0f, 1.0f, 1.0f});
                continue;
            }
            for (int i = 0; i < kStrips; ++i) {
                float const t0 = static_cast<float>(i) / kStrips;
                float const t1 = static_cast<float>(i + 1) / kStrips;
                float const h  = std::max(0.0f, h0 + (h1 - h0) * (t0 + t1) * 0.5f);
                if (h < 0.001f) continue;
                if (s == 0 || s == 1) sc.rects.push_back(FaceRect{0.0f, t0, h, t1}); // u=y, v=z
                else sc.rects.push_back(FaceRect{t0, 0.0f, t1, h});                   // u=x, v=y
            }
        }
    };
    auto coverFor = [&](::BlockPos const& bp) -> BlockCover const& {
        auto const key = ::structfix::preview::packPosKeyBiased(bp.x, bp.y, bp.z);
        auto       it  = coverCache.find(key);
        if (it == coverCache.end()) {
            BlockCover cov;
            if (liquidKindOf(region->getBlock(bp)) != LiqKind::None) computeLiquidCover(bp, cov);
            else computeCover(bp, cov);
            it = coverCache.emplace(key, std::move(cov)).first;
        }
        return it->second;
    };

    // cells a moving block visually covers right now.
    // When a piston is animated (visual ext 0..1), the native engine has
    // usually already landed the real block at the destination cell (2 game
    // ticks) while our visual MB is still sliding.  Tessellating that cell
    // would draw the block at the TARGET position before the animation ends
    // (OptiPiston's "meshSuppressed"; here it caused: target block appears
    // early / z-fight / through-arm).  Hide every cell between piston+F and
    // piston+2F for each visually-animating piston while its visual runs.
    // the hidden-cell decision is evaluated at the FRAME's
    // single clock sample (pistonVisualClockCurrent), the same sample the BE
    // pass / MB pass use, so a frame that straddles a tick boundary can no
    // longer hide a cell in the mesh while the BE pass still draws its proxy
    // (or the reverse).  The sweep still discovers the piston positions (they
    // never depend on the clock); ownership comes from collectHiddenCellsFastAt().
    std::unordered_set<std::uint64_t> mbHiddenCells;
    mbHiddenCells.reserve(std::min<size_t>(cells / 8 + 64, 16384));
    auto cellKey = [](::BlockPos const& p) -> std::uint64_t {
        return ::structfix::preview::packPosKeyXor(p.x, p.y, p.z);
    };
    std::vector<std::uint64_t> mbPistonKeys;
    mbPistonKeys.reserve(std::min<size_t>(cells / 16 + 64, 8192));

    // decide full vs incremental BEFORE the piston-shell sweep, so an
    // incremental build can reuse the cached piston-base list instead of
    // re-scanning the entire outer shell (~12k cells on the 36x15x17 structure).
    int const nx = (static_cast<int>(size.x) + kChunkSize - 1) / kChunkSize;
    int const ny = (static_cast<int>(size.y) + kChunkSize - 1) / kChunkSize;
    int const nz = (static_cast<int>(size.z) + kChunkSize - 1) / kChunkSize;
    int const nChunks = nx * ny * nz;
    bool const cacheMatch = g_chunkCache.valid
        && g_chunkCache.minX == minX && g_chunkCache.minY == minY && g_chunkCache.minZ == minZ
        && g_chunkCache.maxX == maxX && g_chunkCache.maxY == maxY && g_chunkCache.maxZ == maxZ
        && g_chunkCache.dirLightEpoch == g_dirLightEpoch.load(std::memory_order_relaxed)
        && static_cast<int>(g_chunkCache.chunks.size()) == nChunks;
    bool const canIncr = incremental && cacheMatch && !dirtyCells.empty();
    if (!cacheMatch) {
        g_chunkCache = ChunkGeomCache{};
        g_chunkCache.chunks.resize(static_cast<size_t>(nChunks));
        g_chunkCache.minX = minX; g_chunkCache.minY = minY; g_chunkCache.minZ = minZ;
        g_chunkCache.maxX = maxX; g_chunkCache.maxY = maxY; g_chunkCache.maxZ = maxZ;
        g_chunkCache.dirLightEpoch = g_dirLightEpoch.load(std::memory_order_relaxed);
    }
    try {
        if (canIncr) {
            // Only the dirty cells themselves can change piston-base status;
            // every other shell cell is unchanged from the cached full sweep.
            g_knownPistonPositions = g_chunkCache.pistons;
            for (auto const& d : dirtyCells) {
                auto const it = std::find_if(g_knownPistonPositions.begin(), g_knownPistonPositions.end(),
                    [&](::BlockPos const& p) { return p.x == d.x && p.y == d.y && p.z == d.z; });
                if (it != g_knownPistonPositions.end()) g_knownPistonPositions.erase(it);
                ::Block const& blk = region->getBlock(d);
                if (isPistonBaseName(blk.getTypeName())) g_knownPistonPositions.push_back(d);
            }
        } else {
            g_knownPistonPositions.clear(); // v19.8.21: refreshed by every full build
            for (int yy = minY - 1; yy <= maxY + 1; ++yy)
            for (int zz = minZ - 1; zz <= maxZ + 1; ++zz)
            for (int xx = minX - 1; xx <= maxX + 1; ++xx) {
                ::BlockPos const p{xx, yy, zz};
                ::Block const& blk = region->getBlock(p);
                if (!isPistonBaseName(blk.getTypeName())) continue;
                g_knownPistonPositions.push_back(p);
            }
            g_chunkCache.pistons = g_knownPistonPositions;
        }
        for (auto const& p : g_knownPistonPositions) mbPistonKeys.push_back(cellKey(p));
    } catch (...) {
    }
    // publish the area bounds for the piston module.
    g_areaMinX.store(minX, std::memory_order_relaxed);
    g_areaMinY.store(minY, std::memory_order_relaxed);
    g_areaMinZ.store(minZ, std::memory_order_relaxed);
    g_areaMaxX.store(maxX, std::memory_order_relaxed);
    g_areaMaxY.store(maxY, std::memory_order_relaxed);
    g_areaMaxZ.store(maxZ, std::memory_order_relaxed);
    if (!mbPistonKeys.empty()) {
        try {
            // share the per-frame hidden set computed in drawOverlayImpl
            // (decoupled from this build so the mesh and the BE pass always
            // agree).  It is rebuilt every frame before the build
            // (refreshHiddenCache), so the fallback below only runs on the very
            // first frame.
            if (g_hiddenCacheTick >= 0) {
                mbHiddenCells = g_hiddenCache;
            } else {
                double const frameNow = ::structfix::max_preview::pistonVisualClockCurrent();
                ::structfix::max_preview::collectHiddenCellsFastAt(mbPistonKeys, frameNow, mbHiddenCells);
            }
        } catch (...) {
        }
    }

    // chunk plan. A dirty edit affects its own cell and the 1-cell
    // neighbourhood (6-face culling + 3x3 liquid corner heights), so only
    // chunks overlapped by [d-1, d+1] are re-tessellated; all other chunks
    // reuse their cached world-space quad streams.
    auto extractChunkLayers = [&](std::vector<LayerGeom>& dst) {
        dst.clear();
        for (auto& [idx, batchPtr] : batches) {
            auto& data = static_cast<::mce::MeshData&>(batchPtr->mMeshData);
            if (data.mPositions.get().empty()) continue;
            LayerGeom g;
            g.layer     = static_cast<::BlockRenderLayer>(idx);
            g.mode      = data.mMode;
            g.positions = *data.mPositions;
            g.normals   = *data.mNormals;
            g.tangents  = *data.mTangents;
            g.colors    = *data.mColors;
            g.bones     = *data.mBoneId0s;
            for (int i = 0; i < 3; ++i) g.uvs[i] = *data.mTextureUVs[i];
            g.pbr       = *data.mPBRTextureIndices;
            g.mers      = *data.mMERS;
            g.geo       = *data.mGeoType;
            g.enabled   = *data.mFieldEnabled;
            g.aabb      = *data.mAABB;
            g.uvAabb    = *data.mUVAABB;
            dst.push_back(std::move(g));
        }
        batches.clear();
    };
    std::vector<bool> rebuild(static_cast<size_t>(nChunks), !canIncr);
    if (canIncr) {
        std::fill(rebuild.begin(), rebuild.end(), false);
        for (auto const& d : dirtyCells) {
            int const cx0 = std::clamp((d.x - 1 - minX) / kChunkSize, 0, nx - 1);
            int const cx1 = std::clamp((d.x + 1 - minX) / kChunkSize, 0, nx - 1);
            int const cy0 = std::clamp((d.y - 1 - minY) / kChunkSize, 0, ny - 1);
            int const cy1 = std::clamp((d.y + 1 - minY) / kChunkSize, 0, ny - 1);
            int const cz0 = std::clamp((d.z - 1 - minZ) / kChunkSize, 0, nz - 1);
            int const cz1 = std::clamp((d.z + 1 - minZ) / kChunkSize, 0, nz - 1);
            for (int cz = cz0; cz <= cz1; ++cz)
            for (int cy = cy0; cy <= cy1; ++cy)
            for (int cx = cx0; cx <= cx1; ++cx)
                rebuild[static_cast<size_t>((cz * ny + cy) * nx + cx)] = true;
        }
    }
    size_t rebuiltChunks = 0;

    try {
        for (int ci = 0; ci < nChunks; ++ci) {
            int const cx = ci % nx;
            int const cy = (ci / nx) % ny;
            int const cz = ci / (nx * ny);
            int const x0 = minX + cx * kChunkSize;
            int const y0 = minY + cy * kChunkSize;
            int const z0 = minZ + cz * kChunkSize;
            int const x1 = std::min(x0 + kChunkSize, maxX + 1);
            int const y1 = std::min(y0 + kChunkSize, maxY + 1);
            int const z1 = std::min(z0 + kChunkSize, maxZ + 1);
            auto& ck = g_chunkCache.chunks[static_cast<size_t>(ci)];
            if (!rebuild[static_cast<size_t>(ci)] && ck.valid) {
                nonAir       += ck.nonAir;
                skipped      += ck.skipped;
                culledFaces  += ck.culledFaces;
                partialFaces += ck.partialFaces;
                addedQuads   += ck.addedQuads;
                continue;
            }
            ++rebuiltChunks;
            size_t const bNonAir = nonAir, bSkipped = skipped, bCulled = culledFaces,
                         bPartial = partialFaces, bAdded = addedQuads;
            batches.clear();
            chunkCells = static_cast<size_t>(x1 - x0) * static_cast<size_t>(y1 - y0)
                * static_cast<size_t>(z1 - z0);
            for (int y = y0; y < y1; ++y) {
                for (int z = z0; z < z1; ++z) {
                    for (int x = x0; x < x1; ++x) {
                    ::BlockPos     pos{x, y, z};
                    ::Block const& block = region->getBlock(pos);
                    if (block.isAir()) continue;
                    // the REAL piston-arm collision block
                    // (piston_arm_collision / sticky_piston_arm_collision) is
                    // NEVER drawn by the static mesh.  Its textured geometry
                    // would appear at its native (already final) cell 2 gt
                    // after the flip, while our self-drawn arm is still
                    // interpolating -> the "arm appears early at the target
                    // cell".  The arm is drawn ONLY by the self-drawn arm batch
                    // (drawPistonArmsBatch, driven by the visual ext) and by the
                    // carried-arm path, so skipping the static block is safe:
                    // its only other uses (support test, outside-arm probe) are
                    // unrelated to rendering.
                    if (isPistonArmCollisionName(block.getTypeName())) {
                        // the static arm collision block is bound to its
                        // piston base's hide.  It sits next to the piston base;
                        // when that base cell is in the hidden set (right now a
                        // moving proxy cell) the arm block belongs to the same
                        // moving piston unit, so it is hidden with it.  In every
                        // other case it is STILL never drawn here -- the
                        // self-drawn arm batch is the only piston-arm painter
                        // (the collision block is a support/probe block whose
                        // texture would otherwise show up at the native landing
                        // cell 2 gt after the flip, before the visual arm).
                        ++culledFaces;
                        continue;
                    }
                    // a cell a moving block visually covers
                    // right now is hidden from the static mesh (the real block
                    // landed there natively at 2 gt but the visual MB is still
                    // sliding) -> no early "target" block / z-fight / through.
                    if (!mbHiddenCells.empty()) {
                        ::BlockPos const ppos{x, y, z};
                        if (mbHiddenCells.count(::structfix::preview::packPosKeyXor(ppos.x, ppos.y, ppos.z))) {
                            ++culledFaces;
                            continue;
                        }
                    }
                    if (++nonAir > kMaxBlocks) {
                        ++skipped;
                        continue;
                    }
                    auto const& type  = block.getBlockType();
                    auto        own   = type.getRenderLayer(block, *region, pos);
                    int         extra = type.getExtraRenderLayers();
                    auto visit = [&](::BlockRenderLayer layer, ::Block const* liquidSource) -> void {
                        LiqKind liquidKind  = LiqKind::None;
                        int     liquidDepth = 0;
                        {
                            ::Block const& lb = liquidSource ? *liquidSource : block;
                            liquidKind        = liquidKindOf(lb);
                            if (liquidKind != LiqKind::None) liquidDepth = liquidDepthOf(lb);
                        }
                        // Lava is an opaque block (alpha-test style layer) yet
                        // its geometry has partial-height faces: on the opaque
                        // pass a neighbour's alpha-tested face (leaves, torch,
                        // ...) loses the depth test against lava and is clipped
                        // away. Force lava onto the blend layer so those
                        // neighbours composite correctly on top of it.
                        if (liquidKind == LiqKind::Lava) layer = ::BlockRenderLayer::RenderlayerBlend;
                        bool const isWater = liquidKind == LiqKind::Water;
                        bool       useTex  = false;
                        unsigned   r = 0xEBu, g = 0x82u, b = 0x28u, a = 255u;
                        if (isWater) {
                            // Biome-aware water appearance: biome mMapWaterColor
                            // for RGB, vanilla flipbook texture, alpha 179/255.
                            int biomeWaterColor = 0x003F76E4;
                            try {
                                ::Biome const& biome = region->getBiome(pos);
                                biomeWaterColor      = static_cast<int>(biome.mMapWaterColor);
                            } catch (...) {
                            }
                            useTex = true;
                            r = static_cast<unsigned>(biomeWaterColor >> 16) & 255u;
                            g = static_cast<unsigned>(biomeWaterColor >> 8) & 255u;
                            b = static_cast<unsigned>(biomeWaterColor) & 255u;
                            a = 179u;
                        } else if (liquidKind == LiqKind::Lava) {
                            useTex = true;
                            r = g = b = 255u; // lava flipbook carries its own colours
                        }
                        // The applied pack's flipbook blit continuously updates
                        // these atlas tiles with the interpolated frame
                        // (blend_frames), so sampling the atlas gives exact
                        // vanilla animation, timing, fade and resource-pack
                        // adaptation with a single draw pass. Top/bottom sample
                        // the flow tile, the four sides sample the still tile
                        // (verified in-game against vanilla).
                        // Fluid tile index: 1 water still, 2 water flow, 3 lava still, 4 lava flow.
                        int const fluidBase = useTex && liquidKind != LiqKind::None ? (isWater ? 1 : 3) : 0;
                        auto&  batch  = getBatch(layer);
                        static_cast<bool&>(batch.mApplyTransform) = false;
                        auto&  data   = static_cast<::mce::MeshData&>(batch.mMeshData);
                        auto&  poss   = *data.mPositions;
                        auto&  cols   = *data.mColors;
                        size_t from   = poss.size();
                        auto&  current = static_cast<int&>(tess->mRenderingLayer);
                        int    was     = current;
                        current        = static_cast<int>(layer);
                        auto& shapeSet = static_cast<bool&>(tess->mCurrentShapeSet);
                        shapeSet       = false;
                        if (liquidKind != LiqKind::None) {
                            // Hand-built liquid mesh (see helpers above). Each
                            // face is clipped by the covering 2D rectangles of
                            // the waterlogged host and the neighbouring cell:
                            // partial hosts (stairs, slabs, trapdoors, ...) in
                            // any orientation no longer overlap the liquid.
                            auto& luv0 = *data.mTextureUVs[0];
                            auto& luv1 = *data.mTextureUVs[1];
                            float       H[4] = {
                                cornerHeight(pos, liquidKind, 0, 0),
                                cornerHeight(pos, liquidKind, 1, 0),
                                cornerHeight(pos, liquidKind, 1, 1),
                                cornerHeight(pos, liquidKind, 0, 1),
                            }; // index: (dx,dz) 0:(0,0) 1:(1,0) 2:(1,1) 3:(0,1)
                            // Horizontal flow direction: VANILLA 16-direction
                            // rule (22.5-deg steps).
                            // Minecraft Wiki (Water / Propagation): the
                            // horizontal current is the vector sum of INFLOW
                            // and OUTFLOW across the 4 horizontal neighbours;
                            // there are 16 possible directions. A shallower
                            // same-liquid neighbour is an inflow (continues
                            // AWAY from it, -dir); a deeper one is an outflow
                            // (TOWARD it, +dir). E.g. at (18,89,30): inflow
                            // from the south source (0) + outflow east (2)
                            // -> (1,-1) = 45 deg NE, which the old 8-octant
                            // downstream-only vector could not express.
                            // Falling neighbours (depth >= 8) are mapped to an
                            // effective horizontal depth: a full-height column
                            // with liquid above is upstream (eff 0, prevents
                            // reversed flow next to a waterfall), while a lip
                            // with air above is the downstream drop (eff 8).
                            // Handedness check: downstream depth is accurate
                            // for planar water and all earlier failures were
                            // pure reversals, so if the vanilla sum ever
                            // opposes the deeper-neighbour direction, fall
                            // back to the downstream vector (no reversal).
                            bool const selfFalling = (liquidDepth >= 8);
                            float fx = 0.0f, fz = 0.0f;
                            float dxD = 0.0f, dzD = 0.0f;
                            if (!selfFalling) {
                                auto effDepth = [&](int ox, int oz) -> int {
                                    ::BlockPos const np{pos.x + ox, pos.y, pos.z + oz};
                                    LiqCell const   nc = cellAt(np);
                                    if (nc.kind != liquidKind) return -1;
                                    if (nc.depth >= 8) {
                                        return cellAt(::BlockPos{np.x, np.y + 1, np.z}).kind == liquidKind
                                            ? 0 : 8; // column upstream : lip downstream
                                    }
                                    return nc.depth;
                                };
                                static constexpr int kDirs[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
                                for (auto const& d : kDirs) {
                                    int const ed = effDepth(d[0], d[1]);
                                    if (ed < 0) continue;
                                    if (ed < liquidDepth) {
                                        fx -= static_cast<float>(d[0]); // inflow continues away
                                        fz -= static_cast<float>(d[1]);
                                    } else if (ed > liquidDepth) {
                                        fx += static_cast<float>(d[0]); // outflow toward
                                        fz += static_cast<float>(d[1]);
                                        dxD += static_cast<float>(d[0]);
                                        dzD += static_cast<float>(d[1]);
                                    }
                                }
                                // Anti-reversal guard using downstream depth.
                                if (dxD * fx + dzD * fz < 0.0f) {
                                    fx = dxD;
                                    fz = dzD;
                                }
                            }
                            float const fmag = std::sqrt(fx * fx + fz * fz);
                            bool const  hasFlow = fmag > 0.01f;
                            constexpr float kDirStep = 3.14159265358979323846f / 8.0f; // 22.5 deg, 16 dirs
                            int const flowDir = hasFlow
                                ? (static_cast<int>(std::lround(std::atan2(fx, fz) / kDirStep)) & 15)
                                : -1;
                            float const flowAngle = static_cast<float>(flowDir < 0 ? 0 : flowDir) * kDirStep;
                            float const flowX = std::sin(flowAngle);
                            float const flowZ = std::cos(flowAngle);
                            unsigned const col = (a << 24) | (b << 16) | (g << 8) | r;
                            float const x0 = static_cast<float>(pos.x), x1 = x0 + 1.0f;
                            float const z0 = static_cast<float>(pos.z), z1 = z0 + 1.0f;
                            float const yb = static_cast<float>(pos.y);
                            LiqCell const aboveCellAt = cellAt(::BlockPos{pos.x, pos.y + 1, pos.z});
                            bool const aboveSame = aboveCellAt.kind == liquidKind;
                            // The liquid shell sits exactly on the cell boundary
                            // (vanilla does not inset it: face culling guarantees
                            // adjacent same-liquid faces never coexist, and
                            // see-through blocks do not z-fight with the liquid
                            // side). xa/xb/za/zb are therefore the raw cell bounds.
                            float const xa = x0, xb = x1;
                            float const za = z0, zb = z1;
                            // ANY same-liquid cell directly ABOVE means this
                            // cell's top is the shared boundary yb+1. cornerHeight()
                            // is a weighted corner average (e.g. 0.963..0.980 under
                            // a waterfall), so leaving H unpinned opened a 0.02..
                            // 0.04 block (~2 px) seam between the side faces of
                            // vertically stacked cells. Pin H=1 whenever aboveSame
                            // holds. NOTE: H[] was already used for the flow
                            // gradient above, so this only affects geometry/UV.
                            if (aboveSame) {
                                H[0] = H[1] = H[2] = H[3] = 1.0f;
                            }
                            // Top face corner heights (world Y): H[] is the
                            // relative surface height (pinned to 1 when covered
                            // by a cell above), clamped to at least the cell
                            // bottom so a solid-pulled corner cannot invert.
                            float const topH[4] = {
                                yb + std::clamp(H[0], 0.0f, 1.0f), yb + std::clamp(H[1], 0.0f, 1.0f),
                                yb + std::clamp(H[2], 0.0f, 1.0f), yb + std::clamp(H[3], 0.0f, 1.0f),
                            };
                            // Vanilla flow UV (16x density, 1 face unit = one
                            // 16x16 core atlas tile), rotated by one of the 16
                            // quantized flow directions around the centre of
                            // the 2x2 "quad" region of the 32x32 flow frame.
                            // Vanilla terrain_texture.json has padding:8 and
                            // "quad":1 on flowing_water_grey/lava: quad means
                            // the shortname exposes only the TOP-LEFT 16x16
                            // quadrant of a 32x32 frame, while the FULL 32x32
                            // frame (2x2 quadrants) is packed into the atlas.
                            // So the 16x16 face unit must be centred on the
                            // quad region's centre = (1,1) in core-tile units:
                            // a 16x16 face rotated by ANY of the 16 directions
                            // spans at most 16*sqrt2 = 22.63 px < 32 px, fully
                            // inside the 32x32 quad region with no wrap/cuts.
                            auto flowRot = [&](float u, float v) -> glm::vec2 {
                                float const dx = u - 0.5f;
                                float const dz = v - 0.5f;
                                return {1.0f + dx * flowZ - dz * flowX, 1.0f + dx * flowX + dz * flowZ};
                            };
                            auto tileUVRaw = [&](int fluidVariant, float ru, float rv) -> glm::vec2 {
                                // (ru,rv) are in normalized core-tile units:
                                // one face unit = one 16px atlas tile (16x).
                                // Do NOT fract() per vertex: that collapses
                                // rotated corners across the wrap seam.
                                float const cu = std::clamp(ru, -8.0f, 8.0f);
                                float const cv = std::clamp(rv, -8.0f, 8.0f);
                                if (!fluidVariant) {
                                    return glm::vec2{
                                        g_liqTileU0 + cu * (g_liqTileU1 - g_liqTileU0), g_liqTileV0 + cv * (g_liqTileV1 - g_liqTileV0)
                                    };
                                }
                                auto const& tile = g_fluidTileUV[fluidVariant];
                                return glm::vec2{tile.x + cu * (tile.z - tile.x), tile.y + cv * (tile.w - tile.y)};
                            };
                            // tileUV: face UV for a given fluid variant, (u,v) in
                            // 0..1 face-local coords.
                            //  - flow variant (2 water / 4 lava) on a TOP or
                            //    BOTTOM face: rotate the tile by the horizontal
                            //    flow direction (vanilla's 8/16 flow directions).
                            //  - flow variant on a SIDE face: the flow tile is
                            //    drawn straight (u = along the wall, v = down the
                            //    wall) so the animation visibly runs downward;
                            //    rotating it by the horizontal flow would make a
                            //    side face look sideways.
                            //  - still variant: plain tile (with atlas inset).
                            auto tileUV = [&](int fluidVariant, float u, float v, bool side) -> glm::vec2 {
                                // Flow tile on a TOP/BOTTOM face: rotated around
                                // the 32x32 quad region's centre (1,1) in core
                                // tile units.
                                if ((fluidVariant == 2 || fluidVariant == 4) && !side) {
                                    auto const r = flowRot(u, v);
                                    return tileUVRaw(fluidVariant, r.x, r.y);
                                }
                                // Flow tile on a SIDE face: only the 16x16 core tile
                                // that the flow tile's UV rectangle exposes (the
                                // top-left quadrant of the 32x32 quad region) is
                                // mapped 1:1 — the FULL 32x32 region is only for the
                                // rotated top/bottom faces. The caller centres the
                                // window on the core tile and clips it to the wall.
                                return tileUVRaw(fluidVariant, u, v);
                            };
                            // All fluid faces share the same atlas-textured
                            // batch: a still/confined source uses the still tile
                            // on every face, while a flowing cell (including an
                            // open source) uses the flow tile on top/bottom and
                            // the still tile on the four sides.
                            auto addQuad = [&](std::initializer_list<glm::vec3> p, std::initializer_list<glm::vec2> uv) {
                                auto&        d    = static_cast<::mce::MeshData&>(batch.mMeshData);
                                auto&        dp   = *d.mPositions;
                                auto&        dc   = *d.mColors;
                                auto&        du0  = *d.mTextureUVs[0];
                                auto&        du1  = *d.mTextureUVs[1];
                                size_t const base = dp.size();
                                auto         pi = p.begin();
                                auto         ui = uv.begin();
                                for (int k = 0; k < 4 && pi != p.end() && ui != uv.end(); ++k, ++pi, ++ui) {
                                    dp.push_back(*pi);
                                    dc.push_back(col);
                                    du0.push_back(*ui);
                                    du1.push_back(glm::vec2{0.0f, 0.00023f});
                                }
                                shadeQuad(dp, dc, base);
                                auto pad = [&](auto& vec) {
                                    if (vec.size() < dp.size()) vec.resize(dp.size());
                                };
                                pad(*d.mNormals);
                                pad(*d.mTangents);
                                pad(*d.mBoneId0s);
                                pad(*d.mPBRTextureIndices);
                                pad(*d.mMERS);
                                pad(*d.mGeoType);
                                auto& en = *d.mFieldEnabled;
                                en.fill(false);
                                en[0] = en[1] = en[4] = en[5] = true;
                            };
                            (void)luv0;
                            (void)luv1;
                            // (Waterlogged hosts still contribute their cover
                            // through coverFor/computeLiquidCover for neighbours
                            // that query this cell.)
                            // Point on liquid face `s`, (u,v) in sideAxes(s)
                            // relative to the cell origin (0..1).
                            auto facePoint = [&](int s, float u, float v) -> glm::vec3 {
                                switch (s) {
                                case 0: { // west (-x): u=y, v=z
                                    float const ht = H[0] + (H[3] - H[0]) * std::clamp(v, 0.0f, 1.0f);
                                    return {xa, yb + std::clamp(u, 0.0f, std::max(0.0f, ht)), za + (zb - za) * v};
                                }
                                case 1: { // east (+x): u=y, v=z
                                    float const ht = H[1] + (H[2] - H[1]) * std::clamp(v, 0.0f, 1.0f);
                                    return {xb, yb + std::clamp(u, 0.0f, std::max(0.0f, ht)), za + (zb - za) * v};
                                }
                                case 2: return {xa + (xb - xa) * u, yb, za + (zb - za) * v}; // bottom
                                case 3: { // top: bilinear corner heights (already absolute Y)
                                    float const h = (1.0f - u) * (1.0f - v) * topH[0] + u * (1.0f - v) * topH[1]
                                        + u * v * topH[2] + (1.0f - u) * v * topH[3];
                                    return {xa + (xb - xa) * u, h, za + (zb - za) * v};
                                }
                                case 4: { // north (-z): u=x, v=y
                                    float const ht = H[0] + (H[1] - H[0]) * std::clamp(u, 0.0f, 1.0f);
                                    return {xa + (xb - xa) * u, yb + std::clamp(v, 0.0f, std::max(0.0f, ht)), za};
                                }
                                default: { // south (+z): u=x, v=y
                                    float const ht = H[3] + (H[2] - H[3]) * std::clamp(u, 0.0f, 1.0f);
                                    return {xa + (xb - xa) * u, yb + std::clamp(v, 0.0f, std::max(0.0f, ht)), zb};
                                }
                                }
                            };
                            // Corner order per side for outward-facing winding.
                            static constexpr int kFaceCorners[6][4][2] = {
                                {{0, 0}, {0, 1}, {1, 1}, {1, 0}}, // 0 west
                                {{0, 1}, {0, 0}, {1, 0}, {1, 1}}, // 1 east
                                {{0, 0}, {1, 0}, {1, 1}, {0, 1}}, // 2 bottom
                                {{0, 0}, {0, 1}, {1, 1}, {1, 0}}, // 3 top
                                {{1, 0}, {0, 0}, {0, 1}, {1, 1}}, // 4 north
                                {{0, 0}, {1, 0}, {1, 1}, {0, 1}}, // 5 south
                            };
                            // Waterlogged host cover for clipping the liquid shell
                            // against the host's own solid faces in this cell.
                            // The LIQUID path (not computeCover) is used so the
                            // water itself is not tessellated as a host.
                            BlockCover hostCov{};
                            bool const  hasHost = !(block.getTypeName() == "minecraft:water" || block.getTypeName() == "minecraft:lava");
                            if (hasHost && liquidKind != LiqKind::None) {
                                computeLiquidCover(pos, hostCov);
                            }
                            // Host cover clipping (NO nudge): liquid faces are
                            // clipped against the host's coplanar rects and never
                            // moved inward, avoiding seams against plain-liquid
                            // neighbours. Block-entity models (piston arms, chests,
                            // beds, cushions...) are handled by the depth-bias
                            // passes instead, not by cover clipping.
                            auto emitFace = [&](int s) {
                                ::BlockPos const q{pos.x + kSideOffset[s][0], pos.y + kSideOffset[s][1], pos.z + kSideOffset[s][2]};
                                // Keep the full liquid face: do NOT clip it
                                // against neighbour cover rectangles (that
                                // left saw-tooth slivers where a partial
                                // neighbour overlapped a liquid face). Only
                                // skip the face when the neighbour is the
                                // same liquid or a full opaque block.
                                // OUT-OF-BOUNDS: the face-cull pass below skips
                                // every neighbour outside the structure AABB,
                                // so a same-liquid neighbour there must NOT cull
                                // the boundary face either, or the two cells
                                // both drop the quad and leave a hole in the
                                // preview (e.g. (28,88,33)/(28,88,29) next to
                                // the maxX plane). The extended probe (cellAt)
                                // is only for geometry/flow, not for culling.
                                // The face is the exact cell boundary, so
                                // keeping it stays flush with the structure.
                                bool const inAabb = q.x >= minX && q.x <= maxX && q.y >= minY && q.y <= maxY
                                    && q.z >= minZ && q.z <= maxZ;
                                if (inAabb) {
                                    if (cellAt(q).kind == liquidKind) return;
                                    // Only the TOP face can be non-full (source
                                    // 8/9, flowing (8-depth)/9 sits below the
                                    // cell ceiling).  Side and bottom faces are
                                    // always flush with the cell boundary
                                    // (bottom face is the full cell floor), so
                                    // an opaque full block in that direction
                                    // fully hides them and still culls them.
                                    // The top face is culled ONLY by same liquid
                                    // directly above (vertical column); an
                                    // opaque block above never culls it, so
                                    // non-full liquid keeps its top face (issue
                                    // #4) regardless of neighbouring heights.
                                    if (s != 3 && isOpaqueCoverAt(q)) return;
                                }
                                // Vanilla texture assignment (verified against
                                // Bedrock in-game):
                                //  - top/bottom faces: FLOWING tile when the
                                //    liquid moves (horizontal flow, or a falling
                                //    column with a downward current); STILL tile
                                //    for a confined/source liquid with no flow.
                                //  - SIDE faces: per-face. FLOW when the cell is
                                //    dropping OR the face's lower corner height is
                                //    below 0.42 (the surface drop runs through ~0.5);
                                //    STILL otherwise. See "SIDE FACE TILE" below.
                                bool const selfFalling = (liquidDepth >= 8);
                                bool const topFlow = selfFalling || hasFlow;
                                // SIDE flow only for the vertical column itself:
                                //  - a falling cell whose cell BELOW is not solid
                                //    ground (i.e. air below: the stream is still
                                //    dropping, including the flat->vertical turn
                                //    at the lip), or a falling cell with more
                                //    liquid below it;
                                //  - NOT the landing cell (below is a solid
                                //    floor): Bedrock renders the landed sheet's
                                //    side edge with the STILL tile.
                                LiqCell const belowCell = cellAt(::BlockPos{pos.x, pos.y - 1, pos.z});
                                // The cell is "falling vertically" when there is no
                                // solid floor under it (air or more liquid below).
                                // This covers both the vertical column AND the
                                // flat->vertical turn at the lip, whose side shows
                                // the flowing tile streaming down. A landed sheet
                                // (solid floor below) keeps the STILL side tile.
                                bool const fallingDown = !(belowCell.kind == LiqKind::None && belowCell.solid);
                                // ============ SIDE FACE TILE: still vs flow (FINAL) ============
                                // Per-face, based on whether the face's OUTWARD NEIGHBOUR
                                // provides SIDE SUPPORT to the liquid surface (the same
                                // list+geometry rule as blockSupportsSurface / cellAt.solid):
                                //   * neighbour supports (a solid block, a button, ... ) -> STILL
                                //   * neighbour does NOT support (air, piston, piston arm, ...)
                                //     -> FLOW
                                // Verified in game (2026-12-25, the (28,88,32..38) water run):
                                //   z=32  W/E = polished_blackstone_button (supports) -> STILL
                                //   z=33  W   = piston_arm_collision (no support)       -> FLOW
                                //         E   = button (supports)                         -> STILL
                                //   z=34  W   = piston (no support)                      -> FLOW
                                //         E   = button (supports)                         -> STILL
                                //   z=35..37 W/E = button -> STILL
                                //   z=38  W/E = air (no support)                        -> FLOW
                                // -> matches the observed SFFSSSF on the -x face and "only 38"
                                //    on the +x face exactly.
                                // NOTE: this is NOT isOpaqueCoverAt (opaque full block). That
                                // was the v0.5.0-v6 mistake: buttons are opaque? no -> they were
                                // treated as "open" and turned flow. The support rule
                                // (cellAt(q).solid: list + geometry) correctly counts buttons
                                // as supporting and pistons / piston arm / air as NOT.
                                // REJECTED rules: sideFlow=fallingDown (v3), ||hasFlow (v2),
                                // low-corner < 0.42 (v7/v8), face drop > 0.25 (v7 test).
                                auto sideFlowFor = [&](int s) -> bool {
                                    if (s == 2 || s == 3) return false; // bottom/top not "side"
                                    ::BlockPos const qq{
                                        pos.x + kSideOffset[s][0], pos.y + kSideOffset[s][1], pos.z + kSideOffset[s][2]
                                    };
                                    // side support from the neighbour that side faces
                                    return !cellAt(qq).solid; // supports -> still ; not -> flow
                                };
                                // ============================================================
                                // BOTTOM face: flowing tile only when the cell
                                // below is NOT solid (dropping column or lip).
                                // A landed cell resting on solid ground -- even
                                // a waterfall's landing cell with depth >= 8 --
                                // shows the STILL tile on its underside. Using
                                // selfFalling here kept depth>=8 landing cells
                                // on FLOW despite the side faces already being still.
                                bool const bottomFlow = fallingDown;
                                bool const useFlow  = (s == 3) ? topFlow : (s == 2) ? bottomFlow : sideFlowFor(s);
                                int const variant     = fluidBase ? fluidBase + (useFlow ? 1 : 0) : 0;
                                bool const sideFace   = (s != 2 && s != 3);
                                bool const verticalIsU = (s == 0 || s == 1);
                                bool const flowTop    = (s == 3) && (variant == 2 || variant == 4);
                                // Top face: ONE quad for both still and flow
                                // tiles. Flow UVs rotate around the centre
                                // (1,1) of the 32x32 quad region; all 16
                                // directions stay inside that frame, so no
                                // periodic cuts or wrap are needed.
                                if (s == 3) {
                                    std::array<glm::vec3, 4> pp;
                                    std::array<glm::vec2, 4> uu;
                                    for (int k = 0; k < 4; ++k) {
                                        // facePoint(3, u, v) maps u,v in 0..1
                                        // onto the cell's xa..xb / za..zb.
                                        float const u = kFaceCorners[s][k][0] ? 1.0f : 0.0f;
                                        float const v = kFaceCorners[s][k][1] ? 1.0f : 0.0f;
                                        pp[static_cast<size_t>(k)] = facePoint(s, u, v);
                                        uu[static_cast<size_t>(k)] = flowTop
                                            ? tileUVRaw(variant, flowRot(u, v).x, flowRot(u, v).y)
                                            : tileUV(variant, u, v, false);
                                    }
                                    glm::vec3 const nn = glm::cross(pp[1] - pp[0], pp[2] - pp[0]);
                                    if (glm::dot(nn, nn) >= 1e-10f) {
                                        addQuad({pp[0], pp[1], pp[2], pp[3]}, {uu[0], uu[1], uu[2], uu[3]});
                                    }
                                    return;
                                }
                                std::array<glm::vec3, 4> p;
                                std::array<glm::vec2, 4> uv;
                                for (int k = 0; k < 4; ++k) {
                                    // facePoint(s, u, v) maps u,v in 0..1 onto the
                                    // cell bounds, so the parameters here are 0/1.
                                    float const u = kFaceCorners[s][k][0] ? 1.0f : 0.0f;
                                    float const v = kFaceCorners[s][k][1] ? 1.0f : 0.0f;
                                    p[static_cast<size_t>(k)] = facePoint(s, u, v);
                                    float tu = u, tv = v;
                                    if (sideFace) {
                                        // Texture U follows the face's horizontal
                                        // axis, texture V follows its vertical axis.
                                        float const horiz = verticalIsU ? v : u;
                                        float const vert  = verticalIsU ? u : v;
                                        float const hEdge = std::clamp(
                                            verticalIsU
                                                ? (s == 0 ? H[0] + (H[3] - H[0]) * v : H[1] + (H[2] - H[1]) * v)
                                                : (s == 4 ? H[0] + (H[1] - H[0]) * u : H[3] + (H[2] - H[3]) * u),
                                            0.0f, 1.0f
                                        );
                                        // Vanilla clips the side tile at the liquid
                                        // surface instead of compressing the whole
                                        // tile into a shorter wall: UV V tracks the
                                        // actual height (0..hEdge), so texel density
                                        // stays constant for partial-depth cells.
                                        // For a FLOWING side (falling column) the
                                        // atlas V must grow DOWNWARD: the tile V
                                        // grows along the flow direction, so map
                                        // the top of the wall to v=0 and the bottom
                                        // to v=hEdge. Earlier tv=vert put the tile's
                                        // downstream edge at the top -> the stream
                                        // appeared to drift UPWARD.
                                        tu = horiz;
                                        // ============ LIQUID SIDE UV (FINAL — DO NOT CHANGE) ============
                                        // Geometry (facePoint) already clamps the wall to the liquid
                                        // height: the wall is only hEdge tall (vert=0 = cell
                                        // bottom, vert=1 = cell top). UV is CLIPPED not scaled:
                                        // the visible band is hEdge tall in tile units (1 tile per
                                        // full cell), i.e. tv in [0,1] spans one 16px tile.
                                        //
                                        // ============ LIQUID SIDE UV (FINAL — DO NOT CHANGE) ============
                                        // Still AND flow use the SAME formula — the anchor must be
                                        // the CELL FLOOR (a fixed horizontal line), never the
                                        // water surface (corner heights differ -> sloped surface
                                        // -> a surface-anchored tile slides its texel rows).
                                        //   tv = 1 - vert * hEdge
                                        //   vert=0 (cell floor) -> tv = 1     = tile BOTTOM edge
                                        //   vert=1 (surface)    -> tv = 1-hEdge = top of the band
                                        //   => the tile's bottom edge sits on the floor; the
                                        //   visible band is the tile's [1-hEdge, 1].
                                        //   Still (16x16 tile): the 16x debug tile's arrow
                                        //   (drawn "up" in the PNG) displays UP on the wall =
                                        //   vanilla. Flow (16px CORE tile — terrain_texture marks
                                        //   flowing_water_grey "quad":1 but
                                        //   getTextureUVCoordinateSet returns 16px, and the 32px
                                        //   region is only for the rotated TOP face flowRot):
                                        //   same mapping, so the stream reads downward.
                                        //   Mirrors vanilla Java LiquidBlockRenderer, whose side
                                        //   quads use a FIXED full-sprite v range (getV(8+-..))
                                        //   and put the height only into the vertex y — v is
                                        //   never scaled by the fluid height.
                                        //   Rejected (do not use): vert*hEdge (arrow DOWN),
                                        //   (1-vert)*hEdge / hEdge-vert*hEdge (bottom row =
                                        //   hEdge varies per corner -> misaligned on sloped
                                        //   water), 1-hEdge+vert*hEdge (band at the water TOP).
                                        //   h=1 -> 1 - vert. tileUV(..., sideFace=true) must
                                        //   NOT multiply flow side uv by 2.
                                        // ============================================================
                                        tv = 1.0f - vert * hEdge;
                                    }
                                    uv[static_cast<size_t>(k)] = tileUV(variant, tu, tv, sideFace);
                                }
                                glm::vec3 const n = glm::cross(p[1] - p[0], p[2] - p[0]);
                                if (glm::dot(n, n) < 1e-10f) return;
                                // Waterlogged host cell (stairs/slab/trapdoor/...):
                                // the host's own solid geometry occupies part of this
                                // cell. Clip the liquid side face against the host's
                                // cover on the SAME cell boundary so the liquid only
                                // shows in the uncovered part: otherwise the liquid
                                // quad sits inside/coplanar with the solid face and
                                // depth-fights it (含水楼梯与水深度冲突).
                                // Host cover culling: the host block's solid
                                // faces in THIS cell. computeCover() stores
                                // side s rects on the cell boundary of side s,
                                // measured in the SAME sideAxes coordinate
                                // system as our liquid faceParameter (u,v):
                                //   side 0/1: u=y, v=z      -> face coords
                                //   side 2/3: u=x, v=z      -> face coords
                                //   side 4/5: u=x, v=y      -> face coords
                                // A liquid face on side s is a quad living on the
                                // cell boundary of side s. A host rect also on
                                // boundary s (hostCov.sides[s]) lies in the SAME
                                // plane -> the host solid face is coplanar with the
                                // liquid face there and must be removed (this is
                                // exactly what rendered the waterlogged stairs'
                                // top water face on top of the stair's solid top
                                // face). A host rect on a DIFFERENT boundary
                                // (hostCov.sides[s^1] etc.) is perpendicular to
                                // the liquid face and does NOT occlude it.
                                // So: clip the liquid face against
                                // hostCov.sides[s].rects only, in the rect's own
                                // cell-local coordinate system (the liquid shell
                                // is the exact cell boundary, no inset).
                                // No nudge here: the host cover is authoritative,
                                // and a host that yields no rects simply leaves
                                // the face unclipped (full quad at the boundary).
                                std::vector<FaceRect> rel;
                                if (hasHost && hostCov.type) {
                                    for (auto const& r : hostCov.sides[s].rects) {
                                        FaceRect q;
                                        q.u0 = std::clamp(r.u0, 0.0f, 1.0f);
                                        q.u1 = std::clamp(r.u1, 0.0f, 1.0f);
                                        q.v0 = std::clamp(r.v0, 0.0f, 1.0f);
                                        q.v1 = std::clamp(r.v1, 0.0f, 1.0f);
                                        if (q.u1 - q.u0 < 1e-4f || q.v1 - q.v0 < 1e-4f) continue;
                                        rel.push_back(q);
                                    }
                                }
                                if (!rel.empty()) {
                                    // facePoint(s, u, v) maps u,v in 0..1 to the
                                    // cell bounds, so the parameter domain is 0..1.
                                    std::vector<float> us{0.0f, 1.0f}, vs{0.0f, 1.0f};
                                    for (auto const& r : rel) {
                                        us.push_back(std::clamp(r.u0, 0.0f, 1.0f));
                                        us.push_back(std::clamp(r.u1, 0.0f, 1.0f));
                                        vs.push_back(std::clamp(r.v0, 0.0f, 1.0f));
                                        vs.push_back(std::clamp(r.v1, 0.0f, 1.0f));
                                    }
                                    auto su = [](std::vector<float>& v) {
                                        std::sort(v.begin(), v.end());
                                        std::vector<float> o;
                                        for (float f : v) if (o.empty() || f - o.back() > 1e-5f) o.push_back(f);
                                        v.swap(o);
                                    };
                                    su(us);
                                    su(vs);
                                    auto covered = [&](float cu, float cv) {
                                        for (auto const& r : rel)
                                            if (cu > r.u0 - 1e-4f && cu < r.u1 + 1e-4f && cv > r.v0 - 1e-4f && cv < r.v1 + 1e-4f) return true;
                                        return false;
                                    };
                                    auto emitSub = [&](float a0, float a1, float b0, float b1) {
                                        if (a1 - a0 < 1e-5f || b1 - b0 < 1e-5f) return;
                                        std::array<glm::vec3, 4> sp;
                                        std::array<glm::vec2, 4> suv;
                                        for (int k = 0; k < 4; ++k) {
                                            float const u = kFaceCorners[s][k][0] ? a1 : a0;
                                            float const v = kFaceCorners[s][k][1] ? b1 : b0;
                                            sp[static_cast<size_t>(k)] = facePoint(s, u, v);
                                            float tu = u, tv = v;
                                            if (sideFace) {
                                                float const horiz = verticalIsU ? v : u;
                                                float const vert  = verticalIsU ? u : v;
                                                float const hEdge = std::clamp(
                                                    verticalIsU
                                                        ? (s == 0 ? H[0] + (H[3] - H[0]) * v : H[1] + (H[2] - H[1]) * v)
                                                        : (s == 4 ? H[0] + (H[1] - H[0]) * u : H[3] + (H[2] - H[3]) * u),
                                                    0.0f, 1.0f
                                                );
                                                tu = horiz;
                                                // Same side-UV mapping as the full face (see
                                                // the "LIQUID SIDE UV (FINAL)" note above):
                                                // tv = 1 - vert * hEdge for still AND flow.
                                                tv = 1.0f - vert * hEdge;
                                            }
                                            suv[static_cast<size_t>(k)] = tileUV(variant, tu, tv, sideFace);
                                        }
                                        glm::vec3 nn = glm::cross(sp[1] - sp[0], sp[2] - sp[0]);
                                        if (glm::dot(nn, nn) < 1e-10f) return;
                                        addQuad({sp[0], sp[1], sp[2], sp[3]}, {suv[0], suv[1], suv[2], suv[3]});
                                    };
                                    for (size_t i = 0; i + 1 < us.size(); ++i) {
                                        for (size_t j = 0; j + 1 < vs.size(); ++j) {
                                            float const a0 = us[i], a1 = us[i + 1];
                                            float const b0 = vs[j], b1 = vs[j + 1];
                                            if (a1 - a0 < 1e-5f || b1 - b0 < 1e-5f) continue;
                                            if (covered((a0 + a1) * 0.5f, (b0 + b1) * 0.5f)) continue;
                                            emitSub(a0, a1, b0, b1);
                                        }
                                    }
                                    return;
                                }
                                addQuad({p[0], p[1], p[2], p[3]}, {uv[0], uv[1], uv[2], uv[3]});
                            };
                            // Lava is an opaque (non see-through) block, yet its
                            // default liquid mesh used the opaque layer, so any
                            // block neighbour's alpha-tested face (leaves, torch,
                            // ...) could bleed through it. Keep water on its
                            // double-sided blend layer and give lava a layered
                            // draw: opaque pass for depth, then the same liquid
                            // geometry blended with alpha blending so partial
                            // neighbours composite on top of it.
                            // ===== 0.5.1 detailed liquid diagnostic =====
                            // Per liquid cell that is actually built: everything the
                            // side/flow decision depends on, so any remaining fluid bug
                            // can be traced from the log without adding probes again.
                            // (capped so a huge structure cannot flood the log)
                            {
                                static std::atomic<int> gLiqDbg{0};
                                if (verboseLogging() && ::structfix::preview::diagLogCapped(gLiqDbg, 120)) {
                                    auto const nameOf = [&](int dx, int dy, int dz) -> std::string {
                                        try {
                                            ::BlockPos const np2{pos.x + dx, pos.y + dy, pos.z + dz};
                                            return std::string(region->getBlock(np2).getTypeName());
                                        } catch (...) { return "?"; }
                                    };
                                    auto nbShort = [&](int dx, int dz) -> std::string {
                                        try {
                                            ::BlockPos const np2{pos.x + dx, pos.y, pos.z + dz};
                                            LiqCell const c = cellAt(np2);
                                            return fmt::format("{}{}{}",
                                                c.kind == LiqKind::Water ? "W" : c.kind == LiqKind::Lava ? "L" : ".",
                                                c.solid ? "S" : "-", c.depth);
                                        } catch (...) { return "?"; }
                                    };
                                    // Recompute the side decision here (sideFlowFor is local to
                                    // emitFace): flow <=> the face's outward neighbour does not
                                    // provide side support.
                                    auto sideFlowAt = [&](int s) -> bool {
                                        ::BlockPos const qq{
                                            pos.x + kSideOffset[s][0], pos.y + kSideOffset[s][1], pos.z + kSideOffset[s][2]
                                        };
                                        return !cellAt(qq).solid;
                                    };
                                    LiqCell const belowC = cellAt(::BlockPos{pos.x, pos.y - 1, pos.z});
                                    bool const fDown = !(belowC.kind == LiqKind::None && belowC.solid);
                                    bool const wF = sideFlowAt(0), eF = sideFlowAt(1);
                                    bool const nF = sideFlowAt(4), sF = sideFlowAt(5);
                                    logLine(fmt::format(
                                        "liqcell ({},{},{}) name={} kind={} depth={} selfFalling={} hasFlow={} "
                                        "belowSolid={} fallingDown={} H=({:.3f},{:.3f},{:.3f},{:.3f}) "
                                        "sides[W={}/{} E={}/{} N={}/{} S={}/{}] "
                                        "nbW={} nbE={} nbN={} nbS={} nbU={} nbD={} "
                                        "nbNames[W={} E={} N={} S={}]",
                                        pos.x, pos.y, pos.z, block.getTypeName(), static_cast<int>(liquidKind), liquidDepth,
                                        selfFalling, hasFlow, belowC.solid, fDown,
                                        H[0], H[1], H[2], H[3],
                                        wF ? "flow" : "still", nameOf(-1, 0, 0),
                                        eF ? "flow" : "still", nameOf(1, 0, 0),
                                        nF ? "flow" : "still", nameOf(0, 0, -1),
                                        sF ? "flow" : "still", nameOf(0, 0, 1),
                                        nbShort(-1, 0), nbShort(1, 0), nbShort(0, -1), nbShort(0, 1),
                                        nbShort(0, 1), nbShort(0, -1),
                                        nameOf(-1, 0, 0), nameOf(1, 0, 0), nameOf(0, 0, -1), nameOf(0, 0, 1)
                                    ));
                                }
                            }
                            for (int s = 0; s < 6; ++s) emitFace(s);
                            auto& en = *data.mFieldEnabled;
                            en.fill(false);
                            en[0] = en[1] = en[4] = en[5] = true;
                        } else {
                            tess->tessellateInWorld(batch, block, pos, false);
                        }
                        shapeSet = false;
                        current  = was;
                        size_t const to = poss.size();
                        if (to < from + 4) return;
                        if (cols.size() < to) cols.resize(to, 0xffffffffu);

                        auto& normals  = *data.mNormals;
                        auto& tangents = *data.mTangents;
                        auto& bones    = *data.mBoneId0s;
                        auto& pbr      = *data.mPBRTextureIndices;
                        auto& mers     = *data.mMERS;
                        auto& geo      = *data.mGeoType;
                        auto& uv0      = *data.mTextureUVs[0];
                        auto& uv1      = *data.mTextureUVs[1];
                        auto& uv2      = *data.mTextureUVs[2];
                        bool const hasNormals  = normals.size() == to;
                        bool const hasTangents = tangents.size() == to;
                        bool const hasColors   = cols.size() == to;
                        bool const hasBones    = bones.size() == to;
                        bool const hasPBR      = pbr.size() == to;
                        bool const hasMERS     = mers.size() == to;
                        bool const hasGeo      = geo.size() == to;
                        bool const hasUV0      = uv0.size() == to;
                        bool const hasUV1      = uv1.size() == to;
                        bool const hasUV2      = uv2.size() == to;

                        // Replaces quad q with the kept sub-rectangles of its
                        // face, interpolating every per-vertex stream. Extra
                        // rectangles are appended after `to` (not reprocessed).
                        auto splitPartial = [&](size_t q, std::vector<SubRect> const& kept, int side, ::BlockPos const& cellPos) {
                            std::array<glm::vec3, 4> op{};
                            for (int k = 0; k < 4; ++k) op[k] = poss[q + k];
                            glm::vec3 const e1     = op[1] - op[0];
                            glm::vec3 const e2     = op[3] - op[0];
                            float const     e1len  = glm::dot(e1, e1);
                            float const     e2len  = glm::dot(e2, e2);
                            if (e1len < 1e-8f || e2len < 1e-8f) return;
                            auto cap4 = [&](auto const& v) {
                                using V = std::decay_t<decltype(v)>;
                                using E = typename V::value_type;
                                std::array<E, 4> a;
                                for (int k = 0; k < 4; ++k) a[static_cast<size_t>(k)] = v[q + static_cast<size_t>(k)];
                                return a;
                            };
                            std::array<glm::vec4, 4> oN{}, oT{};
                            std::array<unsigned, 4>  oC{}, oM{};
                            std::array<ushort, 4>    oB{}, oP{};
                            std::array<glm::vec2, 4> oU0{}, oU1{}, oU2{};
                            std::array<uchar, 4>     oG{};
                            if (hasNormals) oN = cap4(normals);
                            if (hasTangents) oT = cap4(tangents);
                            if (hasColors) oC = cap4(cols);
                            if (hasBones) oB = cap4(bones);
                            if (hasPBR) oP = cap4(pbr);
                            if (hasMERS) oM = cap4(mers);
                            if (hasGeo) oG = cap4(geo);
                            if (hasUV0) oU0 = cap4(uv0);
                            if (hasUV1) oU1 = cap4(uv1);
                            if (hasUV2) oU2 = cap4(uv2);

                            int axis, ua, va;
                            sideAxes(side, axis, ua, va);
                            int const cell[3]{cellPos.x, cellPos.y, cellPos.z};
                            float const plane = static_cast<float>(cell[axis] + (side % 2 ? 1 : 0));
                            auto cornerPos    = [&](float u, float v) {
                                float cc[3];
                                cc[axis] = plane;
                                cc[ua]   = static_cast<float>(cell[ua]) + u;
                                cc[va]   = static_cast<float>(cell[va]) + v;
                                return glm::vec3{cc[0], cc[1], cc[2]};
                            };
                            auto uvOf = [&](glm::vec3 const& p) {
                                float cc[3]{p.x, p.y, p.z};
                                return glm::vec2{cc[ua] - static_cast<float>(cell[ua]), cc[va] - static_cast<float>(cell[va])};
                            };
                            auto paramOf = [&](glm::vec3 const& p, float& s, float& t) {
                                glm::vec3 const d = p - op[0];
                                s                 = std::clamp(glm::dot(d, e1) / e1len, 0.0f, 1.0f);
                                t                 = std::clamp(glm::dot(d, e2) / e2len, 0.0f, 1.0f);
                            };
                            std::array<glm::vec2, 4> ouv{};
                            for (int k = 0; k < 4; ++k) ouv[static_cast<size_t>(k)] = uvOf(op[k]);
                            float area = 0.0f;
                            for (int k = 0; k < 4; ++k) {
                                auto const& a = ouv[static_cast<size_t>(k)];
                                auto const& b = ouv[static_cast<size_t>((k + 1) % 4)];
                                area += a.x * b.y - b.x * a.y;
                            }
                            bool const flipWinding = area < 0.0f;

                            auto bilinear = [](auto const& a, float s, float t) {
                                float const w0 = (1.0f - s) * (1.0f - t);
                                float const w1 = s * (1.0f - t);
                                float const w2 = s * t;
                                float const w3 = (1.0f - s) * t;
                                return a[0] * w0 + a[1] * w1 + a[2] * w2 + a[3] * w3;
                            };
                            auto bilinearColor = [](std::array<unsigned, 4> const& a, float s, float t) -> unsigned {
                                float const w0 = (1.0f - s) * (1.0f - t);
                                float const w1 = s * (1.0f - t);
                                float const w2 = s * t;
                                float const w3 = (1.0f - s) * t;
                                auto        ch = [&](int sh) -> unsigned {
                                    float const v = ((a[0] >> sh) & 255) * w0 + ((a[1] >> sh) & 255) * w1 + ((a[2] >> sh) & 255) * w2
                                        + ((a[3] >> sh) & 255) * w3;
                                    return static_cast<unsigned>(std::lround(std::clamp(v, 0.0f, 255.0f))) << sh;
                                };
                                return ch(0) | ch(8) | ch(16) | ch(24);
                            };

                            for (size_t ki = 0; ki < kept.size(); ++ki) {
                                auto const& r = kept[ki];
                                std::array<glm::vec2, 4> corners{
                                    glm::vec2{r.u0, r.v0}, glm::vec2{r.u1, r.v0}, glm::vec2{r.u1, r.v1}, glm::vec2{r.u0, r.v1}
                                };
                                if (flipWinding) std::swap(corners[1], corners[3]);
                                size_t base;
                                if (ki == 0) {
                                    base = q;
                                } else {
                                    base = poss.size();
                                    poss.resize(base + 4);
                                    if (hasNormals) normals.resize(base + 4);
                                    if (hasTangents) tangents.resize(base + 4);
                                    if (hasColors) cols.resize(base + 4);
                                    if (hasBones) bones.resize(base + 4);
                                    if (hasPBR) pbr.resize(base + 4);
                                    if (hasMERS) mers.resize(base + 4);
                                    if (hasGeo) geo.resize(base + 4);
                                    if (hasUV0) uv0.resize(base + 4);
                                    if (hasUV1) uv1.resize(base + 4);
                                    if (hasUV2) uv2.resize(base + 4);
                                }
                                for (size_t c = 0; c < 4; ++c) {
                                    glm::vec3 const pc = cornerPos(corners[c].x, corners[c].y);
                                    float           s, t;
                                    paramOf(pc, s, t);
                                    poss[base + c] = pc;
                                    if (hasNormals) normals[base + c] = bilinear(oN, s, t);
                                    if (hasTangents) tangents[base + c] = bilinear(oT, s, t);
                                    if (hasColors) cols[base + c] = bilinearColor(oC, s, t);
                                    if (hasUV0) uv0[base + c] = bilinear(oU0, s, t);
                                    if (hasUV1) uv1[base + c] = bilinear(oU1, s, t);
                                    if (hasUV2) uv2[base + c] = bilinear(oU2, s, t);
                                    if (hasBones) bones[base + c] = oB[0];
                                    if (hasPBR) pbr[base + c] = oP[0];
                                    if (hasMERS) mers[base + c] = oM[0];
                                    if (hasGeo) geo[base + c] = oG[0];
                                }
                            }
                        };

                        // Per-vertex ambient occlusion (vanilla "smooth
                        // lighting"), applied BEFORE face culling and partial
                        // splitting so split children inherit the AO gradient
                        // through the existing bilinear colour interpolation.
                        // Vanilla rules (Java AoCalculator semantics):
                        //  - curve 1.0/0.8/0.6/0.5 over side+side+corner
                        //    queries in the layer the face points into; two
                        //    occluded sides -> darkest regardless of corner;
                        //  - only opaque FULL cubes cast occlusion: slabs,
                        //    stairs, fences etc. RECEIVE AO but never darken
                        //    their neighbours (fastFull is exactly the
                        //    mIsOpaqueFullBlock fast path of the cover cache);
                        //  - see-through blocks (glass, leaves) never occlude.
                        // Faces take two paths: quads lying on a cell boundary
                        // plane (side >= 0) sample the straight neighbour
                        // layer; mid-cell planes (slab tops, stair backs, ...)
                        // sample the layer along their dominant normal axis --
                        // where vanilla takes the face's neighbour light from.
                        // Cells outside the AABB are empty.  Occluder queries
                        // reuse the cover cache: a full-cube neighbour costs
                        // one hash lookup (mIsOpaqueFullBlock early-outs the
                        // tessellation), so the extra diagonal queries stay
                        // cheap.
                        auto aoOcc = [&](int x, int y, int z) -> bool {
                            if (x < minX || x > maxX || y < minY || y > maxY || z < minZ || z > maxZ) return false;
                            ::BlockPos const bp{x, y, z};
                            ::Block const&   b = region->getBlock(bp);
                            if (b.isAir()) return false;
                            if (!mbHiddenCells.empty()
                                && mbHiddenCells.count(::structfix::preview::packPosKeyXor(bp.x, bp.y, bp.z))) {
                                return false;
                            }
                            if (liquidKindOf(b) != LiqKind::None) return false;
                            BlockCover const& cov = coverFor(bp);
                            return cov.fastFull;
                        };
                        constexpr float kAoCurve[4]{1.0f, 0.8f, 0.6f, 0.5f};
                        // Core bake: `base` = the cell layer the face points
                        // into (its ua/va components equal the face cell's, so
                        // in-plane vertex coordinates are shared); (ua, va) =
                        // the two in-plane axes; vertex corner direction from
                        // its in-cell (u, v), u > 0.5 -> +1.
                        auto aoBake = [&](std::vector<glm::vec3> const& ps, std::vector<unsigned>& cs, size_t q, glm::vec3 const& n, int const* base, int ua, int va) {
                            float const factor = faceBrightnessFactor(n);
                            for (size_t k = 0; k < 4; ++k) {
                                glm::vec3 const& p = ps[q + k];
                                float const      u = (ua == 0 ? p.x : ua == 1 ? p.y : p.z) - static_cast<float>(base[ua]);
                                float const      v = (va == 0 ? p.x : va == 1 ? p.y : p.z) - static_cast<float>(base[va]);
                                int const        du = u > 0.5f ? 1 : -1;
                                int const        dv = v > 0.5f ? 1 : -1;
                                int        e1[3]{base[0], base[1], base[2]};
                                e1[ua] += du;
                                int        e2[3]{base[0], base[1], base[2]};
                                e2[va] += dv;
                                int        ec[3]{base[0], base[1], base[2]};
                                ec[ua] += du;
                                ec[va] += dv;
                                bool const s1  = aoOcc(e1[0], e1[1], e1[2]);
                                bool const s2  = aoOcc(e2[0], e2[1], e2[2]);
                                int const  lvl = (s1 && s2) ? 3 : (s1 ? 1 : 0) + (s2 ? 1 : 0) + (aoOcc(ec[0], ec[1], ec[2]) ? 1 : 0);
                                float const f  = factor * kAoCurve[lvl];
                                auto&       c  = cs[q + k];
                                auto        channel = [&](int shift) {
                                    return static_cast<unsigned>(std::lround(((c >> shift) & 255u) * f)) << shift;
                                };
                                c = channel(0) | channel(8) | channel(16) | (c & 0xff000000u);
                            }
                        };
                        auto quadNormal = [&](std::vector<glm::vec3> const& ps, size_t q) {
                            glm::vec3 n = glm::cross(ps[q + 1] - ps[q], ps[q + 2] - ps[q]);
                            if (glm::dot(n, n) < 1e-10f) n = glm::cross(ps[q + 2] - ps[q], ps[q + 3] - ps[q]);
                            float const len = glm::length(n);
                            return len > 1e-6f ? n / len : glm::vec3{0.0f};
                        };

                        // Model-gated AO receiving: torches, cross plants and
                        // the flat redstone components never take AO (see
                        // aoNoReceiveName); everything else still does.
                        bool const aoSkip =
                            aoNoReceiveName(region->getBlock(pos).getTypeName());
                        for (size_t q = from; q + 4 <= to; q += 4) {
                            // Hand-built liquid faces are already shaded,
                            // culled and inset by 0.001; do not process them here.
                            if (liquidKind != LiqKind::None) continue;
                            bool  shaded = false;
                            int   side = -1;
                            float qu0 = 0, qv0 = 0, qu1 = 0, qv1 = 0;
                            for (int s = 0; s < 6; ++s) {
                                if (isAxisRect(poss, q, pos.x, pos.y, pos.z, s, qu0, qv0, qu1, qv1)) {
                                    side = s;
                                    break;
                                }
                            }
                            if (::structfix::max_preview::smoothLight() && !aoSkip) {
                                glm::vec3 const n = quadNormal(poss, q);
                                if (side >= 0) {
                                    // Boundary-plane face: sample the straight
                                    // neighbour layer, in-plane axes from side.
                                    int const   base[3]{
                                        pos.x + kSideOffset[side][0], pos.y + kSideOffset[side][1], pos.z + kSideOffset[side][2]
                                    };
                                    int axis, ua, va;
                                    sideAxes(side, axis, ua, va);
                                    aoBake(poss, cols, q, n, base, ua, va);
                                    shaded = true;
                                } else if (std::abs(n.x) > 0.9f || std::abs(n.y) > 0.9f || std::abs(n.z) > 0.9f) {
                                    // Mid-cell plane (slab tops, stair backs,
                                    // ...): sample the layer along the dominant
                                    // normal axis so partial blocks receive AO
                                    // too, where vanilla takes the face's
                                    // neighbour light from.
                                    int const   ax = std::abs(n.x) > 0.9f ? 0 : std::abs(n.y) > 0.9f ? 1 : 2;
                                    float const nv = ax == 0 ? n.x : ax == 1 ? n.y : n.z;
                                    int         base[3]{pos.x, pos.y, pos.z};
                                    base[ax] += nv > 0.0f ? 1 : -1;
                                    int ua = -1, va = -1;
                                    for (int a = 0; a < 3; ++a) {
                                        if (a == ax) continue;
                                        if (ua < 0) ua = a;
                                        else va = a;
                                    }
                                    aoBake(poss, cols, q, n, base, ua, va);
                                    shaded = true;
                                }
                            }
                            if (!shaded) shadeQuad(poss, cols, q);
                            if (side < 0) continue;
                            int const nx = pos.x + kSideOffset[side][0];
                            int const ny = pos.y + kSideOffset[side][1];
                            int const nz = pos.z + kSideOffset[side][2];
                            if (nx < minX || nx > maxX || ny < minY || ny > maxY || nz < minZ || nz > maxZ) continue;
                            ::BlockPos      nbPos{nx, ny, nz};
                            ::Block const&  nb = region->getBlock(nbPos);
                            if (nb.isAir()) continue;
                            // a cell hidden from the static mesh
                            // (covered by a proxy moving block) must NOT occlude
                            // the neighbour's face: the real block there is not
                            // drawn, so its "culling" of the neighbour used to
                            // leave a hole when the block visually moved away
                            // ("夹的面仍被剔除").  Skip the occlusion for hidden
                            // neighbours (mirrors OptiPiston's FaceOcclusionHook).
                            if (!mbHiddenCells.empty()
                                && mbHiddenCells.count(::structfix::preview::packPosKeyXor(nbPos.x, nbPos.y, nbPos.z))) {
                                continue;
                            }

                            // A liquid neighbour must not cull or clip the face of
                            // another block: keep the block face complete and let
                            // the liquid cover it, so no saw-tooth slivers appear
                            // where a liquid side meets a partial neighbour.
                            // EXCEPTION: this block is see-through (glass etc.) and
                            // the neighbour is liquid: the liquid cell emits its own
                            // side face on the very same plane, and two coplanar
                            // translucent quads z-fight (the darkened triangle seen
                            // at the water/glass boundary). Drop the see-through
                            // block's face there and let the liquid face show.
                            if (liquidKindOf(nb) != LiqKind::None) continue;
                            BlockCover const& cov = coverFor(nbPos);
                            // Rule set:
                            //  - an opaque neighbor hides this face (any layer);
                            //  - a see-through neighbor only hides a face of the
                            //    SAME block type (glass against glass, water
                            //    against water, ...); two different see-through
                            //    blocks keep both faces;
                            //  - an opaque face next to a transparent block
                            //    stays (you see it through the glass).
                            bool const sameType = cov.type == &type;
                            bool const occludes = !cov.seeThrough || sameType;
                            if (!occludes) continue;
                            auto const& face = cov.sides[side ^ 1];
                            if (face.rects.empty()) continue;
                            if (face.full) {
                                for (size_t k = 1; k < 4; ++k) poss[q + k] = poss[q];
                                ++culledFaces;
                                continue;
                            }

                            // Subtract the neighbor's covered rectangles from
                            // this quad's rectangle on a shared 2D grid.
                            std::vector<float> us{qu0, qu1};
                            std::vector<float> vs{qv0, qv1};
                            bool               anyOverlap = false;
                            for (auto const& r : face.rects) {
                                float const x0 = std::max(qu0, r.u0);
                                float const x1 = std::min(qu1, r.u1);
                                float const y0 = std::max(qv0, r.v0);
                                float const y1 = std::min(qv1, r.v1);
                                if (x1 - x0 < 1e-4f || y1 - y0 < 1e-4f) continue;
                                anyOverlap = true;
                                us.push_back(x0);
                                us.push_back(x1);
                                vs.push_back(y0);
                                vs.push_back(y1);
                            }
                            if (!anyOverlap) continue;
                            auto sortUnique = [](std::vector<float>& v) {
                                std::sort(v.begin(), v.end());
                                std::vector<float> out;
                                out.reserve(v.size());
                                for (float f : v) {
                                    if (out.empty() || f - out.back() > 1e-4f) out.push_back(f);
                                }
                                v.swap(out);
                            };
                            sortUnique(us);
                            sortUnique(vs);
                            std::vector<SubRect> kept;
                            for (size_t i = 0; i + 1 < us.size(); ++i) {
                                for (size_t j = 0; j + 1 < vs.size(); ++j) {
                                    float const a0 = us[i], a1 = us[i + 1];
                                    float const b0 = vs[j], b1 = vs[j + 1];
                                    if (a1 - a0 < 1e-4f || b1 - b0 < 1e-4f) continue;
                                    float const cu = (a0 + a1) * 0.5f;
                                    float const cv = (b0 + b1) * 0.5f;
                                    bool        covered = false;
                                    for (auto const& r : face.rects) {
                                        if (cu > r.u0 - 1e-4f && cu < r.u1 + 1e-4f && cv > r.v0 - 1e-4f && cv < r.v1 + 1e-4f) {
                                            covered = true;
                                            break;
                                        }
                                    }
                                    if (!covered) kept.push_back(SubRect{a0, b0, a1, b1});
                                }
                            }
                            if (kept.empty()) {
                                for (size_t k = 1; k < 4; ++k) poss[q + k] = poss[q];
                                ++culledFaces;
                                continue;
                            }
                            bool const unchanged = kept.size() == 1 && std::abs(kept[0].u0 - qu0) < 1e-3f
                                && std::abs(kept[0].v0 - qv0) < 1e-3f && std::abs(kept[0].u1 - qu1) < 1e-3f
                                && std::abs(kept[0].v1 - qv1) < 1e-3f;
                            if (unchanged) continue;
                            size_t const before = poss.size();
                            splitPartial(q, kept, side, pos);
                            if (poss.size() != before) {
                                ++partialFaces;
                                addedQuads += kept.size() - 1;
                            }
                        }
                        // Post-pass: collapse duplicate coplanar quads (rails emit
                        // the same flat sprite twice). Runs over every surviving
                        // quad of this visit, including non-axis-aligned ones
                        // (they `continue`d before the culling code).
                        {
                            auto& sq = g_seenQuads;
                            for (size_t qd = from; qd + 4 <= to; qd += 4) {
                                glm::vec3 const& p0 = poss[qd];
                                glm::vec3 const& p1 = poss[qd + 1];
                                glm::vec3 const& p2 = poss[qd + 2];
                                glm::vec3 const& p3 = poss[qd + 3];
                                float const      ar = glm::length(glm::cross(p2 - p0, p3 - p0));
                                float const      ar1 = glm::length(glm::cross(p1 - p0, p2 - p0));
                                if (ar1 < 1e-10f && ar < 1e-10f) continue; // collapsed/degenerate
                                std::array<std::array<int, 3>, 4> key{};
                                for (int k = 0; k < 4; ++k) {
                                    key[static_cast<size_t>(k)] = {
                                        static_cast<int>(std::lround(poss[qd + static_cast<size_t>(k)].x * 4096.0f)),
                                        static_cast<int>(std::lround(poss[qd + static_cast<size_t>(k)].y * 4096.0f)),
                                        static_cast<int>(std::lround(poss[qd + static_cast<size_t>(k)].z * 4096.0f)),
                                    };
                                }
                                std::sort(key.begin(), key.end());
                                if (!sq.insert(key).second) {
                                    // Duplicate quad (rails are emitted twice, one per
                                    // side). Do NOT collapse it: the pair is actually
                                    // the front+back of a double-sided plane, and a
                                    // single remaining winding is back-face culled in
                                    // the blend layer. Separate the duplicate from its
                                    // twin by a hair along its normal so both sides
                                    // stay visible without z-fighting.
                                    glm::vec3 n2 = glm::cross(p1 - p0, p2 - p0);
                                    if (glm::dot(n2, n2) < 1e-12f) n2 = glm::cross(p2 - p0, p3 - p0);
                                    float const ln = glm::length(n2);
                                    if (ln > 1e-7f) {
                                        glm::vec3 const off = n2 / ln * 0.0008f;
                                        for (size_t k = 0; k < 4; ++k) poss[qd + k] += off;
                                    }
                                }
                            }
                        }
                    };
                    visit(own, nullptr);
                    for (int layer = 0; layer < static_cast<int>(::BlockRenderLayer::RenderlayerCount); ++layer) {
                        if ((extra >> layer & 1) && layer != static_cast<int>(own)) visit(static_cast<::BlockRenderLayer>(layer), nullptr);
                    }
                    // Waterlogged blocks (slabs, stairs, trapdoors, ...): the
                    // cell is not a liquid block itself but holds liquid in the
                    // real world / preview region. Vanilla draws that liquid
                    // with the liquid tessellator on the liquid's own layer.
                    {
                        auto const& bname = block.getTypeName();
                        if (bname != "minecraft:water" && bname != "minecraft:lava") {
                            ::Block const& lb = region->getLiquidBlock(pos);
                            if (!lb.isAir() && &lb != &block) {
                                auto const& lname = lb.getTypeName();
                                if (lname == "minecraft:water" || lname == "minecraft:lava") {
                                    auto const& ltype  = lb.getBlockType();
                                    auto        llayer = ltype.getRenderLayer(lb, *region, pos);
                                    visit(llayer, &lb);
                                }
                            }
                        }
                    }
                }
            }
            } // end for y (chunk-local)
            extractChunkLayers(ck.layers);
            ck.nonAir       = nonAir - bNonAir;
            ck.skipped      = skipped - bSkipped;
            ck.culledFaces  = culledFaces - bCulled;
            ck.partialFaces = partialFaces - bPartial;
            ck.addedQuads   = addedQuads - bAdded;
            ck.valid        = true;
        } // chunk loop
        // ---- out-of-AABB halves / bases that belong to the structure -----------------
        batches.clear();
        chunkCells = static_cast<size_t>(maxX - minX + 3) * static_cast<size_t>(maxY - minY + 3)
            * static_cast<size_t>(maxZ - minZ + 3);
        // 1) A piston arm reaching one cell into the structure has its PistonBlockActor
        //    on the BASE cell outside the AABB -> draw that base block here so the arm's
        //    4x4 alpha=0 shaft-back hole is covered.
        // 2) A two-cell door with one half inside the AABB must be drawn whole: draw its
        //    outside half here as well (DoorBlock has no BlockActor, so the BE pass
        //    cannot cover it). getSecondPart points from the outside half to the inside
        //    half for both upper and lower door halves.
        {
            ::BlockPos const coreLo{minX, minY, minZ};
            ::BlockPos const coreHi{maxX, maxY, maxZ};
            // Only the one-cell shell outside the AABB can be part of such a block.
            for (int oy = minY - 1; oy <= maxY + 1; ++oy) {
                for (int oz = minZ - 1; oz <= maxZ + 1; ++oz) {
                    for (int ox = minX - 1; ox <= maxX + 1; ++ox) {
                        if (inCellBox(::BlockPos{ox, oy, oz}, coreLo, coreHi)) continue;
                        ::BlockPos const bp{ox, oy, oz};
                        ::Block const&   blk = region->getBlock(bp);
                        auto const&      bt  = blk.getBlockType();
                        bool             belongs = outsidePistonArmReachesIn(*region, bp, blk, coreLo, coreHi);
                        if (!belongs && isDoorBlockName(blk.getTypeName())) {
                            ::BlockPos other{};
                            if (bt.getSecondPart(*region, bp, other) && inCellBox(other, coreLo, coreHi)) belongs = true;
                        }
                        if (!belongs) continue;
                        auto const layer = bt.getRenderLayer(blk, *region, bp);
                        auto&      batch = getBatch(layer);
                        auto&      data  = static_cast<::mce::MeshData&>(batch.mMeshData);
                        auto&      tposs = *data.mPositions;
                        size_t const from0 = tposs.size();
                        static_cast<bool&>(batch.mApplyTransform) = false;
                        tess->tessellateInWorld(batch, blk, bp, false);
                        size_t const to0 = tposs.size();
                        if (to0 <= from0) continue;
                        auto& oc = *data.mColors;
                        if (oc.size() < to0) oc.resize(to0, 0xffffffffu);
                        // v15.12: the out-of-AABB halves / bases drawn here to keep
                        // multi-cell blocks whole must get the same fixed preview face
                        // shading as every in-structure block; otherwise they were
                        // rendered with raw (unshaded) vertex colours.
                        for (size_t q = from0; q + 4 <= to0; q += 4) shadeQuad(tposs, oc, q);
                    }
                }
            }
        }
        extractChunkLayers(g_chunkCache.shell);
        g_chunkCache.valid = true;
    } catch (std::exception const& e) {
        g_chunkCache.valid = false;
        logLine(fmt::format("tessellation threw: {} (nonAirSoFar={})", e.what(), nonAir));
        return false;
    } catch (...) {
        g_chunkCache.valid = false;
        logLine(fmt::format("tessellation threw (unknown) (nonAirSoFar={})", nonAir));
        return false;
    }
    if (buildDiagLog()) logLine(fmt::format(
        "tessellation loop done: nonAir={} skipped={} culledFaces={} partialFaces={} addedQuads={} chunks={}/{}",
        nonAir, skipped, culledFaces, partialFaces, addedQuads, rebuiltChunks, nChunks
    ));

    out.center      = origin;
    out.lightOrigin = glm::vec3{static_cast<float>(minX), static_cast<float>(minY), static_cast<float>(minZ)};
    out.size        = size;

    // Merge cached chunk quad streams (plus the live out-of-AABB shell) by
    // render layer, then apply the same direction-light normal flattening and
    // centre offset as a full single-pass build.
    try {
        std::set<int> layerIds;
        for (auto const& ck : g_chunkCache.chunks)
            for (auto const& g : ck.layers) layerIds.insert(static_cast<int>(g.layer));
        for (auto const& g : g_chunkCache.shell) layerIds.insert(static_cast<int>(g.layer));
        out.layers.clear();
        out.layers.reserve(layerIds.size());
        auto appendVec = [](auto& dst, auto const& src) { dst.insert(dst.end(), src.begin(), src.end()); };
        for (int id : layerIds) {
            LayerGeom merged;
            bool have = false;
            auto appendLayer = [&](LayerGeom const& src) {
                if (src.positions.empty()) return;
                if (!have) {
                    merged.layer  = src.layer;
                    merged.mode   = src.mode;
                    merged.aabb   = src.aabb;
                    merged.uvAabb = src.uvAabb;
                    have = true;
                }
                for (size_t i = 0; i < src.enabled.size(); ++i)
                    if (src.enabled[i]) merged.enabled[i] = true;
                appendVec(merged.positions, src.positions);
                appendVec(merged.normals, src.normals);
                appendVec(merged.tangents, src.tangents);
                appendVec(merged.colors, src.colors);
                appendVec(merged.bones, src.bones);
                appendVec(merged.pbr, src.pbr);
                appendVec(merged.mers, src.mers);
                appendVec(merged.geo, src.geo);
                for (int i = 0; i < 3; ++i) appendVec(merged.uvs[i], src.uvs[i]);
            };
            for (auto const& ck : g_chunkCache.chunks)
                for (auto const& g : ck.layers)
                    if (static_cast<int>(g.layer) == id) appendLayer(g);
            for (auto const& g : g_chunkCache.shell)
                if (static_cast<int>(g.layer) == id) appendLayer(g);
            if (!have) continue;
            // Normals stay the real tessellator face normals.  The old
            // directionLight-off flatten-to-up branch is gone (2027-01-02:
            // measured it had no visual effect -- the classic face table is
            // baked in the cached vertex colours, not applied off normals).
            for (auto& p : merged.positions) p -= origin;
            out.layers.push_back(std::move(merged));
        }
    } catch (std::exception const& e) {
        logLine(fmt::format("layer copy failed: {}", e.what()));
        return false;
    } catch (...) {
        logLine("layer copy failed (unknown)");
        return false;
    }

    // Block entities and entities are never cached across frames: a ticking
    // structure preview can destroy their objects at any moment, so they are
    // re-fetched from the live source inside the draw pass instead.
    size_t totalQuads = 0;
    std::string layerSummary;
    for (auto& g : out.layers) {
        totalQuads += g.positions.size() / 4;
        layerSummary += fmt::format(" {}:{}", static_cast<int>(g.layer), g.positions.size() / 4);
    }
    // v13: `valid` means the structure range is valid and tessellation
    // completed, NOT that it contains blocks.  An all-air range has zero
    // quads but must still render its bounding box, so keep valid=true and
    // let `hasMesh` (computed in drawOverlayImpl) gate only the block passes.
    out.valid = true;
    if (totalQuads == 0) {
        logLine(fmt::format("no geometry: cells={} nonAir={} skipped={} (all-air range; bbox still drawn)", cells, nonAir, skipped));
    }

    // The published hidden set is the per-frame cache (refreshHiddenCache
    // owns it); the build only flags whether the mesh it produced matches it,
    // so the next frame rebuilds.
    g_hiddenMeshStale.store(mbHiddenCells != g_hiddenCache, std::memory_order_relaxed);
    if (buildDiagLog()) logLine(fmt::format(
        "mesh built: area=({},{},{})..({},{},{}) blocks={} skippedOverCap={} quads={} culledFaces={} layers:{} in {} ms",
        minX, minY, minZ, maxX, maxY, maxZ, nonAir, skipped, totalQuads, culledFaces, layerSummary, nowMs() - started
    ));
    return out.valid;
}

// texel-centre UV snap using the REAL atlas texel size.
// The terrain atlas is NOT square (2048 x 1024): a 16x16 tile has UV span
// 16/2048 in u and 16/1024 in v, so the texel count is su*atlasW / sv*atlasH.
// (wrongly assumed atlas texel count = 1/span -> 128 x 64 grids and
// shifted the texture by half a tile.)
// Each quad's boundary vertices are snapped to the CENTRE of the texel
// nearest to them inside the quad's own UV rectangle: bilinear sampling at a
// shared edge stays inside the tile (no seam / no sky bleed) and all 16x16
// texels are displayed (no half-texel loss).
// Only UVs move; quad positions stay at the full cell bounds.
// `uv1` is the second UV stream: fluid quads carry a marker there (y ==
// 0.00023) and must NOT be touched.
void clampAtlasUVs(std::vector<glm::vec2>& uv, std::vector<glm::vec2> const& uv1) {
    bool const hasMarker = uv1.size() == uv.size();
    // DIAGNOSTIC: print texel metrics for the first quads.
    static unsigned long long diagLastMs = 0;
    static int                diagCount  = 0;
    unsigned long long const  diagNowMs  = static_cast<unsigned long long>(::GetTickCount64());
    bool const                diagOn    = verboseLogging() && (diagLastMs == 0 || diagNowMs - diagLastMs >= 400)
                                       && diagCount < 24;
    if (diagOn) {
        diagLastMs = diagNowMs;
    }
    for (size_t q = 0; q + 4 <= uv.size(); q += 4) {
        if (hasMarker && std::abs(uv1[q].y - 0.00023f) < 1e-6f) continue;
        float uMin = uv[q].x, uMax = uv[q].x, vMin = uv[q].y, vMax = uv[q].y;
        for (size_t k = 1; k < 4; ++k) {
            uMin = std::min(uMin, uv[q + k].x);
            uMax = std::max(uMax, uv[q + k].x);
            vMin = std::min(vMin, uv[q + k].y);
            vMax = std::max(vMax, uv[q + k].y);
        }
        float const su = uMax - uMin;
        float const sv = vMax - vMin;
        if (!(su > 0.0f) || !(sv > 0.0f)) continue;
        float const insetDiv = uvEdgeInsetDiv();
        // Texel counts from the real atlas size (non-square atlas!).
        float const tuF = su * static_cast<float>(g_atlasTexW > 0 ? g_atlasTexW : 2048);
        float const tvF = sv * static_cast<float>(g_atlasTexH > 0 ? g_atlasTexH : 1024);
        int const   tu  = static_cast<int>(std::lround(tuF));
        int const   tv  = static_cast<int>(std::lround(tvF));
        if (diagOn && diagCount < 24) {
            ++diagCount;
            try {
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    mod->getLogger().info(
                        "[StructFix][uvdiag] q={} uMin={:.6f} uMax={:.6f} vMin={:.6f} vMax={:.6f} "
                        "su={:.6f} sv={:.6f} atlas={}x{} tuF={:.2f} tvF={:.2f} tu={} tv={} "
                        "inset={:.5f} texel (span/{:.0f})",
                        q / 4, uMin, uMax, vMin, vMax, su, sv, g_atlasTexW, g_atlasTexH, tuF, tvF, tu, tv,
                        insetDiv > 0.0f
                            ? (su / insetDiv) * static_cast<float>(g_atlasTexW > 0 ? g_atlasTexW : 2048)
                            : 0.0f,
                        insetDiv);
                }
            } catch (...) {}
        }
        // Only snap when the UV span is a whole number of texels (a full tile).
        if (tu < 1 || tv < 1 || std::abs(tuF - static_cast<float>(tu)) > 0.02f
            || std::abs(tvF - static_cast<float>(tv)) > 0.02f) {
            // irregular UV: float-noise guard only
            float const eu = su * 1e-5f;
            float const ev = sv * 1e-5f;
            for (size_t k = 0; k < 4; ++k) {
                uv[q + k].x = std::clamp(uv[q + k].x, uMin + eu, uMax - eu);
                uv[q + k].y = std::clamp(uv[q + k].y, vMin + ev, vMax - ev);
            }
            continue;
        }
        // AtlasBleedGuard pads the 16px holes and rebuilds mips; the active
        // inset divisor (span/512 hole-fill guard, span/256 span-only fallback)
        // then applies a sub-texel inset to reduce bilinear bleed across
        // tightly packed tile borders (no hole exists there to bleed into).
        // Quad positions are untouched.
        float const eu = insetDiv > 0.0f ? su * (1.0f / insetDiv) : 0.0f;
        float const ev = insetDiv > 0.0f ? sv * (1.0f / insetDiv) : 0.0f;
        for (size_t k = 0; k < 4; ++k) {
            uv[q + k].x = std::clamp(uv[q + k].x, uMin + eu, uMax - eu);
            uv[q + k].y = std::clamp(uv[q + k].y, vMin + ev, vMax - ev);
        }
    }
}

// ---------------------------------------------------------------------------
// Fluid atlas tiles. Vanilla's own flipbook blit writes the interpolated
// frame (blend_frames, ticks_per_frame, replicate, frames, custom pack paths)
// into the terrain atlas tile of the applied resource pack every tick.
// Sampling those tiles with the block's own material reproduces vanilla water
// and lava animation exactly, with a single draw pass and no custom clock.
// ---------------------------------------------------------------------------

void refreshFluidAtlasTiles() {
    g_fluidTileUVLoaded = true;
    for (int v = 1; v <= 4; ++v) {
        g_fluidTileUV[v] = {g_liqTileU0, g_liqTileV0, g_liqTileU1, g_liqTileV1};
        try {
            auto const t = ::BlockGraphics::getTextureUVCoordinateSet(std::string{kFluidTileKey[v]}, 0, 0);
            if (t._u1 > t._u0 && t._v1 > t._v0) {
                g_fluidTileUV[v] = {t._u0, t._v0, t._u1, t._v1};
            }
            if (t._texSizeW > 0 && t._texSizeH > 0) {
                g_atlasTexW = static_cast<int>(t._texSizeW);
                g_atlasTexH = static_cast<int>(t._texSizeH);
            }
            logLine(fmt::format(
                "fluid atlas tile {}: uv=({:.6f},{:.6f})..({:.6f},{:.6f}) tex={}x{} src={}x{}", kFluidTileKey[v],
                g_fluidTileUV[v].x, g_fluidTileUV[v].y, g_fluidTileUV[v].z, g_fluidTileUV[v].w, t._texSizeW, t._texSizeH,
                t._sourceImageWidth, t._sourceImageHeight
            ));
        } catch (std::exception const& e) {
            logLine(fmt::format("fluid atlas tile {} failed: {}", kFluidTileKey[v], e.what()));
        } catch (...) {
        }
    }
}

// v9: geometry is camera-independent.  `geom.activeQuads` (degenerate filter)
// and `geom.quadCenters` are built once per geometry build (see the block
// below); a camera move only recomputes depth keys + sorts + uploads vertices.
bool uploadSortedMesh(::ScreenContext& screen, LayerGeom& geom, float yaw, float pitch) {
    if (geom.positions.empty()) return false;
    try {
        size_t const       total = geom.positions.size();
        size_t const       rawQuads = total / 4;
        Eye const          eye   = eyeDir(yaw, pitch);

        // v9: the degenerate-quad filter and the quad centres are camera
        // independent, so they are computed once per geometry build and cached
        // on the layer.  A camera move only recomputes the depth keys and sorts.
        if (geom.activeQuads.empty() && geom.quadCenters.size() != rawQuads) {
            geom.activeQuads.reserve(rawQuads);
            geom.quadCenters.assign(rawQuads, glm::vec3{0.0f});
            for (size_t q = 0; q < rawQuads; ++q) {
                glm::vec3 const c = (geom.positions[q * 4] + geom.positions[q * 4 + 1] + geom.positions[q * 4 + 2] + geom.positions[q * 4 + 3]) * 0.25f;
                geom.quadCenters[q] = c;
                auto const& p0 = geom.positions[q * 4];
                auto const& p1 = geom.positions[q * 4 + 1];
                auto const& p2 = geom.positions[q * 4 + 2];
                auto const& p3 = geom.positions[q * 4 + 3];
                float       area = glm::length(glm::cross(p1 - p0, p2 - p0));
                if (area < 1e-10f) area = glm::length(glm::cross(p2 - p0, p3 - p0));
                if (area < 1e-10f) continue;
                geom.activeQuads.push_back(static_cast<std::uint32_t>(q));
            }
        }
        auto const& active = geom.activeQuads;
        size_t const quads = active.size();
        if (quads == 0) return false;

        struct Key {
            float         depth;
            std::uint32_t index;
        };
        std::vector<Key> keys;
        keys.reserve(quads);
        glm::vec3 const eyeVec{eye.x, eye.y, eye.z};
        for (std::uint32_t q : active) {
            keys.push_back({glm::dot(geom.quadCenters[q], eyeVec), q});
        }
        std::stable_sort(keys.begin(), keys.end(), [](Key const& a, Key const& b) { return a.depth < b.depth; });

        ::Tessellator batch(screen.tessellator.mBufferResourceService);
        batch.begin({}, geom.mode, static_cast<int>(quads * 4), false);
        auto& data = static_cast<::mce::MeshData&>(batch.mMeshData);

        auto pick = [&](auto const& from, auto& to) {
            to.clear();
            if (from.size() != total) return;
            to.reserve(quads * 4);
            for (auto const& k : keys) {
                for (size_t v = 0; v < 4; ++v) to.push_back(from[k.index * 4 + v]);
            }
        };
        pick(geom.positions, *data.mPositions);
        pick(geom.normals, *data.mNormals);
        pick(geom.tangents, *data.mTangents);
        pick(geom.colors, *data.mColors);
        pick(geom.bones, *data.mBoneId0s);
        pick(geom.uvs[0], *data.mTextureUVs[0]);
        for (int i = 1; i < 3; ++i) pick(geom.uvs[i], *data.mTextureUVs[i]);
        clampAtlasUVs(*data.mTextureUVs[0], *data.mTextureUVs[1]);
        pick(geom.pbr, *data.mPBRTextureIndices);
        pick(geom.mers, *data.mMERS);
        pick(geom.geo, *data.mGeoType);
        *data.mFieldEnabled = geom.enabled;
        *data.mAABB         = geom.aabb;
        *data.mUVAABB       = geom.uvAabb;
        static_cast<unsigned&>(batch.mCount) = static_cast<unsigned>(quads * 4);
        geom.mesh.emplace(batch.end(::Tessellator::UploadMode::Buffered, "StructFix maximized preview", ::SupplementaryFieldAutoGenerationMode{}));
        geom.vertices  = static_cast<unsigned>(quads * 4);
        geom.meshYaw   = yaw;
        geom.meshPitch = pitch;
        bool const ok  = geom.mesh->isValid();
        if (!geom.meshLogged) {
            geom.meshLogged = true;
            if (buildDiagLog()) logLine(fmt::format(
                "mesh uploaded: layer={} quads={}/{} vertices={} valid={} streams: nrm={} tan={} col={} uv0={} uv1={} uv2={} mers={} pbr={} bone={} geo={} enabled=0x{:x}",
                static_cast<int>(geom.layer), quads, rawQuads, geom.vertices, ok, geom.normals.size(), geom.tangents.size(),
                geom.colors.size(), geom.uvs[0].size(), geom.uvs[1].size(), geom.uvs[2].size(), geom.mers.size(), geom.pbr.size(), geom.bones.size(),
                geom.geo.size(),
                [&] {
                    unsigned mask = 0;
                    for (size_t i = 0; i < geom.enabled.size(); ++i)
                        if (geom.enabled[i]) mask |= 1u << i;
                    return mask;
                }()
            ));
        }
        return ok;
    } catch (std::exception const& e) {
        logLine(fmt::format("mesh upload failed: layer={} {}", static_cast<int>(geom.layer), e.what()));
        geom.mesh.reset();
        geom.vertices = 0;
        return false;
    } catch (...) {
        logLine(fmt::format("mesh upload failed: layer={} (unknown)", static_cast<int>(geom.layer)));
        geom.mesh.reset();
        geom.vertices = 0;
        return false;
    }
}

// ---------------------------------------------------------------------------
// Overlay drawing
// ---------------------------------------------------------------------------

template <typename F>
struct Finally {
    F fn;
    ~Finally() {
        fn();
    }
};

// Draws block entities (piston arms, chests, signs, banners...) with their
// own vanilla renderers. Components are re-fetched from the currently live
// preview source on every frame; caching their raw pointers caused crashes
// when a running redstone machine rebuilt the preview region.
//
// Piston arms are NEVER handed to the vanilla piston-arm renderer: every arm
// is collected into armBatch and self-drawn (drawPistonArmsBatch) at the
// timeline's ext, steady or animating alike.  A moving_block BE is collected
// here but drawn by the preview's own block pipeline (drawMovingBlocksBatch)
// after the loop.  (dispatcher.render is called only for other BE classes.)
// `depthUnitZ` is the world-z delta that shifts NDC depth by +1e-6 under the
// preview's orthographic projection (screen x/y unchanged). Per-block-entity
// depth bias lets individual BE classes win or lose coplanar depth tests
// against water without touching geometry:
//   - default: BE pulled 1e-6 nearer -> wins over water (+1e-6) and opaque floor (0)
//   - bed head half: pulled another 2e-6 nearer -> wins the seam with the foot half
//   - piston arm BE: pushed 6e-5 farther -> water wins (and the outside 4x4 patch wins)
void drawBlockEntities(
    ::MinecraftUIRenderContext& context, ::ScreenContext& screen, Built& built, ::BlockSource& region, ::AABB const& area,
    float depthUnitZ
) {
    // Expand the query one block beyond the structure AABB: a piston arm
    // block placed just outside the AABB (its arm reaches in one cell) is
    // drawn by the block-entity pass and must still appear in the preview.
    ::AABB const query{
        ::Vec3{area.min.x - 1.0f, area.min.y - 1.0f, area.min.z - 1.0f},
        ::Vec3{area.max.x + 1.0f, area.max.y + 1.0f, area.max.z + 1.0f},
    };
    bool const beBench = benchActive();
    if (beBench && g_timingBeStages.size() < 2048) g_timingBeStages.push_back({});
    unsigned long long const beFetchT0 = beBench ? nowUs() : 0;
    std::vector<::gsl::not_null<::IVanillaRenderBlockActorComponent*>> comps;
    try {
        region.fetchRenderBlockActorComponents(query, comps, true);
    } catch (std::exception const& e) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 4)) logLine(fmt::format("block entity fetch failed: {}", e.what()));
        return;
    } catch (...) {
        if (beBench && !g_timingBeStages.empty()) g_timingBeStages.back()[kBeFetch] += (nowUs() - beFetchT0);
        return;
    }
    if (beBench && !g_timingBeStages.empty()) g_timingBeStages.back()[kBeFetch] += (nowUs() - beFetchT0);
    if (comps.empty()) {
        // still run the per-frame handover audit (0 proxies)
        // so the 1 s `handover-window` summary keeps a steady cadence.
        static int emptyFrames = 0;
        ++emptyFrames;
        static unsigned long long lastEmptyLog = 0;
        unsigned long long const nowE = nowMs();
        if (lastEmptyLog == 0 || nowE - lastEmptyLog >= 1000) {
            lastEmptyLog = nowE;
            logLine(fmt::format("handover-window: frames={} (no BE components this second, proxies=0)", emptyFrames));
            emptyFrames = 0;
        }
        return;
    }
    ::BlockPos const coreLo{
        static_cast<int>(std::floor(area.min.x + 1e-3f)),
        static_cast<int>(std::floor(area.min.y + 1e-3f)),
        static_cast<int>(std::floor(area.min.z + 1e-3f))
    };
    ::BlockPos const coreHi{
        static_cast<int>(std::ceil(area.max.x - 1e-3f)) - 1,
        static_cast<int>(std::ceil(area.max.y - 1e-3f)) - 1,
        static_cast<int>(std::ceil(area.max.z - 1e-3f)) - 1
    };
    auto const minX = coreLo.x - 1;
    auto const minY = coreLo.y - 1;
    auto const minZ = coreLo.z - 1;
    auto const maxX = coreHi.x + 1;
    auto const maxY = coreHi.y + 1;
    auto const maxZ = coreHi.z + 1;
    try {
        ::IClientInstance&       client = context.mClient;
        ::BaseActorRenderContext actorContext(screen, client, client.getMinecraftGame_DEPRECATED());
        // BE pass uses the engine light colour (orig rgb, w=-1)
        // instead of the F10 direction L; hooks re-assert it after each engine
        // setup call.  drawBlockEntities' caller restores L right after.
        bool const bePassF10 = g_open.load(std::memory_order_relaxed);
        if (bePassF10) {
            g_f10BePassActive.store(true, std::memory_order_relaxed);
            writeF10BeTileLight();
        }
        struct BePassReset {
            bool active;
            ~BePassReset() {
                if (active) g_f10BePassActive.store(false, std::memory_order_relaxed);
            }
        } const bePassReset{bePassF10};
        // mIgnoresLighting = true: BE renderers do not sample the world's
        // sky/block light (mForceLightingOn = true gives the forced light).
        // This is the ONLY switch deciding BE light behaviour (the `false`
        // passed to dispatcher.render below is renderAlphaLayer, not
        // ignoreLighting).  Keep this pair together with the global preview
        // light constants or the current BE look changes.
        actorContext.mIgnoresLighting = true;
        actorContext.mForceLightingOn = true;
        ::mce::MaterialPtr const none(::mce::RenderMaterialGroup::common(), ::HashedString{"structfix_no_forced_material"});
        auto&                    dispatcher = client.getBlockEntityRenderDispatcher();
        ::MatrixStack*           wStack     = &*screen.camera.worldMatrixStack;
        auto                     applyZ     = [&](float deltaZ) {
            if (deltaZ == 0.0f || !wStack || wStack->stack->empty()) return;
            (*wStack->getTop()._m)[3].z += deltaZ;
            wStack->_isDirty = true;
        };
        int drawn = 0, failed = 0, total = 0;
        // hit-rate counters for the no-timeline MB native-progress
        // fallback (out-of-structure pistons pushing through the preview box).
        static std::atomic<int>      fbSeen{0}, fbActor{0}, fbNoActor{0}, fbEndpoint{0}, fbOrdinary{0}, fbDrawn{0}, fbTimeline{0};
        static unsigned long long    fbLastLogMs = 0;
        // one clock sample for the BE pass (arms, MB ownership,
        // re-collect, cache re-injection) -- the same value buildInto used.
        double const frameNow = ::structfix::max_preview::pistonVisualClockCurrent();
        // clear the carried-piston-cell set for this frame. It is
        // filled after the armBatch draw (from the carried arm path) and read
        // by notePistonObservedAt -- a pushed piston's PistonArm BE on its
        // landing cell must NOT re-enter the visual timeline (that would make
        // it draw itself a second arm at the landing cell).
        ::structfix::max_preview::clearCarriedPistonCells();
        // All piston arms of this frame are collected here (armBatch) and drawn
        // in ONE batched call after the loop (per (facing,ext) group).
        // moving_block BEs are ALSO collected here, but they are
        // NOT handed to the vanilla MovingBlockActorRenderer: the vanilla MB
        // renderer tessellates with the entity-path depth state, so a moving
        // glass shows through the self-drawn arms (the vanilla structure
        // preview / world has the same see-through).  They are drawn by the
        // preview's own block pipeline after the loop (drawMovingBlocksBatch,
        // same block material + atlas as the static block layers), AFTER the
        // arm batch -- so the draw order is:
        //   opaque block mesh -> piston arms -> moving-block mesh
        //   -> actors -> translucent block mesh (glass / water) -> bbox -> gizmo
        std::vector<PistonArmDrawInput> armBatch;
        std::vector<MovingBlockDrawInput> movingBlockBatch;
        // single-owner audit (done after the batch is final;
        // see the `handover:` log below).
        int auditProxy = 0, auditProxyInHidden = 0;
        unsigned long long const beLoopT0  = beBench ? nowUs() : 0;
        unsigned long long       beGapUs   = 0;
        for (auto const& compPtr : comps) {
            auto* component = &*compPtr;
            if (!component) continue;
            try {
                auto const& worldPos = component->getBlockActorPosition();
                if (worldPos.x < minX || worldPos.x > maxX || worldPos.y < minY || worldPos.y > maxY || worldPos.z < minZ
                    || worldPos.z > maxZ)
                    continue;
                ::Block const&    block = region.getBlock(worldPos);
                std::string const name  = block.getTypeName();
                // Kinds of block entities that may come from the 1-cell shell:
                //   - an outside piston base whose extended arm reaches into the AABB;
                //   - a MovingBlock component whose cell is outside but its landed
                //     first part is inside (v19.8.26, see the branch below);
                //   - a multi-cell block (bed, door, double chest, tall plant, ...) whose
                //     BE sits on a half outside the AABB while the other half is inside
                //     (getSecondPart; render the inside half). Doors have no BE in
                //     vanilla and are already clipped by the main tessellation loop, but
                //     the generic rule covers them too if a BE component ever appears.
                ::BlockPos     drawPos   = worldPos;
                ::Block const* drawBlock = &block;
                if (isPistonBaseName(name)) {
                    if (!inCellBox(worldPos, coreLo, coreHi)
                        && !outsidePistonArmReachesIn(region, worldPos, block, coreLo, coreHi))
                        continue;
                } else if (!inCellBox(worldPos, coreLo, coreHi)) {
                    // a MovingBlock component whose cell is just
                    // outside the structure box (the moving cell piston+F lives
                    // outside, the landed block is inside) belongs to the moving
                    // cell itself: it must be redirected to its FIRST part
                    // instead of being dropped by getSecondPart().  The moving
                    // cells of a structure piston are always inside the box.
                    bool isMbCompForFirstPart = false;
                    try {
                        isMbCompForFirstPart = (component->getBlockActorType() == ::BlockActorType::MovingBlock);
                    } catch (...) {}
                    ::BlockPos other{};
                    bool hasOther = false;
                    if (isMbCompForFirstPart) {
                        // a moving cell is never a two-part block: its cell IS
                        // the first part (getFirstPart is not exposed by
                        // BlockType, so take it as-is)
                        other    = worldPos;
                        hasOther = true;
                    } else {
                        hasOther = block.getBlockType().getSecondPart(region, worldPos, other);
                    }
                    if (!hasOther || !inCellBox(other, coreLo, coreHi)) continue;
                    // A stale MovingBlock component (cell already holds the
                    // landed block) renders under the same conditions as the
                    // in-box branch below: only when the timeline owns the
                    // cells, and it is redirected to its own cell (its cell is
                    // never a two-part block).
                    if (!isMbCompForFirstPart && region.getBlockEntity(other)) {
                        // If the inside half has its own BE (e.g. a double chest),
                        // let that component draw it instead of rendering the same
                        // cell twice.
                        continue;
                    }
                    drawPos   = other;
                    drawBlock = &region.getBlock(drawPos);
                }
                ++total;
                ::Vec3 const renderPos{
                    static_cast<float>(drawPos.x) - built.center.x,
                    static_cast<float>(drawPos.y) - built.center.y,
                    static_cast<float>(drawPos.z) - built.center.z,
                };
                // NDC bias in 1e-6 units; see the comment above.
                float biasNdc = -1.0f;
                if (isPistonBaseName(name)) {
                    biasNdc = 60.0f; // water at +1.0 -> water wins
                } else if (isBedBlockName(name)) {
                    auto const head = drawBlock->getState<bool>(::VanillaStates::HeadPieceBit());
                    if (head.has_value() && *head) biasNdc = -3.0f; // head wins the bed seam
                }
                float const deltaZ = biasNdc * depthUnitZ;
                applyZ(deltaZ);
                Finally const restore{[&] { applyZ(-deltaZ); }};
                // NOTE: this `false` is renderAlphaLayer, NOT ignoreLighting - the
                // BlockActorRenderDispatcher::render overload has no ignoreLighting
                // parameter.  Whether BE lights ignore the world light is decided
                // only by actorContext.mIgnoresLighting (= true, set above);
                // mForceLightingOn = true supplies the forced light.  The current
                // "satisfactory" BE look depends on exactly this combination plus
                // the global preview light constants (TILE_LIGHT_COLOR.w = -1,
                // TILE_LIGHT_INTENSITY.x = 0) - do not flip these flags casually.
                // Self-drawn piston arm (v0.5.3-v19.6 final).
                // The vanilla arm is a BE drawn through the terrain PSO chain
                // (6164/5420) whose light follows the camera pitch.  We draw
                // it ourselves with the opaque block material, the arm's own
                // texture (pistonArm.png) and the world-normal face brightness
                // (up 1.00 / +Z,-Z 0.82 / +X,-X 0.60 / down 0.42) + the
                // block setupShaderParameters lighting state.  Geometry/UVs
                // are final: 16x4x16 plate + 4x8x4 rod + 6x8x6 column (see
                // PistonArmPreview.h).  The BE loop only COLLECTS each arm's
                // input; drawPistonArmsBatch draws them all in one batched
                // call after the loop (one mesh + renderMesh per facing/ext
                // group), and the vanilla dispatcher.render is skipped for
                // these components.
                bool drewOwnPistonArm = false;
                if (isPistonBaseName(name)) {
                    try {
                        if (auto const* actor = region.getBlockEntity(worldPos)) {
                            if (actor->getType() == ::BlockActorType::PistonArm) {
                                auto const* piston = static_cast<::PistonBlockActor const*>(actor);
                                int bfd = 1;
                                if (auto st = block.getState<int>(::VanillaStates::FacingDirection())) bfd = *st;
                                int const st = static_cast<int>(static_cast<signed char>(piston->mState));
                                float const prog = static_cast<float>(piston->mProgress);
                                // smooth animation.  EVERY arm is
                                // self-drawn (steady and animating): the visual
                                // timeline turns the native discrete progress into
                                // a continuous ext (notePistonObserved observes
                                // the native state/progress every frame and
                                // returns the visual ext to draw this frame).
                                // observe at the frame's single
                                // clock sample so a piston seen twice in the same
                                // frame (main loop + re-collect) is never re-timed
                                // between two different clocks.
                                float const visualExt = ::structfix::max_preview::notePistonObservedAt(worldPos, st, prog, frameNow);
                                PistonArmDrawInput ai;
                                ai.facing   = bfd;
                                ai.sticky   = static_cast<bool>(piston->mSticky);
                                ai.state    = st;
                                // `progress` carries the VISUAL ext (0..1); the
                                // batch treats it as the extension length.
                                ai.progress = visualExt;
                                // renderPos is the cell MIN
                                // corner (= blockPos - built.center).  The arm
                                // mesh is authored around the cell CENTRE, so
                                // add half a block for the rotation pivot.
                                ai.posX     = renderPos.x + 0.5f;
                                ai.posY     = renderPos.y + 0.5f;
                                ai.posZ     = renderPos.z + 0.5f;
                                // do NOT draw here -- collect and
                                // draw all arms of the frame in one batched call after
                                // the BE loop (see armBatch below).
                                armBatch.push_back(ai);
                                drewOwnPistonArm = true;
                            }
                        }
                    } catch (...) {
                        drewOwnPistonArm = false;
                    }
                }
                // MOVING BLOCK (moving_block BE) is drawn by our
                // own block pipeline instead of the vanilla MovingBlockActorRenderer.
                // Root cause (user-confirmed in vanilla too): the vanilla MB
                // renderer tessellates the wrapped block with the entity path's
                // own PSO/depth state, so a MOVING glass does not write depth /
                // test against the self-drawn piston arms (and cannot be mixed
                // into the preview's layered block pass) -> the arm shows
                // through the moving glass.  Here the wrapped block is
                // tessellated with the preview's BlockTessellator (same block
                // material, same edge-culling / face-brightness rules) and
                // collected into mblockBatch, then drawn in ONE call after the
                // BE loop using the SAME material/texture/renderMesh call as the
                // static block layers (depth test + depth write ON).  Draw
                // order: opaque block mesh -> BEs (arms) -> moving-block mesh
                // -> actors -> translucent block mesh (glass/water) -> bbox ->
                // gizmo.  The moving glass therefore wins/loses depth exactly
                // like a static glass at the same place.
                // recognize a moving-block component by its
                // ACTOR TYPE, not by the block name at its cell.  The engine
                // keeps listing a MovingBlock component for a frame or more
                // after the cell already holds the landed block (name !=
                // "minecraft:moving_block"); keying on the name let those stale
                // components fall through to the vanilla MovingBlockActorRenderer
                // (dispatcher.render, entity-path draw = double-blended "mb ghost"
                // / landed glass sees through the self-drawn arm when OptiPiston
                // is off).  Every MovingBlock component now goes through this
                // branch only: drawn by our own MB pipeline while the timeline
                // OWNS the cells, skipped entirely when it does not -- and never
                // handed to the vanilla renderer.
                // v19.8.26 in-game result (user, 2026-12-29): no ghosting in any
                // tested case (1x / 1/2x, OptiPiston on/off).  The vanilla
                // fallback path below is dead code for moving blocks; the
                // `mb blocked-vanilla` log counts how often a stale component was
                // intercepted, so it should be > 0 in 1x runs once the landed
                // block already sits in the cell.
                bool isMovingBlockComp = (name == "minecraft:moving_block");
                try {
                    if (component->getBlockActorType() == ::BlockActorType::MovingBlock) isMovingBlockComp = true;
                } catch (...) {}
                if (isMovingBlockComp) {
                    try {
                        ::BlockActor* mbc = nullptr;
                        try {
                            mbc = &component->getBlockActor();
                        } catch (...) {
                            mbc = nullptr;
                        }
                        if (!mbc || mbc->getType() != ::BlockActorType::MovingBlock) {
                            mbc = region.getBlockEntity(worldPos);
                        }
                        if (mbc && mbc->getType() == ::BlockActorType::MovingBlock) {
                            auto* mba = static_cast<::MovingBlockActor const*>(mbc);
                                ::BlockPos const pistonPos = mba->mPistonBlockPos.get();
                                // DO NOT trust the engine's mPistonBlockExpanding
                                // for the draw direction.  On a sticky piston's retract leg the
                                // engine still lists a MovingBlock with expanding=true (stale from
                                // the previous push) -> that stale cell (the ORIGIN cell, piston+2F)
                                // was drawn as an extra proxy on top of the cache proxy of the
                                // landing cell (piston+F) for a frame (the "extra mb at cell 0" every
                                // few cycles).  Our timeline (vs.visualState) is the direction
                                // authority: 1 = expanding, 3 = retracting.  The engine flag is
                                // only the fallback when there is no timeline.
                                bool expanding = mba->mPistonBlockExpanding;
                                // facing comes from the piston BASE
                                // BLOCK STATE, not from the PistonArm BE (OptiPiston may
                                // hide/swap the BE; the old fallback defaulted to +Y or
                                // left slide at (0,0,0), drawing the MB as a full cube at
                                // cellPos -> the "early ghost block").
                                int pistonFacing = -1; // Bedrock facing_direction 0:-Y 1:+Y 2:+Z 3:-Z 4:+X 5:-X
                                ::Block const& pbase = region.getBlock(pistonPos);
                                if (auto fs = pbase.getState<int>(::VanillaStates::FacingDirection())) {
                                    pistonFacing = *fs;
                                }
                                bool const haveFacing = (pistonFacing >= 0 && pistonFacing < 6);
                                float progress = 0.0f;
                                // MB progress is READ-ONLY from OUR timeline; the MB
                                // pass never creates/advances a timeline. It adds a
                                // pure read-only native fallback when no timeline exists
                                // (a piston outside the preview shell that pushes into it).
                                ::structfix::max_preview::PistonVisualState vs{};
                                bool haveTimeline =
                                    haveFacing
                                    && ::structfix::max_preview::pistonVisualStateReadOnlyAt(pistonPos, frameNow, vs);
                                // no-timeline reverse lookup on the
                                // external piston's base. It promotes the
                                // moving state into the SAME visual timeline as
                                // in-box pistons (smooth vs.ext + hidden set +
                                // anti-flicker cache); the discrete native step
                                // remains only as a last-resort fallback when no
                                // timeline could be created.
                                bool nativeFallback       = false;
                                int  nativeFallbackState  = 0;
                                if (!haveTimeline && haveFacing) {
                                    fbSeen.fetch_add(1, std::memory_order_relaxed);
                                    try {
                                        if (auto const* pactor = region.getBlockEntity(pistonPos)) {
                                            if (pactor->getType() == ::BlockActorType::PistonArm) {
                                                auto const* pPiston = static_cast<::PistonBlockActor const*>(pactor);
                                                int const   fbState = static_cast<int>(static_cast<signed char>(pPiston->mState));
                                                float const fbProg  = std::clamp(static_cast<float>(pPiston->mProgress), 0.0f, 1.0f);
                                                bool const  fbSticky = static_cast<bool>(pPiston->mSticky);
                                                fbActor.fetch_add(1, std::memory_order_relaxed);
                                                if (fbState == 1 || fbState == 3) {
                                                    bool const legExpanding = (fbState == 1);
                                                    // Native endpoints (expand 0.0 / retract 1.0)
                                                    // coincide with the static mesh's real block;
                                                    // a proxy there would double-draw (glass
                                                    // double-blend).  Only the mid-leg step moves.
                                                    bool const atEndpoint = legExpanding ? (fbProg <= 1e-4f)
                                                                                          : (fbProg >= 1.0f - 1e-4f);
                                                    bool const ordinaryRetract = (!legExpanding && !fbSticky);
                                                    if (atEndpoint) {
                                                        fbEndpoint.fetch_add(1, std::memory_order_relaxed);
                                                    } else if (ordinaryRetract) {
                                                        fbOrdinary.fetch_add(1, std::memory_order_relaxed);
                                                    } else {
                                                        // A: event reverse-lookup -> feed the
                                                        // external piston into our visual
                                                        // timeline (smooth interpolation at
                                                        // pistonAnimDuration, not the native 0.5).
                                                        (void)::structfix::max_preview::notePistonObservedAt(
                                                            pistonPos, fbState, fbProg, frameNow);
                                                        ::structfix::max_preview::PistonVisualState fbVs{};
                                                        if (::structfix::max_preview::pistonVisualStateReadOnlyAt(
                                                                pistonPos, frameNow, fbVs)) {
                                                            vs           = fbVs;
                                                            haveTimeline = true;
                                                            progress     = vs.ext;
                                                            expanding    = (vs.visualState == 1);
                                                            ::structfix::max_preview::notePistonChainSticky(
                                                                pistonPos, fbSticky, vs.legId, expanding);
                                                            fbTimeline.fetch_add(1, std::memory_order_relaxed);
                                                        } else {
                                                            expanding          = legExpanding;
                                                            progress           = fbProg;
                                                            nativeFallbackState = fbState;
                                                            nativeFallback     = true;
                                                        }
                                                    }
                                                }
                                            } else {
                                                fbNoActor.fetch_add(1, std::memory_order_relaxed);
                                            }
                                        } else {
                                            fbNoActor.fetch_add(1, std::memory_order_relaxed);
                                        }
                                    } catch (...) {
                                    }
                                }
                                // the MB pass is evaluated at the frame's
                                // single clock sample `frameNow` (it already is above);
                                // isOrdinaryRetract() below is the single rule helper.
                                // PULL vs PUSH (again, on the DRAW side).
                                // A retract leg (visualState 3) of a NON-sticky piston
                                // moves NO block: the piston just retracts its arm and
                                // the block in front stays where it is.  Drawing the
                                // cached proxy sliding back would "stick the block back"
                                // -> skip the whole MB branch for it (no proxy, no cache,
                                // no capture).  This leg also owns NOTHING
                                // (segLiveForHide false), so the static mesh keeps
                                // showing the block in front untouched.
                                bool const isNormalRetract =
                                    haveTimeline
                                    && ::structfix::max_preview::isOrdinaryRetract(
                                           vs, pbase.getTypeName() == "minecraft:sticky_piston");
                                if (isNormalRetract) {
                                    // nothing moves: the arm alone retracts.
                                } else {
                                // Draw the proxy ONLY while the timeline owns the cells
                                // (incl. the landed-handover hold).  After handover the
                                // static mesh owns the landed block; drawing the proxy
                                // there as well would double-draw it on top of the static
                                // block.  There is no picture lag: every capture of the
                                // current leg is the one to draw.
                                bool const owned = haveTimeline && vs.owner;
                                if (haveTimeline) progress = vs.ext; // keep native fallback progress
                                // when OUR timeline owns the cells, the
                                // DIRECTION authority is our timeline (vs.visualState:
                                // 1 expanding / 3 retracting), not the engine's
                                // mPistonBlockExpanding.  A sticky retract leg can still
                                // list a stale MovingBlock with expanding=true (from the
                                // previous push) at the ORIGIN cell (piston+2F) while our
                                // leg is a RETRACT and the cache proxy is the LANDING cell
                                // (piston+F).  Drawing that BE next to the cache proxy gave
                                // the "extra mb at cell 0".  v19.8.55 gated this on "the
                                // cell is the table's proxy cell", which was WRONG for a row
                                // push: the table only knows cells already in the cache, so
                                // the 2nd/3rd row cell was rejected too and the pushed row
                                // lost blocks ("方块消失").  Direction mismatch is the real
                                // test: skip a BE whose direction contradicts the leg.
                                bool staleBeDir = false;
                                if (owned && (vs.visualState == 1 || vs.visualState == 3)) {
                                    bool const legExpanding = (vs.visualState == 1);
                                    if (expanding != legExpanding) {
                                        staleBeDir = true;
                                        static std::atomic<int> staleDirLogs{0};
                                        if (verboseLogging() && ::structfix::preview::diagLogCapped(staleDirLogs, 30)) {
                                            try {
                                                if (auto mod = ::ll::mod::NativeMod::current()) {
                                                    mod->getLogger().info(
                                                        "[StructFix][pistonArm] mb skip: piston=({},{},{}) cell=({},{},{}) reason=staleDir (BE exp={} vs leg vs={})",
                                                        pistonPos.x, pistonPos.y, pistonPos.z, worldPos.x, worldPos.y,
                                                        worldPos.z, expanding ? 1 : 0, vs.visualState);
                                                }
                                            } catch (...) {}
                                        }
                                    }
                                }
                                if (name != "minecraft:moving_block") {
                                    static std::atomic<int> blockedVanillaLogs{0};
                                    if (verboseLogging() && ::structfix::preview::diagLogCapped(blockedVanillaLogs, 40)) {
                                        try {
                                            if (auto mod = ::ll::mod::NativeMod::current()) {
                                                mod->getLogger().info(
                                                    "[StructFix][pistonArm] mb blocked-vanilla: piston=({},{},{}) cell=({},{},{}) block={} owner={}",
                                                    pistonPos.x, pistonPos.y, pistonPos.z, worldPos.x, worldPos.y,
                                                    worldPos.z, name, owned ? 1 : 0);
                                            }
                                        } catch (...) {}
                                    }
                                }
                                if (!haveFacing) {
                                    static std::atomic<int> noFaceLogs{0};
                                    if (verboseLogging() && ::structfix::preview::diagLogCapped(noFaceLogs, 20)) {
                                        try {
                                            if (auto mod = ::ll::mod::NativeMod::current()) {
                                                mod->getLogger().info(
                                                    "[StructFix][pistonArm] mb skip: piston=({},{},{}) cell=({},{},{}) reason=noFacing",
                                                    pistonPos.x, pistonPos.y, pistonPos.z, worldPos.x, worldPos.y,
                                                    worldPos.z);
                                            }
                                        } catch (...) {}
                                    }
                                } else if (!haveTimeline && !nativeFallback) {
                                    static std::atomic<int> noTlLogs{0};
                                    if (verboseLogging() && ::structfix::preview::diagLogCapped(noTlLogs, 20)) {
                                        try {
                                            if (auto mod = ::ll::mod::NativeMod::current()) {
                                                mod->getLogger().info(
                                                    "[StructFix][pistonArm] mb skip: piston=({},{},{}) cell=({},{},{}) reason=noTimeline",
                                                    pistonPos.x, pistonPos.y, pistonPos.z, worldPos.x, worldPos.y,
                                                    worldPos.z);
                                            }
                                        } catch (...) {}
                                    }
                                } else if (!owned && !nativeFallback) {
                                    // stale component after handover:
                                    // the static mesh owns the landed block now.
                                    static std::atomic<int> noOwnerLogs{0};
                                    if (verboseLogging() && ::structfix::preview::diagLogCapped(noOwnerLogs, 12)) {
                                        try {
                                            if (auto mod = ::ll::mod::NativeMod::current()) {
                                                mod->getLogger().info(
                                                    "[StructFix][pistonArm] mb skip: piston=({},{},{}) cell=({},{},{}) reason=notOwner",
                                                    pistonPos.x, pistonPos.y, pistonPos.z, worldPos.x, worldPos.y,
                                                    worldPos.z);
                                            }
                                        } catch (...) {}
                                    }
                                } else if (staleBeDir) {
                                    // a stale MovingBlock whose direction
                                    // contradicts the leg (e.g. expanding=true during a
                                    // sticky retract) -> the cache proxy draws the real
                                    // block; skip this BE (logged above).
                                } else if (owned || nativeFallback) {
                                    // `nativeFallback` shares this geometry
                                    // path with `owned`, but never writes the MB cache
                                    // and never participates in the hidden set.
                                    // REPUSH -- the wrapped block is itself
                                    // a minecraft:moving_block (a block pushed again before
                                    // its previous push finished).  OptiPiston ("carriedMoving")
                                    // unwraps the stand-in: the REAL payload is the inner
                                    // MovingBlockActor's wrapped block.  Follow the chain so
                                    // the block keeps being drawn (otherwise the square renders
                                    // as the moving_block placeholder / vanishes entirely).
                                    ::Block const* payload = mba->mWrappedBlock;
                                    try {
                                        int depth = 0;
                                        while (payload && !payload->isAir() && depth < 8) {
                                            if (payload->getTypeName().find("moving_block") != std::string::npos) {
                                                ::BlockActor* innerActor = mba->mWrappedBlockActor.get();
                                                if (innerActor && innerActor->getType() == ::BlockActorType::MovingBlock) {
                                                    auto const* inner = static_cast<::MovingBlockActor const*>(innerActor);
                                                    if (inner->mWrappedBlock) {
                                                        payload = inner->mWrappedBlock;
                                                        ++depth;
                                                        continue;
                                                    }
                                                }
                                                break;
                                            }
                                            break;
                                        }
                                    } catch (...) {}
                                    if (payload && !payload->isAir()) {
                                        // the moving_block BE cell is NOT fixed
                                        // relative to the piston -- logs show it is sometimes
                                        // pistonPos + F (adjacent) and sometimes pistonPos + 2F
                                        // (the engine re-creates the BE at the target cell mid-push).
                                        // The wrapped block's CORRECT position is independent of the
                                        // BE cell: it sits at piston + (1 + progress) * F
                                        //   p=0 -> piston+F (in front of the arm plate)
                                        //   p=1 -> piston+2F (the target cell), same for retract.
                                        // slide = (piston + (1+p)*F) - cell  ->  works for BOTH
                                        // cell placements (no 1-cell jump when the BE cell moves).
                                        // cell k (cell = piston + k*F) sits at
                                        //   piston + (k + progress) * F   ->  slide = progress*F
                                        // so the row moves as ONE rigid body (spacing kept); the old
                                        // "all cells at piston+(1+progress)F" stacked them on one point.
                                        // Off-axis cells (k==0, carried corner) keep the old target.
                                        int kAxis = 0;
                                        {
                                            int const d[3] = {worldPos.x - pistonPos.x, worldPos.y - pistonPos.y,
                                                              worldPos.z - pistonPos.z};
                                            int axis = -1, v = 0;
                                            bool off = false;
                                            for (int i = 0; i < 3; ++i) {
                                                if (kFacingDir[pistonFacing][i] != 0) {
                                                    if (axis >= 0) { off = true; break; }
                                                    axis = i;
                                                    v    = d[i] * kFacingDir[pistonFacing][i];
                                                }
                                            }
                                            if (!off && axis >= 0 && v > 0) {
                                                for (int i = 0; i < 3; ++i) {
                                                    if (i != axis && d[i] != 0) { off = true; break; }
                                                }
                                                if (!off) kAxis = v;
                                            }
                                        }
                                        // worldPos is the LANDING cell
                                        // (the engine moves the block into the destination at
                                        // leg start).  The general rule (OptiPiston:
                                        // offset = facing * (value - to)):
                                        //     world = piston + (kAxis + progress - to) * F
                                        // with to = 1 for an EXPAND leg, to = 0 for a RETRACT
                                        // leg (ext runs 1..0 on a retract).  The old
                                        // `kAxis + progress` (to = 0 always) started an expand
                                        // slide AT the landing cell and slid one cell too far.
                                        float const to    = expanding ? 1.0f : 0.0f;
                                        float const s     = (kAxis > 0) ? (static_cast<float>(kAxis) + progress - to)
                                                                        : (1.0f + progress);
                                        float const tgtX  = static_cast<float>(pistonPos.x) + static_cast<float>(kFacingDir[pistonFacing][0]) * s;
                                        float const tgtY  = static_cast<float>(pistonPos.y) + static_cast<float>(kFacingDir[pistonFacing][1]) * s;
                                        float const tgtZ  = static_cast<float>(pistonPos.z) + static_cast<float>(kFacingDir[pistonFacing][2]) * s;
                                        ::Vec3 slide{tgtX - static_cast<float>(worldPos.x),
                                                     tgtY - static_cast<float>(worldPos.y),
                                                     tgtZ - static_cast<float>(worldPos.z)};
                                        // at most ONE moving block per
                                        // piston per frame.  The engine sometimes lists the
                                        // same piston's BE at piston+F and piston+2F (or a
                                        // cell twice) -> skip duplicates by piston OR cell,
                                        // otherwise the wrapped block is drawn twice
                                        // (double-blended glass = ghosting).
                                        bool dupMb = false;
                                        for (auto const& b : movingBlockBatch) {
                                            bool const sameCell =
                                                (b.cellPos.x == worldPos.x && b.cellPos.y == worldPos.y
                                                 && b.cellPos.z == worldPos.z);
                                            bool const samePiston =
                                                (b.pistonPos.x == pistonPos.x && b.pistonPos.y == pistonPos.y
                                                 && b.pistonPos.z == pistonPos.z);
                                            // dedup by (piston + cell), NOT by piston
                                            // alone.  A piston pushing a row has several moving cells in
                                            // the same frame (piston+F, piston+2F, ...); keying the dup
                                            // test on the piston dropped every cell but the first one ->
                                            // only the cell next to the piston animated.  Only a TRUE
                                            // duplicate (same piston AND same cell) is skipped now.
                                            if (sameCell && samePiston) {
                                                dupMb = true;
                                                static std::atomic<int> dupCellLogs{0};
                                                if (verboseLogging() && ::structfix::preview::diagLogCapped(dupCellLogs, 20)) {
                                                    try {
                                                        if (auto mod = ::ll::mod::NativeMod::current()) {
                                                            mod->getLogger().info(
                                                                "[StructFix][pistonArm] mb dup-cell: piston=({},{},{}) cell=({},{},{}) (same cell)",
                                                                pistonPos.x, pistonPos.y, pistonPos.z, worldPos.x,
                                                                worldPos.y, worldPos.z);
                                                        }
                                                    } catch (...) {}
                                                }
                                                break;
                                            }
                                        }
                                        if (!dupMb) {
                                            // proxies only for cells whose trajectory
                                            // actually crosses the preview area.
                                            // for the native fallback also accept a target
                                            // cell inside the AABB (a BE cell just outside
                                            // sliding in), without painting the off-box row.
                                            bool const inArea =
                                                previewCellInArea(worldPos)
                                                || (nativeFallback
                                                    && previewCellInArea(::BlockPos{
                                                           static_cast<int>(std::floor(tgtX)),
                                                           static_cast<int>(std::floor(tgtY)),
                                                           static_cast<int>(std::floor(tgtZ))}));
                                            if (!inArea) {
                                                static std::atomic<int> offAreaLogs{0};
                                                if (verboseLogging() && ::structfix::preview::diagLogCapped(offAreaLogs, 20)) {
                                                    try {
                                                        if (auto mod = ::ll::mod::NativeMod::current()) {
                                                            mod->getLogger().info(
                                                                "[StructFix][pistonArm] mb skip: piston=({},{},{}) cell=({},{},{}) reason=offArea",
                                                                pistonPos.x, pistonPos.y, pistonPos.z, worldPos.x,
                                                                worldPos.y, worldPos.z);
                                                        }
                                                    } catch (...) {}
                                                }
                                                dupMb = true;
                                            }
                                        }
                                        if (!dupMb) {
                                            movingBlockBatch.push_back(MovingBlockDrawInput{
                                                payload,
                                                expanding,
                                                worldPos,
                                                static_cast<float>(worldPos.x) + 0.5f - built.center.x,
                                                static_cast<float>(worldPos.y) + 0.5f - built.center.y,
                                                static_cast<float>(worldPos.z) + 0.5f - built.center.z,
                                                slide.x,
                                                slide.y,
                                                slide.z,
                                                progress,
                                                pistonPos,
                                                pistonFacing,
                                            });
                                            if (nativeFallback) {
                                                fbDrawn.fetch_add(1, std::memory_order_relaxed);
                                                static std::atomic<int> fbDrawLogs{0};
                                                if (verboseLogging() && ::structfix::preview::diagLogCapped(fbDrawLogs, 40)) {
                                                    try {
                                                        if (auto mod = ::ll::mod::NativeMod::current()) {
                                                            mod->getLogger().info(
                                                                "[StructFix][pistonArm] mb native-fallback draw: piston=({},{},{}) cell=({},{},{}) "
                                                                "st={} prog={:.2f} kAxis={} exp={}",
                                                                pistonPos.x, pistonPos.y, pistonPos.z, worldPos.x,
                                                                worldPos.y, worldPos.z, nativeFallbackState,
                                                                progress, kAxis, expanding ? 1 : 0);
                                                        }
                                                    } catch (...) {}
                                                }
                                            } else {
                                                // remember this piston's MB so
                                                // it can be re-drawn on frames where the engine
                                                // has temporarily dropped its moving_block BE.
                                                ::structfix::max_preview::noteMovingBlockSeen(
                                                    pistonPos, payload, worldPos, pistonFacing, expanding);
                                            }
                                        }
                                    }
                                }
                        }
                    } // v19.8.31: end of the isNormalRetract else
                    } catch (...) {
                    }
                    // The vanilla MovingBlockActorRenderer is NOT called for this
                    // component; the wrapped block is drawn above at most once
                    // (or not at all when the timeline does not own the cells).
                    drewOwnPistonArm = true;
                }
                if (!drewOwnPistonArm) {
                    // hard guard -- a MovingBlock component must never reach the
                    // vanilla MovingBlockActorRenderer through any other path.
                    // a PistonArm BE component must NEVER reach the
                    // vanilla renderer either (the arm is only ever self-drawn /
                    // carried); the guard stayed in place after the cleanup --
                    // it is a harmless safety net (it never fired in practice, but
                    // a leftover component should not be handed to the vanilla
                    // renderer).  No diagnostic log.
                    bool guard = false;
                    try {
                        auto const t = component->getBlockActorType();
                        guard = (t == ::BlockActorType::MovingBlock || t == ::BlockActorType::PistonArm);
                    } catch (...) {}
                    if (!guard) {
                        dispatcher.render(actorContext, region, *component, *drawBlock, renderPos, drawPos, false, none, nullptr, 0, std::nullopt);
                    }
                }
                // put the F10 direction (world +Y in shading
                // space) back into TILE_LIGHT_COLOR.rgb right after every BE
                // draw, because the BE renderer's own setupShaderParameters
                // resets the slot to the engine colour mid-draw (v19.4.6
                // proof).  The F10-xyz twin reads rgb as the light direction.
                if (bePassF10 && g_beLightMode == 2) writeF10TileLightWImpl();
                ++drawn;
            } catch (std::exception const& e) {
                ++failed;
                if (failed <= 4) logLine(fmt::format("block entity render failed: {}", e.what()));
            } catch (...) {
                ++failed;
            }
        }
        if (beBench && !g_timingBeStages.empty()) g_timingBeStages.back()[kBeLoop] += (nowUs() - beLoopT0);
        unsigned long long const beRestT0 = beBench ? nowUs() : 0;
        // ROOT CAUSE of the "pushed piston's arm appears at the
        // TARGET cell early" bug.  The pushed piston base ends up on the landing
        // cell of another piston's current leg after 2 gt (engine moves the
        // block there and leaves a PistonArm BE on that cell, whose block name
        // is piston/sticky_piston).  This block-entity pass then collects that
        // BE as if it were a normal piston base -> armBatch -> visual ext 0
        // (retracted) -> an arm is DRAWN AT THE TARGET CELL while the carried
        // arm (cell + slide) is still sliding the block along.  The result:
        // "a retracted arm appears at the target cell and both exist for a
        // while".  It is NOT a vanilla arm: PistonArm BEs never reach
        // dispatcher.render (blocked in this file) and the static
        // piston_arm_collision block is skipped -- this is the ONLY remaining
        // painter.
        // Fix: the CARRIED path is the single authority for a pushed piston's
        // arm.  Collect the frame's carried piston cells and DROP the matching
        // armBatch entries before drawing.  Do not remove collected entries
        // from `armBatch` in place: the block-entity "missing from comps"
        // re-collect below (OptiPiston case) checks `armBatch` for `already`
        // and must not re-add the same cell.  (Earlier attempts patched
        // instead: extra carried arms at the start cell -> "one more arm
        // floating around", arm_collision hide-only candidates that were
        // filtered out by targetK, dispatcher.render PistonArm guards -- all
        // were treating symptoms.)
        // collect the frame's carried piston cells BEFORE the armBatch
        // filter (used here and by the carried-arm draw below).
        std::vector<::structfix::max_preview::CarriedPistonArm> carriedNow;
        try {
            ::structfix::max_preview::collectCarriedPistonArms(frameNow, carriedNow);
            ::structfix::max_preview::collectPistonBaseArms(frameNow, carriedNow);
        } catch (...) {}

        if (!armBatch.empty()) {
            try {
                if (!carriedNow.empty()) {
                    std::vector<PistonArmDrawInput> kept;
                    kept.reserve(armBatch.size());
                    for (auto const& a : armBatch) {
                        float const ax = a.posX + built.center.x - 0.5f;
                        float const ay = a.posY + built.center.y - 0.5f;
                        float const az = a.posZ + built.center.z - 0.5f;
                        int const gx = static_cast<int>(std::lround(ax));
                        int const gy = static_cast<int>(std::lround(ay));
                        int const gz = static_cast<int>(std::lround(az));
                        bool isCarried = false;
                        for (auto const& c : carriedNow) {
                            if (c.pistonPos.x == gx && c.pistonPos.y == gy && c.pistonPos.z == gz) {
                                isCarried = true;
                                break;
                            }
                        }
                        if (isCarried) continue;
                        kept.push_back(a);
                    }
                    drawPistonArmsBatch(context, screen, kept);
                } else {
                    drawPistonArmsBatch(context, screen, armBatch);
                }
            } catch (...) {
                try {
                    drawPistonArmsBatch(context, screen, armBatch);
                } catch (...) {
                }
            }
        }
        // piston-arm BE 缺席补画（OptiPiston 接管时）。
        // OptiPiston 的活塞优化会把 piston arm 的 BE 从
        // fetchRenderBlockActorComponents 的列表里临时隐藏/替换（日志：BE 数
        // 3/3、4/4、5/5 在帧间跳变，同时 visual: 日志间断 ~100ms）。 那个 BE
        // 不在 comps 里 → 上面的 for 循环根本遍历不到它 → 自绘臂收集不到 →
        // 那一帧活塞臂没画（"透过玻璃看穿活塞臂"），下一帧 BE 回来时 ext 已经
        // 按时间走了一段（"吸附感"）。  这里在循环之后按方块扫描预览区域内的
        // 活塞底座格：若 region 里确实有该 PistonBlockActor 但本帧没收集它的臂
        // → 用同一个 notePistonObserved 计算 ext 并补进 armBatch。
        {
            unsigned long long const beGapT0 = beBench ? nowUs() : 0;
            ::BlockPos const scanLo{minX, minY, minZ};
            ::BlockPos const scanHi{maxX, maxY, maxZ};
            // buildInto already refreshes g_knownPistonPositions for
            // exactly this core±1 shell (all isPistonBaseName cells) on the
            // build earlier in this same frame.  The old full 3D grid walk
            // called region.getBlock() + getTypeName() ~14k times PER FRAME
            // (~22ms on a 9180-cell structure).  Walking the short piston
            // list is behaviourally identical (getBlock/getTypeName only for
            // the rare PistonArm BE hits, to read FacingDirection).
            for (::BlockPos const& p : g_knownPistonPositions) {
                if (!inCellBox(p, scanLo, scanHi)) continue;
                bool already = false;
                for (auto const& a : armBatch) {
                    // armBatch stores preview-space centres; compare via the
                    // region position by re-deriving: preview centre = pos+0.5-center
                    float const ax = a.posX + built.center.x - 0.5f;
                    float const ay = a.posY + built.center.y - 0.5f;
                    float const az = a.posZ + built.center.z - 0.5f;
                    if (static_cast<int>(std::lround(ax)) == p.x && static_cast<int>(std::lround(ay)) == p.y
                        && static_cast<int>(std::lround(az)) == p.z) {
                        already = true;
                        break;
                    }
                }
                if (already) continue;
                try {
                    if (auto const* actor = region.getBlockEntity(p)) {
                        if (actor->getType() == ::BlockActorType::PistonArm) {
                            auto const* piston = static_cast<::PistonBlockActor const*>(actor);
                            int bfd = 1;
                            if (auto st = region.getBlock(p).getState<int>(::VanillaStates::FacingDirection())) bfd = *st;
                            int const st = static_cast<int>(static_cast<signed char>(piston->mState));
                            float const prog = static_cast<float>(piston->mProgress);
                            float const visualExt = ::structfix::max_preview::notePistonObservedAt(p, st, prog, frameNow);
                            PistonArmDrawInput ai;
                            ai.facing   = bfd;
                            ai.sticky   = static_cast<bool>(piston->mSticky);
                            ai.state    = st;
                            ai.progress = visualExt;
                            ai.posX     = static_cast<float>(p.x) + 0.5f - built.center.x;
                            ai.posY     = static_cast<float>(p.y) + 0.5f - built.center.y;
                            ai.posZ     = static_cast<float>(p.z) + 0.5f - built.center.z;
                            armBatch.push_back(ai);
                            static std::atomic<int> gapLogs{0};
                            if (verboseLogging() && ::structfix::preview::diagLogCapped(gapLogs, 30)) {
                                logLine(fmt::format(
                                    "piston arm BE missing from comps -> re-collected at ({},{},{}) ext={:.3f}",
                                    p.x, p.y, p.z, visualExt));
                            }
                        }
                    }
                } catch (...) {
                }
            }
            if (beBench) beGapUs = nowUs() - beGapT0;
        }
        // anti-flicker.  The engine rebuilds a moving_block BE
        // mid-move and briefly drops it from the component list; for every
        // piston whose visual segment is still in flight but whose MB was not
        // collected this frame, re-inject the cached MB at the current visual
        // ext so the block keeps sliding instead of blinking out.
        {
            std::size_t const before = movingBlockBatch.size();
            try {
                // evaluated at the frame's single clock sample
                // (same tau/ownership as buildInto and the MB branch above).
                ::structfix::max_preview::fillMovingBlocksFromCache(
                    movingBlockBatch, ::structfix::max_preview::pistonVisualClockCurrent()
                );
            } catch (...) {
            }
            // The cached entries carry the cell CENTRE in world space; shift
            // them to preview space (cell centre - built.center) like the
            // collected ones.
            for (std::size_t i = before; i < movingBlockBatch.size(); ++i) {
                movingBlockBatch[i].posX -= built.center.x;
                movingBlockBatch[i].posY -= built.center.y;
                movingBlockBatch[i].posZ -= built.center.z;
            }
        }
        // carried piston arms -- pistons whose base is itself the
        // payload of a moving block (pushed / pulled by another piston) must
        // have their self-drawn arm follow the moving block.  Collected after
        // the MB cache re-injection so the carrier's slide is final; drawn
        // right here (before the MB bodies) so the arm sits INSIDE the carried
        // piston body like a normal piston.  Uses the SAME batch path as all
        // other arms (texture, lighting, grouping).
        {
            // `carriedNow` was collected once above (used to drop
            // the pushed piston's armBatch entries at the landing cell); the
            // carried-arm draw reuses the same set so both agree.
            auto const& carried = carriedNow;
            std::vector<PistonArmDrawInput> carriedArms;
            carriedArms.reserve(carried.size());
            for (auto const& c : carried) {
                PistonArmDrawInput ai;
                ai.facing   = c.facing;
                ai.sticky   = c.sticky;
                ai.state    = 0;
                ai.progress = 0.0f; // a carried piston is always retracted
                ai.posX     = static_cast<float>(c.pistonPos.x) + 0.5f - built.center.x + c.slideX;
                ai.posY     = static_cast<float>(c.pistonPos.y) + 0.5f - built.center.y + c.slideY;
                ai.posZ     = static_cast<float>(c.pistonPos.z) + 0.5f - built.center.z + c.slideZ;
                ai.carried  = true;
                carriedArms.push_back(ai);
            }
            if (!carriedArms.empty()) {
                try {
                    // a carried piston whose own PistonArm BE was
                    // already observed by this frame's notePistonObservedAt
                    // (the engine may keep that BE on the landing cell) would
                    // advance its visual timeline to ext=0/1 and DRAW ITSELF
                    // again later (a second, very short arm at the landing
                    // cell until carriedNow goes empty).  Publish the carried
                    // cells to the timeline so notePistonObservedAt ignores
                    // them: the carried path is the only arm painter for a
                    // pushed piston.
                    {
                        std::vector<::BlockPos> carriedCells;
                        carriedCells.reserve(carried.size());
                        for (auto const& c : carried) carriedCells.push_back(c.pistonPos);
                        ::structfix::max_preview::setCarriedPistonCells(carriedCells);
                    }
                    drawPistonArmsBatch(context, screen, carriedArms);
                    static std::atomic<int> carriedLogs{0};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(carriedLogs, 12)) {
                        logLine(fmt::format(
                            "carried piston arms drawn: count={} (retracted arm, slide from carrier)", carriedArms.size()));
                    }
                } catch (...) {
                }
            }
        }
        // moving blocks (piston moving_block BE) drawn by the
        // preview's own block pipeline (same material / depth as the static
        // block layers) -- AFTER the piston arms, so a moving glass depth-tests
        // against the self-drawn arms exactly like a static glass would.
        // split by layer.  Non-blend moving blocks stay here
        // (opaque BE pass); blend moving blocks (moving GLASS) are deferred to
        // the preview's translucent pass so they share the static glass depth
        // state/order (fixes z-fight + "moving glass shows through the arms").
        if (!movingBlockBatch.empty()) {
            try {
                drawMovingBlocksBatch(context, screen, movingBlockBatch, 0);
            } catch (...) {
            }
            g_mbBlendPending = movingBlockBatch;
        } else {
            g_mbBlendPending.clear();
        }
        if (beBench && !g_timingBeStages.empty()) {
            unsigned long long const restTotal = nowUs() - beRestT0;
            g_timingBeStages.back()[kBeGapScan] += beGapUs;
            g_timingBeStages.back()[kBeRest] += (restTotal > beGapUs ? restTotal - beGapUs : 0);
        }
        // once-per-second hit-rate summary for the no-timeline
        // native-progress fallback (verbose window only, so it does not
        // become a new fixed log noise source).
        if (verboseLogging()) {
            unsigned long long const ms = nowMs();
            if (fbLastLogMs == 0 || ms - fbLastLogMs >= 1000) {
                int const nSeen = fbSeen.load(std::memory_order_relaxed);
                if (nSeen > 0) {
                    fbLastLogMs = ms;
                    logLine(fmt::format(
                        "mb native-fallback: seen={} actor={} noActor={} endpoint={} ordinaryRetract={} timeline={} drawn={}",
                        nSeen, fbActor.load(std::memory_order_relaxed),
                        fbNoActor.load(std::memory_order_relaxed),
                        fbEndpoint.load(std::memory_order_relaxed),
                        fbOrdinary.load(std::memory_order_relaxed),
                        fbTimeline.load(std::memory_order_relaxed),
                        fbDrawn.load(std::memory_order_relaxed)));
                }
            }
        }
        // Per-frame handover LOG window: every frame accumulates (drawing
        // pass) proxyInHidden / ordinaryRetractProxy, distinct proxy-cell /
        // hidden-cell union sizes, frames drawn, and the number of frames
        // where the two sets disagreed.  The one-line 500 ms `handover:`
        // sample below is a short periodic summary.
        {
            int const frameProxy = static_cast<int>(movingBlockBatch.size());
            int frameInHidden = 0;
            int frameOrdRetract = 0;
            {
                double const fn = ::structfix::max_preview::pistonVisualClockCurrent();
                for (auto const& b : movingBlockBatch) {
                    ::BlockPos const pp{b.pistonPos.x, b.pistonPos.y, b.pistonPos.z};
                    ::structfix::max_preview::PistonVisualState vs{};
                    if (::structfix::max_preview::pistonVisualStateReadOnlyAt(pp, fn, vs)) {
                        bool sticky = false;
                        try {
                            ::Block const& pb = region.getBlock(pp);
                            sticky = pb.getTypeName() == "minecraft:sticky_piston";
                        } catch (...) {}
                        if (::structfix::max_preview::isOrdinaryRetract(vs, sticky)) ++frameOrdRetract;
                    }
                    // AUDIT INVARIANT: every cell carrying a proxy (the
                    // proxy's own source cell, b.cellPos) must be in the
                    // hidden set, so the static mesh does not draw an original
                    // block at the same cell as the sliding proxy (the "串"
                    // double draw).  `proxyInHidden` counts PROXIES WHOSE SOURCE
                    // CELL IS NOT HIDDEN (0 = perfect).
                    {
                        std::uint64_t const tk = ::structfix::preview::packPosKeyXor(
                            b.cellPos.x, b.cellPos.y, b.cellPos.z
                        );
                        bool const cellHidden = g_frameHiddenCells.count(tk) != 0;
                        if (!cellHidden) ++frameInHidden;
                    }
                }
            }
            bool const stale = g_hiddenMeshStale.exchange(false, std::memory_order_relaxed);
            static int sWinFrames = 0, sWinProxyFrames = 0, sWinBadFrames = 0, sWinStaleFrames = 0;
            static int sWinOrdRetract = 0, sWinInHidden = 0;
            static unsigned long long sWinStart = 0;
            static std::unordered_set<std::uint64_t> sWinProxyCells, sWinHiddenCells;
            if (sWinStart == 0) sWinStart = nowMs();
            ++sWinFrames;
            if (frameProxy > 0) ++sWinProxyFrames;
            if (frameInHidden > 0) { ++sWinBadFrames; sWinInHidden += frameInHidden; }
            if (frameOrdRetract > 0) sWinOrdRetract += frameOrdRetract;
            if (stale) ++sWinStaleFrames;
            for (auto const& b : movingBlockBatch) {
                sWinProxyCells.insert(
                    ::structfix::preview::packPosKeyXor(b.cellPos.x, b.cellPos.y, b.cellPos.z)
                );
            }
            for (auto const k : g_frameHiddenCells) sWinHiddenCells.insert(k);
            unsigned long long const nowAuditMs = nowMs();
            if (nowAuditMs - sWinStart >= 1000) {
                logLine(fmt::format("handover-window: frames={} proxyFrames={} proxyCells={} hiddenCells={} "
                                    "badFrames={} inHiddenSum={} ordRetractSum={} staleFrames={}",
                                    sWinFrames, sWinProxyFrames, sWinProxyCells.size(), sWinHiddenCells.size(),
                                    sWinBadFrames, sWinInHidden, sWinOrdRetract, sWinStaleFrames));
                sWinFrames = sWinProxyFrames = sWinBadFrames = sWinStaleFrames = 0;
                sWinOrdRetract = sWinInHidden = 0;
                sWinStart = nowAuditMs;
                sWinProxyCells.clear();
                sWinHiddenCells.clear();
            }
            // one-shot detail of the first mismatching frames: WHICH cells are
            // hidden and WHICH are drawn as proxies, plus the
            // timeline state of their pistons.  This tells "proxy on a hidden
            // cell" (double draw) apart from "hidden cell without proxy" (hole)
            // and from a geometry/placement error inside the draw itself.
            if (frameInHidden > 0 || stale) {
                static std::atomic<int> detailLogs{0};
                if (verboseLogging() && ::structfix::preview::diagLogCapped(detailLogs, 3)) {
                    auto unpackKey = [](std::uint64_t k) {
                        return fmt::format(
                            "({},{},{})", static_cast<int>((k >> 42) & 0x1FFFFFu) << 11 >> 11,
                            static_cast<int>((k >> 21) & 0x1FFFFFu) << 11 >> 11,
                            static_cast<int>(k & 0x1FFFFFu) << 11 >> 11);
                    };
                    std::string hs;
                    for (auto const k : g_frameHiddenCells) hs += unpackKey(k);
                    std::string ps;
                    for (auto const& b : movingBlockBatch) {
                        ps += fmt::format(
                            "({},{},{} p={},{},{} e={} pr={:.2f})", b.cellPos.x, b.cellPos.y, b.cellPos.z,
                            b.pistonPos.x, b.pistonPos.y, b.pistonPos.z, b.expanding ? 1 : 0, b.progress);
                    }
                    double const dn = ::structfix::max_preview::pistonVisualClockCurrent();
                    std::string sts;
                    for (auto const& b : movingBlockBatch) {
                        ::BlockPos const pp{b.pistonPos.x, b.pistonPos.y, b.pistonPos.z};
                        ::structfix::max_preview::PistonVisualState vs{};
                        if (::structfix::max_preview::pistonVisualStateReadOnlyAt(pp, dn, vs)) {
                            sts += fmt::format(
                                " p=({},{},{}):leg={},vs={},own={},until={:.2f} ", pp.x, pp.y, pp.z, vs.legId,
                                vs.visualState, vs.owner ? 1 : 0, vs.ownerUntil);
                        }
                    }
                    logLine(fmt::format(
                        "handover-detail: proxy={} inHidden={} stale={} hidden=[{}] proxies=[{}] clock={:.3f} {}",
                        frameProxy, frameInHidden, stale ? 1 : 0, hs, ps, dn, sts));
                }
            }
            if (frameProxy > 0 && (frameInHidden > 0 || stale)) {
                static std::atomic<int> badLogs{0};
                if (verboseLogging() && ::structfix::preview::diagLogCapped(badLogs, 20)) {
                    logLine(fmt::format("handover-bad: proxy={} proxyInHidden={} stale={}", frameProxy, frameInHidden,
                                        stale ? 1 : 0));
                }
            }
        }
        // single-owner audit -- log at most a few frames with
        // proxies drawn and how many of them were NOT in the hidden set.
        {
            auditProxy = static_cast<int>(movingBlockBatch.size());
            // ordinaryRetract = a proxy drawn while its piston is in an ORDINARY
            // piston's retract leg (visualState 3 and not sticky).  Must be 0.
            int ordinaryRetractProxies = 0;
            double const auditNow = ::structfix::max_preview::pistonVisualClockCurrent();
            for (auto const& b : movingBlockBatch) {
                ::BlockPos const pp{b.pistonPos.x, b.pistonPos.y, b.pistonPos.z};
                ::structfix::max_preview::PistonVisualState vs{};
                if (::structfix::max_preview::pistonVisualStateReadOnlyAt(pp, auditNow, vs)) {
                    // ordinary piston = base block is not sticky_piston; ONE rule helper
                    bool sticky = false;
                    try {
                        ::Block const& pb = region.getBlock(pp);
                        sticky = pb.getTypeName() == "minecraft:sticky_piston";
                    } catch (...) {}
                    if (::structfix::max_preview::isOrdinaryRetract(vs, sticky)) ++ordinaryRetractProxies;
                }
            }
            if (auditProxy > 0) {
                int inHidden = 0;
                for (auto const& b : movingBlockBatch) {
                    bool const hit = g_frameHiddenCells.count(
                        ::structfix::preview::packPosKeyXor(b.cellPos.x, b.cellPos.y, b.cellPos.z)
                    ) != 0;
                    if (hit) ++inHidden;
                }
                auditProxyInHidden = inHidden;
                static int auditLogs = 0;
                if (auditLogs < 6 || auditProxyInHidden > 0 || ordinaryRetractProxies > 0) {
                    ++auditLogs;
                    // chain length of the first piston behind a proxy (diagnostic)
                    int chainLen = 0;
                    for (auto const& b : movingBlockBatch) {
                        chainLen = std::max(chainLen, static_cast<int>(
                            ::structfix::max_preview::pistonChainLength(b.pistonPos)));
                        if (chainLen > 0) break;
                    }
                    // rate-limited: every 500 ms
                    static unsigned long long lastAuditMs = 0;
                    unsigned long long const nowAuditMs = nowMs();
                    if (auditLogs <= 6 || ordinaryRetractProxies > 0 || lastAuditMs == 0
                        || nowAuditMs - lastAuditMs >= 500) {
                        lastAuditMs = nowAuditMs;
                        logLine(fmt::format("handover: proxy={} proxyInHidden={} hiddenCells={} chain={} "
                                            "ordinaryRetractProxy={}",
                                            auditProxy, auditProxyInHidden, g_frameHiddenCells.size(), chainLen,
                                            ordinaryRetractProxies));
                    }
                }
            }
        }
        // one log line per frame with arm counts (self-drawn arms by state)
        {
            int animState[4] = {0, 0, 0, 0};
            for (auto const& a : armBatch) {
                if (a.state >= 0 && a.state < 4) ++animState[a.state];
            }
            static std::atomic<int> frameLogCount{0};
            if (verboseLogging() && ::structfix::preview::diagLogCapped(frameLogCount, 8)) {
                logLine(fmt::format(
                    "piston arms frame: own={} (retracted={} extended={}) vanillaAnim={} total={}",
                    armBatch.size(), animState[0], animState[2], drawn, total
                ));
            }
        }
        if (!built.actorsLogged) {
            built.actorsLogged = true;
            if (buildDiagLog()) logLine(fmt::format("block entities drawn: {}/{} failed={}", drawn, total, failed));
        }
    } catch (std::exception const& e) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 4)) logLine(fmt::format("block entity pass failed: {}", e.what()));
    } catch (...) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 4)) logLine("block entity pass failed (unknown)");
    }
}


// ---------------------------------------------------------------------------
// Entities
// ---------------------------------------------------------------------------
// Ordinary entities use the vanilla actor renderers for now; the lighting
// inversion is left untouched in this 0.4.5 "structure-block look" build and
// will be addressed in the separate renderer rewrite.
// Draws entities (mobs, armor stands, ...) present in the preview region with
// the vanilla actor renderers. Actors are re-fetched each frame so dead actors
// are never dereferenced.
int g_entitySrcWorld = 0, g_entitySrcRuntime = 0, g_entitySrcPreview = 0;
// Entities keep their vanilla depth (0); the translucent water pass is pushed
// +1e-6 NDC farther, so water consistently wins coplanar depth tests against
// entities without any per-actor special cases.
// v0.5.3-v11/v13: copy the authoritative armor-stand pose state (pose index +
// Molang pose variables) from every other live Actor carrying the same
// ActorUniqueID.  When the structure editor is opened before the client
// replica has received SetActorData, the client draws the stand in the default
// "attention" pose.  The old code required the CLIENT actor to already have
// the pose components before it even looked for a source; a replica that never
// received SetActorData has neither component, so poseSynced stayed 0 and the
// stand rendered in the default pose.  Now the trigger is the drawn actor's
// type (minecraft:armor_stand), the lookup accepts any runtime actor with the
// same unique ID, and missing components are created on the client.
void syncArmorStandPoseFromServer(
    ::Actor&                                                     clientActor,
    std::unordered_map<::ActorUniqueID, ::Actor*> const&          serverActors,
    int&                                                         synced,
    bool                                                         hasPoseComp,
    bool                                                         hasVarComp
) {
    auto it = serverActors.find(clientActor.getOrCreateUniqueID());
    if (it == serverActors.end() || !it->second || it->second == &clientActor) return;
    ::Actor& serverActor = *it->second;
    auto&    cCtx        = clientActor.getEntityContext();
    auto&    sCtx        = serverActor.getEntityContext();
    bool     changed     = false;
    if (auto sc = sCtx.tryGetComponent<::ArmorStandPoseIndexComponent>()) {
        auto& cc = cCtx.getOrAddComponent<::ArmorStandPoseIndexComponent>();
        if (cc.mValue != sc->mValue) {
            cc.mValue = sc->mValue;
            changed   = true;
        }
    }
    if (auto sv = sCtx.tryGetComponent<::ArmorStandVariableIndexComponent>()) {
        auto& cv = cCtx.getOrAddComponent<::ArmorStandVariableIndexComponent>();
        if (cv.mArmorStand != sv->mArmorStand) {
            cv.mArmorStand = sv->mArmorStand;
            changed        = true;
        }
    }
    // Copy the per-entity Molang variable values (pose angles) element-wise:
    // MolangVariableMap::operator= is MCNAPI (not exported), but its public
    // mVariables vector and MolangScriptArg's inline copy assignment are.
    // If the client map is shorter than the source it was never populated ->
    // clone the missing entries (no default ctor for MolangVariable).
    try {
        auto& cv = clientActor.mMolangVariables.get().mVariables.get();
        auto& sv = serverActor.mMolangVariables.get().mVariables.get();
        size_t const n = (std::min)(cv.size(), sv.size());
        for (size_t i = 0; i < n; ++i) {
            if (cv[i] && sv[i]) {
                cv[i]->mValue = sv[i]->mValue;
                changed       = true;
            }
        }
        for (size_t i = cv.size(); i < sv.size(); ++i) {
            if (sv[i]) {
                cv.emplace_back(std::make_unique<::MolangVariable>(*sv[i]));
                changed = true;
            }
        }
    } catch (...) {
    }
    if (changed) ++synced;
    static std::atomic<int> diagLogged{0};
    if (verboseLogging() && ::structfix::preview::diagLogCapped(diagLogged, 6)) {
        logLine(fmt::format(
            "armor stand pose sync: sameObj=0 clientHasPose={} clientHasVar={} serverHasPose={} serverHasVar={} "
            "serverVars={} clientVars={} changed={}",
            hasPoseComp, hasVarComp,
            sCtx.hasComponent<::ArmorStandPoseIndexComponent>() ? 1 : 0,
            sCtx.hasComponent<::ArmorStandVariableIndexComponent>() ? 1 : 0,
            serverActor.mMolangVariables.get().mVariables.get().size(),
            clientActor.mMolangVariables.get().mVariables.get().size(),
            changed ? 1 : 0
        ));
    }
}

void drawEntities(::MinecraftUIRenderContext& context, ::ScreenContext& screen, Built& built, ::AABB const& area) {
    std::vector<::Actor*> actors;
    try {
        std::unordered_set<::Actor const*> seen;
        auto const                        add = [&](::Actor* actor) {
            if (!actor || !actor->isAlive() || actor->isPlayer()) return;
            if (!seen.insert(actor).second) return;
            actors.push_back(actor);
        };
        // Strict structure AABB: entities outside the selection must not leak
        // into the preview (no 0.5-block expansion).
        ::AABB const query{area.min, area.max};
        int fromWorld = 0, fromRuntime = 0, fromPreview = 0;
        if (auto* world = context.mClient.getRegion(); world) {
            if (auto* player = context.mClient.getLocalPlayer()) {
                for (auto actor : world->fetchEntities(player, query, false, false)) add(actor.get());
            }
            fromWorld = static_cast<int>(actors.size());
        }
        if (actors.empty()) {
            if (auto* player = context.mClient.getLocalPlayer()) {
                for (auto* actor : player->getLevel().getRuntimeActorList()) {
                    if (!actor) continue;
                    ::Vec3 const p = actor->getPosition();
                    if (p.x >= query.min.x && p.x <= query.max.x && p.y >= query.min.y && p.y <= query.max.y && p.z >= query.min.z
                        && p.z <= query.max.z)
                        add(actor);
                }
            }
            fromRuntime = static_cast<int>(actors.size()) - fromWorld;
        }
        g_entitySrcWorld   = fromWorld;
        g_entitySrcRuntime = fromRuntime;
        g_entitySrcPreview = fromPreview;
    } catch (...) {
    }
    if (actors.empty()) return;
    try {
        auto dispatcher = context.mClient.getEntityRenderDispatcher();
        if (!dispatcher) {
            if (!built.entitiesLogged) {
                built.entitiesLogged = true;
                logLine("entity dispatcher missing");
            }
            return;
        }
        ::BaseActorRenderContext actorContext(screen, context.mClient, context.mClient.getMinecraftGame_DEPRECATED());
        // v0.5.3-v11: entities in BOTH modes use the world's real sky/block
        // lighting (ignoreLighting = false), matching the blocks; the twin VS
        // then applies its own directional term on top (F10: L from rgb =
        // preview world +Y; window: N.y*w).  Note the window and F10 light
        // formulas differ (v8.4 split) - that is deliberate, see
        // PreviewLight.inc.
        actorContext.mIgnoresLighting = false;
        actorContext.mForceLightingOn = true;

        // v0.5.3-v13: pose sync is driven by the drawn actor's TYPE (armor
        // stand), not by the client copy already carrying the pose components
        // (a replica that never received SetActorData has neither -> poseSynced
        // stayed 0).  The source map holds every runtime actor that is an armor
        // stand or carries the pose component.
        // v0.5.3-v18.2 log observation: `armor stand pose sync: serverVars=0
        // clientVars=3 changed=0` - the runtime-list "server" copy has an
        // EMPTY mMolangVariables vector (the client map has 3), so the Molang
        // copy loop copies nothing and poseSynced stays 0.  The pose actually
        // comes from the client actor's own components (clientHasPose/Var=true
        // in the same log).  Keep this in mind if a wrong pose ever recurs.
        std::unordered_map<::ActorUniqueID, ::Actor*> serverActors;
        bool wantPoseSync = false;
        for (auto* a : actors) {
            if (!a) continue;
            if (a->getTypeName() == "minecraft:armor_stand" || a->getTypeName().find("armor_stand") != std::string::npos) {
                wantPoseSync = true;
                break;
            }
        }
        if (wantPoseSync) {
            try {
                if (auto level = ::ll::service::getLevel()) {
                    for (auto* sa : level->getRuntimeActorList()) {
                        if (!sa) continue;
                        if (sa->getTypeName().find("armor_stand") != std::string::npos
                            || sa->getEntityContext().hasComponent<::ArmorStandPoseIndexComponent>())
                            serverActors[sa->getOrCreateUniqueID()] = sa;
                    }
                }
            } catch (...) {
            }
        }
        int                      drawn = 0, failed = 0, poseSynced = 0;
        std::string              detail;
        for (auto* actor : actors) {
            if (!actor || !actor->isAlive()) continue;
            try {
                ::Vec3 const w = actor->getPosition();
                // fetchEntities can return actors whose bounding box merely overlaps
                // the AABB; keep only those whose origin is inside the structure.
                if (w.x < area.min.x || w.x >= area.max.x || w.y < area.min.y || w.y >= area.max.y || w.z < area.min.z
                    || w.z >= area.max.z)
                    continue;
                if (!serverActors.empty() && actor->getTypeName().find("armor_stand") != std::string::npos) {
                    syncArmorStandPoseFromServer(
                        *actor, serverActors, poseSynced,
                        actor->getEntityContext().hasComponent<::ArmorStandPoseIndexComponent>() ? true : false,
                        actor->getEntityContext().hasComponent<::ArmorStandVariableIndexComponent>() ? true : false
                    );
                }
                ::Vec3 const pos{w.x - built.center.x, w.y - built.center.y, w.z - built.center.z};
                ::Vec2 const rot = actor->getRotation();
                std::string const typeName = actor->getTypeName();
                // v0.5.3-v18.2: posed actors (armor stands, SKINNED) no longer
                // need a special lighting route here - the window twin VS now
                // extracts the bone rotation for its normal (same Gram-Schmidt
                // as F10), which removed the occasional wrong-arm-light flash.
                if (detail.size() < 200) {
                    detail += fmt::format(" {}@({:.1f},{:.1f},{:.1f})", typeName, pos.x, pos.y, pos.z);
                }
                // ignoreLighting = false: entities read the preview world's
                // real sky/block light (v11); the twin VS still applies L from
                // its own rule (F10: rgb direction, window: N.y*w).
                dispatcher->render(actorContext, *actor, ::Vec3{0.0f, 0.0f, 0.0f}, pos, rot, false);
                ++drawn;
            } catch (std::exception const& e) {
                ++failed;
                if (failed <= 4) logLine(fmt::format("entity render failed: {}", e.what()));
            } catch (...) {
                ++failed;
            }
        }
        if (!built.entitiesLogged) {
            built.entitiesLogged = true;
            logLine(fmt::format("entities drawn: {}/{} failed={} (sources world={} runtime={} preview={} poseSynced={}){}", drawn,
                                actors.size(), failed, g_entitySrcWorld, g_entitySrcRuntime, g_entitySrcPreview, poseSynced, detail));
        }
        // v39 diagnostic: re-read the entity color constants right after the
        // actor pass. If they changed from what we wrote, something reset
        // them mid-pass; if they are unchanged, the VS sees our values and the
        // colour shift must come from the PSO / CB binding instead.
    } catch (std::exception const& e) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 4)) logLine(fmt::format("entity pass failed: {}", e.what()));
    } catch (...) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 4)) logLine("entity pass failed (unknown)");
    }
}


// One-shot diagnostic for the entity tint/light constants in F10; read-only,
// never modifies anything.

// v15.2: top-right orientation gizmo, like the vanilla structure-block screen.
// v15.3/v15.4/v15.5: proportions matched to the vanilla look measured from
// the reference screenshot (preview inner area ~722 px high): origin sits
// ~0.070*min(w,h) from the top-right corner, the longest axis is ~40 px.
// v15.6: screen-space flat quads instead of 3D bars.  The old bars had a
// cross-section spanned by the other two projected axes, so their on-screen
// width changed with the view direction (fat when viewed along an axis);
// vanilla keeps a constant line width.  Each axis is now one unit quad in
// local X (length) / Y (width) / Z = 0, mapped per frame to screen space:
// X -> proj(axis) * gs, Y -> screen-space perpendicular * W pixels, so the
// line width is exactly W px at every rotation angle.  The gizmo is drawn
// window-only (not in the F10 full-screen pass).
std::mutex                 g_gizmoMutex;
std::optional<::mce::Mesh> g_gizmoMesh[3];  // one unit quad per axis
unsigned                   g_gizmoVertices = 0;
bool                       g_gizmoTried    = false;
bool                       g_gizmoOk       = false;

bool ensureGizmoMesh(::ScreenContext& screen) {
    std::lock_guard<std::mutex> lock(g_gizmoMutex);
    if (g_gizmoTried) return g_gizmoOk;
    g_gizmoTried = true;
    try {
        auto pack = [](float r, float g, float bl, float a) -> unsigned {
            auto u = [](float v) { return static_cast<unsigned>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
            return u(r) | (u(g) << 8) | (u(bl) << 16) | (u(a) << 24);
        };
        unsigned const col[3] = {
            pack(1.00f, 0.00f, 0.00f, 1.0f),
            pack(0.00f, 1.00f, 0.00f, 1.0f),
            pack(0.00f, 0.635f, 1.00f, 1.0f),
        };
        glm::vec2 uv{0.5f, 0.5f};
        try {
            auto const t = ::BlockGraphics::getTextureUVCoordinateSet(std::string{"snow"}, 0, 0);
            if (t._u1 > t._u0 && t._v1 > t._v0)
                uv = glm::vec2{(t._u0 + t._u1) * 0.5f, (t._v0 + t._v1) * 0.5f};
        } catch (...) {
        }
        // Local quad: x in [0,1] along the axis, y in [-0.5,0.5] across the line.
        glm::vec3 const unitQuad[4] = {
            {0.0f, -0.5f, 0.0f}, {1.0f, -0.5f, 0.0f}, {1.0f, 0.5f, 0.0f}, {0.0f, 0.5f, 0.0f}
        };
        bool allOk = true;
        for (int ax = 0; ax < 3; ++ax) {
            ::Tessellator batch(screen.tessellator.mBufferResourceService);
            batch.begin({}, ::mce::PrimitiveMode::QuadList, 8, false);
            auto& data = static_cast<::mce::MeshData&>(batch.mMeshData);
            data.mPositions->clear(); data.mPositions->reserve(8);
            data.mColors->clear();    data.mColors->reserve(8);
            data.mNormals->clear();   data.mNormals->reserve(8);
            data.mTextureUVs[0]->clear(); data.mTextureUVs[0]->reserve(8);
            data.mTextureUVs[1]->clear(); data.mTextureUVs[1]->reserve(8);
            data.mTextureUVs[2]->clear(); data.mTextureUVs[2]->reserve(8);
            static int const wind[2][4] = {{0, 1, 2, 3}, {3, 2, 1, 0}};
            for (auto const& wv : wind) {
                for (int k = 0; k < 4; ++k) {
                    data.mPositions->push_back(unitQuad[wv[k]]);
                    data.mColors->push_back(col[ax]);
                    data.mNormals->push_back(glm::vec4{0, 1, 0, 0});
                    data.mTextureUVs[0]->emplace_back(uv.x, uv.y);
                    data.mTextureUVs[1]->emplace_back(0.0f, 0.0f);
                    data.mTextureUVs[2]->emplace_back(0.0f, 0.0f);
                }
            }
            auto& en = *data.mFieldEnabled;
            en.fill(false);
            en[0] = en[1] = en[4] = en[5] = true;
            unsigned const nVerts = static_cast<unsigned>(data.mPositions->size());
            static_cast<unsigned&>(batch.mCount) = nVerts;
            g_gizmoMesh[ax].emplace(batch.end(::Tessellator::UploadMode::Buffered, "StructFix gizmo", ::SupplementaryFieldAutoGenerationMode{}));
            g_gizmoVertices = nVerts;
            allOk = allOk && g_gizmoMesh[ax] && g_gizmoMesh[ax]->isValid();
        }
        g_gizmoOk = allOk;
        logLine(fmt::format("gizmo: built ok={} vertsPerAxis={} lineUI=0.5 lengthScale=0.062", g_gizmoOk, g_gizmoVertices));
    } catch (...) {
        g_gizmoOk = false;
    }
    return g_gizmoOk;
}

void drawOverlayImpl(
    ::MinecraftUIRenderContext& context, ::RectangleArea const& rect, bool useFrozenSnapshot
) {
    if (!g_open.load() && !g_inPreviewPass.load()) return;
    // sample the engine tick clock ONCE for this
    // whole preview frame -- tick + render alpha (OptiPiston: visualTime =
    // tick - 1 + alpha) -- so every piston arm / moving block of the frame
    // uses the same visual time on the engine's own quantised time base.
    {
        long long tickCounter = 0;
        float     alpha       = 0.0f;
        bool      haveTick    = false;
        try {
            if (::IClientInstance* ci = &context.mClient; ci) {
                if (auto* lvl = ci->getLevel(); lvl) {
                    ::Tick const& t = lvl->getCurrentTick();
                    tickCounter = static_cast<long long>(t.tickID);
                    haveTick    = true;
                }
                alpha = ci->getFrameAlpha();
            }
        } catch (...) {
            haveTick = false;
        }
        // Freeze the piston visual clock for the entire F9 capture window:
        // the 4 RGSS sub-samples x 2 backdrops must see the exact same pose,
        // otherwise any moving piston blurs across the averaged frames.
        if (!::structfix::max_preview::shotActive()) {
            if (haveTick) {
                ::structfix::max_preview::pistonVisualClockSample(tickCounter, alpha);
            } else {
                ::structfix::max_preview::pistonVisualClockSample(-1, alpha);
            }
        }
    }
    ::structfix::max_preview::tickShot();
    struct FrameTimer {
        unsigned long long t0 = nowUs();
        FrameTimer() {
            if (benchActive() && g_timingStages.size() < 2048) g_timingStages.push_back({});
        }
        ~FrameTimer() { noteTiming(g_timingDraw, t0); }
    } frameTimer;

    StageScope stageSetup(kBsSetup);
    // F10 freezes the structure area when it opens (full-screen pass); the
    // window slot / AfterUi passes use the live snapshot so editor changes show up.
    Snapshot snap;
    {
        std::lock_guard<std::mutex> lock(g_snapMutex);
        Snapshot const& src = useFrozenSnapshot ? g_frozenSnap : g_snap;
        if (!src.hasArea) {
            logLine("overlay draw skipped: no preview snapshot");
            return;
        }
        snap = src;
    }
    // Stable real-world region for shader setup.
    ::BlockSource* stableRegion = context.mClient.getRegion();

    // Resolve the applied pack's animated fluid atlas tiles (before building).
    if (!g_fluidTileUVLoaded) refreshFluidAtlasTiles();
    // A new atlas.terrain upload (resource pack / server resource pack) can
    // change the atlas pixel size, fluid tile UVs and which UV edge layer is
    // active; refresh the cached atlas size whenever AtlasBleedGuard saw an
    // upload (it bumps a generation counter for padded AND skipped uploads).
    {
        static std::atomic<uint32_t> s_seenGen{0};
        static std::atomic<bool>     s_haveSeen{false};
        uint32_t const gen  = ::structfix::atlas_bleed_guard::generation();
        bool const     have = s_haveSeen.load(std::memory_order_relaxed);
        if (!have) {
            s_haveSeen.store(true, std::memory_order_relaxed);
            s_seenGen.store(gen, std::memory_order_relaxed);
        } else if (gen != s_seenGen.load(std::memory_order_relaxed)) {
            s_seenGen.store(gen, std::memory_order_relaxed);
            refreshFluidAtlasTiles();
            logLine(fmt::format("atlas.terrain upload #{} -> refreshed atlas size / fluid tile UVs", gen));
        }
    }
    // a resource-pack change (applied/reloaded in-game) moves
    // the atlas tiles; the arm texture cache (pistonArm*.png) was resolved
    // against the OLD pack and would keep pointing at the old / placeholder
    // image.  Detect the move and drop the arm cache once so the next arm
    // draw re-resolves the textures from the current pack.
    {
        static std::array<glm::vec4, 5> lastFluidUV{};
        static bool                     haveLast = false;
        if (haveLast && lastFluidUV != g_fluidTileUV) {
            ::structfix::max_preview::invalidatePistonArmResources();
            logLine("fluid atlas UV changed -> piston arm resource cache invalidated");
        }
        lastFluidUV = g_fluidTileUV;
        haveLast    = true;
    }

    auto& screen = static_cast<::ScreenContext&>(context.mScreenContext);

    // Backdrop:
    //  - F10 full-screen (useFrozenSnapshot): the vanilla editor UI is
    //    cancelled there, so the game world would show through; a full black
    //    backdrop (F9 phases: black -> white -> fade) covers the whole clip.
    //    Also, F10 skips LevelRenderer::renderLevel while g_open, so the
    //    world behind the preview is never drawn: translucent preview
    //    geometry (e.g. glass held by an armor stand) blends over black
    //    instead of letting the world bleed through.
    //  - small window: the editor UI / world frame is the background; the
    //    preview is drawn over it with NO own backdrop.  Known limitation:
    //    translucent preview geometry lets the world behind show through.
    //    Tried and reverted in v18: fillRectangle in the window pass is
    //    batched AFTER the 3D preview draws (same UI batch), so it never
    //    covered the preview.  F10 is the correct-hiding path.
    //
    // The UI batch flush (flushImages + flushText) is kept in BOTH modes:
    // removing it let the 3D pass splice into the editor's still-pending UI
    // batch and tint entities / block entities dark blue-black. Flushing only
    // submits what the UI has already emitted; it paints nothing.
    ::RectangleArea const clip = rect;
    // v0.5.3: F9 screenshot difference matting. While a shot is active the
    // F10 backdrop is black on phase 1 and white on phase 2; the two
    // backbuffer readbacks then solve straight-alpha RGBA (ShotCapture.cpp).
    int const shotP = useFrozenSnapshot ? ::structfix::max_preview::shotPhase() : 0;
    if (useFrozenSnapshot) {
        float const lev = ::structfix::max_preview::shotBackdropLevel();
        ::mce::Color const backdrop{lev, lev, lev, 1.0f};
        if (shotP != 0) {
            static std::atomic<int> s_lastShotP{0};
            if (s_lastShotP.exchange(shotP) != shotP) {
                ::structfix::max_preview::shotTrace(fmt::format(
                    "draw backdrop phase {} color={} rect=({},{})..({},{})",
                    shotP, shotP == 2 ? "WHITE" : shotP == 3 ? "FADE" : "BLACK",
                    clip._x0, clip._y0, clip._x1, clip._y1
                ));
            }
        }
        context.fillRectangle(clip, backdrop, 1.0f);
    }
    context.flushImages(::mce::Color{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f, ::HashedString{"ui_fillColor"});
    context.flushText(0.0f, std::nullopt);
    if (shotP != 0) ::structfix::max_preview::noteShotFrameRendered(shotP);

    float const x0 = clip._x0;
    float const y0 = clip._y0;
    float const w  = clip._x1 - clip._x0;
    float const h  = clip._y1 - clip._y0;
    if (w < 8.0f || h < 8.0f) return;

    float const yaw   = g_yaw.load();
    float const pitch = g_pitch.load();
    // v10: the small window (useFrozenSnapshot == false: window slot / AfterUi
    // pass) keeps the fixed initial zoom (1.0) — a zoom done in F10 must not
    // follow back into the window (the model would overflow the window rect).
    // F10 full-screen (useFrozenSnapshot == true) uses the live g_zoom (wheel);
    // multiplied by the shot tile grid factor during F9 capture (grid=1 today).
    float const zoom  = useFrozenSnapshot
        ? g_zoom.load() * ((shotP == 1 || shotP == 2)
            ? static_cast<float>(::structfix::max_preview::shotTileGrid()) : 1.0f)
        : 1.0f;

    // Quantised camera key.  Geometry (quad streams + quadCenters/activeQuads)
    // is camera independent, so a camera move only needs the sort/upload path;
    // the safety-net idle refresh must not re-tessellate every drag frame.
    auto const makeCamKey = [](float y, float p, float z) -> unsigned long long {
        auto q = [](float v, float s) -> unsigned long long {
            return static_cast<unsigned long long>(static_cast<long long>(std::llround(v * s)) + 1000000000ll);
        };
        unsigned long long k = q(y, 100.0f);            // 0.01 deg
        k = k * 1000003ull + q(p, 100.0f);
        k = k * 1000003ull + q(z, 1000.0f);             // 0.001 zoom
        return k;
    };
    unsigned long long const camKey = makeCamKey(yaw, pitch, zoom);
    stageSetup.finish();

    // ------------------------------------------------------------------
    // Rebuild policy (cache only): rebuild ONLY when the structure box /
    // editor settings changed (snapshot serial) or a block inside the box
    // changed (dirty flag from the BlockChangedEvent listener), or on the
    // first frame / invalid build.  Camera changes (yaw/pitch/zoom) only
    // re-sort and re-upload the existing quads.  The rebuild itself is the
    // only stage that reads the world (buildInto -> getBlock / tessellation);
    // everything else is cheap.
    // ------------------------------------------------------------------
    unsigned long long const frameNow = nowMs();

    ::BlockSource* buildRegion = stableRegion;
    if (!buildRegion) return;

    StageScope stageObserve(kBsObserve);
    // Observe every known piston BEFORE the mesh build / rebuild test.  The
    // timeline then already holds
    // this frame's leg (scheduled on the native tick grid) and its cell
    // ownership, so buildInto hides the moving cells in the very frame the
    // flip is first seen (no "build ran before the flip was observed" gap).
    try {
        observePistonsBeforeBuild(*buildRegion);
    } catch (...) {
    }
    // reverse-look up external pistons from moving_block BEs so
    // their visual timelines (and hidden cells) are ready BEFORE the build.
    try {
        observeExternalPistonsBeforeBuild(
            *buildRegion, ::structfix::max_preview::pistonVisualClockCurrent()
        );
    } catch (...) {
    }
    stageObserve.finish();

    // Publish the box for the BlockChangedEvent listener (flat ints, atomics).
    {
        ::AABB const& a = snap.area;
        g_boxMinX.store(static_cast<int>(std::floor(a.min.x)), std::memory_order_relaxed);
        g_boxMinY.store(static_cast<int>(std::floor(a.min.y)), std::memory_order_relaxed);
        g_boxMinZ.store(static_cast<int>(std::floor(a.min.z)), std::memory_order_relaxed);
        g_boxMaxX.store(static_cast<int>(std::ceil(a.max.x)) - 1, std::memory_order_relaxed);
        g_boxMaxY.store(static_cast<int>(std::ceil(a.max.y)) - 1, std::memory_order_relaxed);
        g_boxMaxZ.store(static_cast<int>(std::ceil(a.max.z)) - 1, std::memory_order_relaxed);
        g_boxActive.store(true, std::memory_order_relaxed);
    }

    // the tessellation hides the cells covered by a moving
    // block that is VISUALLY animating (segLiveForHide).  That
    // hidden set changes with the visual clock, not with the region, so a
    // build must also be forced when the set changes (else the landed block
    // stays hidden after the animation ends / stays visible after it starts).
    std::uint64_t curHiddenSig = 0;
    StageScope stageHidden(kBsHidden);
    try {
        // frame-pinned -- same clock sample as buildInto's
        // hidden-cell decision, so the rebuild trigger and the mesh agree.
        curHiddenSig = ::structfix::max_preview::pistonAnimatingSignatureAt(
            ::structfix::max_preview::pistonVisualClockCurrent()
        );
        // refresh the hidden-set cache here (before the build
        // decision) so a tick-boundary change requests a rebuild in the SAME
        // frame and the build uses the same set the BE pass will publish.
        refreshHiddenCache(*buildRegion, ::structfix::max_preview::pistonVisualClockCurrent());
    } catch (...) {
    }
    stageHidden.finish();
    bool       dirty      = g_boxDirty.exchange(false, std::memory_order_relaxed);
    int        dirtyX = g_boxDirtyX.load(std::memory_order_relaxed);
    int        dirtyY = g_boxDirtyY.load(std::memory_order_relaxed);
    int        dirtyZ = g_boxDirtyZ.load(std::memory_order_relaxed);
    std::vector<::BlockPos> dirtyCells;
    bool dirtyOverflow = false;
    {
        std::lock_guard<std::mutex> lock(g_dirtyCellsMutex);
        dirtyCells.swap(g_pendingDirtyCells);
        dirtyOverflow = g_dirtyOverflow;
        g_dirtyOverflow = false;
    }

    bool needBuild   = false;
    bool fullRebuild = true; // only a plain dirty edit may use chunk incremental
    {
        std::lock_guard<std::mutex> lock(g_builtMutex);
        if (!g_built || !g_built->valid) {
            needBuild = true; // first frame or the last build produced nothing usable
        } else if (g_built->serial != snap.serial || dirty) {
            // camKey is deliberately NOT part of the rebuild test: a camera
            // move only re-sorts/re-uploads in uploadSortedMesh.
            needBuild = true;
            fullRebuild = (g_built->serial != snap.serial);
        } else if (g_built->hiddenSig != curHiddenSig) {
            // the hidden-cell set (owning pistons) changed -> rebuild so the
            // landed block reappears when the animation ends / hides when it
            // starts.
            needBuild = true;
        } else if (g_built->dirLightEpoch != g_dirLightEpoch.load(std::memory_order_relaxed)) {
            // the directional-light switch flipped -> rebuild the
            // static mesh so its normal stream matches the new state.
            needBuild = true;
        } else if (g_hiddenMeshStale.exchange(false, std::memory_order_relaxed)) {
            // the mesh was built with a hidden set the per-frame refresh has
            // since replaced -> rebuild now.
            needBuild = true;
        } else if (g_boxDirty.load(std::memory_order_relaxed)) {
            needBuild = true;
            dirty = true;
            fullRebuild = false;
        } else {
            // v7 safety net: if no dirty event has ever been delivered (listener
            // not wired / event name changed), fall back to a slow 1 s refresh
            // so live edits still appear instead of freezing forever.
            // use the persistent listener latch (bench windows zero
            // g_dirtyEventSeen) and skip the blind timer for large structures
            // (>= 8x8x8), where each full rebuild costs ~36ms while the editor
            // window itself cannot edit blocks; range changes still bump
            // snap.serial and rebuild normally.
            bool const heard = g_dirtyListenerHeard.load(std::memory_order_relaxed);
            size_t const boxCells =
                static_cast<size_t>(std::max(0, g_boxMaxX.load(std::memory_order_relaxed)
                                                - g_boxMinX.load(std::memory_order_relaxed) + 1))
                * static_cast<size_t>(std::max(0, g_boxMaxY.load(std::memory_order_relaxed)
                                                   - g_boxMinY.load(std::memory_order_relaxed) + 1))
                * static_cast<size_t>(std::max(0, g_boxMaxZ.load(std::memory_order_relaxed)
                                                   - g_boxMinZ.load(std::memory_order_relaxed) + 1));
            if (!heard && boxCells < kAutoBenchMinCells && frameNow - g_built->builtMs >= 1000)
                needBuild = true;
            // a failed mesh upload (VBO creation) is retried next frame
            for (auto& g : g_built->layers) {
                if (!g.positions.empty() && (!g.mesh || !g.mesh->isValid())) { needBuild = true; break; }
            }
        }
    }
    if (needBuild) {
        bool const doIncremental = !fullRebuild && !dirtyOverflow && !dirtyCells.empty()
            && g_chunkCache.valid
            && g_chunkCache.dirLightEpoch == g_dirLightEpoch.load(std::memory_order_relaxed);
        unsigned long long const t0 = nowUs();
        Snapshot src = snap;
        src.region   = buildRegion;
        auto built     = std::make_unique<Built>();
        built->serial  = snap.serial;
        built->builtMs = frameNow;
        built->camKey  = camKey;
        built->hiddenSig = curHiddenSig;
        built->dirLightEpoch = g_dirLightEpoch.load(std::memory_order_relaxed);
        int const bn = g_buildCount.fetch_add(1, std::memory_order_relaxed) + 1;
        bool const ok  = buildInto(screen, src, *built, doIncremental, dirtyCells);
        if (!ok) built->valid = false;
        noteTiming(g_timingBuild, t0);
        auto const dtUs = nowUs() - t0;
        if (benchActive() && !g_timingStages.empty())
            g_timingStages.back()[kBsBuild] += dtUs;
        if (bn <= 4 || bn % 20 == 0)
            logLine(fmt::format("build committed #{}: serial={} ok={} dirty={}({},{},{}) mode={} cells={} took={:.2f}ms",
                                bn, built->serial, ok, dirty, dirtyX, dirtyY, dirtyZ,
                                doIncremental ? "incr" : "full", dirtyCells.size(),
                                static_cast<double>(dtUs) / 1000.0));
        // Automatic benchmark on large structures: the structure editor / F10
        // preview blocks typing `/structfix bench`, so sample rolling 10s
        // windows from the render thread whenever the volume >= 8x8x8.
        {
            size_t const cells = static_cast<size_t>(std::max(0.0f, built->size.x))
                * static_cast<size_t>(std::max(0.0f, built->size.y))
                * static_cast<size_t>(std::max(0.0f, built->size.z));
            size_t quads = 0;
            for (auto const& g : built->layers) quads += g.positions.size() / 4;
            if (cells < kAutoBenchMinCells) {
                if (g_benchAutoUntilMs.load(std::memory_order_relaxed) != 0) {
                    g_benchAutoUntilMs.store(0, std::memory_order_relaxed);
                    logBenchReport("auto");
                }
            } else {
                g_autoBenchCells.store(static_cast<int>(std::min<size_t>(cells, std::numeric_limits<int>::max())), std::memory_order_relaxed);
                g_autoBenchQuads.store(static_cast<int>(std::min<size_t>(quads, std::numeric_limits<int>::max())), std::memory_order_relaxed);
                if (g_benchAutoUntilMs.load(std::memory_order_relaxed) == 0
                    && g_benchUntilMs.load(std::memory_order_relaxed) == 0) {
                    clearBenchSamples();
                    g_dirtyEventSeen.store(0, std::memory_order_relaxed);
                    g_dirtyEventInBox.store(0, std::memory_order_relaxed);
                    g_benchAutoUntilMs.store(nowMs() + kAutoBenchWindowMs, std::memory_order_relaxed);
                    logLine(fmt::format("bench [auto] sampling started: cells={} quads={} (>= {}, {}s window)",
                                        cells, quads, kAutoBenchMinCells, kAutoBenchWindowMs / 1000ull));
                }
            }
        }
        std::lock_guard<std::mutex> lock(g_builtMutex);
        g_built = std::move(built);
    }

    std::lock_guard<std::mutex> lock(g_builtMutex);
    // v13: an all-air range has no layers; it still needs the bounding box.
    if (!g_built || !g_built->valid) return;
    auto& built = *g_built;

    bool hasMesh = false;
    for (auto& g : built.layers) {
        if (g.positions.empty()) continue;
        if (!g.mesh || !g.mesh->isValid() || g.meshYaw != yaw || g.meshPitch != pitch) {
            auto const t0 = nowUs();
            uploadSortedMesh(screen, g, yaw, pitch);
            auto const dtUs = nowUs() - t0;
            noteTiming(g_timingUpload, t0);
            if (benchActive() && !g_timingStages.empty())
                g_timingStages.back()[kBsUpload] += dtUs;
        }
        if (g.mesh && g.mesh->isValid() && g.vertices > 0) hasMesh = true;
    }
    // v13: do NOT return here when hasMesh is false — the bounding-box mesh
    // is built below even for an all-air structure range.

    // Build the bounding-box line mesh once per built geometry, even when the
    // range is all air.  Controlled by the editor toggle "Show Bounding Box"
    // (snap.showBB) and the F10 pass gate (g_bboxInF10).
    {
        StageScope stage(kBsBbox);
        auto buildBoxMesh = [&](Built& b) -> bool {
            if (b.boxTried) return b.boxOk;
            b.boxTried = true;
            b.boxOk    = false;
            if (!snap.showBB) return false;
            glm::vec3 const c{built.center};
            b.boxMin    = glm::vec3{snap.area.min.x, snap.area.min.y, snap.area.min.z} - c;
            b.boxMax    = glm::vec3{snap.area.max.x, snap.area.max.y, snap.area.max.z} - c;
            b.boxOrigin = snap.origin - c;
            glm::vec3 const o{b.boxOrigin};
            // exact vanilla colours measured by the user
            auto pack = [](float r, float g, float bl, float a) -> unsigned {
                auto u = [](float v) { return static_cast<unsigned>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
                return u(r) | (u(g) << 8) | (u(bl) << 16) | (u(a) << 24);
            };
            unsigned const cRed   = pack(1.00f, 0.00f, 0.00f, 1.0f);
            unsigned const cGreen = pack(0.00f, 1.00f, 0.00f, 1.0f);
            unsigned const cBlue  = pack(0.00f, 0.635f, 1.00f, 1.0f);
            unsigned const cWhite = pack(1.00f, 1.00f, 1.00f, 1.0f);
            auto nearEq = [](float a, float c) { return std::abs(a - c) < 1e-3f; };

            // v11.11 FRAME, FLUSH ON THE BOX: per-face border rings that lie
            // entirely INSIDE the face rectangle and are extruded OUTWARD.
            //
            //   * every face carries a square ring of width w along its border
            //     (vanilla: 12 edges, each face draws its own outline);
            //   * the ring is FLUSH with the face rectangle: a band occupies
            //     [edge, edge +- w] TOWARD the face centre (the v11.5/v12.5
            //     band straddled the edge by +-hw, so half of it stuck out
            //     into the neighbouring block cell -> "实心管侵入方块");
            //   * the band is extruded OUTWARD along the face normal by `depth`
            //     = 1/128 block: its inner surface lies on the block face, the
            //     outer surface 1/128 outside.  Nothing is inside the box and
            //     the wire footprint equals the box;
            //   * 45deg FRAME MITRE at the face corners: on the face the four
            //     bands meet along the diagonal through the box corner point C
            //     (the corner square [C, C+w]^2 is cut by the diagonal from C to
            //     the inner corner): band along t keeps the region where
            //     (t - tCorner)*in_t >= (f - fSide)*in_f (a <= b).  This is a
            //     trapezoid whose inner long side is shorter by w at each end;
            //   * the SAME trapezoid is used at the inner (box plane) and outer
            //     (extruded) faces, so the mitre plane is perpendicular to the
            //     face -> 90deg cross-section, no twist;
            //   * because the bands sit INSIDE the face, bands of two adjacent
            //     faces only touch along the edge line (measure zero): no
            //     cross-face overlap, no colour stabbing at the corners (verified
            //     by sampling: 0 multi-band overlap, 0 intrusion into the box).
            //
            // colours: an edge running along X/Y/Z through the structure origin
            // is red/green/blue, the other 9 edges white.
            float const w     = 1.0f / 64.0f;  // line width = 1/4 texture pixel
            float const depth = 1.0f / 128.0f; // outward extrusion thickness
            glm::vec3 const lo = b.boxMin, hi = b.boxMax;
            auto axisOf  = [](glm::vec3 const& v, int ax) -> float { return ax == 0 ? v.x : (ax == 1 ? v.y : v.z); };
            auto setAxis = [](glm::vec3& v, int ax, float val) { if (ax == 0) v.x = val; else if (ax == 1) v.y = val; else v.z = val; };
            // Colour of a cube edge: red/green/blue when the edge runs along
            // X/Y/Z through the structure-origin corner, otherwise white.
            auto edgeColour = [&](int alongAxis, glm::vec3 const& fixedPt) -> unsigned {
                if (alongAxis == 0) {
                    if (nearEq(fixedPt.y, o.y) && nearEq(fixedPt.z, o.z)) return cRed;
                } else if (alongAxis == 1) {
                    if (nearEq(fixedPt.x, o.x) && nearEq(fixedPt.z, o.z)) return cGreen;
                } else {
                    if (nearEq(fixedPt.x, o.x) && nearEq(fixedPt.y, o.y)) return cBlue;
                }
                return cWhite;
            };

            ::Tessellator batch(screen.tessellator.mBufferResourceService);
            // 6 faces * 4 bands * 6 quads = 144 quads, both windings -> 288.
            // faces: 6 faces * 4 bands * 6 quads * 2 windings = 288 quads
            size_t const nQuads = 6 * 4 * 6 * 2;
            batch.begin({}, ::mce::PrimitiveMode::QuadList, static_cast<int>(nQuads * 4), false);
            auto& data = static_cast<::mce::MeshData&>(batch.mMeshData);
            data.mPositions->clear(); data.mPositions->reserve(nQuads * 4);
            data.mColors->clear();    data.mColors->reserve(nQuads * 4);
            data.mNormals->clear();   data.mNormals->reserve(nQuads * 4);
            data.mTextureUVs[0]->clear(); data.mTextureUVs[0]->reserve(nQuads * 4);
            data.mTextureUVs[1]->clear(); data.mTextureUVs[1]->reserve(nQuads * 4);
            data.mTextureUVs[2]->clear(); data.mTextureUVs[2]->reserve(nQuads * 4);
            glm::vec2 boxUV{0.0f, 0.0f};
            {
                static std::atomic<int> uvLogged{0};
                try {
                    auto const t = ::BlockGraphics::getTextureUVCoordinateSet(std::string{"snow"}, 0, 0);
                    if (t._u1 > t._u0 && t._v1 > t._v0)
                        boxUV = glm::vec2{(t._u0 + t._u1) * 0.5f, (t._v0 + t._v1) * 0.5f};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(uvLogged, 2))
                        logLine(fmt::format("bbox wireframe: white tile uv=({:.6f},{:.6f})", boxUV.x, boxUV.y));
                } catch (...) {
                }
            }
            auto pushQuad = [&](glm::vec3 const q[4], unsigned col) {
                static int const wind[2][4] = {{0, 1, 2, 3}, {3, 2, 1, 0}};
                for (auto const& wv : wind) {
                    for (int k = 0; k < 4; ++k) {
                        data.mPositions->push_back(q[wv[k]]);
                        data.mColors->push_back(col);
                        data.mNormals->push_back(glm::vec4{0, 1, 0, 0});
                        data.mTextureUVs[0]->emplace_back(boxUV.x, boxUV.y);
                        data.mTextureUVs[1]->emplace_back(0.0f, 0.0f);
                        data.mTextureUVs[2]->emplace_back(0.0f, 0.0f);
                    }
                }
            };
            // pt(nAx, fAx, tAx, normalValue, fixedValue, tangentValue):
            // a point whose coordinates on the three axes are given.
            auto mkPt = [&](int nAx, int fAx, int tAx, float nv, float fv, float tv) -> glm::vec3 {
                glm::vec3 v{0.0f};
                setAxis(v, nAx, nv);
                setAxis(v, fAx, fv);
                setAxis(v, tAx, tv);
                return v;
            };
            struct FaceDef { int nAx; float nSign; int uAx; int vAx; };
            static FaceDef const faces[6] = {
                {0, -1.0f, 1, 2}, {0, 1.0f, 1, 2},
                {1, -1.0f, 0, 2}, {1, 1.0f, 0, 2},
                {2, -1.0f, 0, 1}, {2, 1.0f, 0, 1},
            };
            for (auto const& f : faces) {
                float const nval  = f.nSign > 0 ? axisOf(hi, f.nAx) : axisOf(lo, f.nAx);
                float const planeIn  = nval;                      // on the block face
                float const planeOut = nval + f.nSign * depth;    // extruded OUTWARD
                // the 4 sides of the face ring: each band runs along `tAx` and
                // hugging the border `fAx = fSide` going inward (in_f).
                struct Side { int fAx; float fSide; float in_f; int tAx; };
                int const a0 = f.uAx, a1 = f.vAx;
                float const uLo = axisOf(lo, a0), uHi = axisOf(hi, a0);
                float const vLo = axisOf(lo, a1), vHi = axisOf(hi, a1);
                Side const sides[4] = {
                    {a1, vLo, +1.0f, a0}, {a1, vHi, -1.0f, a0},
                    {a0, uLo, +1.0f, a1}, {a0, uHi, -1.0f, a1},
                };
                for (auto const& sd : sides) {
                    // band cross-section in the face plane: from the border line
                    // (fSide) inward by w, so its footprint stays inside the box
                    float const fEdge = sd.fSide;                 // on the box edge
                    float const fIn   = sd.fSide + sd.in_f * w;   // one band width inside
                    int const tAx = sd.tAx;
                    float const tLo = axisOf(lo, tAx), tHi = axisOf(hi, tAx);
                    // 45deg frame mitre through the corner point: at a t end the
                    // band keeps (t - tEnd)*in_t >= (f - fEdge)*in_f.
                    // => at the edge line (f=fEdge) the band reaches the corner,
                    //    at the inner line (f=fIn) it is inset by w.
                    // v11.13: the OUTER plane (the extruded visible surface) has
                    // its outer line pushed outward by `depth` as well, so its
                    // mitre tip lands on the OUTER corner point O = C + s*depth
                    // instead of the box corner C.  The 3 faces' outer tips then
                    // all converge at the same point O (the 3 colours meet in a
                    // clean Y, the "tip reaches the end"), no corner cap needed.
                    // On the outer plane: outer line f = fEdge - in_f*depth,
                    // tip t = tEnd - in_t*depth; inner line f = fIn, t = tEnd + in_t*w
                    // (collinear with the 45deg diagonal through O).
                    auto tAt = [&](bool atHi, bool atInner) -> float {
                        float const tEnd = atHi ? tHi : tLo;
                        float const in_t = atHi ? -1.0f : +1.0f;
                        float const a = atInner ? w : 0.0f; // (f-fEdge)*in_f
                        return tEnd + in_t * a;
                    };
                    float const fEdgeOut = fEdge - sd.in_f * depth; // outer-plane outer line
                    // tip shift: t = tEnd - in_t*depth (lo end in_t=+1 -> tLo-depth; hi end in_t=-1 -> tHi+depth)
                    glm::vec3 const oLoE = mkPt(f.nAx, sd.fAx, tAx, planeOut, fEdgeOut, tLo - depth);
                    glm::vec3 const oHiE = mkPt(f.nAx, sd.fAx, tAx, planeOut, fEdgeOut, tHi + depth);
                    glm::vec3 const oLoI = mkPt(f.nAx, sd.fAx, tAx, planeOut, fIn, tAt(false, true));
                    glm::vec3 const oHiI = mkPt(f.nAx, sd.fAx, tAx, planeOut, fIn, tAt(true, true));
                    glm::vec3 const iLoE = mkPt(f.nAx, sd.fAx, tAx, planeIn, fEdge, tAt(false, false));
                    glm::vec3 const iHiE = mkPt(f.nAx, sd.fAx, tAx, planeIn, fEdge, tAt(true, false));
                    glm::vec3 const iLoI = mkPt(f.nAx, sd.fAx, tAx, planeIn, fIn, tAt(false, true));
                    glm::vec3 const iHiI = mkPt(f.nAx, sd.fAx, tAx, planeIn, fIn, tAt(true, true));
                    // colour: the edge along tAx on the box border line
                    glm::vec3 colPt{0, 0, 0};
                    setAxis(colPt, sd.fAx, fEdge);
                    setAxis(colPt, f.nAx, nval);
                    unsigned const col = edgeColour(tAx, colPt);
                    // 6 quads: outer face (on the extrude plane), inner face (on
                    // the block face), 2 long sides, 2 mitre end faces.
                    glm::vec3 const qOuter[4] = {oLoE, oHiE, oHiI, oLoI};
                    glm::vec3 const qInner[4] = {iLoE, iHiE, iHiI, iLoI};
                    glm::vec3 const qLongA[4] = {oLoE, oHiE, iHiE, iLoE};
                    glm::vec3 const qLongB[4] = {oLoI, oHiI, iHiI, iLoI};
                    glm::vec3 const qEndLo[4] = {oLoE, oLoI, iLoI, iLoE};
                    glm::vec3 const qEndHi[4] = {oHiE, oHiI, iHiI, iHiE};
                    pushQuad(qOuter, col);
                    pushQuad(qInner, col);
                    pushQuad(qLongA, col);
                    pushQuad(qLongB, col);
                    pushQuad(qEndLo, col);
                    pushQuad(qEndHi, col);
                }
            }
            auto& en = *data.mFieldEnabled;
            en.fill(false);
            en[0] = en[1] = en[4] = en[5] = true;
            // corner clipping retriangulates faces, so use the real vertex count
            unsigned const nVerts = static_cast<unsigned>(data.mPositions->size());
            static_cast<unsigned&>(batch.mCount) = nVerts;
            b.boxMesh.emplace(batch.end(::Tessellator::UploadMode::Buffered, "StructFix bbox", ::SupplementaryFieldAutoGenerationMode{}));
            b.boxVertices = nVerts;
            b.boxOk = b.boxMesh && b.boxMesh->isValid();
            logLine(fmt::format(
                "bbox wireframe: built ok={} showBB={} width={:.5f} depth={:.5f} flush=insideFace mitre=45deg extrude=outward verts={} min=({:.1f},{:.1f},{:.1f}) max=({:.1f},{:.1f},{:.1f}) origin=({:.1f},{:.1f},{:.1f})",
                b.boxOk, snap.showBB, w, depth, nVerts, b.boxMin.x, b.boxMin.y, b.boxMin.z, b.boxMax.x, b.boxMax.y, b.boxMax.z,
                b.boxOrigin.x, b.boxOrigin.y, b.boxOrigin.z));
            return b.boxOk;
        };
        if (!useFrozenSnapshot || g_bboxInF10.load(std::memory_order_relaxed)) buildBoxMesh(built);
    }

    StageScope stagePreDraw(kBsPreDraw);
    ::IClientInstance& client       = context.mClient;
    auto*              lightTexture = client.getLightTexture();
    if (!lightTexture) return;

    // v13: the moving renderer provides the opaque block material + atlas
    // also used by the bounding-box mesh, so fetch it even when hasMesh is
    // false (all-air range).
    ::MovingBlockActorRenderer* moving = static_cast<::MovingBlockActorRenderer*>(
        client.getBlockEntityRenderDispatcher().mRenderers.get()[::BlockActorRendererId::MovingBlock].get()
    );
    if (!moving) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 4)) logLine("missing moving block renderer");
        hasMesh = false;
    }
    // v13: continue to the 3D pass whenever either block geometry OR the
    // bounding box needs drawing; drawMeshLayer / drawBlockEntities / drawEntities
    // handle empty geometry on their own.
    bool const gizmoOk  = ensureGizmoMesh(screen);
    // v0.5.3: F9 screenshot captures the model only (no gizmo, no bbox wire).
    bool const shotSuppress = ::structfix::max_preview::shotActive();
    // v15.5: the gizmo is window-only; the F10 full-screen pass (frozen
    // snapshot) no longer draws it, so it must not keep the pass alive.
    bool const gizmoDraw = gizmoOk && moving && !useFrozenSnapshot && !shotSuppress;
    bool const boxReady = built.boxOk && built.boxMesh && built.boxMesh->isValid() && moving
        && (!useFrozenSnapshot || g_bboxInF10.load(std::memory_order_relaxed)) && !shotSuppress;
    if (!hasMesh && !boxReady && !gizmoDraw) {
        return;
    }

    Eye const   e     = eyeDir(yaw, pitch);
    float scale = fitScale(built.size, w, h) * std::max(zoom, 0.05f);
    auto const  r     = projectPoint(e, yaw, 1, 0, 0);
    auto const  u     = projectPoint(e, yaw, 0, 1, 0);
    auto const  f     = projectPoint(e, yaw, 0, 0, 1);

    float depth = 0.0f, middle = 0.0f, nearZ = 0.0f;
    // F10 uses an orthographic projection: translating the WORLD matrix along
    // screen z changes ONLY NDC depth, never screen x/y. We use that for a tiny
    // depth bias on the translucent pass (see drawMeshLayer(1, true) below), so
    // coplanar block-entity faces (e.g. the chest latch) win the depth test
    // against water without any geometry nudge or seam between water cells.
    float baseW = 1.0f, stepZ = 0.0f;
    try {
        if (!screen.camera.viewMatrixStack->stack->empty() && !screen.camera.projectionMatrixStack->stack->empty()
            && !screen.camera.worldMatrixStack->stack->empty()) {
            glm::mat4 clipM = *screen.camera.projectionMatrixStack->top()._m * *screen.camera.viewMatrixStack->top()._m
                            * *screen.camera.worldMatrixStack->top()._m;
            glm::vec4 base = clipM * glm::vec4(x0 + w / 2.0f, y0 + h / 2.0f, 0.0f, 1.0f);
            glm::vec4 step = clipM * glm::vec4(x0 + w / 2.0f, y0 + h / 2.0f, 1.0f, 1.0f) - base;
            baseW          = base.w;
            stepZ          = step.z;
            float     half = 0.5f * std::sqrt(built.size.x * built.size.x + built.size.y * built.size.y + built.size.z * built.size.z);
            if (std::abs(step.z) > 1e-12f && std::abs(step.w) < 1e-6f && std::abs(base.w) > 1e-6f && half > 0) {
                auto  at      = [&](float ndc) { return (ndc * base.w - base.z) / step.z; };
                float nearest = at(kPreviewNear), farthest = at(kPreviewFar);
                nearZ         = nearest;
                middle        = (nearest + farthest) / 2.0f;
                depth         = (farthest - nearest) / (2.0f * half);
            }
        }
    } catch (...) {
    }
    // World-z delta for a +1e-6 NDC depth shift (screen x/y unchanged).
    constexpr float kDepthUnitNdc = 1e-6f;
    float const depthUnitZ = (std::abs(stepZ) > 1e-12f && std::abs(baseW) > 1e-6f)
        ? (kDepthUnitNdc * baseW / stepZ)
        : 0.0f;

    // Physical-pixel alignment (anti-crispness / edge shimmer): UI coordinates
    // are logical pixels scaled by the live GUI scale, so a fractional model
    // centre or per-block scale lands on half physical pixels and smears
    // straight block edges across two pixel columns (and makes axis-aligned
    // edges shimmer while zooming/dragging).  Snap both the model centre and
    // the per-block scale onto the physical pixel grid; 1 physical pixel per
    // block is the smallest representable step.  This is exact for the 1-6
    // axis views and removes sub-pixel jitter for free angles without changing
    // the projection or the vanilla look.
    float guiScale = 1.0f;
    try {
        float const s = client.getGuiScale();
        if (std::isfinite(s) && s >= 1.0f) guiScale = s;
    } catch (...) {
    }
    float const pxStep   = 1.0f / guiScale;
    float const rawScale = scale;
    scale                = std::max(pxStep, std::round(scale / pxStep) * pxStep);
    float const cx = std::round((x0 + w / 2.0f) * guiScale) / guiScale;
    float const cy = std::round((y0 + h / 2.0f) * guiScale) / guiScale;

    // F9 optional 16x RGSS jitter supersampling (shotSupersample, default off):
    // during capture each black/white frame shifts the model centre by a
    // sub-physical-pixel offset so averaging the readbacks yields coverage AA.
    // The general tiled-canvas formula is kept here for the 2x tiled variant:
    // a (grid*w, grid*h) canvas places the model centre at (grid*w/2,grid*h/2),
    // so quadrant (ix,iy) shifts by ((grid-1)/2 - ix)*w, ((grid-1)/2 - iy)*h
    // relative to the viewport centre.  With grid=1 (current) shift is 0 and
    // only the jitter offset applies.  Note: never use (grid/2 - ix)*w, which
    // over-shifts by half a viewport and tears the stitched image.
    float shiftX = 0.0f, shiftY = 0.0f, jx = 0.0f, jy = 0.0f;
    if (useFrozenSnapshot && (shotP == 1 || shotP == 2)) {
        ::structfix::max_preview::ShotRenderState const st = ::structfix::max_preview::shotRenderState();
        if (st.tileIndex >= 0) {
            int const grid = ::structfix::max_preview::shotTileGrid();
            int const ix   = st.tileIndex % grid;
            int const iy   = st.tileIndex / grid;
            shiftX = ((grid - 1) * 0.5f - static_cast<float>(ix)) * w;
            shiftY = ((grid - 1) * 0.5f - static_cast<float>(iy)) * h;
            jx     = st.jitterX / guiScale;
            jy     = st.jitterY / guiScale;
        }
    }

    glm::mat4 model{1.0f};
    model[0] = {scale * r.right, scale * r.down, -depth * r.toward, 0.0f};
    model[1] = {scale * u.right, scale * u.down, -depth * u.toward, 0.0f};
    model[2] = {scale * f.right, scale * f.down, -depth * f.toward, 0.0f};
    model[3] = {cx + shiftX + jx, cy + shiftY + jy, middle, 1.0f};
    static std::atomic<int> alignLogged{0};
    if (verboseLogging() && ::structfix::preview::diagLogCapped(alignLogged, 4))
        logLine(fmt::format("pixel align: guiScale={:.3f} scale {:.4f}->{:.4f} centre ({:.3f},{:.3f})",
                            guiScale, rawScale, scale, cx, cy));

    g_f10Model           = model;
    g_modelBuildScale    = scale;
    g_modelBuildDepth    = depth;
    // ------------------------------------------------------------------
    // 0.4.7 entity / block-entity lighting: WORLD = pure rotation.
    //
    // The entity VS computes N = normalize(Bones * u_model * NORMAL) with
    // u_model == WORLD, then uses N.y as the up/down lighting term. The UI
    // preview pushes the camera-aligned `model` (which bakes the whole camera
    // track: rotation + scale + translation) as WORLD, so N.y became a
    // SCREEN-space component: top faces (world +Y) went dark, bottoms bright,
    // side brightness shifted with pitch.
    //
    // Fix without touching PROJ or the block mesh: keep `model` exactly as
    // before for the self-written block mesh and for the actor positions, and
    // only swap the WORLD stack during the actor passes to the ROTATION PART
    // of `model` (orthonormalised columns). With WORLD = R the normal transform
    // drops the UI camera rotation (World-space Y again), while the actor
    // pass's geometry still uses the same `model` translation/scale, so
    // positions do not move. (An earlier attempt pushed PROJ too and produced
    // an empty frame: the engine rebuilds WVP from its own state.)
    // ------------------------------------------------------------------
    // 0.4.6 camera alignment: push `model` onto WORLD so P·V·W sends the
    // local block mesh and actor vertices to the screen. MatrixStackRef's
    // destructor pops this single frame automatically — never pop manually
    // (double-popping removed the engine's own frame and blanked the screen).
    // ------------------------------------------------------------------
    auto worldRef = screen.camera.worldMatrixStack->push(false);
    worldRef.stack->_isDirty = true;
    worldRef.mat->_m         = model;
    try {
        ::BrightnessPair bright;
        bright.sky->mValue   = 15;
        bright.block->mValue = 15;
        auto setupLight = [&] {
            if (!stableRegion) return;
        ::ActorShaderManager::setupShaderParameters(
            screen, *stableRegion, bright, glm::vec4{1, 1, 1, 1}, 1.0f, false, *lightTexture, ::Vec2{1.0f, 1.0f}, ::Vec4{0, 0, 1, 1}
        );
        };
        bindF10TileLightSlot(screen);
        setupLight();
        writeF10TileLightWImpl();
        // v42 draw order:
        //   1) opaque block mesh (depth writes)
        //   2) block entities
        //   3) actors (armor stands, mobs, ...)
        //   4) translucent block mesh (glass, water; blended, depth-tested)
        // Drawing the blend layers last is the vanilla order: when glass was
        // drawn before the actors its depth write rejected every actor behind
        // it, so entities behind glass disappeared. Translucent layers only
        // blend over what is already in the colour buffer, and their depth
        // write is off in the block materials, so actors drawn earlier stay
        // visible through glass.
        auto drawMeshLayer = [&](bool blendPass) {
            if (!hasMesh || !moving) return;
            diagMaterialSamplers();
            std::variant<std::monostate, ::mce::TexturePtr, ::mce::ClientTexture, ::mce::ServerTexture> texture{
                moving->mAtlasTexture.get()};
            ::mce::MaterialPtr const blendMaterial =
                moving->mBlockMaterials[static_cast<int>(::BlockRenderLayer::RenderlayerBlend)].get();
            for (auto& g : built.layers) {
                if (!g.mesh || !g.mesh->isValid() || g.vertices == 0) continue;
                bool const blend = g.layer == ::BlockRenderLayer::RenderlayerBlend
                    || g.layer == ::BlockRenderLayer::RenderlayerDeferredWater
                    || g.layer == ::BlockRenderLayer::RenderlayerRayTracedWater;
                if (blend != blendPass) continue;
                ::mce::MaterialPtr material = moving->mBlockMaterials[static_cast<int>(g.layer)].get();
                if (!material.mRenderMaterialInfoPtr) {
                    static std::atomic<int> logged{0};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 8)) logLine(fmt::format("layer {} material null", static_cast<int>(g.layer)));
                    material = blendMaterial;
                    if (!material.mRenderMaterialInfoPtr) continue;
                }
                // diagnostic: dump the sampler state bytes once per layer
                {
                    static std::atomic<int> dumped{0};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(dumped, 8)) {
                        try {
                            auto const& rm = *material.mRenderMaterialInfoPtr->mPtr;
                            auto const* raw = reinterpret_cast<unsigned char const*>(&rm.samplerStateDescriptions);
                            std::string hex;
                            for (size_t i = 0; i < 96; ++i) {
                                hex += fmt::format("{:02x}", raw[i]);
                                if ((i & 11) == 11) hex += ' ';
                            }
                            logLine(fmt::format(
                                "[uvdiag] layer={} sampler bytes: {}", static_cast<int>(g.layer), hex));
                        } catch (...) {}
                    }
                }
                g.mesh->renderMesh(screen, material, texture, 0, g.vertices, ::OffscreenCaptureDescription{}, nullptr);
            }
        };
        auto drawEntityPass = [&] { drawEntities(context, screen, built, snap.area); };
    stagePreDraw.finish();
        // 1) opaque block mesh
        {
        StageScope stage(kBsMeshOpaque);
        drawMeshLayer(false);
        writeF10TileLightWImpl();
        }
        // 2) block entities (per-BE depth bias applied inside drawBlockEntities)
        {
        StageScope stage(kBsBE);
        drawBlockEntities(context, screen, built, *buildRegion, snap.area, depthUnitZ);
        worldRef.stack->_isDirty = true;
        writeF10TileLightWImpl();
        }
        // 3) actors
        {
        StageScope stage(kBsActors);
        drawEntityPass();
        }
        // 4) v15.2: bounding-box wireframe, drawn BEFORE the translucent pass.
        // Per-face SOLID band prisms with rectangular 90deg cross-section,
        // extruded OUTWARD from the block faces by 1/128 block (wire == box
        // size, no nudge).  Opaque block material (depth test + write on) so
        // edges behind opaque blocks stay hidden like vanilla, while glass /
        // water (translucent, blended later) can no longer depth-occlude the
        // wireframe: everything transparent is drawn after the box, and the
        // box's outer plane (1/128 outside the face) stays in front of glass
        // at the boundary.  Cache-once path: renderMesh(screen, ...).
        {
        StageScope stage(kBsWire);
        if (boxReady) {
            try {
                ::mce::MaterialPtr material = moving->mBlockMaterials[static_cast<int>(::BlockRenderLayer::RenderlayerOpaque)].get();
                if (!material.mRenderMaterialInfoPtr) {
                    material = moving->mBlockMaterials[static_cast<int>(::BlockRenderLayer::RenderlayerBlend)].get();
                }
                if (material.mRenderMaterialInfoPtr) {
                    std::variant<std::monostate, ::mce::TexturePtr, ::mce::ClientTexture, ::mce::ServerTexture> texture{
                        moving->mAtlasTexture.get()};
                    built.boxMesh->renderMesh(screen, material, texture, 0, built.boxVertices, ::OffscreenCaptureDescription{}, nullptr);
                    static std::atomic<int> drawnLogged{0};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(drawnLogged, 4)) logLine("bbox wireframe: drawn (opaque block material, solid bands, rect90, outward; before translucent)");
                } else {
                    static std::atomic<int> nullLogged{0};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(nullLogged, 4)) logLine("bbox wireframe: block material null");
                }
            } catch (std::exception const& e) {
                static std::atomic<int> elog{0};
                if (verboseLogging() && ::structfix::preview::diagLogCapped(elog, 4)) logLine(fmt::format("bbox wireframe draw failed: {}", e.what()));
            } catch (...) {
                static std::atomic<int> elog{0};
                if (verboseLogging() && ::structfix::preview::diagLogCapped(elog, 4)) logLine("bbox wireframe draw failed (unknown)");
            }
        }
        }
        // 5) translucent block mesh (glass / water) last, on top of the actors.
        // Push it +1e-6 NDC farther for this pass only, so opaque blocks (0),
        // normal BEs (-1e-6) and actors (0) win coplanar depth tests against
        // water, while the piston-arm BE (+6e-5) loses to water. Screen
        // position and water-to-water seams stay untouched.
        // Restore the matrix afterwards (worldRef pops on exit).
        {
        StageScope stage(kBsMeshBlend);
        if (depthUnitZ != 0.0f) {
            (*worldRef.mat->_m)[3].z += depthUnitZ;
            worldRef.stack->_isDirty = true;
        }
        drawMeshLayer(true);
        // moving glass (blend-layer moving blocks) drawn in
        // the same translucent pass, AFTER the static glass/water -- same
        // depth state and order as a static glass layer (no z-fight with the
        // static glass, and it depth-tests against the self-drawn arms).
        if (!g_mbBlendPending.empty()) {
            try {
                drawMovingBlocksBatch(context, screen, g_mbBlendPending, 1);
            } catch (...) {
            }
            g_mbBlendPending.clear();
        }
        if (depthUnitZ != 0.0f) {
            (*worldRef.mat->_m)[3].z -= depthUnitZ;
            worldRef.stack->_isDirty = true;
        }
        }
        // 6) v15.2: top-right orientation gizmo (structure editor window only;
        // v15.5: not drawn in the F10 full-screen pass).  Same rotation
        // as the structure model, fixed pixel size at the near plane, drawn
        // last so transparent layers and the wireframe cannot cover it.
        {
        StageScope stage(kBsGizmo);
        if (gizmoDraw) {
            try {
                ::mce::MaterialPtr material = moving->mBlockMaterials[static_cast<int>(::BlockRenderLayer::RenderlayerOpaque)].get();
                if (!material.mRenderMaterialInfoPtr) {
                    material = moving->mBlockMaterials[static_cast<int>(::BlockRenderLayer::RenderlayerBlend)].get();
                }
                if (material.mRenderMaterialInfoPtr) {
                    // v15.3: vanilla proportions (reference preview inner height 722 px):
                    // origin 49 px from the top/right inner edges, longest axis 41 px.
                    // v15.6: each axis quad is mapped to screen space separately so
                    // the line width is a fixed pixel count at every rotation angle.
                    // v15.8: calibrated against the vanilla front-view screenshot
                    // (preview rect 241 UI px high, GUI scale 4 = 964 physical px):
                    // origin 66 px from the top/right content corner, axes 60 px
                    // long, lines 2 px thick, opaque pure RGB.  In UI units:
                    // gs = 0.062*min -> 60 px at scale 4; lw = 0.5 -> 2 px;
                    // margin ~0.007*min -> 6.5 px clearance at the corner.
                    float const gs  = std::min(w, h) * 0.062f;
                    float const mgn = std::max(1.5f, std::min(w, h) * 0.007f);
                    float const lw  = 0.5f;  // fixed line width in UI pixels
                    glm::vec2 const gox{x0 + w - mgn - gs, y0 + mgn + gs};
                    Projected const axes[3] = {r, u, f};
                    static int const drawOrder[3] = {2, 1, 0};  // blue, green, red on top
                    std::variant<std::monostate, ::mce::TexturePtr, ::mce::ClientTexture, ::mce::ServerTexture> texture{
                        moving->mAtlasTexture.get()};
                    for (int oi = 0; oi < 3; ++oi) {
                        int const       ax = drawOrder[oi];
                        glm::vec2 const d{gs * axes[ax].right, gs * axes[ax].down};
                        float const     len = std::sqrt(d.x * d.x + d.y * d.y);
                        if (len < 0.5f) continue;  // axis points at the camera: nothing to draw
                        glm::vec2 const dir{d.x / len, d.y / len};
                        glm::vec2 const nrm{-dir.y, dir.x};
                        glm::mat4       gizmoModel{1.0f};
                        gizmoModel[0] = {d.x, d.y, 0.0f, 0.0f};
                        gizmoModel[1] = {lw * nrm.x, lw * nrm.y, 0.0f, 0.0f};
                        gizmoModel[2] = {0.0f, 0.0f, 1e-4f, 0.0f};
                        gizmoModel[3] = {gox.x, gox.y, nearZ, 1.0f};
                        auto gizmoRef = screen.camera.worldMatrixStack->push(false);
                        gizmoRef.stack->_isDirty = true;
                        gizmoRef.mat->_m         = gizmoModel;
                        g_gizmoMesh[ax]->renderMesh(screen, material, texture, 0, 8u, ::OffscreenCaptureDescription{}, nullptr);
                    }
                    static std::atomic<int> glogged{0};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(glogged, 3)) logLine(fmt::format("gizmo: drawn at ({:.1f},{:.1f}) scale={:.1f} lineWidthPx={:.1f}",
                                                                      gox.x, gox.y, gs, lw));
                }
            } catch (std::exception const& e) {
                static std::atomic<int> glog{0};
                if (verboseLogging() && ::structfix::preview::diagLogCapped(glog, 3)) logLine(fmt::format("gizmo: draw failed: {}", e.what()));
            } catch (...) {
                static std::atomic<int> glog{0};
                if (verboseLogging() && ::structfix::preview::diagLogCapped(glog, 3)) logLine("gizmo: draw failed (unknown)");
            }
        }
        if (!built.drawLogged) {
            built.drawLogged = true;
            if (buildDiagLog()) {
                std::string layers;
                for (auto& g : built.layers) layers += fmt::format(" {}:{}", static_cast<int>(g.layer), g.positions.size() / 4);
                logLine(fmt::format(
                    "drawing mesh: layers{} region={} scale={:.3f} depth={:.5f} middle={:.3f} rect=({:.0f},{:.0f})..({:.0f},{:.0f})", layers,
                    static_cast<void*>(buildRegion), scale, depth, middle, x0, y0, x0 + w, y0 + h
                ));
            }
        }
        }
    } catch (std::exception const& e) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 8)) logLine(fmt::format("draw failed: {}", e.what()));
        return;
    } catch (...) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 8)) logLine("draw failed (unknown)");
        return;
    }
}

void drawOverlay(
    ::MinecraftUIRenderContext& context, ::RectangleArea const& rect, bool useFrozenSnapshot
) {
    try {
        drawOverlayImpl(context, rect, useFrozenSnapshot);
    } catch (std::exception const& e) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 8)) logLine(fmt::format("overlay exception: {}", e.what()));
    } catch (...) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 8)) logLine("overlay exception (unknown)");
    }
}

// Shared render entry for both F10 full-screen and the small preview window.
// Lighting hooks, TileLightColor, twin PSO and pointer drag all live here.
void renderPreviewPass(
    ::MinecraftUIRenderContext& ctx, ::ScreenView* view, ::RectangleArea const& rect, bool useFrozenSnapshot
) {
    if (view) updateDrag(*view);
    // drawEntities / drawBlockEntities reset TILE_LIGHT_COLOR.w to +1 through
    // setupShaderParameters / setEntityConstants. The zero-syscall restore
    // hooks are installed once at startup and gate all writes on
    // g_open/g_inPreviewPass, so no lifetime management is needed here.
    g_inPreviewPass.store(true);
    try {
        auto& screen = static_cast<::ScreenContext&>(ctx.mScreenContext);
        bindF10TileLightSlot(screen);
        drawOverlay(ctx, rect, useFrozenSnapshot);
    } catch (std::exception const& e) {
        static std::atomic<int> logged{0};
        if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 8)) logLine(fmt::format("preview pass failed: {}", e.what()));
    } catch (...) {
    }
    g_inPreviewPass.store(false);
    clearF10TileLightCache();
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
//
// Mouse event coordinates vs. the preview window rectangle:
//   * MouseInputEvent.x()/y() are in RAW GUI PIXELS: ScreenView::mSize *
//     guiScale (e.g. viewSize (641,338) x guiScale 4 -> 2564 x 1352).
//   * g_lastWindowRect is in ScreenView UI units: the owner control's
//     mCachedPosition / mSize, e.g. (178,33)..(627,274).
//   * ScreenView::mPointerLocationPrevious (read by updateDrag each frame) is
//     also in UI units.
// So event.x()/guiScale => UI-space x, which is what the rect compare uses.
//
// The window-mode handler only RECEIVES / vetoes events; it never moves the
// pointer itself.  Rotation is produced by updateDrag(), which reads the live
// ScreenView pointer every rendered preview frame while g_dragging is set.
// That is also why movement events are never cancelled: cancelling them stops
// the ScreenView from updating mPointerLocationPrevious (the drag source).
// ---------------------------------------------------------------------------

// Is the mouse event inside the small preview window (window mode)?
// `event.x()/y()` are in raw GUI pixels (ScreenView viewSize * guiScale); the
// cached window rect is in ScreenView UI units (e.g. (178,33)..(627,274) when
// viewSize = (641,338), guiScale = 4). Divide by guiScale to compare.
// Returns false while the rect is still unknown (first frame) so early input
// never gets swallowed.
// F10 input interception.  While the full-screen overlay is
// open the editor UI is not rendered (BeforeUIRenderEvent cancels it) but the
// editor ScreenView is still alive and stays on the screen stack, so a click
// on the black backdrop could still hit and press a structure-block button
// behind the preview.  Every mouse event is therefore CANCELLED while g_open
// is set.  The ScreenView pointer location is kept up to date by hand instead
// (the drag source updateDrag() reads): the cancelled event never reaches the
// ScreenView, so we write its mPointerLocationPrevious ourselves from the
// event's raw coordinates divided by the GUI scale.

bool mouseInWindow(::IClientInstance* client, ::ll::event::input::MouseInputEvent& event) {
    ::RectangleArea const r = g_lastWindowRect.load();
    if (!(r._x1 - r._x0 >= 8.0f && r._y1 - r._y0 >= 8.0f)) return false;
    float scale = 1.0f;
    try {
        if (client) {
            float const s = client->getGuiScale();
            if (std::isfinite(s) && s >= 1.0f) scale = s;
        }
    } catch (...) {
    }
    float const mx = static_cast<float>(event.x()) / scale;
    float const my = static_cast<float>(event.y()) / scale;
    return mx >= r._x0 && mx <= r._x1 && my >= r._y0 && my <= r._y1;
}

void onMouse(::ll::event::input::MouseInputEvent& event, ::IClientInstance* client) {
    if (!g_previewEnabled.load(std::memory_order_relaxed)) return;
    if (::structfix::max_preview::shotActive()) return; // freeze camera during F9 capture
    int const action = static_cast<int>(event.actionButtonId());
    int const data   = static_cast<int>(event.buttonData());
    // Window mode NEVER cancels mouse events (v36): the editor UI is live
    // behind the small preview and must keep receiving clicks / drags.
    //
    // Why: v34's window-mode handler cancelled presses. A cancelled press
    // never reaches the vanilla ScreenView / control state machine, while the
    // matching release still did -> the editor saw a release without a press,
    // its button state and our g_dragging/g_dragButton drifted apart, and
    // after ESC returned from the full-screen preview to the structure screen
    // clicks stopped working (the editor was alive but every click was
    // mis-paired).  Window mode therefore only OBSERVES the events to drive
    // our own rotation (updateDrag reads the live ScreenView pointer) and
    // zoom.
    //
    // F10 full-screen mode DOES cancel every mouse event (v0.5.3-v19.6.1):
    // the editor screen is still alive under the black backdrop, so an
    // un-cancelled click would hit its buttons "through" the preview.  See
    // the F10 block below.
    bool const isMove  = action == ::MouseAction::ActionMove || action == ::MouseAction::ActionMoveRelative;
    bool const isWheel = action == ::MouseAction::ActionWheel;
    bool const inWindow = mouseInWindow(client, event);
    (void)inWindow;
    if (!g_open.load()) {
        if (isMove) return; // never touch movement: the ScreenView pointer source must keep updating
        // -------------------------------------------------------------------
        // Window mode: small-window mouse control (observe only).
        //   left-drag inside the window  -> rotate (yaw / pitch)
        //   wheel inside the window      -> zoom 0.25 .. 4.0
        // Releases are tracked regardless of where they happen so a drag that
        // started inside the window always ends (rotation must not stick).
        // -------------------------------------------------------------------
        if (action == ::MouseAction::ActionLeft) {
            if (data == ::MouseAction::DataDown) {
                if (inWindow) {
                    g_dragging.store(true);
                    g_dragButton.store(1);
                    g_prevPointerValid = false;
                }
            } else if (data == ::MouseAction::DataUp) {
                if (g_dragButton.load() == 1) {
                    g_dragging.store(false);
                    g_dragButton.store(0);
                }
            }
            return;
        }
        // v10: the small window has a fixed zoom (initial value).  Wheel is
        // ignored here; zoom is controlled in F10 full-screen only.
        return;
    }
    // -----------------------------------------------------------------------
    // F10 full-screen mouse control.
    // every mouse event is now CANCELLED while full-screen.
    // The structure editor screen is still alive underneath (the overlay only
    // cancels its render), so a click on the black backdrop could hit its
    // buttons (e.g. "Done") through the preview.  Cancelling stops the editor
    // from seeing the event; the preview's own drag/zoom only OBSERVE the
    // event and keep working.
    // the old code mirrored x/y of EVERY
    // event into ScreenView::mPointerLocationPrevious and let updateDrag()
    // diff it each frame.  While the left button is held the event stream also
    // contains non-absolute events (ActionMoveRelative raw deltas, wheel,
    // button events); writing their x/y as if they were the cursor position
    // teleported the pointer (e.g. to a tiny delta or 0,0), updateDrag saw a
    // huge delta for one frame and the view JUMPED.  Now only an absolute
    // ActionMove updates the pointer, and the rotation is applied directly on
    // it (no shared ScreenView pointer involved in F10 at all).
    float pointerScale = 1.0f;
    try {
        if (client) {
            float const s = client->getGuiScale();
            if (std::isfinite(s) && s >= 1.0f) pointerScale = s;
        }
    } catch (...) {
    }
    glm::vec2 const ui{
        static_cast<float>(event.x()) / pointerScale,
        static_cast<float>(event.y()) / pointerScale
    };
    bool const absMove = action == ::MouseAction::ActionMove;
    // Keep the ScreenView pointer roughly in sync for anything that peeks at
    // it, but ONLY from absolute moves / button events -- never from relative
    // or wheel events whose x/y are not a cursor position.
    if ((absMove || action == ::MouseAction::ActionLeft) && std::isfinite(ui.x) && std::isfinite(ui.y)) {
        if (::ScreenView* view = g_f10InputView.load(std::memory_order_relaxed)) {
            try {
                view->mPointerLocationPrevious = ui;
            } catch (...) {
            }
        }
    }
    event.cancel();
    if (absMove) {
        bool const dragging = g_dragging.load(std::memory_order_relaxed);
        if (dragging && g_f10PointerValid) {
            float const dx = ui.x - g_f10Pointer.x;
            float const dy = ui.y - g_f10Pointer.y;
            if (dx != 0.0f || dy != 0.0f) {
                static std::atomic<int> jumpLogs{0};
                if ((std::abs(dx) > 200.0f || std::abs(dy) > 200.0f) && verboseLogging() && ::structfix::preview::diagLogCapped(jumpLogs, 16)) {
                    logLine(fmt::format(
                        "f10 drag: large pointer delta dx={:.1f} dy={:.1f} prev=({:.1f},{:.1f}) now=({:.1f},{:.1f}) "
                        "scale={:.2f} ev=({},{})",
                        dx, dy, g_f10Pointer.x, g_f10Pointer.y, ui.x, ui.y, pointerScale, event.x(), event.y()));
                }
                float yaw = std::fmod(g_yaw.load(std::memory_order_relaxed) - dx * 0.4f, 360.0f);
                if (yaw < 0.0f) yaw += 360.0f;
                g_yaw.store(yaw, std::memory_order_relaxed);
                g_pitch.store(
                    std::clamp(g_pitch.load(std::memory_order_relaxed) + dy * 0.3f, -90.0f, 90.0f),
                    std::memory_order_relaxed
                );
                markFreeView();
            }
        }
        g_f10Pointer      = ui;
        g_f10PointerValid = dragging;
        return;
    }
    if (action == ::MouseAction::ActionLeft) {
        bool const down = data == ::MouseAction::DataDown;
        bool const up   = data == ::MouseAction::DataUp;
        if (down || up) {
            g_dragging.store(down);
            g_dragButton.store(down ? 1 : 0);
            // Anchor the drag at the press position: the next ActionMove only
            // records it, so no rotation is produced by the press itself.
            g_f10Pointer      = ui;
            g_f10PointerValid = false;
        }
        return;
    }
    if (isWheel) {
        if (data == 0) return;
        float const step = data > 0 ? 1.15f : 1.0f / 1.15f;
        g_zoom.store(std::clamp(g_zoom.load() * step, 0.25f, 4.0f));
    }
}


// A/B benchmark summary: prints counts / medians / max of the per-stage
// timings collected since the last report.
void logBenchReport(char const* tag) {
    auto summarize = [](std::vector<TimingSample>& v) -> std::string {
        if (v.empty()) return "n=0";
        std::vector<unsigned long long> d;
        d.reserve(v.size());
        for (auto const& s : v) d.push_back(s.t1 >= s.t0 ? s.t1 - s.t0 : 0);
        std::sort(d.begin(), d.end());
        auto sum = 0ull;
        for (auto x : d) sum += x;
        return fmt::format("n={} avg={:.2f}ms med={:.2f}ms p95={:.2f}ms max={:.2f}ms (qpc)", d.size(),
                           static_cast<double>(sum) / 1000.0 / static_cast<double>(d.size()),
                           static_cast<double>(d[d.size() / 2]) / 1000.0,
                           static_cast<double>(d[std::min(d.size() - 1, (d.size() * 95) / 100)]) / 1000.0,
                           static_cast<double>(d.back()) / 1000.0);
    };
    size_t slow8 = 0, slow16 = 0;
    for (auto const& s : g_timingBuild) {
        unsigned long long const dt = s.t1 >= s.t0 ? s.t1 - s.t0 : 0;
        if (dt > 8000ull) ++slow8;
        if (dt > 16000ull) ++slow16;
    }
    int const cells = g_autoBenchCells.load(std::memory_order_relaxed);
    int const quads = g_autoBenchQuads.load(std::memory_order_relaxed);
    logLine(fmt::format("bench events: seen={} inBox={} slow8={} slow16={}{}",
                        g_dirtyEventSeen.load(std::memory_order_relaxed),
                        g_dirtyEventInBox.load(std::memory_order_relaxed), slow8, slow16,
                        cells > 0 ? fmt::format(" cells={} quads={}", cells, quads) : ""));
    g_dirtyEventSeen.store(0, std::memory_order_relaxed);
    g_dirtyEventInBox.store(0, std::memory_order_relaxed);
    logLine(fmt::format("bench [{}] build:{} | upload:{} | draw:{}", tag,
                        summarize(g_timingBuild), summarize(g_timingUpload), summarize(g_timingDraw)));
    if (!g_timingStages.empty()) {
        size_t const n = g_timingStages.size();
        std::array<unsigned long long, kBsCount> sum{};
        std::array<unsigned long long, kBsCount> mx{};
        for (auto const& row : g_timingStages) {
            for (int i = 0; i < kBsCount; ++i) {
                sum[static_cast<size_t>(i)] += row[static_cast<size_t>(i)];
                mx[static_cast<size_t>(i)] = std::max(mx[static_cast<size_t>(i)], row[static_cast<size_t>(i)]);
            }
        }
        std::string stages = fmt::format("bench stages (n={}):", n);
        for (int i = 0; i < kBsCount; ++i) {
            stages += fmt::format(" {}={:.2f}/{:.2f}", kBenchStageNames[i],
                                  static_cast<double>(sum[static_cast<size_t>(i)]) / 1000.0 / static_cast<double>(n),
                                  static_cast<double>(mx[static_cast<size_t>(i)]) / 1000.0);
        }
        logLine(stages);
    }
    if (!g_timingBeStages.empty()) {
        size_t const n = g_timingBeStages.size();
        std::array<unsigned long long, kBeCount> sum{};
        std::array<unsigned long long, kBeCount> mx{};
        for (auto const& row : g_timingBeStages) {
            for (int i = 0; i < kBeCount; ++i) {
                sum[static_cast<size_t>(i)] += row[static_cast<size_t>(i)];
                mx[static_cast<size_t>(i)] = std::max(mx[static_cast<size_t>(i)], row[static_cast<size_t>(i)]);
            }
        }
        std::string beStages = fmt::format("bench be-stages (n={}):", n);
        for (int i = 0; i < kBeCount; ++i) {
            beStages += fmt::format(" {}={:.2f}/{:.2f}", kBeStageNames[i],
                                    static_cast<double>(sum[static_cast<size_t>(i)]) / 1000.0 / static_cast<double>(n),
                                    static_cast<double>(mx[static_cast<size_t>(i)]) / 1000.0);
        }
        logLine(beStages);
    }
    clearBenchSamples();
    // Any report (including overlay OFF) closes an active auto window so no
    // empty follow-up report is emitted after the preview closes.
    g_benchAutoUntilMs.store(0, std::memory_order_relaxed);
}

void closeOverlayKeepScreen(char const* reason);

void toggleOverlay(::IClientInstance& client) {
    if (!g_previewEnabled.load(std::memory_order_relaxed)) return;
    if (::structfix::max_preview::shotActive()) return; // don't tear down mid-capture
    // v0.5.3-v10: a window size-move drag can synthesize ESC/F10 key events
    // (or cancel the modal loop) while the user is only trying to resize.
    if (g_open.load() && ::structfix::max_preview::shotResizeActive()) return;
    (void)client; // no chat notices: they would be hidden under the full-screen overlay
    if (!g_open.load()) {
        Snapshot snap{};
        bool     ok = false;
        {
            std::lock_guard<std::mutex> lock(g_snapMutex);
            ok   = g_snap.hasArea && g_snap.region != nullptr && g_snap.lastRenderMs != 0 && nowMs() - g_snap.lastRenderMs <= 500;
            snap = g_snap;
        }
        if (!ok) {
            logLine("toggle denied: preview not active");
            return;
        }
        // v40: keep the window's camera. Opening F10 must not reset
        // yaw/pitch/zoom, otherwise operations done in the small window are
        // lost as soon as the full-screen preview opens (one-way sync: F10
        // changes were visible in the window, window changes were wiped).
        // Only the first open (nothing rotated yet) uses the defaults, which
        // the initial values already provide (35, 30, 1).
        g_dragging.store(false);
        g_dragButton.store(0);
        g_prevPointerValid = false;
        g_f10PointerValid  = false;
        {
            std::lock_guard<std::mutex> lock(g_builtMutex);
            g_built.reset();
        }
        g_lastReplacedMs.store(nowMs());
        g_lastEditorSeenMs.store(nowMs());
        g_sawStructureEditor.store(false);
        {
            std::lock_guard<std::mutex> lock(g_snapMutex);
            g_frozenSnap = snap;
        }
        g_open.store(true);
        logLine(fmt::format("overlay ON: area=({:.1f},{:.1f},{:.1f})..({:.1f},{:.1f},{:.1f}) region={}",
                            snap.area.min.x, snap.area.min.y, snap.area.min.z, snap.area.max.x, snap.area.max.y,
                            snap.area.max.z, static_cast<void*>(snap.region)));
    } else {
        // v35: F10 / ESC while full-screen -> back to the structure block UI,
        // NOT closing it.  (Previously ESC popped the vanilla screen stack and
        // left the editor screen closed; mouse clicks then did nothing.)
        closeOverlayKeepScreen("F10");
    }
}

// v35: leave the full-screen preview and stay on the structure block screen.
// The vanilla StructureEditor screen is still on the screen stack (F10 only
// cancelled its render, never popped it), so stopping the overlay is enough:
// the next BeforeUIRenderEvent renders the editor normally again.
// `reason` is only for the log ("F10" / "ESC").
void closeOverlayKeepScreen(char const* reason) {
    if (!g_open.load()) return;
    ::structfix::max_preview::cancelShot("overlay closed");
    g_inPreviewPass.store(false);
    clearF10TileLightCache();
    g_open.store(false);
    g_sawStructureEditor.store(false);
    g_dragging.store(false);
    g_dragButton.store(0);
    g_prevPointerValid = false;
    g_f10PointerValid  = false;
    {
        std::lock_guard<std::mutex> lock(g_snapMutex);
        g_frozenSnap = Snapshot{};
    }
    g_fluidTileUVLoaded = false;
    {
        std::lock_guard<std::mutex> lock(g_builtMutex);
        g_built.reset();
    }
    // The window slot's rectangle is stale after the full-screen pass; force
    // the next StructureVolumeRenderer::$render to publish a fresh one before
    // any window-mode mouse hit test runs.
    g_lastWindowRect.storeEmpty();
    g_boxActive.store(false, std::memory_order_relaxed);
    g_boxDirty.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(g_dirtyCellsMutex);
        g_pendingDirtyCells.clear();
        g_dirtyOverflow = false;
    }
    logBenchReport("overlay OFF");
    logLine(fmt::format("overlay OFF ({}) -> back to structure screen", reason));
}

} // namespace

// true only while the F10 block-entity pass draws.
std::atomic<bool> g_f10BePassActive{false};

// v7: called by the BlockChangedEvent listener for every block change.
// Only a change inside the previewed box marks the preview dirty; the
// exported counters let the benchmark report how many events were seen.
void noteBlockChanged(int x, int y, int z) {
    g_dirtyListenerHeard.store(true, std::memory_order_relaxed);
    g_dirtyEventSeen.fetch_add(1, std::memory_order_relaxed);
    if (!g_boxActive.load(std::memory_order_relaxed)) return;
    if (x < g_boxMinX.load(std::memory_order_relaxed) || x > g_boxMaxX.load(std::memory_order_relaxed)
        || y < g_boxMinY.load(std::memory_order_relaxed) || y > g_boxMaxY.load(std::memory_order_relaxed)
        || z < g_boxMinZ.load(std::memory_order_relaxed) || z > g_boxMaxZ.load(std::memory_order_relaxed))
        return;
    g_boxDirtyX.store(x, std::memory_order_relaxed);
    g_boxDirtyY.store(y, std::memory_order_relaxed);
    g_boxDirtyZ.store(z, std::memory_order_relaxed);
    g_boxDirty.store(true, std::memory_order_relaxed);
    g_dirtyEventInBox.fetch_add(1, std::memory_order_relaxed);
    // hand over the exact dirty cells so incremental rebuilds never
    // miss multi-cell edits coalesced into a single frame.  Overflow triggers
    // a full rebuild rather than silently dropping cells.
    {
        std::lock_guard<std::mutex> lock(g_dirtyCellsMutex);
        if (!g_dirtyOverflow) {
            if (g_pendingDirtyCells.size() >= 2048) {
                g_dirtyOverflow = true;
                g_pendingDirtyCells.clear();
            } else {
                g_pendingDirtyCells.push_back(::BlockPos{x, y, z});
            }
        }
    }
}

// Command-thread entry point: posts a sampling window (clamped 1..10s).
// Returns the effective duration for the chat reply.
int requestBench(int seconds) {
    int const clamped = std::clamp(seconds, 1, 10);
    g_benchRequestedSec.store(clamped, std::memory_order_relaxed);
    return clamped;
}

void setBboxInF10(bool on) {
    g_bboxInF10.store(on, std::memory_order_relaxed);
}

// Per-vertex AO ("smooth lighting") backend, declared in PistonArmPreview.h.
bool smoothLight() {
    return g_smoothLight.load(std::memory_order_relaxed);
}
void setSmoothLight(bool on) {
    bool const prev = g_smoothLight.exchange(on, std::memory_order_relaxed);
    if (prev != on) {
        g_dirLightEpoch.fetch_add(1, std::memory_order_relaxed);
        g_boxDirty.store(true, std::memory_order_relaxed);
        logLine(fmt::format("smoothLight: {}", on ? "on" : "off"));
    }
}
bool bboxInF10() {
    return g_bboxInF10.load(std::memory_order_relaxed);
}

bool previewEnabled() {
    return g_previewEnabled.load(std::memory_order_relaxed);
}

void setPreviewEnabled(bool on) {
    bool const prev = g_previewEnabled.exchange(on, std::memory_order_relaxed);
    if (!on && g_open.load(std::memory_order_relaxed)) {
        try {
            closeOverlayKeepScreen("preview off");
        } catch (...) {
        }
    }
    if (prev != on) logLine(fmt::format("self preview rule: {}", on ? "on" : "off"));
}

bool resetViewOnExit() {
    return g_resetViewOnExit.load(std::memory_order_relaxed);
}

void setResetViewOnExit(bool on) {
    bool const prev = g_resetViewOnExit.exchange(on, std::memory_order_relaxed);
    if (prev != on) logLine(fmt::format("preview reset-view rule: {}", on ? "on" : "off"));
}

void initialize() {
    installGraphicsHooks();
    ::structfix::max_preview::installShotCaptureHooks();
    // Permanent, self-gating hooks: restore TILE_LIGHT_COLOR.w=-1/L after
    // setupShaderParameters only when g_open or g_inPreviewPass is true
    // (zero writes over the world), so no hook lifetime state machine is needed.
    setActorLightFlipHook(true);
    logLine(fmt::format("permanent actor light restore hook: {}",
                        g_actorLightHookInstalled.load() ? "ok" : "failed"));
    auto& bus = ::ll::event::EventBus::getInstance();
    // leave the world -> drop every texture-side cache so the
    // next world / pack resolves fresh handles (pistonArm*.png texture group
    // entries, fluid atlas UVs, snow fallback tile).
    auto resetTextureCaches = []() {
        try {
            g_fluidTileUVLoaded = false;
            g_liqTileReady      = false;
            ::structfix::max_preview::invalidatePistonArmResources();
            ::structfix::max_preview::resetPistonVisuals();
        } catch (...) {
        }
    };
    bus.emplaceListener<::ll::event::client::ClientExitLevelEvent>(
        [resetTextureCaches](::ll::event::client::ClientExitLevelEvent&) {
            resetTextureCaches();
            logLine("client level exited -> fluid/arm texture caches reset");
        }
    );
    bus.emplaceListener<::ll::event::client::ClientJoinLevelEvent>(
        [resetTextureCaches](::ll::event::client::ClientJoinLevelEvent&) {
            resetTextureCaches();
            logLine("client joined level -> fluid/arm texture caches reset");
        }
    );
    // Editor screen heartbeat + snapshot refresh. F10 full-screen still cancels
    // the vanilla ScreenView; WindowSlot / AfterUi leave the UI intact and draw
    // inside the preview window's own render slot (or after the UI pass).
    bus.emplaceListener<::ll::event::BeforeUIRenderEvent>([](auto& event) {
        if (!g_previewEnabled.load(std::memory_order_relaxed)) return;
        try {
            auto& view              = event.screenView();
            bool  isStructureEditor = false;
            try {
                auto const& tree = view.mVisualTree;
                if (tree) {
                    auto const& name = tree->mRootControlName.get();
                    isStructureEditor = name.find("structure_editor") != std::string::npos;
                }
            } catch (...) {
            }
            if (isStructureEditor) {
                g_currentScreenView   = &view;
                g_f10InputView.store(&view, std::memory_order_relaxed);
                g_slotDrawnForFrame.store(false);
                g_editorScreenActive.store(true, std::memory_order_relaxed);
                g_sawStructureEditor.store(true);
                advanceViewAnimation(); // per-frame view transition interpolation
                captureEditorInfoFromView(view);
                g_lastEditorSeenMs.store(nowMs());
                auto& uiCtx = event.uiRenderContext();
                if (g_open.load()) {
                    // Full-screen F10: suppress the vanilla editor UI entirely.
                    event.cancel();
                    g_lastReplacedMs.store(nowMs());
                    renderPreviewPass(
                        uiCtx, &view, uiCtx.getFullClippingRectangle(), true
                    );
                } else {
                    // Small window: keep the live snapshot fresh and let the
                    // editor UI render normally (the preview is drawn inside
                    // StructureVolumeRenderer::$render).
                    updateSnapshot(uiCtx.mClient);
                }
                return;
            }
            if (!g_open.load()) {
                // Several UI layers (background screen + structure editor) each
                // emit BeforeUIRenderEvent every frame.  Only treat the editor as
                // closed after it has not been seen for kEditorGoneMs; otherwise
                // a non-editor layer in the same frame would reset the view
                // constantly and dragging would snap back.
                constexpr unsigned long long kEditorGoneMs = 150;
                // v0.5.3-v8: dragging the window edge stalls the editor's UI
                // render for a few frames.  Do not reset the camera during that
                // stall (nor treat it as a real editor exit).
                if (::structfix::max_preview::shotResizeActive()) {
                    g_lastEditorSeenMs.store(nowMs(), std::memory_order_relaxed);
                    return;
                }
                if (g_editorScreenActive.load(std::memory_order_relaxed)
                    && nowMs() - g_lastEditorSeenMs.load(std::memory_order_relaxed) >= kEditorGoneMs) {
                    g_editorScreenActive.store(false, std::memory_order_relaxed);
                    g_currentScreenView = nullptr;
                    g_f10InputView.store(nullptr, std::memory_order_relaxed);
                    resetPreviewView("window");
                    g_lastWindowRect.storeEmpty();
                    g_lcInvalidRectStrikes.store(0, std::memory_order_relaxed);
                    // PREVIEW RESYNC ON RE-ENTRY.  The built
                    // preview (g_built) survived the window exit; when the editor
                    // was re-opened on the SAME area (same snap.serial) and no
                    // block-changed event arrived while we were away, nothing
                    // forced a rebuild -> the preview showed the old mesh (pistons
                    // that changed during the absence were stale).  Drop the
                    // built mesh here so the next frame rebuilds from the world.
                    {
                        std::lock_guard<std::mutex> lock(g_builtMutex);
                        g_built.reset();
                    }
                    g_lastAreaHash = 0; // force the snapshot serial to bump (self area re-log)
                }
                return;
            }
            {
                // On F10 open, other screens' UI render events arrive ~140ms
                // before the editor's own event, and during F10 they can be
                // interspersed between editor frames. Ignore them until the
                // editor has been seen and then goes quiet for ~100ms (a few
                // frames). This avoids both a startup mis-close and the old
                // 300ms post-exit lighting delay.
                // F10's key-down handler is swallowed by the editor on close,
                // so this UI observation is the real close path.
                if (!g_sawStructureEditor.load()) return;
                // v0.5.3-v8: a window drag/resize can pause the structure
                // editor's UI pass for >100 ms while other screens keep
                // emitting BeforeUIRenderEvent.  That is a resize stall, not a
                // real F10 close; ignore non-editor UI during the resize
                // cooldown so F10 stays open.
                if (::structfix::max_preview::shotResizeActive()) {
                    g_lastEditorSeenMs.store(nowMs(), std::memory_order_relaxed);
                    return;
                }
                if (nowMs() - g_lastEditorSeenMs.load() < 100) {
                    static std::atomic<int> nonEditorLogged{0};
                    if (verboseLogging() && ::structfix::preview::diagLogCapped(nonEditorLogged, 6)) {
                        try {
                            auto const& tree = view.mVisualTree;
                            logLine(fmt::format("ui non-editor root: {}", tree ? tree->mRootControlName.get() : "<null>"));
                        } catch (...) {
                        }
                    }
                    return;
                }
                {
                    int const closeGapMs = static_cast<int>(nowMs() - g_lastReplacedMs.load());
                    ::structfix::max_preview::cancelShot("overlay closed");
                    g_inPreviewPass.store(false);
                    clearF10TileLightCache();
                    g_open               = false;
                    g_sawStructureEditor = false;
                    g_editorScreenActive.store(false, std::memory_order_relaxed);
                    g_currentScreenView  = nullptr;
                    g_f10InputView.store(nullptr, std::memory_order_relaxed);
                    resetPreviewView("fullscreen");
                    g_dragging           = false;
                    g_dragButton         = 0;
                    g_prevPointerValid   = false;
                    g_f10PointerValid    = false;
                    {
                        std::lock_guard<std::mutex> lock(g_snapMutex);
                        g_frozenSnap = Snapshot{};
                    }
                    g_fluidTileUVLoaded = false;
                    // v35: the window rect cached before F10 is stale once the
                    // editor screen is gone; drop it so window-mode mouse hit
                    // tests cannot act on a rectangle that no longer exists.
                    g_lastWindowRect.storeEmpty();
                    g_boxActive.store(false, std::memory_order_relaxed);
                    g_boxDirty.store(false, std::memory_order_relaxed);
                    {
                        std::lock_guard<std::mutex> lock(g_dirtyCellsMutex);
                        g_pendingDirtyCells.clear();
                        g_dirtyOverflow = false;
                    }
                    {
                        int swapped = 0, missed = 0;
                        try {
                            swapped = ::structfix::max_preview::psoSwappedCount();
                            missed  = ::structfix::max_preview::psoMissCount();
                        } catch (...) {
                        }
                        logLine(fmt::format("structure screen gone, overlay closed (closeGapMs={} d3d12 patch swapped={} miss={})",
                                            closeGapMs, swapped, missed));
                        try {
                            ::structfix::max_preview::dumpPsoUseStats();
                        } catch (...) {
                        }
                    }
                }
                return;
            }
        } catch (std::exception const& e) {
            static std::atomic<int> logged{0};
            if (verboseLogging() && ::structfix::preview::diagLogCapped(logged, 8)) logLine(fmt::format("overlay screen render failed: {}", e.what()));
        } catch (...) {
        }
    });
    bus.emplaceListener<::ll::event::input::MouseInputEvent>([](auto& event) {
        try {
            ::IClientInstance* client = nullptr;
            try {
                if (auto ci = ::ll::service::bedrock::getClientInstance())
                    client = static_cast<::IClientInstance*>(&*ci);
            } catch (...) {
            }
            onMouse(event, client);
        } catch (...) {
        }
    });

    try {
        auto& registry = ::ll::input::KeyRegistry::getInstance();
        auto& key      = registry.getOrCreateKey("preview3d_max", {kToggleKeyCode}, true);
        key.registerButtonDownHandler([](::FocusImpact, ::IClientInstance& client) {
            try {
                toggleOverlay(client);
            } catch (...) {
            }
        });
        logLine("key registered: F10 (keyCode=0x79), remappable in controls settings");
    } catch (...) {
        logLine("failed to register F10 key");
    }
    // v35: ESC while the F10 full-screen preview is open -> back to the
    // structure block screen.  The vanilla ESC handler would otherwise pop the
    // structure editor screen off the stack (the overlay's BeforeUIRenderEvent
    // cancels the editor's render but not its screen), after which the editor
    // is gone and mouse clicks appear to do nothing.  We intercept ESC in
    // that state only: cancel the key event and stop the overlay, the vanilla
    // editor screen renders again on the next frame.
    try {
        auto& bus2 = ::ll::event::EventBus::getInstance();
        bus2.emplaceListener<::ll::event::input::KeyInputEvent>([](auto& event) {
            try {
                if (!event.isDown()) return;
                bool const fullscreen = g_open.load();
                if (!fullscreen) {
                    // Window mode: only the view preset / flip hotkeys respond,
                    // and only while the structure editor screen (with the
                    // self-drawn preview) is on screen.
                    if (!g_editorScreenActive.load(std::memory_order_relaxed)) return;
                    if (event.keyCode() == kShotKeyCode) {
                        event.cancel();
                        logLine("F9 ignored: capture is available only in F10 full-screen preview");
                        return;
                    }
                    if (handleViewHotkey(event.keyCode())) event.cancel();
                    return;
                }
                // While the resize cooldown is active (a window-drag stall):
                // ignore F9 (no capture during resize) but let a real ESC
                // close the overlay - otherwise a lingering cooldown after a
                // drag makes ESC feel dead for up to 600 ms.
                if (::structfix::max_preview::shotResizeActive()) {
                    if (event.keyCode() == kEscapeKeyCode) {
                        event.cancel();
                        closeOverlayKeepScreen("ESC");
                    }
                    return;
                }
                if (event.keyCode() == kShotKeyCode) {
                    event.cancel();
                    if (::structfix::max_preview::shotActive()) {
                        // F9 again while sampling: cancel the in-flight shot
                        // (phase 3 fade-out/save is left to finish).
                        ::structfix::max_preview::requestCancelShot();
                    } else {
                        // F9 capture freezes onMouse for its ~0.5s; a left-button
                        // release that arrives during the capture would be
                        // dropped by onMouse's shotActive() early-return and
                        // leave g_dragging stuck (view keeps rotating after the
                        // shot).  Cancel the drag before the shot starts.
                        g_dragging.store(false);
                        g_dragButton.store(0);
                        g_prevPointerValid = false;
                        g_f10PointerValid  = false;
                        ::structfix::max_preview::requestShot();
                    }
                    return;
                }
                if (handleViewHotkey(event.keyCode())) {
                    event.cancel();
                    return;
                }
                if (event.keyCode() != kEscapeKeyCode) return;
                event.cancel();
                closeOverlayKeepScreen("ESC");
            } catch (...) {
            }
        });
        logLine("key listener registered: ESC exits F10 fullscreen preview; F9 saves transparent PNG (F9 again cancels sampling; ignored outside F10)");
    } catch (...) {
        logLine("failed to register ESC listener");
    }
    logLine(fmt::format(
        "preview initialized (F10-only patched Entity VS lighting): tick={}", nowMs()
    ));
}

// exported for PistonArmPreview.cpp.  After the self-drawn
// arm wrote the engine tile-light state (rgb white, w=+1, intensity=1) and
// rendered, put the F10 direction light back so the following BE / entity
// draws see the same state as before.
// (optimisation step 5): was calling writeF10TileLightWImpl()
// which recomputes L (sqrt/normalise from g_f10Model) on every call -- 80
// arms/frame.  The values it writes only change when the camera / model
// changes, i.e. once per frame via the full function.  Restore the cached
// last-written values instead (plain 4-float copy + descriptor dirty flag);
// fall back to the full function until the cache has ever been filled.
void restoreF10TileLightAfterArm() {
    float* s = g_f10TileLightSlot;
    if (!s || !previewLightActive()) return;
    if (!g_f10TileLightLastValid) {
        writeF10TileLightWImpl();
        return;
    }
    if (s[0] != g_f10TileLightLastW[0] || s[1] != g_f10TileLightLastW[1]
        || s[2] != g_f10TileLightLastW[2] || s[3] != g_f10TileLightLastW[3]) {
        s[0] = g_f10TileLightLastW[0];
        s[1] = g_f10TileLightLastW[1];
        s[2] = g_f10TileLightLastW[2];
        s[3] = g_f10TileLightLastW[3];
        if (g_f10TileLightDesc) g_f10TileLightDesc[0x31] = 1;
    }
    if (g_f10TileLightIntSlot && g_f10TileLightIntSlot[0] != 0.0f) {
        g_f10TileLightIntSlot[0] = 0.0f;
        if (g_f10TileLightIntDesc) g_f10TileLightIntDesc[0x31] = 1;
    }
}


// atlas size accessors for the self-drawn moving blocks (see
// PistonArmPreview.cpp).  g_atlasTexW/H live in the anonymous namespace above.
int uvAtlasTexW() { return g_atlasTexW > 0 ? g_atlasTexW : 2048; }
int uvAtlasTexH() { return g_atlasTexH > 0 ? g_atlasTexH : 1024; }

// UV edge-seam fallback, recomputed when AtlasBleedGuard observes a new
// atlas.terrain generation or a change in the engine's padding mode.
// L1: engine/AtlasPad padded atlas (PaddingMode=0) -> inset 0.
// L2: no padded atlas detected (gen == 0 or L0-padded) -> 0.1.0 baseline span/512.
// L3: explicitly skipped upload -> conservative span/256.
float uvEdgeInsetDiv() {
    static std::atomic<uint32_t> s_seenGen{0xFFFFFFFFu};
    static std::atomic<bool>     s_seenEnginePadded{false};
    static std::atomic<float>    s_div{-1.0f};
    uint32_t const gen          = ::structfix::atlas_bleed_guard::generation();
    bool const enginePadded     = ::structfix::atlas_bleed_guard::enginePaddedAtlas();
    uint32_t const seen         = s_seenGen.load(std::memory_order_acquire);
    bool const seenEnginePadded = s_seenEnginePadded.load(std::memory_order_acquire);
    if (gen != seen || enginePadded != seenEnginePadded || s_div.load(std::memory_order_relaxed) < 0.0f) {
        bool const skipped = gen != 0 && !::structfix::atlas_bleed_guard::lastPadded();
        float const div    = enginePadded ? kUvEdgeInsetDivAtlasPad
                           : skipped     ? kUvEdgeInsetDivSpanOnly
                                         : kUvEdgeInsetDivHoleFill;
        float const prev   = s_div.exchange(div, std::memory_order_acq_rel);
        s_seenGen.store(gen, std::memory_order_release);
        s_seenEnginePadded.store(enginePadded, std::memory_order_release);
        if (prev != div) {
            try {
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    char const* reason = enginePadded ? "engine padded atlas (hook yielded)"
                                       : skipped     ? "not-padded/span-only fallback"
                                                     : "padded";
                    mod->getLogger().info(
                        "[StructFix][uv] inset layer -> span/{} (atlas generation {}, AtlasBleedGuard {})",
                        static_cast<int>(div), gen, reason);
                }
            } catch (...) {
            }
        }
    }
    return s_div.load(std::memory_order_acquire);
}

} // namespace structfix::max_preview
