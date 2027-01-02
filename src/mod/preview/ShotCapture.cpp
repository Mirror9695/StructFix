// v0.5.3: F9 transparent PNG screenshot for the F10 full-screen preview.
//
// Difference matting on the real swapchain backbuffer (no offline re-render):
// MaxPreview draws the preview model over a full-screen opaque backdrop whose
// colour it picks from our phase:
//   phase 1 -> black (0,0,0) : Cb = c*a
//   phase 2 -> white (1,1,1) : Cw = c*a + (1-a)
// Both frames are copied from the DXGI backbuffer in the Present hook (D3D12
// copy to a readback buffer on the game's direct queue) and solved per pixel:
//   a = 1 - mean(Cw - Cb),  c = Cb / a
// producing straight-alpha RGBA with anti-aliased coverage intact.
//
// Hooks installed here:
//   - DXGI factory CreateSwapChain* (to learn the game's swapchain)
//   - IDXGISwapChain::Present / Present1 (capture point)
// D3D12 device / direct-queue pointers are fed in from PreviewHooks.cpp.

#include "mod/preview/ShotCapture.h"

#include <windows.h>

#include <objbase.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <initguid.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>

// mc/_HeaderOutputPredefine.h (pulled in by ll headers) provides empty stub
// structs for these D3D12 types unless the matching macro is defined. The
// real Windows SDK d3d12.h is already included above, so suppress the stubs
// (the macros are only used as #ifndef guards, never as the type name).
#ifndef D3D12_RAYTRACING_GEOMETRY_DESC
#define D3D12_RAYTRACING_GEOMETRY_DESC
#endif
#ifndef D3D12_FEATURE_DATA_ARCHITECTURE
#define D3D12_FEATURE_DATA_ARCHITECTURE
#endif
#ifndef D3D12_FEATURE_DATA_D3D12_OPTIONS
#define D3D12_FEATURE_DATA_D3D12_OPTIONS
#endif

#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"

#pragma comment(lib, "ole32.lib")

