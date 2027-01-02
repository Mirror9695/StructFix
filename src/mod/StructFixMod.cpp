#include "mod/StructFixMod.h"
#include "mod/Commands.h"
#include "mod/Localization.h"
#include "mod/MaxPreview.h"
#include "mod/SilenceManager.h"
#include "mod/preview/ShotCapture.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

#include <fmt/format.h>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/client/ClientJoinLevelEvent.h"
#include "ll/api/event/client/ClientStartJoinLevelEvent.h"
#include "ll/api/event/command/ServerCommandRegisterEvent.h"
#include "ll/api/event/world/BlockChangedEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/memory/Symbol.h"
#include "ll/api/mod/NativeMod.h"
#include "ll/api/mod/RegisterHelper.h"

#include <unordered_set>

#include "mc/client/gui/GuiData.h"
#include "mc/deps/nbt/ByteTag.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/network/packet/StructureBlockUpdatePacket.h"
#include "mc/network/packet/StructureBlockUpdatePacketPayload.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/level/BlockPalette.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/BlockTickingQueue.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/NeighborChangeHistory.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockChangeContext.h"
#include "mc/world/level/block/CommandBlock.h"
#include "mc/world/level/block/ComparatorBlock.h"
#include "mc/world/level/block/CrafterBlock.h"
#include "mc/world/level/block/PumpkinBlock.h"
#include "mc/world/level/block/SkullBlock.h"
#include "mc/world/level/block/PistonBlock.h"
#include "mc/world/level/block/block_events/BlockPlaceEvent.h"
#include "mc/world/level/block/RedStoneWireBlock.h"
#include "mc/world/level/block/RedstoneTorchBlock.h"
#include "mc/world/level/block/actor/BlockActor.h"
#include "mc/world/level/block/states/BlockState.h"
#include "mc/world/level/block/block_events/BlockQueuedTickEvent.h"
#include "mc/world/level/block/block_events/BlockRedstoneUpdateEvent.h"
#include "mc/world/level/block/block_events/BlockStateChangeEvent.h"
#include "mc/world/level/levelgen/structure/StructureEditorData.h"
#include "mc/world/level/levelgen/structure/StructureSettings.h"
#include "mc/world/level/levelgen/structure/StructureTelemetryServerData.h"
#include "mc/world/level/levelgen/structure/StructureTemplate.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/redstone/circuit/CircuitSystem.h"

namespace structfix {

namespace {

thread_local std::uint64_t g_windowSetBlocks           = 0;
thread_local std::uint64_t g_windowExtraSet            = 0;
thread_local std::uint64_t g_windowNeighborsSuppressed = 0;
thread_local int           g_sampleLogCount            = 0;
thread_local int           g_neighborSampleLogCount    = 0;
thread_local int           g_comparatorLogCount        = 0;

thread_local bool g_placeHasBounds = false;
thread_local int  g_placeMinX = 0, g_placeMinY = 0, g_placeMinZ = 0;
thread_local int  g_placeMaxX = 0, g_placeMaxY = 0, g_placeMaxZ = 0;
thread_local int  g_waterClearLogCount = 0;

std::uint64_t placementTickOffset();
std::atomic<bool> g_logEnabled{true};
std::atomic<std::uint64_t> g_waterClearedCount{0};
std::atomic<std::uint64_t> g_waterlogForcedCount{0};
std::atomic<std::uint64_t> g_dustHoldCount{0};
thread_local int g_dustLogCount = 0;

inline std::uint64_t packPos(::BlockPos const& pos) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) << 42)
         | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.y)) << 21)
         | static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z) & 0x1FFFFFu);
}

thread_local std::vector<::BlockPos>       g_placementPositions;
thread_local std::unordered_set<std::uint64_t> g_placementExtraTouched;

void recordPlacementPos(::BlockPos const& pos) {
    g_placementPositions.push_back(pos);
    if (!g_placeHasBounds) {
        g_placeHasBounds = true;
        g_placeMinX = g_placeMaxX = pos.x;
        g_placeMinY = g_placeMaxY = pos.y;
        g_placeMinZ = g_placeMaxZ = pos.z;
        return;
    }
    g_placeMinX = std::min(g_placeMinX, pos.x);
    g_placeMinY = std::min(g_placeMinY, pos.y);
    g_placeMinZ = std::min(g_placeMinZ, pos.z);
    g_placeMaxX = std::max(g_placeMaxX, pos.x);
    g_placeMaxY = std::max(g_placeMaxY, pos.y);
    g_placeMaxZ = std::max(g_placeMaxZ, pos.z);
}

