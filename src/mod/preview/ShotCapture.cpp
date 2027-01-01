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
std::atomic<unsigned long long> g_frameSeq{0};           // bumped for every drawn shot-backdrop frame
std::atomic<int>                g_frameBackdropPhase{0}; // backdrop phase of the newest drawn frame
std::atomic<unsigned long long> g_startMs{0};
std::atomic<unsigned long long> g_phaseEnterMs{0};       // v0.5.3-v5: when the current backdrop phase began
std::atomic<unsigned long long> g_phaseEnterSeq{0};      // v0.5.3-v8: frameSeq at phase entry
std::atomic<unsigned long long> g_lastCapturedSeq{0};

// v0.5.3-v8: the hold is a *minimum* settle gate, not a fixed wait.  We require
// both a short wall-clock floor and several drawn F10 frames of this backdrop
// so the D3D12 flip-model pipeline (3 backbuffers, 1-2 frames in flight) cannot
// hand us the previous phase.  The corner-pixel check + retry below guarantees
// correctness even if settle takes longer, so the normal hold can be much
// shorter than the old conservative 300 ms.
constexpr unsigned long long kBlackHoldMs        = 120;
constexpr unsigned long long kWhiteHoldMs        = 80;
constexpr unsigned long long kBlackSettleFrames  = 6;
constexpr unsigned long long kWhiteSettleFrames  = 4; // pipeline already warm from black phase
constexpr unsigned long long kFadeOutMs          = 420; // pure white 80ms + fade 420ms = 0.5s
constexpr unsigned long long kPhaseRetryMs       = 1800;
constexpr unsigned long long kShotTimeoutMs      = 8000;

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