namespace structfix::max_preview {

namespace {

using Microsoft::WRL::ComPtr;

void shotLog(std::string const& text) {
    // User-facing feedback: always logged, not gated by the 3-minute verbose
    // window used by MaxPreview's logLine.
    try {
        if (auto mod = ::ll::mod::NativeMod::current()) {
            mod->getLogger().info("[StructFix][shot] {}", text);
        }
    } catch (...) {
    }
}

unsigned long long nowMsShot() { return static_cast<unsigned long long>(::GetTickCount64()); }

std::string pathToUtf8(std::filesystem::path const& p) {
    try {
        auto u8 = p.u8string();
        return std::string(reinterpret_cast<char const*>(u8.data()), u8.size());
    } catch (...) {
        return p.string();
    }
}

// ---------------------------------------------------------------------------
// State shared with MaxPreview.cpp (polled per frame, lock-free)
// ---------------------------------------------------------------------------
std::atomic<int>                g_phase{0};              // 0 idle, 1 black hold, 2 white hold, 3 fade-out
std::atomic<bool>               g_userCancel{false};     // user pressed F9 again: cancel on next tickShot
std::atomic<unsigned long long> g_frameSeq{0};           // bumped for every drawn shot-backdrop frame
std::atomic<int>                g_frameBackdropPhase{0}; // backdrop phase of the newest drawn frame
std::atomic<unsigned long long> g_startMs{0};
std::atomic<unsigned long long> g_phaseEnterMs{0};       // v0.5.3-v5: when the current backdrop phase began
std::atomic<unsigned long long> g_phaseEnterSeq{0};      // v0.5.3-v8: frameSeq at phase entry
std::atomic<unsigned long long> g_lastCapturedSeq{0};

// F9 capture geometry and jitter grid.
//
// Active (default-tested, ruled "more stable than tiled" by the user):
//   kShotTileGrid = 1 -> normal zoom and model centre, no stitching or seams;
//   kShotMaxSubSamples = 16 uniform sub-physical-pixel offsets on a 4x4 grid
//   over [-3/8,+3/8] (MaxPreview divides by guiScale to get UI-pixel units).
//   g_shotSubSamples is latched at F9: 1 when shotSupersample() is off (fast
//   two-frame matting), 16 when on (16x coverage AA).
//
// Tiled 2x alternative (fully implemented, verified once on 2027-01-02; kept
// because it additionally halves UV screen derivatives -> one lower mip level
// at grazing angles).  To switch to it:
//   1. set kShotTileGrid = 2 (drawOverlayImpl then multiplies F10 zoom by 2 and
//      shifts the model centre across a 2x2 quadrant grid);
//   2. in requestShot(), latch 4 samples per tile and select the 4-point RGSS
//      rotated grid (+1/8,+3/8) (+3/8,-1/8) (-1/8,-3/8) (-3/8,+1/8);
//   3. set kShotExportFullRes = true to keep the 2x canvas, or false to
//      box-filter it back to backbuffer resolution.
//   Two hard-won red lines for tiled mode:
//     - model centre shift MUST be ((grid-1)*0.5 - ix)*w, ((grid-1)*0.5 - iy)*h.
//       (grid*0.5 - ix)*w over-shifts by half a viewport and tears the PNG.
//     - kSampleGapFrames MUST stay >= 6, otherwise a tile switch reads the
//       previous shift's presented frame and the black/white alpha washes out.
constexpr int   kShotMaxSubSamples = 16;
constexpr int   kShotTileGrid      = 1;
constexpr int   kShotTileCount     = kShotTileGrid * kShotTileGrid;
constexpr float kShotRgss[kShotMaxSubSamples][2] = {
    {-0.375f, -0.375f}, {-0.125f, -0.375f}, { 0.125f, -0.375f}, { 0.375f, -0.375f},
    {-0.375f, -0.125f}, {-0.125f, -0.125f}, { 0.125f, -0.125f}, { 0.375f, -0.125f},
    {-0.375f,  0.125f}, {-0.125f,  0.125f}, { 0.125f,  0.125f}, { 0.375f,  0.125f},
    {-0.375f,  0.375f}, {-0.125f,  0.375f}, { 0.125f,  0.375f}, { 0.375f,  0.375f},
};
// High-resolution output switch for tiled mode: false = box-filter the stitched
// canvas back to backbuffer size, true = write the (grid*w, grid*h) canvas.
constexpr bool  kShotExportFullRes = false;
std::atomic<bool> g_shotSupersample{false};   // config "shotSupersample", default off
std::atomic<int>  g_shotSubSamples{1};        // latched per F9 shot: 1 or 16
inline int shotSubSampleCount() { return g_shotSubSamples.load(std::memory_order_acquire); }
inline int shotTotalSamples()   { return kShotTileCount * shotSubSampleCount(); }
std::atomic<int>                g_activeSample{0}; // 0..shotTotalSamples()-1
std::atomic<unsigned long long> g_nextSampleSeq{0}; // gate between sub-sample readbacks
// D3D12 flip-model swapchains use 3 backbuffers plus 1-2 frames in flight.
// In tiled mode a shift changes the whole view (unlike sub-pixel-only jitter),
// so a 2-frame gap could read back a frame rendered with the PREVIOUS shift;
// black/white frames then disagree and the solved alpha washes out.  Waiting 6
// rendered frames after each sample switch keeps readback in sync.
constexpr unsigned long long    kSampleGapFrames = 6;

// v0.5.3-v8: the hold is a *minimum* settle gate, not a fixed wait.  We require
// both a short wall-clock floor and several drawn F10 frames of this backdrop
// so the D3D12 flip-model pipeline (3 backbuffers, 1-2 frames in flight) cannot
// hand us the previous phase.  The corner-pixel check + retry below guarantees
// correctness even if settle takes longer, so the normal hold can be much
// shorter than the old conservative 300 ms.
constexpr unsigned long long kBlackHoldMs        = 120;
constexpr unsigned long long kWhiteHoldMs        = 80;
constexpr unsigned long long kBlackSettleFrames  = 8;
constexpr unsigned long long kWhiteSettleFrames  = 8;
constexpr unsigned long long kFadeOutMs          = 420; // pure white 80ms + fade 420ms = 0.5s
constexpr unsigned long long kPhaseRetryMs       = 1800;
constexpr unsigned long long kShotTimeoutMs      = 45000; // up to 32 readbacks x 6-frame gate + settle

std::mutex         g_captureMutex; // serialises Present-side capture and buffers

// v0.5.3-v2: raw backbuffer readback of one frame.  Present only copies the
// backbuffer bytes; decoding, matting and PNG encoding run on a worker thread
// so the render thread is never blocked long enough to trip the editor-gone
// debounce (the old synchronous WIC write took ~160 ms and closed F10).
struct RawFrame {
    int                 w        = 0;
    int                 h        = 0;
    DXGI_FORMAT         fmt      = DXGI_FORMAT_UNKNOWN;
    UINT                rowPitch = 0;
    UINT                bbIndex  = 0; // v0.5.3-v4 diagnostics: swapchain buffer read
    bool                qi3Ok    = false;
    std::vector<uint8_t> bytes;
};

// Per-phase float RGB accumulation (w*h*3 working space) over the latched RGSS
// samples.  Averaging happens in float, before the black/white difference
// solve, so 8-bit backbuffer quantisation does not compound across samples.
struct ShotAccum {
    int                  w     = 0;
    int                  h     = 0;
    DXGI_FORMAT          fmt   = DXGI_FORMAT_UNKNOWN;
    int                  count = 0;
    std::vector<float>   rgb;
};
// One float RGB average per tile and backdrop.  The worker thread solves alpha
// per tile, stitches the tile grid canvas and downsamples if needed.
struct TilePair {
    ShotAccum black;
    ShotAccum white;
};
TilePair  g_tiles[kShotTileCount];
ShotAccum g_accum; // current tile / current backdrop accumulation
int       g_tileIndex = 0; // guarded by g_captureMutex
void clearShotAccums() {
    for (auto& t : g_tiles) {
        t.black = ShotAccum{};
        t.white = ShotAccum{};
    }
    g_accum     = ShotAccum{};
    g_tileIndex = 0;
    g_activeSample.store(0, std::memory_order_release);
    g_nextSampleSeq.store(0, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// D3D12 device / direct queue learned from PreviewHooks.cpp
// ---------------------------------------------------------------------------
std::atomic<void*> g_device{nullptr};
std::atomic<void*> g_queue{nullptr}; // first DIRECT queue created (fallback only)
// v0.5.3-v3: the first DIRECT queue created is not necessarily the queue that
// renders and presents the swapchain frame.  Submitting the readback copy on a
// different queue has no ordering against the frame's render commands, so the
// copy raced ahead and read the buffer's previous content (always the old
// black-backdrop F10 frame) -> both captures identical, opaque black result.
// Track every DIRECT queue and the one that most recently executed command
// lists (the presenting queue), and run the copy there.
constexpr int      kMaxDirectQueues = 16;
std::atomic<void*> g_directQueueSlots[kMaxDirectQueues]{}; // AddRef'd DIRECT queues
std::atomic<int>   g_directQueueCount{0};
std::atomic<void*> g_lastExecDirect{nullptr};
std::atomic<int>   g_execHookHits{0};
bool isDirectQueue(void* q) {
    if (!q) return false;
    int const n = g_directQueueCount.load(std::memory_order_acquire);
    for (int i = 0; i < n && i < kMaxDirectQueues; ++i) {
        if (g_directQueueSlots[i].load(std::memory_order_acquire) == q) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// DXGI hooks
// ---------------------------------------------------------------------------
using PresentFn       = long(__stdcall*)(void*, unsigned, unsigned);
using Present1Fn      = long(__stdcall*)(void*, unsigned, unsigned, void const*);
using ResizeBuffersFn = long(__stdcall*)(void*, unsigned, unsigned, unsigned, DXGI_FORMAT, unsigned);
using ResizeTargetFn  = long(__stdcall*)(void*, void const*);
using ResizeBuffers1Fn = long(__stdcall*)(void*, unsigned, unsigned, unsigned, DXGI_FORMAT, unsigned,
                                          unsigned const*, void* const*);
using CreateSCFn      = long(__stdcall*)(void*, void*, void const*, void**);
using CreateSCForHwndFn       = long(__stdcall*)(void*, void*, void*, void const*, void const*, void*, void**);
using CreateSCForCoreWindowFn = long(__stdcall*)(void*, void*, void*, void const*, void*, void**);
using CreateSCForCompFn       = long(__stdcall*)(void*, void*, void const*, void*, void**);
using CreateFactory2Fn        = long(__stdcall*)(UINT, void const*, void**);

PresentFn       g_origPresent      = nullptr;
Present1Fn      g_origPresent1     = nullptr;
ResizeBuffersFn g_origResizeBuffers = nullptr;
ResizeTargetFn  g_origResizeTarget  = nullptr;
ResizeBuffers1Fn g_origResizeBuffers1 = nullptr;
std::atomic<unsigned long long> g_resizeCooldownUntilMs{0};
// v0.5.3-v18.2: Present size-change detection is per swapchain object; a
// global single pair made two live swapchains (briefly, during recreation)
// overwrite each other's size and fake a resize.
std::mutex                                   g_swapSizesMutex;
std::unordered_map<void*, std::pair<unsigned, unsigned>> g_swapSizes;
CreateSCFn   g_origCreateSC = nullptr;
CreateSCForHwndFn       g_origCreateSCForHwnd       = nullptr;
CreateSCForCoreWindowFn g_origCreateSCForCoreWindow = nullptr;
CreateSCForCompFn       g_origCreateSCForComposition = nullptr;

std::mutex               g_hookMutex;
std::unordered_set<void*> g_hookedAddrs;

void hookOnce(void* addr, void* detour, void** origOut, char const* name) {
    if (!addr) return;
    std::lock_guard<std::mutex> lock(g_hookMutex);
    if (!g_hookedAddrs.insert(addr).second) return;
    int rc = ::ll::memory::hook(
        reinterpret_cast<::ll::memory::FuncPtr>(addr),
        reinterpret_cast<::ll::memory::FuncPtr>(detour),
        reinterpret_cast<::ll::memory::FuncPtr*>(origOut),
        ::ll::memory::HookPriority::Normal,
        false
    );
    shotLog(fmt::format("hook {} addr={} rc={}", name, addr, rc));
}

// ---------------------------------------------------------------------------
// Format helpers
// ---------------------------------------------------------------------------
bool formatSupported(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
        return true;
    default:
        return false;
    }
}

bool srgbFormat(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

// Formats blended in linear space need the straight-alpha colour re-encoded to
// sRGB for PNG.  Plain _UNORM targets blend directly on the stored values, so
// their solved colour is already in the output space.
bool outputNeedsSrgbEncode(DXGI_FORMAT f) {
    return srgbFormat(f) || f == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

float srgbToLinear(float c) {
    if (c <= 0.0f) return 0.0f;
    if (c >= 1.0f) return 1.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float linearToSrgb(float c) {
    if (c <= 0.0f) return 0.0f;
    if (c >= 1.0f) return 1.0f;
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

float halfToFloat(uint16_t h) {
    uint32_t const sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    uint32_t       exp  = (h >> 10) & 0x1Fu;
    uint32_t       man  = h & 0x3FFu;
    uint32_t       bits = 0;
    if (exp == 0) {
        if (man == 0) {
            bits = sign;
        } else {
            int e = -14;
            while ((man & 0x400u) == 0) {
                man <<= 1;
                --e;
            }
            man &= 0x3FFu;
            bits = sign | (static_cast<uint32_t>(e + 127) << 23) | (man << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (man << 13);
    } else {
        bits = sign | ((exp + 127u - 15u) << 23) | (man << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

// ---------------------------------------------------------------------------
// D3D12 readback of the swapchain backbuffer
// ---------------------------------------------------------------------------
bool readbackFrame(void* swapChainPtr, RawFrame& out, std::string& err) {
    auto* deviceRaw = static_cast<ID3D12Device*>(g_device.load(std::memory_order_acquire));
    // v0.5.3-v3: prefer the DIRECT queue that most recently executed command
    // lists (the one rendering/presenting the frame) so the copy is ordered
    // after that frame's render commands.  Fall back to the first queue seen.
    void* renderQueuePtr = g_lastExecDirect.load(std::memory_order_acquire);
    bool  usedLastExec   = renderQueuePtr != nullptr;
    if (!renderQueuePtr) renderQueuePtr = g_queue.load(std::memory_order_acquire);
    auto* queueRaw = static_cast<ID3D12CommandQueue*>(renderQueuePtr);
    if (!deviceRaw || !queueRaw) {
        err = "d3d12 device/queue not captured yet";
        return false;
    }
    {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 2) {
            shotLog(fmt::format(
                "readback queue: use={} lastExec={} first={} directQueues={} execHookHits={}",
                renderQueuePtr, usedLastExec, g_queue.load(std::memory_order_relaxed),
                g_directQueueCount.load(std::memory_order_relaxed),
                g_execHookHits.load(std::memory_order_relaxed)
            ));
        }
    }
    if (!swapChainPtr) {
        err = "null swapchain";
        return false;
    }
    auto* sc = static_cast<IDXGISwapChain*>(swapChainPtr);

    // v0.5.3-v2: flip-model swapchains rotate several back buffers; the frame
    // being presented is the one at GetCurrentBackBufferIndex(), NOT always
    // index 0.  Reading buffer 0 every time gave the previous frame (black)
    // twice -> alpha solved to 1 everywhere (opaque black background).
    UINT bbIndex = 0;
    bool qi3Ok   = false;
    {
        ComPtr<IDXGISwapChain3> sc3;
        HRESULT const hrQi = sc->QueryInterface(IID_PPV_ARGS(&sc3));
        if (SUCCEEDED(hrQi) && sc3) {
            bbIndex = sc3->GetCurrentBackBufferIndex();
            qi3Ok   = true;
        }
    }
    ComPtr<ID3D12Resource> bb;
    HRESULT hr = sc->GetBuffer(bbIndex, IID_PPV_ARGS(bb.GetAddressOf()));
    if (FAILED(hr) || !bb) {
        err = fmt::format("GetBuffer({}) failed hr=0x{:08x}", bbIndex, static_cast<unsigned>(hr));
        return false;
    }
    D3D12_RESOURCE_DESC const bbDesc = bb->GetDesc();
    if (bbDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        err = "backbuffer is not a texture2d";
        return false;
    }
    int const         w   = static_cast<int>(bbDesc.Width);
    int const         h   = static_cast<int>(bbDesc.Height);
    DXGI_FORMAT const fmt = bbDesc.Format;
    if (w <= 0 || h <= 0) {
        err = "empty backbuffer";
        return false;
    }
    if (!formatSupported(fmt)) {
        err = fmt::format("unsupported swapchain format {}", static_cast<int>(fmt));
        return false;
    }

    UINT64                            totalBytes = 0;
    UINT                              numRows    = 0;
    UINT64                            rowSize    = 0; // unaligned row size (width * 4)
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    deviceRaw->GetCopyableFootprints(&bbDesc, 0, 1, 0, &layout, &numRows, &rowSize, &totalBytes);
    // The readback copy lays rows out at Footprint.RowPitch (256-byte aligned),
    // NOT at RowSizeInBytes.  Using the unaligned row size only worked while
    // 4*width happened to be a multiple of 256 (e.g. a 2560px-wide window);
    // after a window resize to any other width every row was read at the wrong
    // stride and the solved PNG came out as diagonal streaks.
    UINT const rowPitch = layout.Footprint.RowPitch;
    if (totalBytes == 0 || rowPitch == 0 || rowSize == 0) {
        err = "empty copyable footprint";
        return false;
    }

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Alignment          = 0;
    rd.Width              = totalBytes;
    rd.Height             = 1;
    rd.DepthOrArraySize   = 1;
    rd.MipLevels          = 1;
    rd.Format             = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count   = 1;
    rd.SampleDesc.Quality = 0;
    rd.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags              = D3D12_RESOURCE_FLAG_NONE;

    ComPtr<ID3D12Resource> readback;
    hr = deviceRaw->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
        IID_PPV_ARGS(readback.GetAddressOf())
    );
    if (FAILED(hr) || !readback) {
        err = fmt::format("CreateCommittedResource(readback) failed hr=0x{:08x}", static_cast<unsigned>(hr));
        return false;
    }

    ComPtr<ID3D12CommandAllocator>    alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence>               fence;
    hr = deviceRaw->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(alloc.GetAddressOf()));
    if (FAILED(hr) || !alloc) {
        err = fmt::format("CreateCommandAllocator failed hr=0x{:08x}", static_cast<unsigned>(hr));
        return false;
    }
    hr = deviceRaw->CreateCommandList(
        0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(list.GetAddressOf())
    );
    if (FAILED(hr) || !list) {
        err = fmt::format("CreateCommandList failed hr=0x{:08x}", static_cast<unsigned>(hr));
        return false;
    }
    list->Close(); // lists start in the recording state; close so Reset is valid
    hr = alloc->Reset();
    if (FAILED(hr)) {
        err = "allocator Reset failed";
        return false;
    }
    hr = list->Reset(alloc.Get(), nullptr);
    if (FAILED(hr)) {
        err = "command list Reset failed";
        return false;
    }

    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource   = bb.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

    // Flip-model swapchains are in the PRESENT state when Present is called.
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &b);

    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource        = readback.Get();
    dst.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint  = layout;
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource        = bb.Get();
    src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

    // Restore the state Present expects.
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
    list->ResourceBarrier(1, &b);

    hr = list->Close();
    if (FAILED(hr)) {
        err = fmt::format("command list Close failed hr=0x{:08x}", static_cast<unsigned>(hr));
        return false;
    }

    ID3D12CommandList* lists[1] = {list.Get()};
    queueRaw->ExecuteCommandLists(1, lists);

    hr = deviceRaw->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf()));
    if (FAILED(hr) || !fence) {
        err = fmt::format("CreateFence failed hr=0x{:08x}", static_cast<unsigned>(hr));
        return false;
    }
    constexpr UINT64 kFenceValue = 1;
    queueRaw->Signal(fence.Get(), kFenceValue);
    if (fence->GetCompletedValue() < kFenceValue) {
        HANDLE ev = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ev) {
            err = "CreateEvent failed";
            return false;
        }
        fence->SetEventOnCompletion(kFenceValue, ev);
        DWORD const wait = ::WaitForSingleObject(ev, 5000);
        ::CloseHandle(ev);
        if (wait != WAIT_OBJECT_0 || fence->GetCompletedValue() < kFenceValue) {
            err = "gpu fence wait failed/timeout";
            return false;
        }
    }

    void* mapped = nullptr;
    D3D12_RANGE const readRange{0, static_cast<SIZE_T>(totalBytes)};
    hr = readback->Map(0, &readRange, &mapped);
    if (FAILED(hr) || !mapped) {
        err = fmt::format("Map(readback) failed hr=0x{:08x}", static_cast<unsigned>(hr));
        return false;
    }

    // Present-side work ends here: only copy the raw bytes out of the mapped
    // readback buffer.  Decoding + matting + PNG encoding happen on a worker
    // thread (solveAndSaveAsync) so the render thread stays under the
    // editor-gone debounce threshold.
    uint8_t const* mappedBytes = static_cast<uint8_t const*>(mapped);
    UINT const     copyBytes = static_cast<UINT>((std::min)(totalBytes, static_cast<UINT64>(rowPitch) * static_cast<UINT64>(h)));
    out.bytes.assign(mappedBytes, mappedBytes + copyBytes);
    out.w        = w;
    out.h        = h;
    out.fmt      = fmt;
    out.rowPitch = rowPitch;
    out.bbIndex  = bbIndex;
    out.qi3Ok    = qi3Ok;
    readback->Unmap(0, nullptr);
    (void)numRows;
    return true;
}

// Decode a raw readback frame to working-space float RGB (w*h*3).
// accumulate=true adds into an existing outRgb of the same size (used for the
// RGSS sub-sample average so the 8-bit readbacks are never averaged in byte space).
void decodeRaw(RawFrame const& f, std::vector<float>& outRgb, bool accumulate = false) {
    int const         w   = f.w;
    int const         h   = f.h;
    DXGI_FORMAT const fmt = f.fmt;
    size_t const      n   = static_cast<size_t>(w) * static_cast<size_t>(h) * 3u;
    if (!accumulate || outRgb.size() != n) outRgb.assign(n, 0.0f);
    float*         dstF  = outRgb.data();
    uint8_t const* bytes = f.bytes.data();
    bool const     linearize = srgbFormat(fmt);
    float srgbLut[256];
    if (linearize) {
        for (int i = 0; i < 256; ++i) srgbLut[i] = srgbToLinear(static_cast<float>(i) / 255.0f);
    }
    auto put = [&](float& slot, float v) {
        if (accumulate) slot += v;
        else slot = v;
    };
    for (int y = 0; y < h; ++y) {
        uint8_t const* row  = bytes + static_cast<size_t>(y) * static_cast<size_t>(f.rowPitch);
        float*         orow = dstF + static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
        switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            for (int x = 0; x < w; ++x) {
                uint8_t const r = row[x * 4 + 0], g = row[x * 4 + 1], b = row[x * 4 + 2];
                if (linearize) {
                    put(orow[x * 3 + 0], srgbLut[r]);
                    put(orow[x * 3 + 1], srgbLut[g]);
                    put(orow[x * 3 + 2], srgbLut[b]);
                } else {
                    put(orow[x * 3 + 0], static_cast<float>(r) / 255.0f);
                    put(orow[x * 3 + 1], static_cast<float>(g) / 255.0f);
                    put(orow[x * 3 + 2], static_cast<float>(b) / 255.0f);
                }
            }
            break;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            for (int x = 0; x < w; ++x) {
                uint8_t const b = row[x * 4 + 0], g = row[x * 4 + 1], r = row[x * 4 + 2];
                if (linearize) {
                    put(orow[x * 3 + 0], srgbLut[r]);
                    put(orow[x * 3 + 1], srgbLut[g]);
                    put(orow[x * 3 + 2], srgbLut[b]);
                } else {
                    put(orow[x * 3 + 0], static_cast<float>(r) / 255.0f);
                    put(orow[x * 3 + 1], static_cast<float>(g) / 255.0f);
                    put(orow[x * 3 + 2], static_cast<float>(b) / 255.0f);
                }
            }
            break;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            for (int x = 0; x < w; ++x) {
                uint32_t v = 0;
                std::memcpy(&v, row + x * 4, 4);
                put(orow[x * 3 + 0], static_cast<float>(v & 0x3FFu) / 1023.0f);
                put(orow[x * 3 + 1], static_cast<float>((v >> 10) & 0x3FFu) / 1023.0f);
                put(orow[x * 3 + 2], static_cast<float>((v >> 20) & 0x3FFu) / 1023.0f);
            }
            break;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            for (int x = 0; x < w; ++x) {
                uint16_t hv[4] = {};
                std::memcpy(hv, row + x * 8, 8);
                put(orow[x * 3 + 0], halfToFloat(hv[0]));
                put(orow[x * 3 + 1], halfToFloat(hv[1]));
                put(orow[x * 3 + 2], halfToFloat(hv[2]));
            }
            break;
        case DXGI_FORMAT_R16G16B16A16_UNORM:
            for (int x = 0; x < w; ++x) {
                uint16_t hv[4] = {};
                std::memcpy(hv, row + x * 8, 8);
                put(orow[x * 3 + 0], static_cast<float>(hv[0]) / 65535.0f);
                put(orow[x * 3 + 1], static_cast<float>(hv[1]) / 65535.0f);
                put(orow[x * 3 + 2], static_cast<float>(hv[2]) / 65535.0f);
            }
            break;
        default:
            break;
        }
    }
}

void accumulateSample(RawFrame const& f, ShotAccum& acc) {
    if (acc.count == 0) {
        acc.w   = f.w;
        acc.h   = f.h;
        acc.fmt = f.fmt;
        decodeRaw(f, acc.rgb, false);
    } else {
        decodeRaw(f, acc.rgb, true);
    }
    ++acc.count;
}

// ---------------------------------------------------------------------------
// PNG writing (WIC, 32bpp straight-alpha RGBA)
// ---------------------------------------------------------------------------
bool writePngFile(
    std::wstring const& path, int w, int h, std::vector<uint8_t> const& rgba, std::string& err
) {
    HRESULT const hrCom = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool const    uninit = SUCCEEDED(hrCom);
    if (FAILED(hrCom) && hrCom != RPC_E_CHANGED_MODE) {
        err = fmt::format("CoInitializeEx failed hr=0x{:08x}", static_cast<unsigned>(hrCom));
        return false;
    }
    bool ok = false;
    {
        ComPtr<IWICImagingFactory> factory;
        HRESULT hr = ::CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf())
        );
        if (FAILED(hr) || !factory) {
            err = fmt::format("CoCreateInstance(WIC) failed hr=0x{:08x}", static_cast<unsigned>(hr));
        } else {
            ComPtr<IWICStream> stream;
            if (SUCCEEDED(hr = factory->CreateStream(stream.GetAddressOf()))) {
                hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
            }
            if (FAILED(hr)) {
                err = fmt::format("WIC stream failed hr=0x{:08x}", static_cast<unsigned>(hr));
            } else {
                ComPtr<IWICBitmapEncoder> encoder;
                hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
                if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
                if (FAILED(hr)) {
                    err = fmt::format("WIC encoder init failed hr=0x{:08x}", static_cast<unsigned>(hr));
                } else {
                    ComPtr<IWICBitmapFrameEncode> frame;
                    ComPtr<IPropertyBag2>         props;
                    hr = encoder->CreateNewFrame(frame.GetAddressOf(), props.GetAddressOf());
                    if (SUCCEEDED(hr)) hr = frame->Initialize(props.Get());
                    if (SUCCEEDED(hr)) hr = frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h));
                    // v0.5.3-v2: WIC's PNG encoder coerces the requested
                    // 32bppRGBA to 32bppBGRA (its native format).  Writing RGBA
                    // bytes into a BGRA frame swapped red and blue.  Request
                    // BGRA, check what the codec actually returned, and feed
                    // it byte-matched rows.
                    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
                    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&pf);
                    if (SUCCEEDED(hr)) {
                        bool const gotBgra = ::IsEqualGUID(pf, GUID_WICPixelFormat32bppBGRA) != 0;
                        bool const gotRgba = ::IsEqualGUID(pf, GUID_WICPixelFormat32bppRGBA) != 0;
                        if (!gotBgra && !gotRgba) {
                            err = "WIC png codec chose an unsupported 32bpp format";
                            hr = WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
                        } else if (gotBgra) {
                            std::vector<uint8_t> bgra = rgba;
                            for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
                                std::swap(bgra[i + 0], bgra[i + 2]);
                            }
                            hr = frame->WritePixels(
                                static_cast<UINT>(h),
                                static_cast<UINT>(w) * 4u,
                                static_cast<UINT>(bgra.size()),
                                bgra.data()
                            );
                            if (SUCCEEDED(hr)) shotLog("png pixel format: 32bppBGRA (r/b swizzled)");
                        } else {
                            hr = frame->WritePixels(
                                static_cast<UINT>(h),
                                static_cast<UINT>(w) * 4u,
                                static_cast<UINT>(rgba.size()),
                                const_cast<BYTE*>(rgba.data())
                            );
                            if (SUCCEEDED(hr)) shotLog("png pixel format: 32bppRGBA (direct)");
                        }
                    }
                    if (SUCCEEDED(hr)) hr = frame->Commit();
                    if (SUCCEEDED(hr)) hr = encoder->Commit();
                    if (FAILED(hr)) {
                        err = fmt::format("WIC png write failed hr=0x{:08x}", static_cast<unsigned>(hr));
                    } else {
                        ok = true;
                    }
                }
            }
        }
    }
    if (uninit) ::CoUninitialize();
    return ok;
}