// Bedrock stores waterlogging in the extra block layer. When a structure places a dry
// block over a previously waterlogged cell, setBlock only replaces the main layer and
// leaves the stale water in the extra layer. Clear that stale water for every dry block
// the structure actually wrote, unless the template itself wrote an extra block there
// (intended waterlogging) or the placed block is a liquid.
void clearStaleWaterloggedCells(::BlockSource& region) {
    if (g_placementPositions.empty()) {
        return;
    }
    auto air = ::Block::tryGetFromRegistry(::HashedString("minecraft:air"));
    if (!air) {
        return;
    }
    std::sort(g_placementPositions.begin(), g_placementPositions.end(), [](::BlockPos const& a, ::BlockPos const& b) {
        if (a.y != b.y) return a.y < b.y;
        if (a.x != b.x) return a.x < b.x;
        return a.z < b.z;
    });
    g_placementPositions.erase(
        std::unique(g_placementPositions.begin(), g_placementPositions.end(), [](::BlockPos const& a, ::BlockPos const& b) {
            return a.x == b.x && a.y == b.y && a.z == b.z;
        }),
        g_placementPositions.end()
    );
    bool log = g_logEnabled.load(std::memory_order_relaxed);
    for (auto const& pos : g_placementPositions) {
        if (g_placementExtraTouched.count(packPos(pos)) != 0) {
            continue;
        }
        ::Block const& mainBlock = region.getBlock(pos);
        if (mainBlock.isAir()) {
            continue;
        }
        auto const& mainName = mainBlock.getTypeName();
        if (mainName.find("water") != std::string::npos || mainName.find("lava") != std::string::npos) {
            continue;
        }
        ::Block const& extraBlock = region.getExtraBlock(pos);
        auto const&     extraName  = extraBlock.getTypeName();
        if (extraName.find("water") == std::string::npos) {
            continue;
        }
        if (region.setExtraBlock(pos, *air, 0x02)) {
            g_waterClearedCount.fetch_add(1, std::memory_order_relaxed);
            if (log && g_waterClearLogCount < 24) {
                ++g_waterClearLogCount;
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    mod->getLogger().info(
                        "[StructFix] waterClear +{}t pos=({},{},{}) main={} extra={} -> air",
                        placementTickOffset(), pos.x, pos.y, pos.z, mainName, extraName
                    );
                }
            }
        }
    }
}

// A freshly loaded structure briefly writes redstone_signal=0 onto dust that is
// powered by a lit comparator (the circuit graph has not caught up yet). That one-tick
// texture flicker is what can pulse an observer. Hold the lit dust state for the short
// observer silence window; the circuit re-evaluates every tick and restores the correct
// strength afterwards, so this never persists beyond the window.
bool shouldHoldDustState(
    SilenceManager&   sm,
    ::BlockSource&    region,
    ::BlockPos const& pos,
    ::Block const&    oldBlock,
    ::Block const&    newBlock
) {
    if (!sm.dustHoldEnabled() || !sm.observerWindowActive() || !sm.inPlacementRange(region, pos)) {
        return false;
    }
    auto const& name = newBlock.getTypeName();
    if (name.find("redstone_wire") == std::string::npos) {
        return false;
    }
    static ::HashedString const signalName("redstone_signal");
    ::BlockState const* state = newBlock.getBlockType().getBlockState(signalName);
    if (state == nullptr) {
        return false;
    }
    auto const oldSignal = oldBlock.getState<int>(*state);
    auto const newSignal = newBlock.getState<int>(*state);
    if (!oldSignal || !newSignal || *oldSignal <= 0 || *newSignal >= *oldSignal) {
        return false;
    }
    if (g_logEnabled.load(std::memory_order_relaxed) && g_dustLogCount < 16) {
        ++g_dustLogCount;
        if (auto mod = ::ll::mod::NativeMod::current()) {
            mod->getLogger().info(
                "[StructFix] dustFlicker +{}t pos=({},{},{}) signal {} -> {} (held)",
                placementTickOffset(), pos.x, pos.y, pos.z, *oldSignal, *newSignal
            );
        }
    }
    return true;
}

std::atomic<std::uint64_t> g_serverTick{0};

std::atomic<std::uint64_t> g_windowCount{0};

// Global mute (diagnostic switch) counters.

// Targeted comparator freeze counters.
// Whole-structure freeze counters (redstone propagation/ticks within the placed AABB).
std::atomic<std::uint64_t> g_serverTickAtPlacement{0};

std::uint64_t placementTickOffset() {
    auto const start = g_serverTickAtPlacement.load(std::memory_order_relaxed);
    auto const now   = g_serverTick.load(std::memory_order_relaxed);
    return start != 0 && now >= start ? now - start : 0;
}

void logSample(char const* kind, ::BlockPos const& pos, ::Block const& block, int rawFlags, int newFlags) {
    if (!g_logEnabled.load(std::memory_order_relaxed)) {
        return;
    }
    if (g_sampleLogCount >= 4) {
        return;
    }
    ++g_sampleLogCount;
    auto& logger = ::ll::mod::NativeMod::current()->getLogger();
    logger.info(
        "[StructFix] setBlock({}) pos=({},{},{}) type={} flags=0x{:x}->0x{:x}",
        kind, pos.x, pos.y, pos.z, block.getTypeName(), rawFlags, newFlags
    );
}