// v0.5.3-v4 diagnostics: cheap sampled FNV hash to compare the two raw frames.
unsigned long long frameHash(RawFrame const& f) {
    unsigned long long h = 1469598103934665603ull;
    for (size_t i = 0; i < f.bytes.size(); i += 61u) {
        h ^= f.bytes[i];
        h *= 1099511628211ull;
    }
    return h;
}
RawFrame g_blackRaw; // phase 1 frame waiting for the phase 2 frame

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
void decodeRaw(RawFrame const& f, std::vector<float>& outRgb) {
    int const         w   = f.w;
    int const         h   = f.h;
    DXGI_FORMAT const fmt = f.fmt;
    outRgb.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u, 0.0f);
    float*         dstF  = outRgb.data();
    uint8_t const* bytes = f.bytes.data();
    bool const     linearize = srgbFormat(fmt);
    float srgbLut[256];
    if (linearize) {
        for (int i = 0; i < 256; ++i) srgbLut[i] = srgbToLinear(static_cast<float>(i) / 255.0f);
    }
    for (int y = 0; y < h; ++y) {
        uint8_t const* row  = bytes + static_cast<size_t>(y) * static_cast<size_t>(f.rowPitch);
        float*         orow = dstF + static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
        switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            for (int x = 0; x < w; ++x) {
                uint8_t const r = row[x * 4 + 0], g = row[x * 4 + 1], b = row[x * 4 + 2];
                if (linearize) {
                    orow[x * 3 + 0] = srgbLut[r];
                    orow[x * 3 + 1] = srgbLut[g];
                    orow[x * 3 + 2] = srgbLut[b];
                } else {
                    orow[x * 3 + 0] = static_cast<float>(r) / 255.0f;
                    orow[x * 3 + 1] = static_cast<float>(g) / 255.0f;
                    orow[x * 3 + 2] = static_cast<float>(b) / 255.0f;
                }
            }
            break;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            for (int x = 0; x < w; ++x) {
                uint8_t const b = row[x * 4 + 0], g = row[x * 4 + 1], r = row[x * 4 + 2];
                if (linearize) {
                    orow[x * 3 + 0] = srgbLut[r];
                    orow[x * 3 + 1] = srgbLut[g];
                    orow[x * 3 + 2] = srgbLut[b];
                } else {
                    orow[x * 3 + 0] = static_cast<float>(r) / 255.0f;
                    orow[x * 3 + 1] = static_cast<float>(g) / 255.0f;
                    orow[x * 3 + 2] = static_cast<float>(b) / 255.0f;
                }
            }
            break;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            for (int x = 0; x < w; ++x) {
                uint32_t v = 0;
                std::memcpy(&v, row + x * 4, 4);
                orow[x * 3 + 0] = static_cast<float>(v & 0x3FFu) / 1023.0f;
                orow[x * 3 + 1] = static_cast<float>((v >> 10) & 0x3FFu) / 1023.0f;
                orow[x * 3 + 2] = static_cast<float>((v >> 20) & 0x3FFu) / 1023.0f;
            }
            break;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            for (int x = 0; x < w; ++x) {
                uint16_t hv[4] = {};
                std::memcpy(hv, row + x * 8, 8);
                orow[x * 3 + 0] = halfToFloat(hv[0]);
                orow[x * 3 + 1] = halfToFloat(hv[1]);
                orow[x * 3 + 2] = halfToFloat(hv[2]);
            }
            break;
        case DXGI_FORMAT_R16G16B16A16_UNORM:
            for (int x = 0; x < w; ++x) {
                uint16_t hv[4] = {};
                std::memcpy(hv, row + x * 8, 8);
                orow[x * 3 + 0] = static_cast<float>(hv[0]) / 65535.0f;
                orow[x * 3 + 1] = static_cast<float>(hv[1]) / 65535.0f;
                orow[x * 3 + 2] = static_cast<float>(hv[2]) / 65535.0f;
            }
            break;
        default:
            break;
        }
    }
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
// Present-side capture (runs on the render thread inside Present)
// ---------------------------------------------------------------------------
// Worker thread: decode both frames, solve straight alpha, write the PNG.
void solveAndSave(RawFrame black, RawFrame white) {
    try {
        std::vector<float> cb, cw;
        decodeRaw(black, cb);
        decodeRaw(white, cw);
        int const             w          = white.w;
        int const             h          = white.h;
        DXGI_FORMAT const     fmt        = white.fmt;
        bool const            encodeSrgb = outputNeedsSrgbEncode(fmt);
        size_t const          pixels     = static_cast<size_t>(w) * static_cast<size_t>(h);
        std::vector<uint8_t>  rgba(pixels * 4u, 0);
        unsigned long long    covered = 0;
        unsigned long long    diffPix = 0;
        float const*          cbPtr   = cb.data();
        float const*          cwPtr   = cw.data();
        for (size_t i = 0; i < pixels; ++i) {
            float const br = cbPtr[i * 3 + 0], bg = cbPtr[i * 3 + 1], bb = cbPtr[i * 3 + 2];
            float const wr = cwPtr[i * 3 + 0], wg = cwPtr[i * 3 + 1], wb = cwPtr[i * 3 + 2];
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

        // v0.5.3-v5 alpha probe: inspect the raw backbuffer alpha channel of
        // both frames (for 8-bit RGBA/BGRA formats).  If the model region
        // already carries alpha < 255 while the backdrop is 255, the UI PSO
        // writes alpha and a single-frame transparent clear (plan B) works.
        if (black.fmt == DXGI_FORMAT_B8G8R8A8_UNORM || black.fmt == DXGI_FORMAT_R8G8B8A8_UNORM
            || white.fmt == DXGI_FORMAT_B8G8R8A8_UNORM || white.fmt == DXGI_FORMAT_R8G8B8A8_UNORM) {
            auto alphaProbe = [](RawFrame const& f) -> std::string {
                if (f.bytes.size() < 4u || f.rowPitch == 0) return "empty";
                unsigned long long nonOpaque = 0, sampled = 0, minA = 255, maxA = 0;
                for (size_t y = 0; y < static_cast<size_t>(f.h); y += 17u) {
                    uint8_t const* row = f.bytes.data() + y * static_cast<size_t>(f.rowPitch);
                    for (size_t x = 0; x < static_cast<size_t>(f.w); x += 17u) {
                        uint8_t const a = row[x * 4u + 3u];
                        ++sampled;
                        if (a < 255) ++nonOpaque;
                        minA = (std::min)(static_cast<unsigned long long>(a), minA);
                        maxA = (std::max)(static_cast<unsigned long long>(a), maxA);
                    }
                }
                return fmt::format("min={} max={} nonOpaque={}/{}", minA, maxA, nonOpaque, sampled);
            };
            shotLog(fmt::format("alpha probe black: {}; white: {}", alphaProbe(black), alphaProbe(white)));
        }

        std::string outPath;
        std::string saveErr;
        bool        saved = false;
        try {
            saved = saveShotPng(w, h, rgba, outPath, saveErr);
        } catch (std::exception const& e) {
            saveErr = e.what();
        } catch (...) {
            saveErr = "unknown exception";
        }
        if (!saved) {
            shotLog(fmt::format("failed: save png: {}", saveErr));
            return;
        }
        shotLog(fmt::format(
            "saved: {} ({}x{} fmt={}, coverage {:.1f}%, diffPix={} of {})",
            outPath, w, h, static_cast<int>(fmt),
            pixels ? 100.0 * static_cast<double>(covered) / static_cast<double>(pixels) : 0.0,
            diffPix, pixels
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
    size_t const off = static_cast<size_t>(8) * f.rowPitch + static_cast<size_t>(8) * 4u;
    if (off + 4u > f.bytes.size()) return false;
    uint8_t const* p = f.bytes.data() + off;
    int const brightest = (std::max)(static_cast<int>(p[0]),
                           (std::max)(static_cast<int>(p[1]), static_cast<int>(p[2])));
    int const darkest   = (std::min)(static_cast<int>(p[0]),
                           (std::min)(static_cast<int>(p[1]), static_cast<int>(p[2])));
    return phase == 1 ? brightest <= 12 : darkest >= 240;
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
    // Wait for the backdrop to settle: several full frames with this phase
    // plus a short wall-clock floor before probing.  This removes 1-2 frame
    // pipeline lag without a conservative fixed 300 ms wait.
    if (elapsed < holdMs || settleFrames < needFrames) return;
    unsigned long long const seq = g_frameSeq.load(std::memory_order_acquire);
    if (seq == g_lastCapturedSeq.load(std::memory_order_relaxed)) return; // this frame already probed
    int const bph = g_frameBackdropPhase.load(std::memory_order_acquire);
    if (bph != phase) return; // newest frame was not drawn with our backdrop yet
    if (nowMs - g_startMs.load(std::memory_order_relaxed) > kShotTimeoutMs) {
        g_phase.store(0, std::memory_order_release);
        g_blackRaw = RawFrame{};
        shotLog(fmt::format("failed: timeout (phase {})", phase));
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
        g_blackRaw = RawFrame{};
        shotLog(fmt::format("failed: readback (phase {}): {}", phase, err));
        return;
    }
    if (g_phase.load(std::memory_order_acquire) != phase) {
        shotLog("aborted: shot was cancelled during readback");
        return;
    }

    bool const good = cornerMatches(frame, phase);
    shotLog(fmt::format(
        "phase {} probe (after {}ms, {} frames): {}x{} fmt={} bb={} qi3={} hash={:016x} corner=({}) {}",
        phase, elapsed, settleFrames, frame.w, frame.h, static_cast<int>(frame.fmt), frame.bbIndex, frame.qi3Ok,
        frameHash(frame), cornerSample(frame), good ? "OK" : "MISMATCH, retrying"
    ));
    if (!good) {
        if (elapsed < holdMs + kPhaseRetryMs) return; // keep holding this backdrop
        g_phase.store(0, std::memory_order_release);
        g_blackRaw = RawFrame{};
        shotLog(fmt::format("failed: phase {} backdrop never appeared (corner=({}))", phase, cornerSample(frame)));
        return;
    }

    if (phase == 1) {
        shotLog(fmt::format(
            "frame 1/2 (black backdrop) ok: {}x{} fmt={} rowPitch={} corner=({}); holding white ~{}ms as feedback",
            frame.w, frame.h, static_cast<int>(frame.fmt), frame.rowPitch, cornerSample(frame), kWhiteHoldMs
        ));
        g_blackRaw      = std::move(frame);
        g_phaseEnterMs.store(nowMsShot(), std::memory_order_release);
        g_phaseEnterSeq.store(g_frameSeq.load(std::memory_order_acquire), std::memory_order_release);
        g_lastCapturedSeq.store(0, std::memory_order_relaxed);
        g_phase.store(2, std::memory_order_release);
        return;
    }

    // phase == 2 (white backdrop)
    RawFrame black = std::move(g_blackRaw);
    g_blackRaw     = RawFrame{};
    if (frame.w != black.w || frame.h != black.h || frame.fmt != black.fmt
        || frame.bytes.size() != black.bytes.size()) {
        g_phase.store(0, std::memory_order_release);
        shotLog(fmt::format(
            "failed: black/white frames mismatch ({}x{} fmt={} vs {}x{} fmt={})",
            black.w, black.h, static_cast<int>(black.fmt), frame.w, frame.h, static_cast<int>(frame.fmt)
        ));
        return;
    }
    // v0.5.3-v6: enter the smooth white->black fade-out phase; PNG solving and
    // WIC encoding run on a worker thread so the render thread stays smooth.
    g_phaseEnterMs.store(nowMsShot(), std::memory_order_release);
    g_phase.store(3, std::memory_order_release);
    shotLog(fmt::format(
        "frame 2/2 (white backdrop) ok: {}x{} fmt={} corner=({}); fading back to black over {}ms, solving+saving on worker thread",
        frame.w, frame.h, static_cast<int>(frame.fmt), cornerSample(frame), kFadeOutMs
    ));
    // v0.5.3-v2: decode + matting + WIC PNG write (~160 ms) must NOT run on the
    // render thread: blocking Present that long made the UI heartbeat miss the
    // editor-gone debounce and close F10 (the "F9 exits the preview" bug).
    std::thread([black = std::move(black), frame = std::move(frame)]() mutable {
        solveAndSave(std::move(black), std::move(frame));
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
    shotLog("requested (F9): holding black/white backdrops, then fading back to black");
}

void noteShotFrameRendered(int phase) {
    g_frameBackdropPhase.store(phase, std::memory_order_relaxed);
    g_frameSeq.fetch_add(1, std::memory_order_release);
}

void cancelShot(char const* reason) {
    int const p = g_phase.exchange(0, std::memory_order_acq_rel);
    if (p != 0) shotLog(fmt::format("cancelled (phase {}): {}", p, reason ? reason : ""));
}

void tickShot() {
    int const phase = g_phase.load(std::memory_order_acquire);
    if (phase == 0) return;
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
        if (p != 0) shotLog(fmt::format("cancelled (phase {}): timeout", p));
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
