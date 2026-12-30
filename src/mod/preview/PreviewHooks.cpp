// D3D12 twin-PSO / entity-VS patch pipeline for the structfix preview:
//  - installs the D3D12 device / command-queue / command-list hooks,
//  - patches the Entity VS inside CreateGraphicsPipelineState: DXIL blobs get
//    our own HLSL-compiled VS (identical cbuffer / signature / position / UV /
//    fog), non-DXIL blobs get the classic in-place SM4/SM5 bit patch,
//  - swaps the patched ("twin") PSO in SetPipelineState only while the preview
//    is active (g_open == F10 full-screen, g_inPreviewPass == window pass).
//
// ===========================================================================
// WHY TWO TWIN SETS (v33)
// ===========================================================================
// The entity VS lighting is `shade = 0.45 - 0.1*N.x^2 + 0.1*N.z^2
// + 0.35*OverlayColor.w + 0.275*(1 + dot(N, L))`.  N is the normal transformed
// by u_model (camera-aligned orthographic preview matrix, which also carries
// each block entity's facing rotation).  Two preview modes need two different
// L sources:
//
//   F10 full-screen -> ORIGINAL v20 route: the CPU writes the structure +Y
//     axis into TILE_LIGHT_COLOR.rgb and w = -1 (see
//     MaxPreview.cpp writeF10TileLightW), and the F10 twin VS
//     (g_f10EntityVS*) reads rgb directly as L.  This reproduces the original
//     F10 look: lighting fixed to the preview structure's world top.
//
//   window / afterui -> TILE_LIGHT_COLOR.rgb MUST stay the engine's original
//     tile-light colour.  Why: every draw that still goes through an
//     UNPATCHED twin-less PSO (vanilla Entity VS) computes
//       OUT_SHADE = vertexColor * vertexColor2 * shade * TILE_LIGHT_COLOR.rgb
//     so writing a direction vector (0,-0.87,0.50) into rgb multiplies every
//     such model by ~(0, 0, 0.5): red/green vanish, the entity turns a dark
//     blue silhouette -- the "blue-black cast" first seen in the small window.
//     The window twin VS (g_customEntityVS*) therefore derives L itself from
//     u_model (column 1 divided by the row-norm scales), leaving rgb untouched.
//
// Each entity PSO (VS byte length 7820 = skinned, 6756 = not) gets TWO twins
// cloned from the same desc; doSetPipelineState picks the table by g_open.
// ===========================================================================
// All state is file-local; the only entry points are the four functions
// declared in PreviewHooks.h.

#include "mod/preview/PreviewHooks.h"
#include "mod/preview/ShotCapture.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>

#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"

#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/common/Brightness.h"
#include "mc/client/renderer/game/ItemInHandRenderer.h"
#include "mc/client/renderer/game/LevelRenderer.h"

#include "mod/custom_entity_vs_bytes.h"