bool saveShotPng(
    int w, int h, std::vector<uint8_t> const& rgba, std::string& outPath, std::string& err
) {
    std::filesystem::path dir;
    try {
        auto mod = ::ll::mod::NativeMod::current();
        if (!mod) {
            err = "native mod unavailable";
            return false;
        }
        dir = std::filesystem::path(mod->getModDir()) / "shots";
    } catch (...) {
        err = "mod directory lookup threw";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        err = fmt::format("create shots dir failed: {}", ec.message());
        return false;
    }

    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    char base[64];
    std::snprintf(
        base, sizeof(base), "shot-%04d%02d%02d-%02d%02d%02d",
        static_cast<int>(st.wYear), static_cast<int>(st.wMonth), static_cast<int>(st.wDay),
        static_cast<int>(st.wHour), static_cast<int>(st.wMinute), static_cast<int>(st.wSecond)
    );
    for (int suffix = 1; suffix < 1000; ++suffix) {
        std::string name = base;
        if (suffix > 1) name += fmt::format("-{}", suffix);
        name += ".png";
        std::filesystem::path const path = dir / name;
        std::error_code exEc;
        if (std::filesystem::exists(path, exEc) && !exEc) continue; // never overwrite
        std::string werr;
        if (writePngFile(path.wstring(), w, h, rgba, werr)) {
            outPath = pathToUtf8(path);
            return true;
        }
        err = werr;
        return false;
    }
    err = "no free filename";
    return false;
}