void logNeighborSample(::BlockSource const& region, ::BlockPos const& myPos, ::BlockPos const& neighPos) {
    if (!g_logEnabled.load(std::memory_order_relaxed)) {
        return;
    }
    if (g_neighborSampleLogCount >= 4) {
        return;
    }
    ++g_neighborSampleLogCount;
    auto const& block = region.getBlock(myPos);
    auto& logger = ::ll::mod::NativeMod::current()->getLogger();
    logger.info(
        "[StructFix] suppressed neighborChanged myPos=({},{},{}) type={} from=({},{},{})",
        myPos.x, myPos.y, myPos.z, block.getTypeName(), neighPos.x, neighPos.y, neighPos.z
    );
}

using TickingQueueAddFn = void (::BlockTickingQueue::*)(
    ::BlockSource&,
    ::BlockPos const&,
    ::Block const&,
    int,
    int
);

using PlaceInWorldFn = void (::StructureTemplate::*)(
    ::BlockSource&,
    ::BlockPalette const&,
    ::BlockPos const&,
    ::StructureSettings const&,
    ::StructureTelemetryServerData*,
    bool
) const;

// Snow golems, iron golems and withers are spawned from block patterns after the
// final block is written. Structure loading writes those blocks in template order, so
// the pattern can complete and spawn a mob even though the player never built it.
//
// Pattern constructs are detected inside the trigger block's own placement handler:
// the pumpkin/skull is placed last, its onPlace runs the pattern match, and on success
// it spawns the mob AND removes the pattern blocks. Suppressing the add-entity call was
// too late (the mob was gone but the pattern blocks were still consumed) and also
// killed real entities saved inside the structure. Hooking the placement handler is
// the earliest choke point that keeps the mob AND its blocks, and leaves addEntity
// untouched so entities stored in the structure load normally.
using PumpkinOnPlaceFn = void (::PumpkinBlock::*)(::BlockEvents::BlockPlaceEvent&) const;

LL_AUTO_TYPE_INSTANCE_HOOK(
    PumpkinOnPlaceConstructHook,
    ::ll::memory::HookPriority::Normal,
    ::PumpkinBlock,
    static_cast<PumpkinOnPlaceFn>(&::PumpkinBlock::onPlace),
    void,
    ::BlockEvents::BlockPlaceEvent& eventData
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.filterEnabled() && sm.constructsBlocked() && (sm.inPlacementWindow() || sm.observerWindowActive())) {
        return;
    }
    origin(eventData);
}

// SkullBlock::onPlace is MCNAPI (no import symbol); its checkMobSpawn is the MCAPI
// helper onPlace calls to run the wither pattern match. Returning false makes onPlace
// treat the pattern as unmatched, so it neither spawns the wither nor consumes the
// soul sand / skull blocks.
using SkullCheckMobSpawnFn = bool (::SkullBlock::*)(::Level&, ::BlockSource&, ::BlockPos const&) const;

LL_AUTO_TYPE_INSTANCE_HOOK(
    SkullCheckMobSpawnConstructHook,
    ::ll::memory::HookPriority::Normal,
    ::SkullBlock,
    static_cast<SkullCheckMobSpawnFn>(&::SkullBlock::checkMobSpawn),
    bool,
    ::Level& region,
    ::BlockSource& blockSource,
    ::BlockPos const& pos
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.filterEnabled() && sm.constructsBlocked() && (sm.inPlacementWindow() || sm.observerWindowActive())) {
        return false;
    }
    return origin(region, blockSource, pos);
}

using SetBlockVirtualFn = bool (::BlockSource::*)(
    ::BlockPos const&,
    ::Block const&,
    int,
    ::ActorBlockSyncMessage const*,
    ::BlockChangeContext const&
);

using SetBlockActorFn = bool (::BlockSource::*)(
    ::BlockPos const&,
    ::Block const&,
    int,
    ::std::shared_ptr<::BlockActor>,
    ::ActorBlockSyncMessage const*,
    ::BlockChangeContext const&
);

using SetExtraBlockFn = bool (::BlockSource::*)(::BlockPos const&, ::Block const&, int);

using NeighborChangedFn = void (::BlockSource::*)(
    ::BlockPos const&,
    ::BlockPos const&,
    ::NeighborChangeHistory const&
);