namespace structfix::max_preview {

// Shared with MaxPreview.cpp (named-namespace definitions there).
extern std::atomic<bool> g_open;
extern std::atomic<bool> g_inPreviewPass;
// F10 block-entity lighting (v19.4.1~25): the BE renderer's Entity PSOs are
// looked up in the WIN table (g_patchedPSO, vanilla N.y*w term) instead of the
// F10-xyz table (g_patchedPSOF10, dot(N, TileLightColor.xyz)).  The F10-xyz
// twin reads rgb as the light direction; only the F10 table has the
// "light from the preview world's top" behaviour.  See the SUMMARY block in
// MaxPreview.cpp (g_beLightMode) before touching the table switch below.
// v0.5.3-v19.4.16: "F10 block-entity pass is drawing" is read through the
// out-of-line accessor f10BePassActive() (PreviewHooks.h).  v19.4.13-15 used
// an extern std::atomic<bool> and always read false on this side.
// The structure-editor ScreenView (set/cleared by MaxPreview.cpp).  Its
// getScreenName() is used by WorldRenderSkipHook to tell the editor screen
// apart from the in-game (play) screen while F10 is open.
extern ::ScreenView* g_currentScreenView;
void logLine(std::string const& text);

namespace {
// 1.26.60 Entity VS (SM4 SHDR / SM5 SHEX) has two independent model matrices:
//   cb0[18..21] * (Bones * POSITION) -> SV_POSITION   (dw87..dw115)
//   cb0[2..5]   * (Bones * NORMAL)   -> N             (dw224..dw252)
//   r0.w = dot(r0, r0); r0.w = rsq(r0.w); r0.xyz *= r0.wwww  (normalize)
//   r0.y = r0.y * cb0[56].w + 1.0
//   shade = 0.45 - 0.1*N.x^2 + 0.1*N.z^2 + 0.35*cb0[1].w
//         + 0.275*(1 + N.y*cb0[56].w)
// In F10 the world stack carries the camera-aligned `model`, so N.y is
// SCREEN-down. Replacing the 4 normal-matrix instructions (38 dwords) with
// 38 single-dword NOPs (0x0000003A, same byte length) leaves N in MODEL-local
// space: light is fixed above the model's head instead of the screen. We also
// set the SM4 negate bit on cb0[56].w so the existing F10 w=-1 write produces
// +1 inside the patched shader, keeping unpatched VS variants consistent.
bool patchEntityVertexShader(void const* bytecode, unsigned int length, std::vector<unsigned char>& out) {
    if (!bytecode || length < 0x400) return false;
    auto const*  w  = reinterpret_cast<uint32_t const*>(bytecode);
    unsigned int dw = length / 4;
    int          nopAt = -1, negAt = -1;

    constexpr uint32_t kCbOperand = 0x00208e46;
    for (unsigned int i = 0; i + 38 <= dw; ++i) {
        // SM4 SHDR encodes 6-dword Mul as 0x08000038; SM5 SHEX uses 0x8000038.
        if (w[i] != 0x08000038 && w[i] != 0x8000038) continue; // Mul r1, r0.yyyy, cb0[3]
        if ((w[i + 8] & 0x7FF) != 50 || (w[i + 18] & 0x7FF) != 50 || (w[i + 28] & 0x7FF) != 50)
            continue;                                      // Mad x3
        int cb[4] = {-1, -1, -1, -1};
        for (int k = 0; k < 38; ++k)
            if (w[i + k] == kCbOperand && k + 1 < 38) {
                int const idx = (w[i + k + 1] == 0 && k + 2 < 38) ? static_cast<int>(w[i + k + 2])
                                                                  : static_cast<int>(w[i + k + 1]);
                for (int s = 0; s < 4; ++s)
                    if (cb[s] < 0) { cb[s] = idx; break; }
            }
        if (cb[0] == 3 && cb[1] == 2 && cb[2] == 4 && cb[3] == 5) { nopAt = static_cast<int>(i); break; }
    }
    if (nopAt < 0) return false;

    for (unsigned int i = static_cast<unsigned int>(nopAt) + 38; i + 4 < dw; ++i) {
        // mad r0.y, r0.y, cb0[56].w, IMM(1.0) with cb operand + index dword
        if (w[i] == 0x0020803a && w[i + 1] == 0x00000000 && w[i + 2] == 0x00000038 &&
            w[i + 3] == 0x00004001 && w[i + 4] == 0x3f800000) {
            negAt = static_cast<int>(i);
            break;
        }
    }
    if (negAt < 0) return false;

    out.assign(reinterpret_cast<unsigned char const*>(bytecode),
               reinterpret_cast<unsigned char const*>(bytecode) + length);
    auto* dst = reinterpret_cast<uint32_t*>(out.data());
    for (int k = 0; k < 38; ++k) dst[nopAt + k] = 0x0000003a; // SM4 Nop (1 dword)
    dst[negAt] = 0x8020803a;                                   // negate cb0[56].w
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 4)
        logLine(fmt::format("shader fix: Entity VS patched len={} nopAt=0x{:x} negAt=0x{:x}",
                            length, nopAt * 4, negAt * 4));
    return true;
}
using D3D12CreateDeviceFn = long(__stdcall*)(void*, int, void const*, void**);
using D3D12CreateCommandQueueFn = long(__stdcall*)(void*, void const*, void const*, void**);
using D3D12ExecuteCommandListsFn = void(__stdcall*)(void*, unsigned, void* const*);
using D3D12CreatePSOFn = long(__stdcall*)(void*, void const*, void const*, void**);
using D3D12SetPipelineStateFn = void(__stdcall*)(void*, void*);
D3D12CreateDeviceFn         g_origD3D12CreateDevice    = nullptr;
D3D12CreateCommandQueueFn   g_origCreateCmdQueue       = nullptr;
D3D12ExecuteCommandListsFn  g_origExecuteCmdLists      = nullptr;
D3D12CreatePSOFn            g_origCreatePSO            = nullptr;
D3D12SetPipelineStateFn     g_origSetPipelineState     = nullptr;
D3D12SetPipelineStateFn     g_origSetPipelineState2    = nullptr;
D3D12SetPipelineStateFn     g_origSetPipelineState3    = nullptr;
D3D12SetPipelineStateFn     g_origSetPipelineState4    = nullptr;
std::unordered_set<void*>   g_hookedListVtables;
std::unordered_set<void*>   g_hookedPsAddrs;
// v0.5.3-v7: ExecuteCommandLists is called concurrently from multiple render
// threads (world / UI / readback), and window resize introduces new command
// list vtables.  Unsynchronised unordered_set inserts plus inline-hook
// installation corrupted the sets / patched hot functions mid-execution ->
// random missing draw layers and UI flicker after resizing.
std::mutex                  g_hookVtableMutex;
std::mutex                  g_d3d12PsoMutex;
std::mutex                  g_psoCodeMutex;
// ---------------------------------------------------------------------------
// v5: lock-free read path for the twin lookup.
//
// The old code took g_d3d12PsoMutex on EVERY SetPipelineState call (ui +
// world + preview threads all contend), mutated g_f10PsoUseCount (an
// unordered_map insert) and did two hash lookups per call.  Now the three
// tables live in ONE immutable snapshot object, published through a
// std::atomic<std::shared_ptr<...>>.  Readers: one atomic load + unordered_map
// find, no mutex, no writes.  Writers (PSO creation in hookedCreatePSO or the
// rare on-demand twin build) still take g_d3d12PsoMutex, copy the snapshot,
// modify their copy and republish it.
// The two PSO->twin maps are kept together so both modes share one snapshot.
// ---------------------------------------------------------------------------
struct PsoVsInfo {
    void const*              vsPtr   = nullptr;
    size_t                   vsLen   = 0;
    void const*              psPtr   = nullptr;   // v0.5.3-v19.4.17: pixel shader blob of this PSO
    size_t                   psLen   = 0;         // v0.5.3-v19.4.17
    bool                     patched = false;
    void*                    device  = nullptr; // v4: for on-demand twin creation
    unsigned char            iid[16] = {};      // v4: interface id of CreatePSO (usually IID_ID3D12PipelineState)
    std::shared_ptr<std::vector<unsigned char>> desc; // v4: 656-byte desc copy (original VS pointer slot)
    // v0.5.3-v19.4.28: original PS bytecode copy + BE-only patched PS twin,
    // used to give block entities a fixed per-face brightness (same table as
    // the block mesh) while entities keep the direction-light twin VS.
    std::shared_ptr<std::vector<unsigned char>> psBytes;
};
struct PsoTables {
    std::unordered_map<void*, void*> g_patchedPSO;    // orig PSO -> window twin (vanilla-style N.y*w light, v8.4)
    std::unordered_map<void*, void*> g_patchedPSOF10; // orig PSO -> F10 twin (TileLightColor.xyz light, v20)
    std::unordered_map<void*, PsoVsInfo> g_psoVsInfo;
};
std::shared_ptr<PsoTables> g_psoTables = std::make_shared<PsoTables>();
std::atomic<std::shared_ptr<PsoTables>> g_psoTablesAtomic{g_psoTables};

// Read-only snapshot accessor (hot path): no lock, no copy.
std::shared_ptr<PsoTables> loadPsoTables() {
    return std::atomic_load_explicit(&g_psoTablesAtomic, std::memory_order_acquire);
}
// Writer-side helper: copy-on-write snapshot under g_d3d12PsoMutex and publish.
// Caller must hold g_d3d12PsoMutex.  Returns the new snapshot (also assigned to
// g_psoTables for the writer's convenience).
std::shared_ptr<PsoTables> mutatePsoTablesLocked() {
    auto next = std::make_shared<PsoTables>(*g_psoTables);
    g_psoTables = next;
    std::atomic_store_explicit(&g_psoTablesAtomic, next, std::memory_order_release);
    return next;
}
constexpr size_t kDescSize = 656;      // D3D12_GRAPHICS_PIPELINE_STATE_DESC on x64
constexpr size_t kCachedPsoOff = 632;  // CachedPSO.Blob offset inside that desc
std::atomic<int> g_d3d12PsoOnDemand{0};
std::vector<std::shared_ptr<std::vector<unsigned char>>> g_patchedBytecodes;
std::atomic<int>            g_d3d12PsoPatched{0};
std::atomic<int>            g_d3d12PsoSwapped{0};
std::atomic<int>            g_d3d12PsoMiss{0};
std::atomic<int>            g_d3d12DeviceCreates{0};
std::atomic<int>            g_d3d12QueueCreates{0};
std::unordered_set<void*>   g_d3d12ListVtables;

} // namespace

int psoSwappedCount() { return g_d3d12PsoSwapped.load(); }
int psoMissCount() { return g_d3d12PsoMiss.load(); }

void dumpPsoUseStats() {
    logLine(fmt::format("d3d12 objects: devices={} queues={} listVtables={} swapped={} miss={} onDemand={}",
                        g_d3d12DeviceCreates.load(), g_d3d12QueueCreates.load(), g_d3d12ListVtables.size(),
                        g_d3d12PsoSwapped.load(), g_d3d12PsoMiss.load(), g_d3d12PsoOnDemand.load()));
}

namespace {
std::atomic<int>            g_d3d12PsoFailLogged{0};
std::atomic<bool>           g_cmdQueueHooked{false};
std::atomic<int>            g_d3d12PsoCalls{0};

bool readableGpuRange(void const* p, size_t len) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(p);
    if (addr < 0x100000000ULL) return false; // exclude low null-page addresses
    MEMORY_BASIC_INFORMATION mbi{};
    size_t    done = 0;
    while (done < len) {
        if (!VirtualQuery(reinterpret_cast<void const*>(addr + done), &mbi, sizeof(mbi))) return false;
        if (mbi.State != MEM_COMMIT || mbi.Protect == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD)) return false;
        size_t const chunk = mbi.BaseAddress ? (reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize - (addr + done)) : len;
        if (chunk == 0) return false;
        done += chunk;
    }
    return true;
}

std::atomic<long long> g_dxilLastMagic{-1};
std::atomic<int>       g_dxilLastHit{0};

// DXBC container header holds a 16-byte proprietary MD5-derived digest at +4.
// D3D12 rejects a hand-edited shader with E_INVALIDARG if this digest is stale,
// so recompute it after flipping the DXIL bits.
static void dxbcMd5Transform(uint32_t state[4], uint32_t const w[16]) {
    static uint32_t const K[64] = {
        0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
        0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
        0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
        0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
        0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
        0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
        0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
        0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u
    };
    static uint8_t const S[64] = {
        7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
        5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
        6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
    };
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t f, g;
        if (i < 16)      { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d;          g = (3 * i + 5) & 15; }
        else             { f = c ^ (b | ~d);       g = (7 * i) & 15; }
        uint32_t const t = a + f + K[i] + w[g];
        unsigned const s = S[i];
        a = d;
        d = c;
        c = b;
        b = b + ((t << s) | (t >> (32 - s)));
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
}