// ---------------------------------------------------------------------------
// Worker-thread PNG matting
// ---------------------------------------------------------------------------
// Solve straight-alpha RGBA for one tile from its averaged black/white frames.
void solveTile(
    TilePair const&      pair,
    std::vector<uint8_t>& rgba,
    bool                 encodeSrgb,
    unsigned long long&  covered,
    unsigned long long&  diffPix
) {
    ShotAccum const& black = pair.black;
    ShotAccum const& white = pair.white;
    int const        w     = white.w;
    int const        h     = white.h;
    size_t const     pixels = static_cast<size_t>(w) * static_cast<size_t>(h);
    float const      invB  = 1.0f / static_cast<float>((std::max)(1, black.count));
    float const      invW  = 1.0f / static_cast<float>((std::max)(1, white.count));
    rgba.assign(pixels * 4u, 0);
    float const* cbPtr = black.rgb.data();
    float const* cwPtr = white.rgb.data();
    for (size_t i = 0; i < pixels; ++i) {
        float const br = cbPtr[i * 3 + 0] * invB, bg = cbPtr[i * 3 + 1] * invB, bb = cbPtr[i * 3 + 2] * invB;
        float const wr = cwPtr[i * 3 + 0] * invW, wg = cwPtr[i * 3 + 1] * invW, wb = cwPtr[i * 3 + 2] * invW;
        if (std::abs(wr - br) + std::abs(wg - bg) + std::abs(wb - bb) > (3.0f / 255.0f)) ++diffPix;
        float a = 1.0f - ((wr - br) + (wg - bg) + (wb - bb)) / 3.0f;
        a = std::clamp(a, 0.0f, 1.0f);
        if (a < (1.0f / 512.0f)) continue; // background: leave (0,0,0,0)
        auto solve = [&](float cblack) -> uint8_t {
            float c = std::clamp(cblack / a, 0.0f, 1.0f);
            if (encodeSrgb) c = linearToSrgb(c);
            return static_cast<uint8_t>(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f));
        };
        uint8_t* o = rgba.data() + i * 4u;
        o[0]       = solve(br);
        o[1]       = solve(bg);
        o[2]       = solve(bb);
        o[3]       = static_cast<uint8_t>(std::lround(a * 255.0f));
        if (o[3] != 0) ++covered;
    }
}

// Worker thread: solve each tile, stitch the (grid*w, grid*h) canvas,
// premultiplied-alpha box-filter back to backbuffer resolution when
// kShotExportFullRes is false, crop to content, write the PNG.
void solveAndSave(std::vector<TilePair> tiles) {
    try {
        if (static_cast<int>(tiles.size()) != kShotTileCount) {
            shotLog("failed: incomplete tile set");
            return;
        }
        int const w = tiles[0].white.w;
        int const h = tiles[0].white.h;
        DXGI_FORMAT const fmt = tiles[0].white.fmt;
        for (int t = 0; t < kShotTileCount; ++t) {
            if (tiles[t].black.w != w || tiles[t].white.w != w
                || tiles[t].black.h != h || tiles[t].white.h != h) {
                shotLog("failed: tile size mismatch");
                return;
            }
        }
        bool const            encodeSrgb = outputNeedsSrgbEncode(fmt);
        unsigned long long    covered = 0, diffPix = 0;
        int const             canvasW = w * kShotTileGrid;
        int const             canvasH = h * kShotTileGrid;
        std::vector<uint8_t>  canvas(static_cast<size_t>(canvasW) * canvasH * 4u, 0);

        // Solve and place each quadrant.  Release the heavy float buffers as
        // soon as a tile is solved to keep peak memory bounded.
        for (int t = 0; t < kShotTileCount; ++t) {
            std::vector<uint8_t> tileRgba;
            solveTile(tiles[t], tileRgba, encodeSrgb, covered, diffPix);
            tiles[t].black = ShotAccum{};
            tiles[t].white = ShotAccum{};
            int const ix = t % kShotTileGrid;
            int const iy = t / kShotTileGrid;
            for (int y = 0; y < h; ++y) {
                std::memcpy(
                    canvas.data() + (static_cast<size_t>(iy * h + y) * canvasW + ix * w) * 4u,
                    tileRgba.data() + static_cast<size_t>(y) * w * 4u,
                    static_cast<size_t>(w) * 4u
                );
            }
        }

        // Downsample the stitched canvas to backbuffer size with a
        // (grid x grid) premultiplied-alpha box filter.  Averaging in
        // premultiplied space keeps transparent pixels from bleeding
        // black/white fringes into antialiased edges.
        std::vector<uint8_t> rgba;
        int                  finalW = canvasW, finalH = canvasH;
        if (!kShotExportFullRes) {
            finalW = w;
            finalH = h;
            rgba.assign(static_cast<size_t>(w) * h * 4u, 0);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    float A = 0.0f, PR = 0.0f, PG = 0.0f, PB = 0.0f;
                    for (int dy = 0; dy < kShotTileGrid; ++dy) {
                        for (int dx = 0; dx < kShotTileGrid; ++dx) {
                            uint8_t const* s = canvas.data() +
                                (static_cast<size_t>(y * kShotTileGrid + dy) * canvasW + x * kShotTileGrid + dx) * 4u;
                            float const a = static_cast<float>(s[3]) / 255.0f;
                            A  += a;
                            PR += (static_cast<float>(s[0]) / 255.0f) * a;
                            PG += (static_cast<float>(s[1]) / 255.0f) * a;
                            PB += (static_cast<float>(s[2]) / 255.0f) * a;
                        }
                    }
                    float const k = 1.0f / static_cast<float>(kShotTileGrid * kShotTileGrid);
                    A *= k;
                    if (A < (1.0f / 512.0f)) continue;
                    uint8_t* o = rgba.data() + (static_cast<size_t>(y) * w + x) * 4u;
                    auto toByte = [](float v) -> uint8_t {
                        return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
                    };
                    o[0] = toByte(PR * k / A);
                    o[1] = toByte(PG * k / A);
                    o[2] = toByte(PB * k / A);
                    o[3] = toByte(A);
                }
            }
        } else {
            rgba = std::move(canvas);
        }

        // Crop to the tight content bbox with a small transparent margin so the
        // PNG is directly usable as an asset without manual trimming.
        int minX = finalW, minY = finalH, maxX = -1, maxY = -1;
        for (int y = 0; y < finalH; ++y) {
            for (int x = 0; x < finalW; ++x) {
                if (rgba[(static_cast<size_t>(y) * finalW + x) * 4u + 3u] != 0) {
                    minX = (std::min)(minX, x);
                    minY = (std::min)(minY, y);
                    maxX = (std::max)(maxX, x);
                    maxY = (std::max)(maxY, y);
                }
            }
        }
        std::vector<uint8_t> cropped;
        int                  outW = finalW, outH = finalH;
        if (maxX >= 0) {
            constexpr int pad = 2;
            minX = (std::max)(0, minX - pad);
            minY = (std::max)(0, minY - pad);
            maxX = (std::min)(finalW - 1, maxX + pad);
            maxY = (std::min)(finalH - 1, maxY + pad);
            outW = maxX - minX + 1;
            outH = maxY - minY + 1;
            if (outW != finalW || outH != finalH) {
                cropped.resize(static_cast<size_t>(outW) * outH * 4u);
                for (int y = 0; y < outH; ++y) {
                    std::memcpy(
                        cropped.data() + static_cast<size_t>(y) * outW * 4u,
                        rgba.data() + (static_cast<size_t>(y + minY) * finalW + minX) * 4u,
                        static_cast<size_t>(outW) * 4u
                    );
                }
            }
        }
        std::vector<uint8_t> const& outRgba = cropped.empty() ? rgba : cropped;

        std::string outPath;
        std::string saveErr;
        bool        saved = false;
        try {
            saved = saveShotPng(outW, outH, outRgba, outPath, saveErr);
        } catch (std::exception const& e) {
            saveErr = e.what();
        } catch (...) {
            saveErr = "unknown exception";
        }
        if (!saved) {
            shotLog(fmt::format("failed: save png: {}", saveErr));
            return;
        }
        size_t const srcPixels = static_cast<size_t>(w) * h;
        shotLog(fmt::format(
            "saved: {} ({}x{} from {}x{} canvas, {}x{} tile, crop x={}..{} y={}..{}, RGSS {}x{}={}x, fmt={}, coverage {:.1f}%, diffPix={} of {})",
            outPath, outW, outH, finalW, finalH, w, h, minX, maxX, minY, maxY,
            kShotTileCount, shotSubSampleCount(), kShotTileCount * shotSubSampleCount(),
            static_cast<int>(fmt),
            srcPixels ? 100.0 * static_cast<double>(covered) / static_cast<double>(srcPixels * kShotTileCount) : 0.0,
            diffPix, srcPixels * kShotTileCount
        ));
    } catch (std::exception const& e) {
        shotLog(fmt::format("failed: worker exception: {}", e.what()));
    } catch (...) {
        shotLog("failed: worker unknown exception");
    }
}