void registerListeners() {
    static auto commandListener = ::ll::event::EventBus::getInstance()
        .emplaceListener<::ll::event::command::ServerCommandRegisterEvent>(
            [](::ll::event::command::ServerCommandRegisterEvent&) { registerCommand(); }
        );
    static auto tickListener = ::ll::event::EventBus::getInstance()
        .emplaceListener<::ll::event::world::ServerLevelTickEvent>(
            [](::ll::event::world::ServerLevelTickEvent& event) {
                g_serverTick.fetch_add(1, std::memory_order_relaxed);
                SilenceManager::getInstance().tick(&event.level());
            }
        );
    static auto exitListener = ::ll::event::EventBus::getInstance()
        .emplaceListener<::ll::event::client::ClientExitLevelEvent>(
            [](::ll::event::client::ClientExitLevelEvent&) {
                SilenceManager::getInstance().clearObserverMuteOnExit();
            }
        );
    // v15: one-time client-local notice when entering a world as a guest (副机).
    // The mod's silence/observer-mute hooks are server-side only, so they do not
    // apply to a remote server; local 3D preview still works in this process.
    static std::atomic<bool> g_joiningLocalServer{true};
    static auto startJoinListener = ::ll::event::EventBus::getInstance()
        .emplaceListener<::ll::event::client::ClientStartJoinLevelEvent>(
            [](::ll::event::client::ClientStartJoinLevelEvent& event) {
                g_joiningLocalServer.store(event.isJoiningLocalServer(), std::memory_order_relaxed);
            }
        );
    static auto joinListener = ::ll::event::EventBus::getInstance()
        .emplaceListener<::ll::event::client::ClientJoinLevelEvent>(
            [](::ll::event::client::ClientJoinLevelEvent& event) {
                if (g_joiningLocalServer.load(std::memory_order_relaxed)) return;
                try {
                    auto const content = loc::tr(
                        event.player().getLocaleCode(),
                        "[StructFix] 副机模式：静默加载与侦测器屏蔽不生效",
                        "[StructFix] Guest mode: silence & observer mute inactive"
                    );
                    event.self().getGuiData()->displayClientMessage(
                        std::string(content), std::nullopt, false
                    );
                } catch (...) {
                }
            }
        );
    static auto blockChangedListener = ::ll::event::EventBus::getInstance()
        .emplaceListener<::ll::event::world::BlockChangedEvent>(
            [](::ll::event::world::BlockChangedEvent& event) {
                // v7: preview dirty tracking (cheap: 6 bounds compares).
                try {
                    auto const& p = event.pos();
                    max_preview::noteBlockChanged(p.x, p.y, p.z);
                } catch (...) {
                }
                auto const& previous = event.previousBlock();
                auto const& next     = event.newBlock();
                if (!SilenceManager::isComparatorBlock(previous) && !SilenceManager::isComparatorBlock(next)) {
                    return;
                }
                auto const oldLit = SilenceManager::comparatorLit(previous);
                auto const newLit = SilenceManager::comparatorLit(next);
                if (oldLit && newLit && *oldLit && !*newLit) {
                    if (g_logEnabled.load(std::memory_order_relaxed) && g_comparatorLogCount < 10) {
                        ++g_comparatorLogCount;
                        auto& logger = ::ll::mod::NativeMod::current()->getLogger();
                        logger.warn(
                            "[StructFix] comparator lit->unlit at ({},{},{}) {} -> {}",
                            event.pos().x, event.pos().y, event.pos().z,
                            previous.getTypeName(), next.getTypeName()
                        );
                    }
                }
            }
        );
    (void)commandListener;
    (void)tickListener;
    (void)exitListener;
    (void)blockChangedListener;
}

// --- Vanilla "Waterlog Blocks" option repair ---------------------------------------
// Vanilla's StructureEditorData::save(0x776ade0) / load(0x776a560) only persist the
// mSettings fields at 0x90 (ignoreEntities) and 0x92 (removeBlocks). The flag at
// 0x93 (mIsWaterLogged, the "水涝方块" toggle) is never written nor read, so the
// toggle resets whenever the UI is reopened. v0.18 tried to force the flag on for
// every packet and every placeInWorld call, but structures saved while the option
// was off have no secondary (liquid) layer: enabling the vanilla load path makes it
// read that missing layer and drop water at drifted positions, waterlogging nearby
// comparators/repeaters at random. So v0.19 only fixes the persistence bug (toggle
// now works) and keeps our own extra-layer cleanup as the actual replacement fix.
constexpr char const* kWaterloggedTag = "isWaterLogged";

// These functions are MCNAPI and absent from the runtime symbol database (v0.18's
// SymbolView hooks logged "Couldn't find: ..." and silently stayed inactive). Locate
// them by RVA in the 1.26.60.05 client and verify the prologue before hooking; on a
// different binary the address resolves to 0 and the hook is skipped safely.
constexpr std::uintptr_t kEditorDataSaveRva = 0x776ade0;
constexpr std::uintptr_t kEditorDataLoadRva = 0x776a560;