static void recomputeDxbcChecksum(uint8_t* blob, size_t len) {
    if (!blob || len < 32 || std::memcmp(blob, "DXBC", 4) != 0) return;
    uint32_t total = 0;
    std::memcpy(&total, blob + 24, 4);
    size_t const n = std::min(len, static_cast<size_t>(total));
    if (n < 32) return;
    uint8_t const* data = blob + 20;
    size_t const dataLen = n - 20;
    uint32_t const nbits = static_cast<uint32_t>(dataLen * 8);
    uint32_t state[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    size_t const full = dataLen & ~static_cast<size_t>(63);
    for (size_t off = 0; off < full; off += 64) {
        uint32_t w[16];
        for (int k = 0; k < 16; ++k) std::memcpy(&w[k], data + off + 4 * k, 4);
        dxbcMd5Transform(state, w);
    }
    size_t const lastLen = dataLen - full;
    uint8_t const* last = data + full;
    uint8_t block[64] = {};
    uint32_t w[16];
    if (lastLen >= 56) {
        std::memcpy(block, last, lastLen);
        block[lastLen] = 0x80;
        for (int k = 0; k < 16; ++k) std::memcpy(&w[k], block + 4 * k, 4);
        dxbcMd5Transform(state, w);
        std::memset(w, 0, sizeof(w));
        w[0] = nbits;
        w[15] = (nbits >> 2) | 1u;
        dxbcMd5Transform(state, w);
    } else {
        std::memcpy(block, &nbits, 4);
        std::memcpy(block + 4, last, lastLen);
        block[4 + lastLen] = 0x80;
        for (int k = 0; k < 16; ++k) std::memcpy(&w[k], block + 4 * k, 4);
        w[15] = (nbits >> 2) | 1u;
        dxbcMd5Transform(state, w);
    }
    std::memcpy(blob + 4, state, 16);
}

bool patchDxilEntityVS(void const* bytecode, size_t len, std::vector<unsigned char>& out) {
    if (!bytecode || len < 64 || len > 2 * 1024 * 1024) return false;
    auto const* b = reinterpret_cast<uint8_t const*>(bytecode);
    if (std::memcmp(b, "DXBC", 4) != 0) return false;
    // The 4-byte sequence BC C0 DE also occurs inside the STAT chunk as data,
    // so locate the LLVM bitcode magic strictly inside the DXIL chunk listed
    // in the DXBC chunk table (header: size @24, chunkCount @28, offsets @32).
    size_t magic = 0;
    bool found = false;
    uint32_t total = 0, nChunks = 0;
    std::memcpy(&total, b + 24, 4);
    std::memcpy(&nChunks, b + 28, 4);
    if (nChunks <= 32 && total <= len && len >= 32 + 4 * static_cast<size_t>(nChunks)) {
        for (uint32_t k = 0; k < nChunks; ++k) {
            uint32_t off = 0;
            std::memcpy(&off, b + 32 + 4 * k, 4);
            if (off + 8 > len || std::memcmp(b + off, "DXIL", 4) != 0) continue;
            uint32_t clen = 0;
            std::memcpy(&clen, b + off + 4, 4);
            size_t const end = std::min<size_t>(len, static_cast<size_t>(off) + 8 + clen);
            for (size_t i = off + 8; i + 4 <= end; ++i) {
                if (b[i] == 0x42 && b[i + 1] == 0x43 && b[i + 2] == 0xC0 && b[i + 3] == 0xDE) {
                    magic = i; found = true; break;
                }
            }
            break;
        }
    }
    g_dxilLastMagic.store(static_cast<long long>(magic));
    g_dxilLastHit.store(0);
    if (!found) return false;
    size_t const bitLen = (len - magic) * 8;
    uint8_t const* bits = b + magic;

    // The entity VS lights with
    //   shade = 0.45 - 0.1*N.x^2 + 0.1*N.z^2 + 0.35*OverlayColor.w
    //         + 0.275*(1 + N.y*TileLightColor.w)
    // where N is transformed by u_model (our world->screen matrix in the F10
    // overlay), so N.y is the SCREEN-Y normal component: top faces go dark,
    // bottom faces bright, and side faces change with pitch. Erasing the three
    // direction-dependent float32 constants (0.275f, 0.1f, 0.1f) in the DXIL
    // bitstream reduces shade to 0.45 + 0.35*OverlayColor.w: truly view- and
    // matrix-independent flat lighting, with geometry/positions untouched.
    auto vbr6 = [](uint32_t v) {
        std::string s;
        uint32_t    x = v;
        for (;;) {
            uint32_t c = x & 0x1fu;
            x >>= 5;
            if (x) c |= 0x20u;
            for (int k = 0; k < 6; ++k) s.push_back(((c >> k) & 1u) ? '1' : '0');
            if (!x) break;
        }
        return s;
    };
    auto findBits = [](uint8_t const* data, size_t bitLen, std::string const& pat) -> int {
        size_t const m = pat.size();
        if (m == 0 || bitLen < m) return -1;
        for (size_t bo = 0; bo + m <= bitLen; ++bo) {
            bool ok = true;
            for (size_t k = 0; k < m; ++k) {
                size_t const p = bo + k;
                unsigned const v = (data[p / 8] >> (p % 8)) & 1u;
                if (v != static_cast<unsigned>(pat[k] == '1')) { ok = false; break; }
            }
            if (ok) return static_cast<int>(bo);
        }
        return -1;
    };
    auto writeBits = [](uint8_t* data, size_t start, std::string const& pat) {
        for (size_t k = 0; k < pat.size(); ++k) {
            size_t const p = start + k;
            if (pat[k] == '1') data[p / 8] |= static_cast<unsigned char>(1u << (p % 8));
            else               data[p / 8] &= static_cast<unsigned char>(~(1u << (p % 8)));
        }
    };
    // 0x20000000 is the smallest canonical 6-chunk VBR6 float (~1e-19), so
    // replacing a 36-bit constant keeps the bitstream aligned and dxc-valid.
    std::string const kZero    = vbr6(0x20000000u);
    std::string const kConst27 = vbr6(0x3E8CCCCDu); // float 0.275f
    std::string const kConst01 = vbr6(0x3DCCCCCDu); // float 0.1f (shared by both terms)
    std::string const kConst45 = vbr6(0x3EE66666u); // float 0.45f (base brightness)
    std::string const kConst35 = vbr6(0x3EB33333u); // float 0.35f (OverlayColor.w term)
    int const p27 = findBits(bits, bitLen, kConst27);
    int const p01 = findBits(bits, bitLen, kConst01);
    int const p45 = findBits(bits, bitLen, kConst45);
    int const p35 = findBits(bits, bitLen, kConst35);
    if (p27 < 0 || p01 < 0) return false;

    out.assign(b, b + len);
    // findBits returns bit offsets relative to `bits = b + magic`; writeBits
    // expects a bit offset from the start of the buffer, so `magic` must be
    // converted to bits (*8) before adding.
    writeBits(out.data(), magic * 8 + static_cast<size_t>(p27), kZero);
    writeBits(out.data(), magic * 8 + static_cast<size_t>(p01), kZero);
    // Flat-light diagnostic: removing 0.275 and 0.1 leaves
    // shade = 0.45 + 0.35 * OverlayColor.w, completely independent of the
    // screen-aligned normal matrix, while keeping entities visible.
    g_dxilLastHit.store(p45 >= 0 && p35 >= 0 ? 15 : 7);

    // D3D12 validates the DXIL validator hash in the HASH container part on
    // PSO creation; use the documented BYPASS sentinel (16 x 0x01, INF-0004)
    // and recompute the DXBC header checksum at +4.
    uint32_t ccount = 0;
    if (out.size() >= 32 && std::memcmp(out.data(), "DXBC", 4) == 0) {
        std::memcpy(&ccount, out.data() + 28, 4);
        if (ccount <= 32 && out.size() >= 32 + 4 * static_cast<size_t>(ccount)) {
            for (uint32_t k = 0; k < ccount; ++k) {
                uint32_t off = 0;
                std::memcpy(&off, out.data() + 32 + 4 * k, 4);
                if (off + 28 > out.size() || std::memcmp(out.data() + off, "HASH", 4) != 0) continue;
                std::memset(out.data() + off + 12, 0x01, 16);
                break;
            }
        }
    }
    recomputeDxbcChecksum(out.data(), out.size());
    return true;
}

// Dump distinct runtime VS blobs once so the exact DXIL bit patterns can be
// derived from the shaders the engine actually builds PSOs from.
constexpr int                 g_maxVsDumps = 24;
std::atomic<int>              g_vsDumpCount{0};
std::mutex                    g_vsDumpMutex;
std::unordered_set<uint64_t>  g_vsDumpedHashes;

void dumpRuntimeVsOnce(void const* vsPtr, size_t vsLen) {
    if (!vsPtr || vsLen < 64 || vsLen > 1024 * 1024) return;
    if (g_vsDumpCount.load(std::memory_order_relaxed) >= g_maxVsDumps) return;
    if (!readableGpuRange(vsPtr, vsLen)) return;
    auto const* b = static_cast<uint8_t const*>(vsPtr);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < vsLen; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    int no = 0;
    {
        std::lock_guard<std::mutex> lock(g_vsDumpMutex);
        if (!g_vsDumpedHashes.insert(h).second) return;
        no = g_vsDumpCount.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    char base[MAX_PATH];
    ::GetTempPathA(static_cast<DWORD>(sizeof(base)), base);
    char dir[MAX_PATH];
    snprintf(dir, sizeof(dir), "%s.tmp_runtime_vs", base);
    ::CreateDirectoryA(dir, nullptr);
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s/vs_%02d_len%u.bin", dir, no, static_cast<unsigned>(vsLen));
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || !f) return;
    fwrite(b, 1, vsLen, f);
    fclose(f);
    logLine(fmt::format("d3d12 patch: dump VS #{} len={} hash={:016x} magic={} -> {}",
                        no, vsLen, h, g_dxilLastMagic.load(), path));
}

// v0.5.3-v19.4.17: dump distinct runtime PIXEL shader blobs once, same idea as
// dumpRuntimeVsOnce.  BE models (bed/chest/piston arm) do not use a VS that
// reads TileLightColor (v19.4.13-16 analysis), so the lighting must live in
// their PS; this lets us inspect the PS cbuffer fields / arithmetic offline.
constexpr int                 g_maxPsDumps = 48;
std::atomic<int>              g_psDumpCount{0};
std::mutex                    g_psDumpMutex;
std::unordered_set<uint64_t>  g_psDumpedHashes;

void dumpRuntimePsOnce(void const* psPtr, size_t psLen) {
    if (!psPtr || psLen < 64 || psLen > 1024 * 1024) return;
    if (g_psDumpCount.load(std::memory_order_relaxed) >= g_maxPsDumps) return;
    if (!readableGpuRange(psPtr, psLen)) return;
    auto const* b = static_cast<uint8_t const*>(psPtr);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < psLen; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    int no = 0;
    {
        std::lock_guard<std::mutex> lock(g_psDumpMutex);
        if (!g_psDumpedHashes.insert(h).second) return;
        no = g_psDumpCount.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    char base[MAX_PATH];
    ::GetTempPathA(static_cast<DWORD>(sizeof(base)), base);
    char dir[MAX_PATH];
    snprintf(dir, sizeof(dir), "%s.tmp_runtime_ps", base);
    ::CreateDirectoryA(dir, nullptr);
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s/ps_%02d_len%u.bin", dir, no, static_cast<unsigned>(psLen));
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || !f) return;
    fwrite(b, 1, psLen, f);
    fclose(f);
    logLine(fmt::format("d3d12 patch: dump PS #{} len={} hash={:016x} -> {}", no, psLen, h, path));
}

long __stdcall hookedCreatePSO(void* device, void const* desc, void const* iid, void** pso) {
    // Serialize VS bytecode read / in-place patch / create / restore so two
    // threads sharing the same VS blob cannot race on the temporary patch.
    std::lock_guard<std::mutex> codeLock(g_psoCodeMutex);
    int const callNo = g_d3d12PsoCalls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!g_origCreatePSO) return -1;

    // D3D12_GRAPHICS_PIPELINE_STATE_DESC: pRootSignature @0, VS.pShaderBytecode @8,
    // VS.BytecodeLength @16, PS @24/@32.
    void const* vsPtr = nullptr;
    size_t      vsLen = 0;
    if (desc && readableGpuRange(desc, 64)) {
        std::memcpy(&vsPtr, reinterpret_cast<char const*>(desc) + 8, sizeof(vsPtr));
        std::memcpy(&vsLen, reinterpret_cast<char const*>(desc) + 16, sizeof(vsLen));
    }
    // v0.5.3-v19.4.17: PS blob lives right after VS in the desc (PS.pShaderBytecode @24,
    // PS.BytecodeLength @32).
    void const* psPtr = nullptr;
    size_t      psLen = 0;
    if (desc && readableGpuRange(desc, 64)) {
        std::memcpy(&psPtr, reinterpret_cast<char const*>(desc) + 24, sizeof(psPtr));
        std::memcpy(&psLen, reinterpret_cast<char const*>(desc) + 32, sizeof(psLen));
    }
    bool dxil = false, dxbc = false;
    std::vector<unsigned char> patched;          // window twin bytes
    std::vector<unsigned char> patchedF10;       // F10 twin bytes (v33)
    bool patchedOk = false;
    bool f10PatchedOk = false;
    if (vsPtr && vsLen >= 16 && vsLen <= 16 * 1024 * 1024 && readableGpuRange(vsPtr, std::min<size_t>(vsLen, 4096))) {
        auto const* b = reinterpret_cast<uint8_t const*>(vsPtr);
        dxbc = std::memcmp(b, "DXBC", 4) == 0;
        size_t const scan = std::min<size_t>(vsLen, 65536);
        if (readableGpuRange(vsPtr, scan)) {
            for (size_t i = 0; i + 4 <= scan; i += 4)
                if (std::memcmp(b + i, "DXIL", 4) == 0) { dxil = true; break; }
        }
        if (dxbc && readableGpuRange(vsPtr, vsLen)) {
            if (dxil) {
                // Detect the Entity VS by its exact lighting constants, then
                // substitute our own HLSL-compiled DXIL VS with identical
                // cbuffer/signature/position/UV/fog but model-space lighting.
                if (patchDxilEntityVS(vsPtr, vsLen, patched)) {
                    unsigned char const* custom = nullptr;
                    size_t customLen = 0;
                    if (vsLen == 7820) {
                        custom = g_customEntityVSSkin;
                        customLen = sizeof(g_customEntityVSSkin);
                    } else if (vsLen == 6756) {
                        custom = g_customEntityVSNoSkin;
                        customLen = sizeof(g_customEntityVSNoSkin);
                    }
                    if (custom) {
                        patched.assign(custom, custom + customLen);
                        patchedOk = true;
                    }
                    // v33: the F10 twin uses the ORIGINAL v20 shader (light
                    // direction from TileLightColor.xyz, written by the CPU
                    // only while g_open), the window twin keeps deriving L
                    // from u_model so unpatched vanilla variants never see a
                    // direction vector in TILE_LIGHT_COLOR.rgb.
                    unsigned char const* customF10 = nullptr;
                    size_t customF10Len = 0;
                    if (vsLen == 7820) {
                        customF10 = g_f10EntityVSSkin;
                        customF10Len = sizeof(g_f10EntityVSSkin);
                    } else if (vsLen == 6756) {
                        customF10 = g_f10EntityVSNoSkin;
                        customF10Len = sizeof(g_f10EntityVSNoSkin);
                    }
                    if (customF10) {
                        patchedF10.assign(customF10, customF10 + customF10Len);
                        f10PatchedOk = true;
                    }
                }
            } else {
                patchedOk = patchEntityVertexShader(vsPtr, static_cast<unsigned int>(vsLen), patched);
                if (patchedOk) { patchedF10 = patched; f10PatchedOk = true; }
            }
            dumpRuntimeVsOnce(vsPtr, vsLen);
        }
    }
    if (psPtr && psLen >= 64 && psLen <= 1024 * 1024 && readableGpuRange(psPtr, std::min<size_t>(psLen, 4096)))
        dumpRuntimePsOnce(psPtr, psLen);
    if (callNo <= 8 || patchedOk)
        logLine(fmt::format("d3d12 patch: PSO #{} VS ptr={} len={} DXBC={} DXIL={} patched={} magic={} hit={}",
                            callNo, vsPtr, vsLen, dxbc, dxil, patchedOk,
                            g_dxilLastMagic.load(), g_dxilLastHit.load()));

    long hr = g_origCreatePSO(device, desc, iid, pso);
    if (hr >= 0 && pso && *pso) {
        // v0.5.3-v7: D3D12 recycles PSO addresses after the game destroys
        // them.  Window resize destroys/recreates many UI/render-target PSOs,
        // so a brand-new PSO often lands on an address that used to hold an
        // entity PSO with a stale twin mapping.  Without clearing those maps,
        // doSetPipelineState() swaps that unrelated new PSO for the old entity
        // twin (wrong VS / RTV formats), causing random missing draw layers
        // and UI background flicker after resizing.  Clear the address on EVERY
        // successful creation; only re-register below if this PSO really gets
        // its own twin.
        std::lock_guard<std::mutex> lock(g_d3d12PsoMutex);
        PsoVsInfo info;
        info.vsPtr   = vsPtr;
        info.vsLen   = vsLen;
        info.psPtr   = psPtr;
        info.psLen   = psLen;
        info.patched = patchedOk;
        info.device  = device;
        if (iid) std::memcpy(info.iid, iid, 16);
        // v0.5.3-v19.4.28: keep a copy of the original PS bytecode (needed to
        // build the BE-only fixed-face-brightness PS twin).  The blob belongs
        // to the engine and may be freed later, so copy it now.
        if (psPtr && psLen >= 64 && psLen <= 1024 * 1024 && readableGpuRange(psPtr, psLen)) {
            info.psBytes = std::make_shared<std::vector<unsigned char>>(
                static_cast<unsigned char const*>(psPtr),
                static_cast<unsigned char const*>(psPtr) + psLen);
        }
        auto tables = mutatePsoTablesLocked();
        tables->g_psoVsInfo[*pso]    = std::move(info);
        tables->g_patchedPSO.erase(*pso);
        tables->g_patchedPSOF10.erase(*pso);
    }
    if (!patchedOk) return hr;

    // Clone the FULL D3D12_GRAPHICS_PIPELINE_STATE_DESC (656 bytes on x64:
    // CachedPSO @632, Flags @648), point VS at our own patched bytecode buffer,
    // and clear CachedPSO so the runtime cannot bypass the patched DXIL via a
    // cached pipeline blob. The earlier 640-byte clone truncated the last 16
    // bytes (including Flags), causing E_INVALIDARG; in-place VS patching with
    // an unchanged desc could hit the engine's PSO cache and ignore our bytes.
    void* origPso = *pso;
    MEMORY_BASIC_INFORMATION mbi{};
    size_t avail = 0;
    if (VirtualQuery(desc, &mbi, sizeof(mbi)))
        avail = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize - reinterpret_cast<uintptr_t>(desc);
    void* patchedPso = nullptr;
    void* patchedPsoF10 = nullptr;
    long hr2 = -1;
    if (avail >= kDescSize && readableGpuRange(desc, kDescSize)) {
        // v4: keep a copy of the original desc for on-demand twin rebuilds.
        auto descStore = std::make_shared<std::vector<unsigned char>>(kDescSize, 0);
        std::memcpy(descStore->data(), desc, kDescSize);
        {
            std::lock_guard<std::mutex> lock(g_d3d12PsoMutex);
            auto tables = mutatePsoTablesLocked();
            auto it = tables->g_psoVsInfo.find(origPso);
            if (it != tables->g_psoVsInfo.end()) it->second.desc = descStore;
        }
        // v33: build up to two twins from the same desc: window bytes and F10
        // bytes. Each gets its own bytecode buffer (kept alive forever).
        auto makeTwin = [&](std::vector<unsigned char> const& bytes, void** outPso) -> long {
            if (bytes.empty()) return -1;
            auto bytecode = std::make_shared<std::vector<unsigned char>>(bytes);
            std::vector<unsigned char> descCopy(kDescSize, 0);
            std::memcpy(descCopy.data(), desc, kDescSize);
            void* p = bytecode->data(); size_t n = bytecode->size();
            std::memcpy(descCopy.data() + 8, &p, sizeof(p));
            std::memcpy(descCopy.data() + 16, &n, sizeof(n));
            std::memset(descCopy.data() + kCachedPsoOff, 0, 16);
            long h = g_origCreatePSO(device, descCopy.data(), iid, outPso);
            if (h >= 0 && *outPso) {
                std::lock_guard<std::mutex> lock(g_d3d12PsoMutex);
                g_patchedBytecodes.push_back(std::move(bytecode));
            }
            return h;
        };
        hr2 = makeTwin(patched, &patchedPso);
        if (f10PatchedOk && patchedF10 != patched)
            makeTwin(patchedF10, &patchedPsoF10);
        else if (f10PatchedOk)
            patchedPsoF10 = patchedPso;
    } else if (g_d3d12PsoFailLogged.fetch_add(1) < 8) {
        logLine(fmt::format("d3d12 patch: twin SKIP avail={} need={}", avail, kDescSize));
    }
    if (hr2 >= 0 && patchedPso) {
        {
            std::lock_guard<std::mutex> lock(g_d3d12PsoMutex);
            auto tables = mutatePsoTablesLocked();
            tables->g_patchedPSO[origPso] = patchedPso;
            if (patchedPsoF10) tables->g_patchedPSOF10[origPso] = patchedPsoF10;
        }
        int const n = g_d3d12PsoPatched.fetch_add(1) + 1;
        if (n <= 10)
            logLine(fmt::format("d3d12 patch: twin PSO #{} orig={} patched={} f10={} vsLen={} clone656=1",
                                n, origPso, patchedPso, patchedPsoF10, vsLen));
    } else if (g_d3d12PsoFailLogged.fetch_add(1) < 8) {
        logLine(fmt::format("d3d12 patch: twin FAIL hr2={} patchedPso={} vsLen={} avail={} hr1={}",
                            hr2, patchedPso, vsLen, avail, hr));
    }
    return hr;
}