// v0.5.3-v3 diagnostics: raw 4 bytes at a background corner (fmt-agnostic BGRA/RGBA
// byte order is irrelevant, only whether black/white changed between frames).
std::string cornerSample(RawFrame const& f) {
    try {
        if (f.w <= 16 || f.h <= 16 || f.rowPitch == 0) return "<none>";
        size_t const off = static_cast<size_t>(8) * f.rowPitch + static_cast<size_t>(8) * 4u;
        if (off + 4u > f.bytes.size()) return "<oob>";
        return fmt::format("{},{},{},{}", f.bytes[off], f.bytes[off + 1], f.bytes[off + 2], f.bytes[off + 3]);
    } catch (...) {
        return "<err>";
    }
}

// v0.5.3-v5: check the 8,8 corner sample against the expected backdrop colour.
// A phase is only accepted once the backbuffer really shows black / white;
// otherwise we keep retrying on subsequent Present frames while holding the
// backdrop.  cornerSample() returns raw "c0,c1,c2,c3" (byte order irrelevant
// for a pure black or pure white backdrop).
bool cornerMatches(RawFrame const& f, int phase) {
    if (f.w <= 16 || f.h <= 16 || f.rowPitch == 0) return false;
    // With 2x tiled capture one corner can be covered by the enlarged model;
    // accept if ANY corner shows the expected pure backdrop.
    int const xs[4] = {8, f.w - 9, 8, f.w - 9};
    int const ys[4] = {8, 8, f.h - 9, f.h - 9};
    for (int c = 0; c < 4; ++c) {
        size_t const off = static_cast<size_t>(ys[c]) * f.rowPitch + static_cast<size_t>(xs[c]) * 4u;
        if (off + 4u > f.bytes.size()) continue;
        uint8_t const* p = f.bytes.data() + off;
        int const brightest = (std::max)(static_cast<int>(p[0]),
                               (std::max)(static_cast<int>(p[1]), static_cast<int>(p[2])));
        int const darkest   = (std::min)(static_cast<int>(p[0]),
                               (std::min)(static_cast<int>(p[1]), static_cast<int>(p[2])));
        if (phase == 1 ? brightest <= 12 : darkest >= 240) return true;
    }
    return false;
}

// Cheap diagnostic: bounding box of non-backdrop pixels (sampled every 4 px).
// Comparing bboxes across tiles/backdrops immediately reveals a stale-frame
// readback (e.g. phase 2 capturing a frame rendered with the previous shift).
std::string contentBBox(RawFrame const& f, int phase) {
    if (f.w <= 16 || f.h <= 16 || f.rowPitch == 0) return "<none>";
    int minX = f.w, minY = f.h, maxX = -1, maxY = -1;
    for (int y = 0; y < f.h; y += 4) {
        uint8_t const* row = f.bytes.data() + static_cast<size_t>(y) * f.rowPitch;
        for (int x = 0; x < f.w; x += 4) {
            uint8_t const* p = row + static_cast<size_t>(x) * 4u;
            int const brightest = (std::max)(static_cast<int>(p[0]),
                                   (std::max)(static_cast<int>(p[1]), static_cast<int>(p[2])));
            int const darkest   = (std::min)(static_cast<int>(p[0]),
                                   (std::min)(static_cast<int>(p[1]), static_cast<int>(p[2])));
            bool const isModel = phase == 1 ? brightest > 20 : darkest < 235;
            if (!isModel) continue;
            minX = (std::min)(minX, x);
            minY = (std::min)(minY, y);
            maxX = (std::max)(maxX, x);
            maxY = (std::max)(maxY, y);
        }
    }
    return maxX >= 0 ? fmt::format("{},{},{},{}", minX, minY, maxX, maxY) : "<empty>";
}

void handleShotPresent(void* swapChain) {
    int const p0 = g_phase.load(std::memory_order_acquire);
    if (p0 == 0 || p0 == 3) return; // idle or fade-out: no readback
    if (nowMsShot() < g_resizeCooldownUntilMs.load(std::memory_order_acquire)) {
        cancelShot("swapchain resize cooldown");
        return;
    }
    std::lock_guard<std::mutex> lock(g_captureMutex);
    int const phase = g_phase.load(std::memory_order_acquire);
    if (phase == 0 || phase == 3) return;
    unsigned long long const nowMs  = nowMsShot();
    unsigned long long const holdMs = phase == 1 ? kBlackHoldMs : kWhiteHoldMs;
    unsigned long long const elapsed = nowMs - g_phaseEnterMs.load(std::memory_order_relaxed);
    unsigned long long const settleFrames =
        g_frameSeq.load(std::memory_order_acquire) - g_phaseEnterSeq.load(std::memory_order_relaxed);
    unsigned long long const needFrames = phase == 1 ? kBlackSettleFrames : kWhiteSettleFrames;
    int const doneTotal = (phase == 1 ? 0 : shotTotalSamples())
        + g_tileIndex * shotSubSampleCount() + g_accum.count;
    // Settle gate only before the very first readback of the shot.  Between
    // sub-samples and tiles, g_nextSampleSeq gives the new view kSampleGapFrames
    // to reach the presented backbuffer.
    if (doneTotal == 0 && (elapsed < holdMs || settleFrames < needFrames)) return;
    unsigned long long const seq = g_frameSeq.load(std::memory_order_acquire);
    if (seq == g_lastCapturedSeq.load(std::memory_order_relaxed)) return;
    if (seq < g_nextSampleSeq.load(std::memory_order_relaxed)) return;
    int const bph = g_frameBackdropPhase.load(std::memory_order_acquire);
    if (bph != phase) return; // newest frame was not drawn with our backdrop yet
    if (nowMs - g_startMs.load(std::memory_order_relaxed) > kShotTimeoutMs) {
        g_phase.store(0, std::memory_order_release);
        clearShotAccums();
        shotLog(fmt::format("failed: timeout (phase {}, {}/{} samples)", phase, doneTotal, 2 * shotTotalSamples()));
        return;
    }

    RawFrame    frame;
    std::string err;
    bool        ok = false;
    try {
        ok = readbackFrame(swapChain, frame, err);
    } catch (std::exception const& e) {
        err = e.what();
    } catch (...) {
        err = "unknown exception";
    }
    g_lastCapturedSeq.store(seq, std::memory_order_relaxed);
    if (!ok) {
        g_phase.store(0, std::memory_order_release);
        clearShotAccums();
        shotLog(fmt::format("failed: readback (phase {}): {}", phase, err));
        return;
    }
    if (g_phase.load(std::memory_order_acquire) != phase) {
        shotLog("aborted: shot was cancelled during readback");
        return;
    }

    bool const good = cornerMatches(frame, phase);
    if (!good) {
        shotLog(fmt::format(
            "phase {} tile {}/{} sample {}/{} MISMATCH (corner=({}))",
            phase, g_tileIndex + 1, kShotTileCount, g_accum.count + 1, shotSubSampleCount(), cornerSample(frame)
        ));
        if (elapsed < holdMs + kPhaseRetryMs) return; // retry same view
        g_phase.store(0, std::memory_order_release);
        clearShotAccums();
        shotLog(fmt::format("failed: phase {} backdrop never appeared (corner=({}))", phase, cornerSample(frame)));
        return;
    }
    if (g_accum.count > 0 && (frame.w != g_accum.w || frame.h != g_accum.h || frame.fmt != g_accum.fmt)) {
        g_phase.store(0, std::memory_order_release);
        clearShotAccums();
        shotLog(fmt::format(
            "failed: sample geometry/format changed mid-shot ({}x{} fmt={} vs {}x{} fmt={})",
            g_accum.w, g_accum.h, static_cast<int>(g_accum.fmt), frame.w, frame.h, static_cast<int>(frame.fmt)
        ));
        return;
    }

    std::string const bbox = contentBBox(frame, phase);
    accumulateSample(frame, g_accum);
    if (g_accum.count < shotSubSampleCount()) {
        g_activeSample.store(g_tileIndex * shotSubSampleCount() + g_accum.count, std::memory_order_release);
        g_nextSampleSeq.store(seq + kSampleGapFrames, std::memory_order_release);
        return;
    }

    // This tile's RGSS samples are complete.
    ShotAccum& slot = phase == 1 ? g_tiles[g_tileIndex].black : g_tiles[g_tileIndex].white;
    slot            = std::move(g_accum);
    g_accum         = ShotAccum{};
    shotLog(fmt::format(
        "phase {} tile {}/{} ({}x{} fmt={}) {}/{} RGSS samples ok; total {}/{}; last bbox=({})",
        phase, g_tileIndex + 1, kShotTileCount, slot.w, slot.h, static_cast<int>(slot.fmt),
        slot.count, shotSubSampleCount(), doneTotal + 1, 2 * shotTotalSamples(), bbox
    ));
    ++g_tileIndex;
    if (g_tileIndex < kShotTileCount) {
        g_activeSample.store(g_tileIndex * shotSubSampleCount(), std::memory_order_release);
        g_nextSampleSeq.store(seq + kSampleGapFrames, std::memory_order_release);
        return;
    }

    // All tiles complete for this backdrop.
    if (phase == 1) {
        shotLog(fmt::format(
            "phase 1 (black backdrop) {}/{} samples ok; switching to white ~{}ms as feedback",
            shotTotalSamples(), shotTotalSamples(), kWhiteHoldMs
        ));
        g_tileIndex = 0;
        g_phaseEnterMs.store(nowMsShot(), std::memory_order_release);
        g_phaseEnterSeq.store(g_frameSeq.load(std::memory_order_acquire), std::memory_order_release);
        g_activeSample.store(0, std::memory_order_release);
        g_nextSampleSeq.store(0, std::memory_order_release);
        g_lastCapturedSeq.store(0, std::memory_order_relaxed);
        g_phase.store(2, std::memory_order_release);
        return;
    }

    // phase == 2 (white backdrop): all tiles x all RGSS samples on both backdrops.
    std::vector<TilePair> tiles(kShotTileCount);
    for (int t = 0; t < kShotTileCount; ++t) tiles[t] = std::move(g_tiles[t]);
    clearShotAccums();
    g_phaseEnterMs.store(nowMsShot(), std::memory_order_release);
    g_phase.store(3, std::memory_order_release);
    shotLog(fmt::format(
        "phase 2 (white backdrop) {}/{} samples ok; fading back to black over {}ms, solving+saving on worker thread",
        2 * shotTotalSamples(), 2 * shotTotalSamples(), kFadeOutMs
    ));
    // v0.5.3-v2: decode + matting + WIC PNG write must NOT run on the render
    // thread: blocking Present that long made the UI heartbeat miss the
    // editor-gone debounce and close F10 (the "F9 exits the preview" bug).
    std::thread([tiles = std::move(tiles)]() mutable {
        solveAndSave(std::move(tiles));
    }).detach();
}