std::uintptr_t resolveVanillaRva(std::uintptr_t rva, unsigned char const* expected, std::size_t size) {
    auto const* base = reinterpret_cast<unsigned char const*>(::GetModuleHandleW(nullptr));
    if (base == nullptr) {
        return 0;
    }
    auto const* dos = reinterpret_cast<::IMAGE_DOS_HEADER const*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return 0;
    }
    auto const* nt = reinterpret_cast<::IMAGE_NT_HEADERS const*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || rva + size > nt->OptionalHeader.SizeOfImage) {
        return 0;
    }
    auto const* p = base + rva;
    if (std::memcmp(p, expected, size) != 0) {
        return 0;
    }
    return reinterpret_cast<std::uintptr_t>(p);
}

std::uintptr_t editorDataSaveAddress() {
    static std::uintptr_t const addr = [] {
        static constexpr unsigned char prologue[] = {
            0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56,
            0x57, 0x53, 0x48, 0x81, 0xEC, 0x78, 0x03, 0x00, 0x00
        };
        return resolveVanillaRva(kEditorDataSaveRva, prologue, sizeof(prologue));
    }();
    return addr;
}

std::uintptr_t editorDataLoadAddress() {
    static std::uintptr_t const addr = [] {
        static constexpr unsigned char prologue[] = {
            0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56,
            0x57, 0x53, 0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00
        };
        return resolveVanillaRva(kEditorDataLoadRva, prologue, sizeof(prologue));
    }();
    return addr;
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    StructureEditorDataSaveHook,
    ::ll::memory::HookPriority::Normal,
    ::StructureEditorData,
    editorDataSaveAddress(),
    void,
    ::CompoundTag& tag
) {
    origin(tag);
    tag.putBoolean(kWaterloggedTag, this->mSettings->mIsWaterLogged);
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    StructureEditorDataLoadHook,
    ::ll::memory::HookPriority::Normal,
    ::StructureEditorData,
    editorDataLoadAddress(),
    void,
    ::CompoundTag const& tag,
    ::DataLoadHelper& dataLoadHelper
) {
    origin(tag, dataLoadHelper);
    // Only override when our key exists; otherwise do not clobber a value the
    // structure block update packet just applied.
    if (tag.contains(kWaterloggedTag)) {
        auto const& variant = tag.at(kWaterloggedTag);
        if (variant.hold<::ByteTag>()) {
            this->mSettings->mIsWaterLogged = variant.get<::ByteTag>().data != 0;
        }
    }
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    StructurePlaceInWorldHook,
    ::ll::memory::HookPriority::Normal,
    ::StructureTemplate,
    static_cast<PlaceInWorldFn>(&::StructureTemplate::placeInWorld),
    void,
    ::BlockSource& region,
    ::BlockPalette const& palette,
    ::BlockPos const& position,
    ::StructureSettings const& settings,
    ::StructureTelemetryServerData* telemetry,
    bool updateItemData
) {
    auto& sm = SilenceManager::getInstance();
    bool outer = !sm.inPlacementWindow();
    if (outer) {
        g_windowSetBlocks = 0;
        g_windowExtraSet = 0;
        g_windowNeighborsSuppressed = 0;
        g_sampleLogCount = 0;
        g_neighborSampleLogCount = 0;
        g_comparatorLogCount = 0;
        g_placeHasBounds = false;
        g_waterClearLogCount = 0;
        g_dustLogCount = 0;
        g_placementPositions.clear();
        g_placementExtraTouched.clear();
    }
    sm.enterPlacement(region, position, settings);
    struct PlacementGuard {
        ~PlacementGuard() {
            SilenceManager::getInstance().leavePlacement();
        }
    } guard;
    // Never force vanilla's "Waterlog Blocks" flag here. Structures saved while the
    // option was off carry no secondary (liquid) layer, and turning the vanilla load
    // path on makes it place water at drifted positions. Our own extra-layer cleanup
    // below handles the stale water instead.
    if (settings.mIsWaterLogged) {
        g_waterlogForcedCount.fetch_add(1, std::memory_order_relaxed);
    }
    origin(region, palette, position, settings, telemetry, updateItemData);
    if (outer) {
        if (g_placeHasBounds) {
            sm.tightenCurrentZoneBounds(
                ::BlockPos{g_placeMinX, g_placeMinY, g_placeMinZ},
                ::BlockPos{g_placeMaxX, g_placeMaxY, g_placeMaxZ}
            );
        }
        if (sm.waterlogEnabled()) {
            clearStaleWaterloggedCells(region);
        }
        sm.finishPlacement(region);
        sm.holdLoadingTorchBurnout(region);
        g_serverTickAtPlacement.store(g_serverTick.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    if (!outer) {
        return;
    }
    auto windows = g_windowCount.fetch_add(1, std::memory_order_relaxed) + 1;
    if (g_logEnabled.load(std::memory_order_relaxed)) {
        auto& logger = ::ll::mod::NativeMod::current()->getLogger();
        logger.info(
            "[StructFix] structure placed at ({},{},{}): {} setBlock, extra={}, waterCleared={} vanillaWaterlog={} dustHeld={}, neighborSuppressed={}, windows={}, freeze={}gt, observer={}gt, zones={}, torchesHeld={}",
            position.x, position.y, position.z,
            g_windowSetBlocks,
            g_windowExtraSet,
            g_waterClearedCount.load(std::memory_order_relaxed),
            g_waterlogForcedCount.load(std::memory_order_relaxed),
            g_dustHoldCount.load(std::memory_order_relaxed),
            g_windowNeighborsSuppressed, windows,
            sm.freezeTicks(), sm.observerTicks(), sm.activeZoneCount(), sm.torchHeldCount()
        );
    }
}

using CircuitEvaluateFn = void (::CircuitSystem::*)(::BlockSource*);

LL_AUTO_TYPE_INSTANCE_HOOK(
    CircuitSystemEvaluateHook,
    ::ll::memory::HookPriority::Normal,
    ::CircuitSystem,
    static_cast<CircuitEvaluateFn>(&::CircuitSystem::evaluate),
    void,
    ::BlockSource* region
) {
    auto&      sm     = SilenceManager::getInstance();
    // Structure-load comparator repair only: keep the virtual container input in place
    // while the captured comparators finish loading. evaluate runs unchanged otherwise.
    bool const active = region != nullptr && sm.filterEnabled() && sm.activeZoneCount() > 0;
    if (active) {
        sm.pinComparatorCapacitors(*region);
    }
    if (region != nullptr && sm.filterEnabled()) {
        // Self-powered (burnout) torches loaded unlit must not restart their 1.6 s
        // half-pulse burst from a fresh capacitor counter (issue #1).
        sm.holdLoadingTorchBurnout(*region);
    }
    origin(region);
    if (active) {
        sm.verifyComparatorCapacitors(*region);
    }
}

using CircuitUpdateBlocksFn = void (::CircuitSystem::*)(::BlockSource&, ::BlockPos const&);

LL_AUTO_TYPE_INSTANCE_HOOK(
    CircuitSystemUpdateBlocksHook,
    ::ll::memory::HookPriority::Normal,
    ::CircuitSystem,
    static_cast<CircuitUpdateBlocksFn>(&::CircuitSystem::updateBlocks),
    void,
    ::BlockSource& region,
    ::BlockPos const& chunkPos
) {
    auto& sm = SilenceManager::getInstance();
    // Keep running the scene-graph update so player edits rebuild connections for
    // redstone wire / repeaters / comparators.
    origin(region, chunkPos);
    if (sm.filterEnabled()) {
        sm.holdLoadingTorchBurnout(region);
    }
    if (sm.filterEnabled() && sm.activeZoneCount() > 0) {
        // The dependency pass (container detection) runs before the capacitor phase;
        // re-apply the virtual value right after it so a missing container cannot
        // reset the analog input to 0.
        sm.pinComparatorCapacitors(region);
    }
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    BlockSourceSetBlockVirtualHook,
    ::ll::memory::HookPriority::Normal,
    ::BlockSource,
    static_cast<SetBlockVirtualFn>(&::BlockSource::$setBlock),
    bool,
    ::BlockPos const& pos,
    ::Block const& block,
    int updateFlags,
    ::ActorBlockSyncMessage const* syncMsg,
    ::BlockChangeContext const& changeSourceContext
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.inPlacementWindow()) {
        recordPlacementPos(pos);
    }
    if (sm.inPlacementWindow() && SilenceManager::isComparatorBlock(block)) {
        sm.noteComparatorPlaced(pos);
    }
    if (shouldHoldDustState(sm, *this, pos, getBlock(pos), block)) {
        g_dustHoldCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    if (sm.inPlacementWindow()) {
        ++g_windowSetBlocks;
        // Keep the neighbour flag: liquids/waterlogged cells and other blocks must receive
        // their normal neighbour updates while the structure loads. Observers are filtered
        // individually in the neighbourChanged hooks instead.
        logSample("virtual", pos, block, updateFlags, updateFlags);
    }
    return origin(pos, block, updateFlags, syncMsg, changeSourceContext);
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    BlockSourceSetBlockActorHook,
    ::ll::memory::HookPriority::Normal,
    ::BlockSource,
    static_cast<SetBlockActorFn>(&::BlockSource::setBlock),
    bool,
    ::BlockPos const& pos,
    ::Block const& block,
    int updateFlags,
    ::std::shared_ptr<::BlockActor> blockEntity,
    ::ActorBlockSyncMessage const* syncMsg,
    ::BlockChangeContext const& changeSourceContext
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.inPlacementWindow()) {
        recordPlacementPos(pos);
    }
    if (sm.inPlacementWindow() && SilenceManager::isComparatorBlock(block)) {
        sm.noteComparatorPlaced(pos);
    }
    if (shouldHoldDustState(sm, *this, pos, getBlock(pos), block)) {
        g_dustHoldCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    if (sm.inPlacementWindow()) {
        ++g_windowSetBlocks;
        logSample("actor", pos, block, updateFlags, updateFlags);
    }
    return origin(pos, block, updateFlags, std::move(blockEntity), syncMsg, changeSourceContext);
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    BlockSourceSetExtraBlockHook,
    ::ll::memory::HookPriority::Normal,
    ::BlockSource,
    static_cast<SetExtraBlockFn>(&::BlockSource::$setExtraBlock),
    bool,
    ::BlockPos const& pos,
    ::Block const& block,
    int updateFlags
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.inPlacementWindow()) {
        recordPlacementPos(pos);
    }
    if (sm.inPlacementWindow() && SilenceManager::isComparatorBlock(block)) {
        sm.noteComparatorPlaced(pos);
    }
    if (sm.inPlacementWindow()) {
        g_placementExtraTouched.insert(packPos(pos));
        ++g_windowExtraSet;
        if ((updateFlags & 0x01) != 0) {
            logSample("extra", pos, block, updateFlags, updateFlags);
        }
    }
    return origin(pos, block, updateFlags);
}

using SetBlockRetainFn = bool (::BlockSource::*)(::BlockPos const&, ::Block const&, int);
using SetExtraBlockSimpleFn = bool (::BlockSource::*)(::BlockPos const&, ::Block const&);

LL_AUTO_TYPE_INSTANCE_HOOK(
    BlockSourceSetBlockRetainHook,
    ::ll::memory::HookPriority::Normal,
    ::BlockSource,
    static_cast<SetBlockRetainFn>(&::BlockSource::setBlockAndRetainCompatibleBlockActor),
    bool,
    ::BlockPos const& pos,
    ::Block const& block,
    int updateFlags
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.inPlacementWindow()) {
        recordPlacementPos(pos);
    }
    if (sm.inPlacementWindow() && SilenceManager::isComparatorBlock(block)) {
        sm.noteComparatorPlaced(pos);
    }
    if (shouldHoldDustState(sm, *this, pos, getBlock(pos), block)) {
        g_dustHoldCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return origin(pos, block, updateFlags);
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    BlockSourceSetExtraBlockSimpleHook,
    ::ll::memory::HookPriority::Normal,
    ::BlockSource,
    static_cast<SetExtraBlockSimpleFn>(&::BlockSource::setExtraBlockSimple),
    bool,
    ::BlockPos const& pos,
    ::Block const& block
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.inPlacementWindow()) {
        g_placementExtraTouched.insert(packPos(pos));
        ++g_windowExtraSet;
    }
    return origin(pos, block);
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    BlockSourceNeighborChangedHook,
    ::ll::memory::HookPriority::Normal,
    ::BlockSource,
    static_cast<NeighborChangedFn>(&::BlockSource::neighborChanged),
    void,
    ::BlockPos const& neighPos,
    ::BlockPos const& myPos,
    ::NeighborChangeHistory const& history
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.filterEnabled()) {
        // Same proven mechanism for both: suppress neighbour updates whose endpoint is
        // an observer. During structure placement this covers the short observer window;
        // the persistent observer mute extends it to the whole world or one chunk.
        // Only the observer endpoint is filtered, never evaluate / capacitor fields / tick.
        bool const neighObs  = SilenceManager::isObserverBlock((*this).getBlock(neighPos));
        bool const myObs     = SilenceManager::isObserverBlock((*this).getBlock(myPos));
        bool const silenced  = (neighObs && sm.isObserverSilencedBy(*this, neighPos, myPos))
                            || (myObs && sm.isObserverSilencedBy(*this, myPos, neighPos));
        if (silenced) {
            ++g_windowNeighborsSuppressed;
            logNeighborSample(*this, myPos, neighPos);
            return;
        }
    }
    origin(neighPos, myPos, history);
}