// v4: on-demand twin rebuild.  Normally hookedCreatePSO registers the twin
// before any draw can use the PSO, but a PSO that is drawn before its twin
// entry exists (first use in a frame, address reuse, ...) would fall back to
// the vanilla entity VS for that draw -> the "occasionally the entity light
// flips upside down" flicker in the small window.  When a SetPipelineState
// misses with an entity-VS PSO (7820 / 6756) we try once to create the twin
// from the stored desc/device/iid and register it, so the very next call
// (and this one, if creation succeeds before orig is invoked) uses it.
// The caller must release g_d3d12PsoMutex before calling this.
void* tryBuildEntityTwinOnDemand(void* pso, bool f10Table) {
    // Lock order must match hookedCreatePSO: codeLock -> PsoMutex.
    std::lock_guard<std::mutex> codeLock(g_psoCodeMutex);
    void*      device = nullptr;
    unsigned char iid[16] = {};
    std::shared_ptr<std::vector<unsigned char>> descCopy;
    size_t     vsLen = 0;
    bool       patched = false;
    {
        auto tables = loadPsoTables();
        auto it = tables->g_psoVsInfo.find(pso);
        if (it == tables->g_psoVsInfo.end()) return nullptr;
        if (it->second.vsLen != 7820 && it->second.vsLen != 6756) return nullptr;
        if (!it->second.patched || !it->second.desc || !it->second.device) return nullptr;
        device  = it->second.device;
        vsLen   = it->second.vsLen;
        patched = it->second.patched;
        std::memcpy(iid, it->second.iid, 16);
        descCopy = it->second.desc;
    }
    (void)patched;
    if (!g_origCreatePSO || !device) return nullptr;
    // Pick the bytecode for the requested table.
    std::vector<unsigned char> bytes;
    if (f10Table) {
        if (vsLen == 7820) bytes.assign(g_f10EntityVSSkin, g_f10EntityVSSkin + sizeof(g_f10EntityVSSkin));
        else if (vsLen == 6756) bytes.assign(g_f10EntityVSNoSkin, g_f10EntityVSNoSkin + sizeof(g_f10EntityVSNoSkin));
    } else {
        if (vsLen == 7820) bytes.assign(g_customEntityVSSkin, g_customEntityVSSkin + sizeof(g_customEntityVSSkin));
        else if (vsLen == 6756) bytes.assign(g_customEntityVSNoSkin, g_customEntityVSNoSkin + sizeof(g_customEntityVSNoSkin));
    }
    if (bytes.empty()) return nullptr;

    auto bytecode = std::make_shared<std::vector<unsigned char>>(std::move(bytes));
    std::vector<unsigned char> desc(kDescSize, 0);
    std::memcpy(desc.data(), descCopy->data(), kDescSize);
    void* p = bytecode->data(); size_t n = bytecode->size();
    std::memcpy(desc.data() + 8, &p, sizeof(p));
    std::memcpy(desc.data() + 16, &n, sizeof(n));
    std::memset(desc.data() + kCachedPsoOff, 0, 16);
    void* newPso = nullptr;
    long h = g_origCreatePSO(device, desc.data(), iid, &newPso);
    if (h >= 0 && newPso) {
        std::lock_guard<std::mutex> lock(g_d3d12PsoMutex);
        auto tables = mutatePsoTablesLocked();
        // The PsoVsInfo table must also know this twin's own VS info so later
        // hooks can identify it.
        PsoVsInfo twinInfo;
        twinInfo.vsPtr   = nullptr;
        twinInfo.vsLen   = vsLen;
        twinInfo.patched = true;
        tables->g_psoVsInfo[newPso] = std::move(twinInfo);
        g_patchedBytecodes.push_back(bytecode);
        if (f10Table) tables->g_patchedPSOF10[pso] = newPso;
        else tables->g_patchedPSO[pso] = newPso;
        int const k = g_d3d12PsoOnDemand.fetch_add(1, std::memory_order_relaxed) + 1;
        if (k <= 8)
            logLine(fmt::format("d3d12 patch: twin built on demand #{} origPso={} twin={} vsLen={} f10={}",
                                k, pso, newPso, vsLen, f10Table));
        return newPso;
    }
    return nullptr;
}