// v0.5.3-v7/v8: window resize destroys/recreates the swapchain backbuffers and
// stalls the structure editor's UI render for a few frames.  Cancel any in-flight
// shot readback, and expose a short resize cooldown so MaxPreview.cpp does not
// mistake that UI stall for an F10 close (the drag-resize exit bug).
void noteSwapChainResize(unsigned w, unsigned h, char const* via) {
    cancelShot("swapchain resize");
    g_resizeCooldownUntilMs.store(nowMsShot() + 600, std::memory_order_release);
    static std::atomic<unsigned long long> lastLogMs{0};
    unsigned long long const t = nowMsShot();
    unsigned long long const prev = lastLogMs.load(std::memory_order_relaxed);
    if (t - prev >= 250) {
        lastLogMs.store(t, std::memory_order_relaxed);
        shotLog(fmt::format("swapchain resize via {}: {}x{}", via, w, h));
    }
}

// v0.5.3-v9: the game tears down the structure editor's UI pass BEFORE calling
// ResizeBuffers1 (observed: "structure screen gone" 10-12 ms before the resize
// hook fired).  A resize cooldown triggered only by DXGI resize arrives too
// late to stop the F10-close heuristic.  Hook the main window's message queue
// so WM_ENTERSIZEMOVE / WM_SIZE / WM_EXITSIZEMOVE open the cooldown at the very
// moment the user starts dragging the window border.
HHOOK   g_windowMsgHook = nullptr;
// v0.5.3-v18.2: the window subclass must be tracked PER HWND.  The old
// code had a single global g_gameHwnd / g_origWndProc and a one-shot
// `installed` flag: a second HWND (window recreated, or a second swapchain)
// was never subclassed, and if it was, CallWindowProcW would have been fed
// the first window's proc.  Now every HWND gets its own original proc.
std::mutex              g_wndProcMutex;
std::unordered_map<HWND, WNDPROC> g_origWndProcs;
bool    g_windowMsgHookInstalled = false;
DWORD   g_windowMsgHookTid       = 0;

void noteWindowResizeMsg(char const* via) {
    noteSwapChainResize(0, 0, via);
}

LRESULT CALLBACK windowGetMsgProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code >= 0 && lParam) {
        MSG const* m = reinterpret_cast<MSG const*>(lParam);
        if (m->message == WM_ENTERSIZEMOVE || m->message == WM_SIZE
            || m->message == WM_EXITSIZEMOVE || m->message == WM_WINDOWPOSCHANGING) {
            noteWindowResizeMsg("GETMESSAGE");
        }
    }
    return ::CallNextHookEx(g_windowMsgHook, code, wParam, lParam);
}

// v0.5.3-v10: WH_GETMESSAGE never saw any WM_SIZE in v9 (CoreWindow-hosted
// HWND dispatches through its own WndProc).  Subclass GWLP_WNDPROC directly so
// every resize/size-move message sent to the HWND opens the cooldown.
// Messages from a HWND we were never told about (should not happen) fall back
// to DefWindowProc instead of calling the wrong original proc.
LRESULT CALLBACK gameWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ENTERSIZEMOVE || msg == WM_SIZE || msg == WM_EXITSIZEMOVE
        || msg == WM_WINDOWPOSCHANGING || msg == WM_CANCELMODE) {
        noteWindowResizeMsg("WNDPROC");
    } else if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)) {
        // Losing focus / alt-tab / minimize mid-capture: the game may stop
        // presenting, so abort instead of waiting for the timeout.  Only an
        // in-flight black/white sampling phase is cancelled; the fade-out /
        // worker save (phase 3) is left alone.
        int const p = g_phase.load(std::memory_order_acquire);
        if (p == 1 || p == 2) cancelShot("window lost focus");
    }
    WNDPROC orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_wndProcMutex);
        auto it = g_origWndProcs.find(hwnd);
        if (it != g_origWndProcs.end()) orig = it->second;
    }
    return orig ? ::CallWindowProcW(orig, hwnd, msg, wParam, lParam)
                : ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

void installWindowResizeMessageHook(void* sc) {
    auto* swap = static_cast<IDXGISwapChain*>(sc);
    ComPtr<IDXGISwapChain1> sc1;
    if (FAILED(swap->QueryInterface(IID_PPV_ARGS(&sc1))) || !sc1) return;
    HWND hwnd = nullptr;
    if (FAILED(sc1->GetHwnd(&hwnd)) || !hwnd) return;
    DWORD const tid = ::GetWindowThreadProcessId(hwnd, nullptr);
    if (!tid) return;
    bool needMsgHook = false;
    {
        std::lock_guard<std::mutex> lock(g_wndProcMutex);
        if (g_origWndProcs.count(hwnd)) return; // already subclassed this HWND
        WNDPROC const prev = reinterpret_cast<WNDPROC>(
            ::SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&gameWndProc))
        );
        if (!prev) return; // GetLastError != 0 -> could not subclass
        g_origWndProcs[hwnd] = prev;
        needMsgHook = !g_windowMsgHookInstalled || g_windowMsgHookTid != tid;
    }
    if (needMsgHook) {
        HMODULE hm = ::GetModuleHandleA("structfix.dll");
        if (!hm) hm = ::GetModuleHandleA(nullptr);
        HHOOK const h = ::SetWindowsHookExW(WH_GETMESSAGE, &windowGetMsgProc, hm, tid);
        if (h) {
            if (g_windowMsgHook) ::UnhookWindowsHookEx(g_windowMsgHook);
            g_windowMsgHook        = h;
            g_windowMsgHookInstalled = true;
            g_windowMsgHookTid = tid;
        }
    }
    shotLog(fmt::format("window resize hooks: hwnd={} tid={} getmsg={} wndproc={} hookedWindows={}",
                        static_cast<void*>(hwnd), tid, g_windowMsgHook != nullptr, true,
                        g_origWndProcs.size()));
}

void checkSwapChainSize(void* sc) {
    if (!sc) return;
    auto* swap = static_cast<IDXGISwapChain*>(sc);
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swap->GetDesc(&desc))) return;
    unsigned const w = desc.BufferDesc.Width;
    unsigned const h = desc.BufferDesc.Height;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(g_swapSizesMutex);
        auto& slot = g_swapSizes[sc];
        if (slot.first && slot.second && (slot.first != w || slot.second != h)) changed = true;
        slot = {w, h};
    }
    if (changed) noteSwapChainResize(w, h, "Present size change");
}

long __stdcall hookedPresent(void* sc, unsigned sync, unsigned flags) {
    {
        static std::atomic<int> hits{0};
        int const n = hits.fetch_add(1, std::memory_order_relaxed);
        if (n < 3) shotLog(fmt::format("Present hook fired #{} sc={}", n + 1, sc));
    }
    try {
        checkSwapChainSize(sc);
        handleShotPresent(sc);
    } catch (...) {
    }
    return g_origPresent ? g_origPresent(sc, sync, flags) : 0;
}

long __stdcall hookedPresent1(void* sc, unsigned sync, unsigned flags, void const* params) {
    {
        static std::atomic<int> hits{0};
        int const n = hits.fetch_add(1, std::memory_order_relaxed);
        if (n < 3) shotLog(fmt::format("Present1 hook fired #{} sc={}", n + 1, sc));
    }
    try {
        checkSwapChainSize(sc);
        handleShotPresent(sc);
    } catch (...) {
    }
    return g_origPresent1 ? g_origPresent1(sc, sync, flags, params) : 0;
}

long __stdcall hookedResizeBuffers(
    void* sc, unsigned count, unsigned w, unsigned h, DXGI_FORMAT fmt, unsigned flags
) {
    noteSwapChainResize(w, h, "ResizeBuffers");
    return g_origResizeBuffers ? g_origResizeBuffers(sc, count, w, h, fmt, flags) : -1;
}

long __stdcall hookedResizeTarget(void* sc, void const* desc) {
    noteSwapChainResize(0, 0, "ResizeTarget");
    return g_origResizeTarget ? g_origResizeTarget(sc, desc) : -1;
}