bool isPrunableRedstoneBlock(::Block const& block) {
    return SilenceManager::isRedstoneComponent(block) && !SilenceManager::isInputSource(block);
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    TickingQueueAddHook,
    ::ll::memory::HookPriority::Normal,
    ::BlockTickingQueue,
    static_cast<TickingQueueAddFn>(&::BlockTickingQueue::add),
    void,
    ::BlockSource& region,
    ::BlockPos const& pos,
    ::Block const& block,
    int tickDelay,
    int priorityOffset
) {
    auto& sm = SilenceManager::getInstance();
    // Placement window drops newly scheduled redstone ticks for non-exempt redstone
    // components (observers, dust and all consumers are exempt). The comparator freeze
    // does not drop ticks: only the captured comparator's own tick is deferred at runtime.
    if (sm.filterEnabled() && isPrunableRedstoneBlock(block)
        && sm.inPlacementWindow() && !SilenceManager::isFreezeExemptBlock(block)) {
        return;
    }
    origin(region, pos, block, tickDelay, priorityOffset);
}

using BlockQueuedTickFn      = void (::Block::*)(::BlockSource&, ::BlockPos const&, ::Random&) const;
using BlockNeighborChangedFn = void (::Block::*)(::BlockSource&, ::BlockPos const&, ::BlockPos const&) const;
using BlockOnStateChangeFn   = void (::Block::*)(
    ::BlockSource&,
    ::BlockPos const&,
    ::Block const&,
    ::BlockChangeContext const&
) const;