void doSetPipelineState(void* cmdList, void* pso, D3D12SetPipelineStateFn orig) {
    std::string missLog;
    if ((g_open.load(std::memory_order_relaxed) || g_inPreviewPass.load(std::memory_order_relaxed)) && pso) {
        // v5: hot path = one atomic snapshot load + one hash lookup, NO lock,
        // NO map writes.  Miss handling (diagnostics + on-demand twin) only
        // runs on the slow path.
        // NOTE: the v8 idea "while the editor is open (window OR F10) route
        // every draw through the F10 (rgb-direction) twin" was REVERTED in
        // v8.4: window draws on the direction twin read the engine tile-light
        // COLOUR as a direction, and any vanilla-VS draw left untouched gets
        // the direction in rgb as a colour multiplier -> blue-black.  Current
        // rule is the v8.4 split (see below and PreviewLight.inc rule 2/5).
        void* patched = nullptr;
        auto  tables  = loadPsoTables();
        // READ src/mod/PreviewLight.inc before changing the table switch.
        //
        // v8.4: F10 full-screen (g_open) uses the F10 twin whose L comes from
        // TileLightColor.xyz (written as world +Y while F10 is open -> "light
        // from the preview world's top").  Window mode (preview pass and any
        // other draw outside F10) uses the window twin, whose light term is
        // the vanilla one (N.y * w, w=-1): stable, no per-entity model-up
        // light, no flip, rgb never carries a direction -> no blue-black.
        // v0.5.3-v17: the verified v12/v14 split is kept:
        //   F10 full-screen (g_open)  -> g_patchedPSOF10 (L from rgb)
        //   window / everything else  -> g_patchedPSO   (vanilla N.y*w term)
        // rgb is NEVER written with a direction in window mode (the v13/v15
        // experiments showed vanilla Entity VS draws that still run during the
        // preview read rgb as a colour multiplier -> blue-black).
        // This is the ONLY switch between the two lighting semantics: F10 gets
        // the "light from the preview world's top" look, window keeps the
        // stable vanilla-style N.y*w term.  Since v0.5.3-v18.2 BOTH twin VS
        // variants extract the bone rotation for SKINNED normals (posed
        // armor-stand limbs), so the posed-actor flash is gone on both sides.
        bool const useF10Table = g_open.load(std::memory_order_relaxed);
        auto const& table = useF10Table ? tables->g_patchedPSOF10 : tables->g_patchedPSO;
        auto it = table.find(pso);
        if (it != table.end()) patched = it->second;
        if (patched) {
            pso = patched;
            g_d3d12PsoSwapped.fetch_add(1, std::memory_order_relaxed);
        } else {
            // ---- slow path: miss -------------------------------------------
            bool  wantOnDemand = false;
            size_t vsLen = 0;
            bool  foundInfo = false;
            {
                auto info = tables->g_psoVsInfo.find(pso);
                if (info != tables->g_psoVsInfo.end()) {
                    foundInfo = true;
                    vsLen     = info->second.vsLen;
                }
            }
            g_d3d12PsoMiss.fetch_add(1, std::memory_order_relaxed);
            bool const f10Mode = g_open.load(std::memory_order_relaxed);
            if (foundInfo) {
                bool const entityVs = (vsLen == 7820 || vsLen == 6756);
                if (!f10Mode && entityVs) {
                    wantOnDemand = true;
                }
            }
            if (wantOnDemand) {
                // v4: the PSO is one of our entity VS variants but its twin was
                // missing (or not registered yet).  Build it now so this very
                // draw (and all following) use the patched shader instead of
                // falling back to the vanilla upside-down light.
                patched = tryBuildEntityTwinOnDemand(pso, f10Mode);
                if (!patched) {
                    static std::atomic<int> logged{0};
                    if (logged.fetch_add(1) < 8)
                        logLine(fmt::format("d3d12 patch: on-demand twin build failed pso={}", pso));
                }
            }
            if (patched) {
                pso = patched;
                g_d3d12PsoSwapped.fetch_add(1, std::memory_order_relaxed);
            }
        }

    }
    if (!missLog.empty()) logLine(missLog);
    if (orig) orig(cmdList, pso);
}