long __stdcall hookedResizeBuffers1(
    void* sc, unsigned count, unsigned w, unsigned h, DXGI_FORMAT fmt, unsigned flags,
    unsigned const* nodeMask, void* const* presentQueue
) {
    noteSwapChainResize(w, h, "ResizeBuffers1");
    return g_origResizeBuffers1 ? g_origResizeBuffers1(sc, count, w, h, fmt, flags, nodeMask, presentQueue) : -1;
}

void captureSwapChain(void* sc, char const* via) {
    if (!sc) return;
    void** vt = *reinterpret_cast<void***>(sc);
    if (!vt) return;
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 4) {
        shotLog(fmt::format("swapchain captured via {}: {} vt={}", via, sc, static_cast<void*>(vt)));
    }
    hookOnce(vt[8], reinterpret_cast<void*>(&hookedPresent), reinterpret_cast<void**>(&g_origPresent),
             "IDXGISwapChain::Present");
    hookOnce(vt[13], reinterpret_cast<void*>(&hookedResizeBuffers), reinterpret_cast<void**>(&g_origResizeBuffers),
             "IDXGISwapChain::ResizeBuffers");
    hookOnce(vt[14], reinterpret_cast<void*>(&hookedResizeTarget), reinterpret_cast<void**>(&g_origResizeTarget),
             "IDXGISwapChain::ResizeTarget");
    // IDXGISwapChain3 vtable: GetCurrentBackBufferIndex=36, ResizeBuffers1=39.
    // MCBE may resize through ResizeBuffers1 rather than ResizeBuffers.
    if (vt[36]) {
        hookOnce(vt[39], reinterpret_cast<void*>(&hookedResizeBuffers1),
                 reinterpret_cast<void**>(&g_origResizeBuffers1), "IDXGISwapChain3::ResizeBuffers1");
    }
    if (vt[22] && vt[22] != vt[8]) {
        hookOnce(vt[22], reinterpret_cast<void*>(&hookedPresent1), reinterpret_cast<void**>(&g_origPresent1),
                 "IDXGISwapChain::Present1");
    }
    installWindowResizeMessageHook(sc);
}

long __stdcall hookedCreateSwapChain(void* factory, void* device, void const* desc, void** ppSC) {
    long hr = g_origCreateSC ? g_origCreateSC(factory, device, desc, ppSC) : -1;
    if (hr >= 0 && ppSC && *ppSC) captureSwapChain(*ppSC, "CreateSwapChain");
    return hr;
}

long __stdcall hookedCreateSwapChainForHwnd(
    void* factory, void* device, void* hwnd, void const* desc, void const* fsDesc, void* restrictOut, void** ppSC
) {
    long hr = g_origCreateSCForHwnd
        ? g_origCreateSCForHwnd(factory, device, hwnd, desc, fsDesc, restrictOut, ppSC)
        : -1;
    if (hr >= 0 && ppSC && *ppSC) captureSwapChain(*ppSC, "CreateSwapChainForHwnd");
    return hr;
}

long __stdcall hookedCreateSwapChainForCoreWindow(
    void* factory, void* device, void* window, void const* desc, void* restrictOut, void** ppSC
) {
    long hr = g_origCreateSCForCoreWindow
        ? g_origCreateSCForCoreWindow(factory, device, window, desc, restrictOut, ppSC)
        : -1;
    if (hr >= 0 && ppSC && *ppSC) captureSwapChain(*ppSC, "CreateSwapChainForCoreWindow");
    return hr;
}

long __stdcall hookedCreateSwapChainForComposition(
    void* factory, void* device, void const* desc, void* restrictOut, void** ppSC
) {
    long hr = g_origCreateSCForComposition
        ? g_origCreateSCForComposition(factory, device, desc, restrictOut, ppSC)
        : -1;
    if (hr >= 0 && ppSC && *ppSC) captureSwapChain(*ppSC, "CreateSwapChainForComposition");
    return hr;
}

void hookFactoryVtable(void* factory, char const* via) {
    if (!factory) return;
    // Upgrade to IDXGIFactory2 so the ForHwnd/ForCoreWindow/ForComposition
    // slots exist (an old IDXGIFactory1 only has CreateSwapChain at vt[10]).
    void*             f2raw = nullptr;
    ComPtr<IUnknown>  f2keep;
    void*             useFactory = factory;
    if (SUCCEEDED(static_cast<IUnknown*>(factory)->QueryInterface(
            __uuidof(IDXGIFactory2), &f2raw)) && f2raw) {
        f2keep.Attach(static_cast<IUnknown*>(f2raw));
        useFactory = f2raw;
    }
    void** vt = *reinterpret_cast<void***>(useFactory);
    if (!vt) return;
    {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
            shotLog(fmt::format(
                "factory vtable via {}: fx={} hasFactory2={} vt={}",
                via, factory, f2raw != nullptr, static_cast<void*>(vt)
            ));
        }
    }
    hookOnce(vt[10], reinterpret_cast<void*>(&hookedCreateSwapChain),
             reinterpret_cast<void**>(&g_origCreateSC), "IDXGIFactory::CreateSwapChain");
    if (f2raw) {
        hookOnce(vt[15], reinterpret_cast<void*>(&hookedCreateSwapChainForHwnd),
                 reinterpret_cast<void**>(&g_origCreateSCForHwnd), "IDXGIFactory2::CreateSwapChainForHwnd");
        hookOnce(vt[16], reinterpret_cast<void*>(&hookedCreateSwapChainForCoreWindow),
                 reinterpret_cast<void**>(&g_origCreateSCForCoreWindow),
                 "IDXGIFactory2::CreateSwapChainForCoreWindow");
        hookOnce(vt[24], reinterpret_cast<void*>(&hookedCreateSwapChainForComposition),
                 reinterpret_cast<void**>(&g_origCreateSCForComposition),
                 "IDXGIFactory2::CreateSwapChainForComposition");
    }
}

// v0.5.3-v1: calling CreateDXGIFactory2 ourselves returned DXGI_ERROR_INVALID_CALL
// (0x887a0001) in the MCBE process, so the old "make a throwaway factory and
// patch its vtable" approach never installed anything.  Instead hook the dxgi
// factory-creation exports: the game's own factory is captured as it is made,
// and its vtable (same code addresses as any other factory) is patched.
using CreateFactoryFn  = long(__stdcall*)(void const*, void**);
CreateFactoryFn  g_origCreateFactory  = nullptr;
CreateFactoryFn  g_origCreateFactory1 = nullptr;
CreateFactory2Fn g_origCreateFactory2 = nullptr;

long __stdcall hookedCreateDXGIFactory(void const* iid, void** ppF) {
    long hr = g_origCreateFactory ? g_origCreateFactory(iid, ppF) : -1;
    if (hr >= 0 && ppF && *ppF) hookFactoryVtable(*ppF, "CreateDXGIFactory");
    return hr;
}

long __stdcall hookedCreateDXGIFactory1(void const* iid, void** ppF) {
    long hr = g_origCreateFactory1 ? g_origCreateFactory1(iid, ppF) : -1;
    if (hr >= 0 && ppF && *ppF) hookFactoryVtable(*ppF, "CreateDXGIFactory1");
    return hr;
}