LL_AUTO_TYPE_INSTANCE_HOOK(
    BlockNeighborChangedHook,
    ::ll::memory::HookPriority::Normal,
    ::Block,
    static_cast<BlockNeighborChangedFn>(&::Block::neighborChanged),
    void,
    ::BlockSource& region,
    ::BlockPos const& pos,
    ::BlockPos const& neighborPos
) {
    auto& sm = SilenceManager::getInstance();
    if (sm.filterEnabled()) {
        // Structure-load observer window or persistent observer mute: suppress only
        // notifications whose endpoint is an observer, leaving liquids/dust/consumers live.
        bool const posObs     = SilenceManager::isObserverBlock(region.getBlock(pos));
        bool const neighborObs = SilenceManager::isObserverBlock(region.getBlock(neighborPos));
        if ((posObs && sm.isObserverSilencedBy(region, pos, neighborPos))
            || (neighborObs && sm.isObserverSilencedBy(region, neighborPos, pos))) {
            return;
        }
    }
    origin(region, pos, neighborPos);
}

LL_AUTO_TYPE_INSTANCE_HOOK(
    BlockOnStateChangeHook,
    ::ll::memory::HookPriority::Normal,
    ::Block,
    static_cast<BlockOnStateChangeFn>(&::Block::onStateChange),
    void,
    ::BlockSource& region,
    ::BlockPos const& pos,
    ::Block const& previousBlock,
    ::BlockChangeContext const& changeSourceContext
) {
    auto& sm = SilenceManager::getInstance();
    bool pause = false;
    if (sm.filterEnabled()) {
        // Observers loaded by the structure (observer window) or covered by the persistent
        // mute stay silent; other blocks keep their callback.
        bool const nowObs  = SilenceManager::isObserverBlock(region.getBlock(pos));
        bool const prevObs = SilenceManager::isObserverBlock(previousBlock);
        if (nowObs || prevObs) {
            if (sm.isObserverSilencedAt(region, pos)) {
                pause = true;
            }
        }
    }
    if (pause) {
        return;
    }
    origin(region, pos, previousBlock, changeSourceContext);
}


} // namespace