void __stdcall hookedSetPipelineState(void* cmdList, void* pso) {
    doSetPipelineState(cmdList, pso, g_origSetPipelineState);
}
void __stdcall hookedSetPipelineState2(void* cmdList, void* pso) {
    doSetPipelineState(cmdList, pso, g_origSetPipelineState2);
}
void __stdcall hookedSetPipelineState3(void* cmdList, void* pso) {
    doSetPipelineState(cmdList, pso, g_origSetPipelineState3);
}
void __stdcall hookedSetPipelineState4(void* cmdList, void* pso) {
    doSetPipelineState(cmdList, pso, g_origSetPipelineState4);
}

// v0.5.3-v7: lock-free snapshot of known command-list vtables for the hot path.
constexpr int kMaxKnownVtables = 16;
std::atomic<void*> g_knownVtableSlots[kMaxKnownVtables]{};
std::atomic<int>   g_knownVtableCount{0};

bool isKnownListVtable(void* vt) {
    int const n = g_knownVtableCount.load(std::memory_order_acquire);
    for (int i = 0; i < n && i < kMaxKnownVtables; ++i) {
        if (g_knownVtableSlots[i].load(std::memory_order_acquire) == vt) return true;
    }
    return false;
}

void rememberListVtable(void* vt) {
    if (isKnownListVtable(vt)) return;
    int n = g_knownVtableCount.load(std::memory_order_relaxed);
    if (n < kMaxKnownVtables) {
        g_knownVtableSlots[n].store(vt, std::memory_order_release);
        g_knownVtableCount.store(n + 1, std::memory_order_release);
    }
}