long __stdcall hookedCreateDXGIFactory2(UINT flags, void const* iid, void** ppF) {
    long hr = g_origCreateFactory2 ? g_origCreateFactory2(flags, iid, ppF) : -1;
    if (hr >= 0 && ppF && *ppF) hookFactoryVtable(*ppF, "CreateDXGIFactory2");
    return hr;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
int shotPhase() { return g_phase.load(std::memory_order_acquire); }

float shotBackdropLevel() {
    int const phase = g_phase.load(std::memory_order_acquire);
    if (phase == 2) return 1.0f;
    if (phase == 3) {
        unsigned long long const elapsed = nowMsShot() - g_phaseEnterMs.load(std::memory_order_relaxed);
        float const p = std::clamp(static_cast<float>(elapsed) / static_cast<float>(kFadeOutMs), 0.0f, 1.0f);
        float const eased = p * p * (3.0f - 2.0f * p); // smoothstep: 0 -> 1
        return 1.0f - eased;                           // white -> black
    }
    return 0.0f; // phase 0 / 1: normal black backdrop
}

void shotTrace(std::string const& msg) { shotLog(msg); }

bool shotActive() { return g_phase.load(std::memory_order_acquire) != 0; }

bool shotSupersample() { return g_shotSupersample.load(std::memory_order_acquire); }

void setShotSupersample(bool on) {
    bool const prev = g_shotSupersample.exchange(on, std::memory_order_acq_rel);
    if (prev != on) {
        shotLog(fmt::format("supersample switch: {}", on ? "on (16x RGSS)" : "off (single sample)"));
    }
}

int shotTileGrid() { return kShotTileGrid; }

ShotRenderState shotRenderState() {
    int const p = g_phase.load(std::memory_order_acquire);
    if (p != 1 && p != 2) return {-1, 0.0f, 0.0f};
    int const n = shotSubSampleCount();
    int const i = g_activeSample.load(std::memory_order_acquire);
    if (i < 0 || i >= kShotTileCount * n) return {-1, 0.0f, 0.0f};
    int const sub = i % n;
    // n == 1: no sub-pixel jitter, plain two-frame difference matting.
    return {i / n, n == 1 ? 0.0f : kShotRgss[sub][0], n == 1 ? 0.0f : kShotRgss[sub][1]};
}

bool shotResizeActive() {
    return nowMsShot() < g_resizeCooldownUntilMs.load(std::memory_order_acquire);
}

void uninstallShotCaptureHooks() {
    {
        std::lock_guard<std::mutex> lock(g_wndProcMutex);
        for (auto const& kv : g_origWndProcs) {
            if (kv.first && kv.second) {
                ::SetWindowLongPtrW(kv.first, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(kv.second));
            }
        }
        g_origWndProcs.clear();
    }
    if (g_windowMsgHook) {
        ::UnhookWindowsHookEx(g_windowMsgHook);
        g_windowMsgHook = nullptr;
    }
    g_windowMsgHookInstalled = false;
    g_windowMsgHookTid       = 0;
}

void requestShot() {
    int expected = 0;
    if (!g_phase.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) return;
    unsigned long long const t = nowMsShot();
    g_startMs.store(t, std::memory_order_relaxed);
    g_phaseEnterMs.store(t, std::memory_order_release);
    g_phaseEnterSeq.store(g_frameSeq.load(std::memory_order_acquire), std::memory_order_release);
    g_lastCapturedSeq.store(0, std::memory_order_relaxed);
    g_userCancel.store(false, std::memory_order_release);
    // Latch the sample count for this shot so toggling the rule mid-capture
    // cannot desync black/white pairs or overrun the kShotRgss table.
    g_shotSubSamples.store(shotSupersample() ? kShotMaxSubSamples : 1, std::memory_order_release);
    clearShotAccums();
    shotLog(fmt::format(
        "requested (F9): {}x{} tiles x {} RGSS = {}x {} on black/white backdrops, then fading back to black",
        kShotTileGrid, kShotTileGrid, shotSubSampleCount(), shotTotalSamples(),
        shotSupersample() ? "supersampling" : "single-sample matting"
    ));
}

void requestCancelShot() {
    int const p = g_phase.load(std::memory_order_acquire);
    if (p == 1 || p == 2) {
        g_userCancel.store(true, std::memory_order_release);
        shotLog(fmt::format("cancel requested (F9 during phase {})", p));
    } else if (p == 3) {
        shotLog("cancel ignored: capture already solved, saving");
    }
}

void noteShotFrameRendered(int phase) {
    g_frameBackdropPhase.store(phase, std::memory_order_relaxed);
    g_frameSeq.fetch_add(1, std::memory_order_release);
}

void cancelShot(char const* reason) {
    int const p = g_phase.exchange(0, std::memory_order_acq_rel);
    if (p != 0) {
        clearShotAccums();
        shotLog(fmt::format("cancelled (phase {}): {}", p, reason ? reason : ""));
    }
}

void tickShot() {
    bool const userCancel = g_userCancel.exchange(false, std::memory_order_acq_rel);
    int const phase = g_phase.load(std::memory_order_acquire);
    if (phase == 0) return;
    if (userCancel && (phase == 1 || phase == 2)) {
        cancelShot("user cancel (F9)");
        return;
    }
    unsigned long long const now = nowMsShot();
    if (phase == 3) {
        if (now - g_phaseEnterMs.load(std::memory_order_relaxed) >= kFadeOutMs) {
            int expected = 3;
            if (g_phase.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) {
                shotLog("fade-out complete, back to normal black backdrop");
            }
        }
        return;
    }
    if (now - g_startMs.load(std::memory_order_relaxed) > kShotTimeoutMs) {
        int const p = g_phase.exchange(0, std::memory_order_acq_rel);
        if (p != 0) {
            clearShotAccums();
            shotLog(fmt::format("cancelled (phase {}): timeout", p));
        }
    }
}

void installShotCaptureHooks() {
    static std::atomic<bool> installed{false};
    if (installed.exchange(true)) return;

    HMODULE dxgi = ::GetModuleHandleA("dxgi.dll");
    if (!dxgi) dxgi = ::LoadLibraryA("dxgi.dll");
    if (!dxgi) {
        shotLog("install failed: dxgi.dll not available");
        return;
    }
    // v0.5.3-v1: calling CreateDXGIFactory2 ourselves returned DXGI_ERROR_INVALID_CALL
    // (0x887a0001) in this process, so the old throwaway-factory vtable patch
    // installed nothing.  Hook the factory-creation exports instead: whenever
    // the game creates a DXGI factory we patch its swapchain-creation slots.
    // noteD3D12Device adds a second path via IDXGIDevice::GetAdapter()->GetParent().
    int rc0 = -1, rc1 = -1, rc2 = -1;
    if (auto p = ::GetProcAddress(dxgi, "CreateDXGIFactory")) {
        rc0 = ::ll::memory::hook(
            reinterpret_cast<::ll::memory::FuncPtr>(p),
            reinterpret_cast<::ll::memory::FuncPtr>(&hookedCreateDXGIFactory),
            reinterpret_cast<::ll::memory::FuncPtr*>(&g_origCreateFactory),
            ::ll::memory::HookPriority::Normal, false
        );
    }
    if (auto p = ::GetProcAddress(dxgi, "CreateDXGIFactory1")) {
        rc1 = ::ll::memory::hook(
            reinterpret_cast<::ll::memory::FuncPtr>(p),
            reinterpret_cast<::ll::memory::FuncPtr>(&hookedCreateDXGIFactory1),
            reinterpret_cast<::ll::memory::FuncPtr*>(&g_origCreateFactory1),
            ::ll::memory::HookPriority::Normal, false
        );
    }
    if (auto p = ::GetProcAddress(dxgi, "CreateDXGIFactory2")) {
        rc2 = ::ll::memory::hook(
            reinterpret_cast<::ll::memory::FuncPtr>(p),
            reinterpret_cast<::ll::memory::FuncPtr>(&hookedCreateDXGIFactory2),
            reinterpret_cast<::ll::memory::FuncPtr*>(&g_origCreateFactory2),
            ::ll::memory::HookPriority::Normal, false
        );
    }
    if (rc0 != 0 && rc1 != 0 && rc2 != 0) {
        shotLog(fmt::format(
            "install failed: dxgi factory export hooks rc={},{},{}", rc0, rc1, rc2
        ));
        return;
    }
    shotLog(fmt::format(
        "dxgi factory export hooks installed: CreateDXGIFactory rc={} CreateDXGIFactory1 rc={} CreateDXGIFactory2 rc={}",
        rc0, rc1, rc2
    ));
}

void noteD3D12Device(void* device) {
    if (!device) return;
    auto* unk = static_cast<IUnknown*>(device);
    unk->AddRef();
    void* expected = nullptr;
    if (!g_device.compare_exchange_strong(expected, device, std::memory_order_acq_rel)) {
        unk->Release();
        return;
    }
    shotLog(fmt::format("d3d12 device captured: {}", device));
    // Secondary swapchain-hook path: the adapter's parent factory is the same
    // dxgi implementation (same vtable function addresses), so patching it
    // captures the game's CreateSwapChain* calls even if the factory was made
    // before our export hooks went in.
    try {
        ComPtr<IDXGIDevice> dxgiDev;
        HRESULT const hrDev = unk->QueryInterface(IID_PPV_ARGS(&dxgiDev));
        if (SUCCEEDED(hrDev) && dxgiDev) {
            ComPtr<IDXGIAdapter> adapter;
            HRESULT const hrAd = dxgiDev->GetAdapter(&adapter);
            if (SUCCEEDED(hrAd) && adapter) {
                ComPtr<IDXGIFactory2> factory;
                HRESULT const hrPar = adapter->GetParent(IID_PPV_ARGS(&factory));
                if (SUCCEEDED(hrPar) && factory) {
                    hookFactoryVtable(factory.Get(), "device adapter parent");
                } else {
                    shotLog(fmt::format(
                        "factory via device adapter failed: GetParent hr=0x{:08x}", static_cast<unsigned>(hrPar)
                    ));
                }
            } else {
                shotLog(fmt::format(
                    "factory via device adapter failed: GetAdapter hr=0x{:08x}", static_cast<unsigned>(hrAd)
                ));
            }
        } else {
            shotLog(fmt::format(
                "factory via device adapter failed: QI IDXGIDevice hr=0x{:08x}", static_cast<unsigned>(hrDev)
            ));
        }
    } catch (...) {
        shotLog("factory via device adapter threw");
    }
}

void noteD3D12CommandQueue(void* queue, int type) {
    if (!queue) return;
    // D3D12_COMMAND_LIST_TYPE_DIRECT == 0 is the graphics/present queue.
    if (type != 0) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 4) shotLog(fmt::format("ignoring non-direct command queue type={}", type));
        return;
    }
    static std::atomic<int> loggedDirect{0};
    if (!isDirectQueue(queue)) {
        int const idx = g_directQueueCount.load(std::memory_order_relaxed);
        if (idx < kMaxDirectQueues) {
            static_cast<IUnknown*>(queue)->AddRef();
            g_directQueueSlots[idx].store(queue, std::memory_order_release);
            g_directQueueCount.store(idx + 1, std::memory_order_release);
        }
        if (loggedDirect.fetch_add(1) < 8) {
            shotLog(fmt::format("direct queue #{} created: {}", idx + 1, queue));
        }
    }
    void* expected = nullptr;
    if (!g_queue.compare_exchange_strong(expected, queue, std::memory_order_acq_rel)) {
        return;
    }
    shotLog(fmt::format("d3d12 direct queue captured: {}", queue));
}

void noteExecuteCommandLists(void* queue) {
    g_execHookHits.fetch_add(1, std::memory_order_relaxed);
    // v0.5.3-v3: remember the DIRECT queue that most recently executed command
    // lists; at Present time that is the queue rendering/presenting the frame,
    // so the readback copy must be submitted there to be ordered after the
    // frame's render commands.
    if (!isDirectQueue(queue)) return;
    void* prev = g_lastExecDirect.exchange(queue, std::memory_order_acq_rel);
    if (prev != queue) {
        static std::atomic<int> loggedExec{0};
        if (loggedExec.fetch_add(1) < 8) {
            shotLog(fmt::format("exec on direct queue: {} (prev={})", queue, prev));
        }
    }
}

// v0.5.3-v19.4.37: read a small slice of a GPU vertex buffer into CPU memory
// via D3D12 CopyBufferRegion -> READBACK heap -> Map.  The CopyBufferRegion
// source address is a D3D12_GPU_VIRTUAL_ADDRESS, so any GPU buffer VA can be
// copied without knowing the resource; the temp command list is executed on
// the same DIRECT queue the game uses (g_lastExecDirect / g_queue).
bool readBackGpuBytes(unsigned long long destVA, unsigned maxSrcSize, unsigned len,
                      void* out, unsigned long long* outVa, unsigned* outSize) {
    (void)destVA; (void)maxSrcSize; (void)len; (void)out; (void)outVa; (void)outSize;
    // D3D12 CopyBufferRegion needs a real ID3D12Resource for the source, so an
    // arbitrary GPU VA cannot be read back this way.  The 6164 VB probe found
    // the VA is not CPU-mapped either (VirtualQuery: PAGE_NOACCESS), so the
    // vertex colour cannot be read from the GPU buffer without the resource.
    return false;
}

} // namespace structfix::max_preview