StructFixMod& StructFixMod::getInstance() {
    static StructFixMod instance;
    return instance;
}

bool StructFixMod::load() {
    auto configPath = getSelf().getConfigDir() / "config.json";
    SilenceManager::getInstance().loadConfig(configPath.string());
    max_preview::initialize();
    getSelf().getLogger().info("StructFix loading (v0.1.3: structure-block-look preview lighting, F9 transparent PNG screenshot, fluid face fixes, obmute, rule-based load configuration, structure-load repairs, self-drawn structure-window preview)");
    return true;
}

bool StructFixMod::enable() {
    auto& logger = getSelf().getLogger();
    logger.info("=============================================");
    logger.info(" StructFix v0.1.3 - structure-block-look preview lighting; F9 transparent PNG screenshot; fluid fixes; obmute; unified /structfix rule configuration; structure-load repairs; self-drawn structure-window preview");
    logger.info(" Commands: /structfix status | on | off | obmute on|off | rule load observer <gt> | rule load comparator <gt> | rule load waterclean <true|false> | rule load blockspawn <true|false> | rule obmute <world|chunk> | rule feedback <true|false> | rule preview <true|false> | rule preview bboxf10 <true|false> | rule preview resetview <true|false> | rule preview pistonduration <gt> | rule preview smoothlight <true|false> | rule preview supersample <true|false>");
    logger.info(" Preview hotkeys (structure editor screen / F10): 1/2/3/4 = south/east/north/west view, 5/6 = top/bottom view, 0 = default iso; same key again = flip to the opposite face on that axis; F = flip 90; drag = user view");
    logger.info("=============================================");
    logger.info(fmt::format(
        "[StructFix] vanilla waterlog toggle hooks: save=0x{:x} load=0x{:x} (0 = prologue mismatch, hook skipped)",
        editorDataSaveAddress(),
        editorDataLoadAddress()
    ));
    registerListeners();
    return true;
}

bool StructFixMod::disable() {
    getSelf().getLogger().info("StructFix disabling");
    ::structfix::max_preview::uninstallShotCaptureHooks();
    return true;
}

} // namespace structfix

LL_REGISTER_MOD(structfix::StructFixMod, structfix::StructFixMod::getInstance());