void __stdcall hookedExecuteCommandLists(void* queue, unsigned count, void* const* lists) {
    ::structfix::max_preview::noteExecuteCommandLists(queue);
    // MCBE uses two command-list vtables (graphics + UI/bundle). Hook
    // SetPipelineState on EVERY vtable we see, not just the first one; the
    // previous single-vtable hook missed the queue drawing F10 entities.
    if (count > 0 && lists) {
        // v0.5.3-v7: serialise vtable discovery + inline-hook installation.
        // Fast path: all known vtables skip the lock via an atomic-read check
        // against our small fixed slot table (no unordered_set read off-lock).
        for (unsigned i = 0; i < count; ++i) {
            if (!lists[i]) continue;
            void** vt = *reinterpret_cast<void***>(lists[i]);
            if (!vt) continue;
            if (isKnownListVtable(vt)) continue;
            std::lock_guard<std::mutex> lock(g_hookVtableMutex);
            if (isKnownListVtable(vt)) continue;
            {
                std::lock_guard<std::mutex> plock(g_d3d12PsoMutex);
                g_d3d12ListVtables.insert(vt);
            }
            if (!g_hookedListVtables.insert(vt).second) continue;
            void* psAddr = vt[25];
            int const n = static_cast<int>(g_hookedListVtables.size());
            logLine(fmt::format("d3d12 patch: cmdlist vt #{} vt={} vt25={} vt32={}",
                                n, static_cast<void*>(vt), psAddr, vt[32]));
            if (!psAddr || !g_hookedPsAddrs.insert(psAddr).second) continue;
            ::ll::memory::FuncPtr detour = nullptr;
            ::ll::memory::FuncPtr* orig = nullptr;
            switch (g_hookedPsAddrs.size()) {
                case 1: detour = reinterpret_cast<::ll::memory::FuncPtr>(&hookedSetPipelineState);  orig = reinterpret_cast<::ll::memory::FuncPtr*>(&g_origSetPipelineState);  break;
                case 2: detour = reinterpret_cast<::ll::memory::FuncPtr>(&hookedSetPipelineState2); orig = reinterpret_cast<::ll::memory::FuncPtr*>(&g_origSetPipelineState2); break;
                case 3: detour = reinterpret_cast<::ll::memory::FuncPtr>(&hookedSetPipelineState3); orig = reinterpret_cast<::ll::memory::FuncPtr*>(&g_origSetPipelineState3); break;
                case 4: detour = reinterpret_cast<::ll::memory::FuncPtr>(&hookedSetPipelineState4); orig = reinterpret_cast<::ll::memory::FuncPtr*>(&g_origSetPipelineState4); break;
                default: break;
            }
            if (detour && orig) {
                int rc = ::ll::memory::hook(reinterpret_cast<::ll::memory::FuncPtr>(psAddr),
                                            detour, orig, ::ll::memory::HookPriority::Normal, false);
                logLine(fmt::format("d3d12 patch: cmdlist SetPipelineState hook #{} rc={} addr={}",
                                    g_hookedPsAddrs.size(), rc, psAddr));
            }
            rememberListVtable(vt);
        }
    }
    if (g_origExecuteCmdLists) g_origExecuteCmdLists(queue, count, lists);
}

long __stdcall hookedCreateCommandQueue(void* device, void const* desc, void const* iid, void** ppQueue) {
    g_d3d12QueueCreates.fetch_add(1, std::memory_order_relaxed);
    long hr = g_origCreateCmdQueue ? g_origCreateCmdQueue(device, desc, iid, ppQueue) : -1;
    if (hr >= 0 && ppQueue && *ppQueue) {
        // D3D12_COMMAND_QUEUE_DESC: first int is Type (0 = DIRECT / graphics).
        int const qtype = desc ? *reinterpret_cast<int const*>(desc) : -1;
        ::structfix::max_preview::noteD3D12CommandQueue(*ppQueue, qtype);
    }
    if (hr >= 0 && ppQueue && *ppQueue && !g_cmdQueueHooked.exchange(true)) {
        void** vt = *reinterpret_cast<void***>(*ppQueue);
        int rc = ::ll::memory::hook(reinterpret_cast<::ll::memory::FuncPtr>(vt[10]),
                                    reinterpret_cast<::ll::memory::FuncPtr>(&hookedExecuteCommandLists),
                                    reinterpret_cast<::ll::memory::FuncPtr*>(&g_origExecuteCmdLists),
                                    ::ll::memory::HookPriority::Normal, false);
        logLine(fmt::format("d3d12 probe: ExecuteCommandLists hook rc={} vt={}", rc, vt[10]));
    }
    return hr;
}

std::atomic<bool> g_d3d12DeviceHooked{false};

long __stdcall hookedD3D12CreateDevice(void* adapter, int level, void const* iid, void** ppDevice) {
    g_d3d12DeviceCreates.fetch_add(1, std::memory_order_relaxed);
    long hr = g_origD3D12CreateDevice ? g_origD3D12CreateDevice(adapter, level, iid, ppDevice) : -1;
    if (hr >= 0 && ppDevice && *ppDevice) {
        ::structfix::max_preview::noteD3D12Device(*ppDevice);
    }
    if (hr >= 0 && ppDevice && *ppDevice && !g_d3d12DeviceHooked.exchange(true)) {
        // ID3D12Device vtable: CreateCommandQueue = 8, CreateGraphicsPipelineState = 10
        void** vt = *reinterpret_cast<void***>(*ppDevice);
        int rc1 = ::ll::memory::hook(reinterpret_cast<::ll::memory::FuncPtr>(vt[8]),
                                     reinterpret_cast<::ll::memory::FuncPtr>(&hookedCreateCommandQueue),
                                     reinterpret_cast<::ll::memory::FuncPtr*>(&g_origCreateCmdQueue),
                                     ::ll::memory::HookPriority::Normal, false);
        int rc2 = ::ll::memory::hook(reinterpret_cast<::ll::memory::FuncPtr>(vt[10]),
                                     reinterpret_cast<::ll::memory::FuncPtr>(&hookedCreatePSO),
                                     reinterpret_cast<::ll::memory::FuncPtr*>(&g_origCreatePSO),
                                     ::ll::memory::HookPriority::Normal, false);
        logLine(fmt::format("d3d12 probe: device hooks rc={},{} vt8={} vt10={}", rc1, rc2, vt[8], vt[10]));
    }
    return hr;
}

void installD3D12Probe() {
    HMODULE d3d12 = LoadLibraryA("d3d12.dll");
    if (!d3d12) { logLine("d3d12 probe: LoadLibrary failed"); return; }
    auto* p = reinterpret_cast<D3D12CreateDeviceFn>(GetProcAddress(d3d12, "D3D12CreateDevice"));
    if (!p) { logLine("d3d12 probe: D3D12CreateDevice not found"); return; }
    int rc = ::ll::memory::hook(reinterpret_cast<::ll::memory::FuncPtr>(p),
                                reinterpret_cast<::ll::memory::FuncPtr>(&hookedD3D12CreateDevice),
                                reinterpret_cast<::ll::memory::FuncPtr*>(&g_origD3D12CreateDevice),
                                ::ll::memory::HookPriority::Normal, false);
    logLine(fmt::format("d3d12 probe: D3D12CreateDevice hook rc={}", rc));
}

} // namespace

// v0.5.3-v16 (restored in v17b, tightened in v17.1): world-layer draw
// suppression while F10 full-screen is open.  The F10 preview is drawn over
// the world's frame; skipping LevelRenderer::renderLevel while g_open removes
// the world draws behind it (sky, chunks, world actors, block entities).  That
// matters for two reasons:
//   1. translucent preview geometry (e.g. glass held by an armor stand) is
//      alpha-blended over the frame - without the skip the world behind the
//      preview bleeds through the glass ("transparent blocks show the world");
//   2. those world draws bind the same entity/actor constant buffer the
//      preview writes (TILE_LIGHT_COLOR / TILE_LIGHT_INTENSITY), so vanilla
//      Entity VS draws could see our preview values.
// The preview draws its own block mesh, block entities and actors from
// drawOverlayImpl, so nothing it needs is lost.  The small window never calls
// renderLevel while g_inPreviewPass is set (logs: every hit was open=true
// inPass=false), so the hook is gated on g_open only.
std::atomic<int> g_worldHiddenLogged{0}; // diagnostic: log the first 4 skips
std::atomic<int> g_playScreenSeenLogged{0}; // diagnostic: log the first 4 play-screen hits

// v0.5.3-v19 / v19.1: "player held item visible through the armor stand's
// translucent block" fix.  While F10 is open, the vanilla play screen
// (InGamePlayScreen) can still render its first-person layer:
// InGamePlayScreen::_renderItemInHand -> ItemInHandRenderer::renderFirstPerson
// -> renderItem / renderItemNew, with the camera at the player's eye.  That
// layer is NOT part of LevelRenderer::renderLevel, so skipping renderLevel
// does not remove it.  While F10 is open the Entity VS uses the F10-xyz light
// table, so these first-person draws come out as blue-black blobs behind a
// translucent preview block (glass held by a preview armor stand) - it looked
// like the player's held item was showing through.
//
// v19 skipped them on g_open alone, which ALSO removed the armor stand's OWN
// held item: our preview pass (drawEntities in drawOverlayImpl) runs with
// g_inPreviewPass == true and uses the same ItemInHandRenderer path.  v19.1:
// skip only when F10 is open AND we are NOT inside the preview pass
// (g_open && !g_inPreviewPass).  The player's first-person layer is drawn
// outside the preview pass, so it is still suppressed; the armor stand's
// held item in drawEntities is drawn inside the pass and comes back.
//   - ItemInHandRenderer::renderFirstPerson: the whole first-person layer.
//   - ItemInHandRenderer::renderItem / renderItemNew: the actual item draws
//     (belt and braces in case the engine calls them from another path while
//     the player is hidden behind the F10 overlay).
// The small window and the normal game loop are untouched (g_open is false).
inline bool firstPersonItemShouldSkip() {
    return g_open.load(std::memory_order_relaxed) && !g_inPreviewPass.load(std::memory_order_relaxed);
}
LL_TYPE_INSTANCE_HOOK(
    FirstPersonItemSkipHook,
    ::ll::memory::HookPriority::Normal,
    ::ItemInHandRenderer,
    &::ItemInHandRenderer::renderFirstPerson,
    void,
    ::BaseActorRenderContext& renderContext,
    ::Matrix const&           prevProj,
    ::ItemContextFlags        itemFlags
) {
    if (firstPersonItemShouldSkip()) return;
    origin(renderContext, prevProj, itemFlags);
}

LL_TYPE_INSTANCE_HOOK(
    FirstPersonRenderItemSkipHook,
    ::ll::memory::HookPriority::Normal,
    ::ItemInHandRenderer,
    &::ItemInHandRenderer::renderItem,
    void,
    ::BaseActorRenderContext& renderContext,
    ::Actor&                  entity,
    ::ItemStack const&        item,
    bool                      posAndRotSetByJSON,
    ::ItemContextFlags        itemFlags,
    bool                      useMatrixAsIs,
    bool                      renderingMainHand
) {
    if (firstPersonItemShouldSkip()) return;
    origin(renderContext, entity, item, posAndRotSetByJSON, itemFlags, useMatrixAsIs, renderingMainHand);
}

LL_TYPE_INSTANCE_HOOK(
    FirstPersonRenderItemNewSkipHook,
    ::ll::memory::HookPriority::Normal,
    ::ItemInHandRenderer,
    &::ItemInHandRenderer::renderItemNew,
    void,
    ::BaseActorRenderContext& renderContext,
    ::Actor&                  entity,
    ::ItemStack const&        item,
    ::ItemContextFlags        itemFlags,
    ::Brightness              lightEmission
) {
    if (firstPersonItemShouldSkip()) return;
    origin(renderContext, entity, item, itemFlags, lightEmission);
}

LL_TYPE_INSTANCE_HOOK(
    WorldRenderSkipHook,
    ::ll::memory::HookPriority::Normal,
    ::LevelRenderer,
    &::LevelRenderer::renderLevel,
    void,
    ::ScreenContext&           screenContext,
    ::FrameRenderObject const& renderObj
) {
    // v0.5.3-v17.1: skip the world layer ONLY while F10 full-screen is open
    // (g_open) and the structure editor is the current screen.
    // v0.5.3-v19: the screen check fixes a latency race.  For a few frames
    // after F10 opens (and after the editor is closed with ESC), the engine
    // still renders the play screen (root screen name does not start with
    // "structure_editor": logs show the editor's own renderLevel calls and
    // other screens'), and skipping renderLevel for THAT frame leaves the
    // character's first-person layer (held item, arm) as the only world draw
    // in the backbuffer.  During F10 the editor's renderLevel is still
    // skipped exactly as before.
    bool const f10Open = g_open.load(std::memory_order_relaxed);
    if (f10Open) {
        bool isEditor = false;
        try {
            if (g_currentScreenView) {
                isEditor = g_currentScreenView->getScreenName().find("structure_editor") != std::string::npos;
            }
        } catch (...) {
        }
        if (!isEditor) {
            int const m = g_playScreenSeenLogged.fetch_add(1, std::memory_order_relaxed);
            if (m < 4) {
                std::string nm = "<null>";
                try {
                    if (g_currentScreenView) nm = g_currentScreenView->getScreenName();
                } catch (...) {
                }
                logLine(fmt::format("world render NOT skipped: current screen is '{}' (not structure_editor)", nm));
            }
            origin(screenContext, renderObj);
            return;
        }
        int const n = g_worldHiddenLogged.fetch_add(1, std::memory_order_relaxed);
        if (n < 4) {
            logLine(fmt::format(
                "world render skipped during preview (F10 open=true inPass={})",
                g_inPreviewPass.load(std::memory_order_relaxed)));
        }
        return;
    }
    origin(screenContext, renderObj);
}

void installWorldRenderSkipHook() {
    static std::atomic<bool> installed{false};
    if (installed.exchange(true)) return;
    int const rc = WorldRenderSkipHook::hook(false);
    logLine(fmt::format("world render skip hook: renderLevel rc={}", rc));
    int const rc2 = FirstPersonItemSkipHook::hook(false);
    int const rc3 = FirstPersonRenderItemSkipHook::hook(false);
    int const rc4 = FirstPersonRenderItemNewSkipHook::hook(false);
    logLine(fmt::format(
        "first-person item skip hooks: renderFirstPerson rc={} renderItem rc={} renderItemNew rc={}",
        rc2, rc3, rc4));
}

void installGraphicsHooks() {
    // The game's Entity.material.bin shaders are D3D12 DXIL PSOs; patch the
    // DXIL Entity VS in memory and swap the twin PSO only while F10 is open.
    // No Mojang file on disk is touched.
    static std::atomic<bool> installed{false};
    if (installed.exchange(true)) return;
    installD3D12Probe(); // file-local (anonymous namespace) above
    installWorldRenderSkipHook();
}

} // namespace structfix::max_preview
