#include "mod/SilenceManager.h"
#include "mod/Localization.h"
#include "mod/MaxPreview.h"
#include "mod/PistonArmPreview.h"
#include "mod/preview/ShotCapture.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <utility>

#include <fmt/format.h>

#include "ll/api/mod/NativeMod.h"

#include "mc/deps/core/string/HashedString.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockType.h"
#include "mc/world/level/block/actor/BlockActor.h"
#include "mc/world/level/block/actor/BlockActorType.h"
#include "mc/world/level/block/actor/ComparatorBlockActor.h"
#include "mc/world/level/block/states/BlockState.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/dimension/DimensionType.h"
#include "mc/world/redstone/circuit/CircuitSceneGraph.h"
#include "mc/world/redstone/circuit/CircuitSystem.h"
#include "mc/world/redstone/circuit/components/BaseCircuitComponent.h"
#include "mc/world/redstone/circuit/components/CircuitComponentType.h"
#include "mc/world/redstone/circuit/components/ComparatorCapacitor.h"
#include "mc/world/redstone/circuit/components/ProducerComponent.h"
#include "mc/world/redstone/circuit/components/RedstoneTorchCapacitor.h"
#include "mc/world/level/levelgen/structure/StructureSettings.h"

namespace structfix {

namespace {

thread_local int                g_placementDepth     = 0;
thread_local std::uint64_t      g_currentZoneId      = 0;
thread_local std::vector<::BlockPos> g_placedComparators;
thread_local ::Level*          g_placementLevel    = nullptr;

std::string readTextFile(std::string const& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool findJsonValuePos(std::string const& text, std::string const& key, std::size_t& valuePos) {
    std::string const needle = "\"" + key + "\"";
    auto const        k      = text.find(needle);
    if (k == std::string::npos) {
        return false;
    }
    auto const colon = text.find(':', k + needle.size());
    if (colon == std::string::npos) {
        return false;
    }
    std::size_t p = colon + 1;
    while (p < text.size() && std::isspace(static_cast<unsigned char>(text[p])) != 0) {
        ++p;
    }
    valuePos = p;
    return true;
}

bool readJsonBool(std::string const& text, std::string const& key, bool fallback) {
    std::size_t p = 0;
    if (!findJsonValuePos(text, key, p)) {
        return fallback;
    }
    if (text.compare(p, 4, "true") == 0) {
        return true;
    }
    if (text.compare(p, 5, "false") == 0) {
        return false;
    }
    if (p < text.size() && text[p] == '1') {
        return true;
    }
    if (p < text.size() && text[p] == '0') {
        return false;
    }
    return fallback;
}

int readJsonInt(std::string const& text, std::string const& key, int fallback) {
    std::size_t p = 0;
    if (!findJsonValuePos(text, key, p)) {
        return fallback;
    }
    bool neg = false;
    if (p < text.size() && text[p] == '-') {
        neg = true;
        ++p;
    }
    int  value = 0;
    bool any   = false;
    while (p < text.size() && text[p] >= '0' && text[p] <= '9') {
        value = value * 10 + (text[p] - '0');
        ++p;
        any = true;
    }
    if (!any) {
        return fallback;
    }
    return neg ? -value : value;
}

std::string readJsonString(std::string const& text, std::string const& key, std::string fallback) {
    std::size_t p = 0;
    if (!findJsonValuePos(text, key, p) || p >= text.size() || text[p] != '"') {
        return fallback;
    }
    ++p;
    std::string value;
    while (p < text.size() && text[p] != '"') {
        value.push_back(text[p]);
        ++p;
    }
    return value.empty() ? fallback : value;
}

std::vector<std::string> snapshotNearTypes(::BlockSource const& region, ::BlockPos const& center) {
    std::vector<std::string> out;
    out.reserve(27);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                auto const& b = region.getBlock(::BlockPos{center.x + dx, center.y + dy, center.z + dz});
                out.emplace_back(b.getTypeName());
            }
        }
    }
    return out;
}

// The redstone circuit keeps every live component in the dimension's scene graph,
// keyed by block position. Linear scan avoids depending on std::hash<BlockPos>.
::ComparatorCapacitor* findComparatorCapacitor(::BlockSource& region, ::BlockPos const& pos) {
    ::Dimension& dim = region.mDimension;
    ::CircuitSystem* system = dim.mCircuitSystem.get();
    if (system == nullptr) {
        return nullptr;
    }
    for (auto const& entry : system->mSceneGraph->mAllComponents) {
        if (entry.first.x != pos.x || entry.first.y != pos.y || entry.first.z != pos.z) {
            continue;
        }
        ::BaseCircuitComponent* component = entry.second.get();
        if (component == nullptr) {
            return nullptr;
        }
        if (component->getCircuitComponentType() != ::CircuitComponentType::ComparatorCapacitor) {
            return nullptr;
        }
        return static_cast<::ComparatorCapacitor*>(component);
    }
    return nullptr;
}

// Rear input a comparator needs so that its evaluation yields `output`.
// Compare mode: output == rear (when side <= rear). Subtract mode: output == rear - max(side).
int virtualRearAnalog(::ComparatorCapacitor& cap, int output) {
    int side = static_cast<int>(cap.mSideStrengths);
    side     = std::max(side, static_cast<int>(cap.mSideAnalogStrengthLeft));
    side     = std::max(side, static_cast<int>(cap.mSideAnalogStrengthRight));
    side     = std::max(side, 0);
    int rear = output;
    if (cap.mMode == ::ComparatorCapacitor::Mode::SubtractMode) {
        rear = output + side;
    }
    return std::clamp(rear, 1, 15);
}

} // namespace

SilenceManager& SilenceManager::getInstance() {
    static SilenceManager instance;
    return instance;
}

bool SilenceManager::isComparatorBlock(::Block const& block) {
    return block.getTypeName().find("comparator") != std::string::npos;
}

SilenceManager::RedstoneRole SilenceManager::redstoneRole(::Block const& block) {
    auto const& name = block.getTypeName();

    // Consumers: blocks that actuate or consume a redstone signal.
    static char const* const consumers[] = {
        "piston",         "moving_block", "redstone_lamp", "dispenser",  "dropper",
        "hopper",         "copper_bulb",  "crafter",       "note_block", "tnt",
        "command_block",  "rail",         "bell",          "door",       "fence_gate",
    };
    for (char const* keyword : consumers) {
        if (name.find(keyword) != std::string::npos) {
            return RedstoneRole::Consumer;
        }
    }

    // Signal / logic components: sources, wires, repeaters, comparators, torches.
    static char const* const signals[] = {
        "comparator",        "repeater",       "redstone",       "observer",
        "lever",             "button",         "pressure_plate", "tripwire_hook",
        "daylight_detector", "target",         "sculk_sensor",   "calibrated_sculk_sensor",
        "lightning_rod",     "trapped_chest",  "lectern",        "jukebox",
    };
    for (char const* keyword : signals) {
        if (name.find(keyword) != std::string::npos) {
            return RedstoneRole::Signal;
        }
    }
    return RedstoneRole::None;
}

bool SilenceManager::isRedstoneComponent(::Block const& block) {
    return redstoneRole(block) != RedstoneRole::None;
}

bool SilenceManager::isObserverBlock(::Block const& block) {
    return block.getTypeName().find("observer") != std::string::npos;
}

bool SilenceManager::isFreezeExemptBlock(::Block const& block) {
    auto const& name = block.getTypeName();
    // Observers run their own 2-tick pulse timer and must stay responsive to block changes;
    // redstone wire must keep updating its redstone_signal block state (render + power) from
    // the circuit so the comparator's virtual output is visible on connected dust immediately.
    if (name.find("observer") != std::string::npos || name.find("redstone_wire") != std::string::npos) {
        return true;
    }
    // Consumer components (dispensers, pistons, lamps, doors, ...) are no longer frozen:
    // they must react to external activation immediately even while a comparator is pinned.
    return redstoneRole(block) == RedstoneRole::Consumer;
}

bool SilenceManager::isInputSource(::Block const& block) {
    auto const& name = block.getTypeName();
    static char const* const inputs[] = {
        "button",
        "lever",
        "pressure_plate",
        "tripwire_hook",
        "sculk_sensor",
        "daylight_detector",
        "target",
    };
    for (char const* keyword : inputs) {
        if (name.find(keyword) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::optional<bool> SilenceManager::comparatorLit(::Block const& block) {
    auto const& name = block.getTypeName();
    if (name.find("unpowered_comparator") != std::string::npos) {
        return false;
    }
    if (name.find("powered_comparator") != std::string::npos) {
        return true;
    }
    static ::HashedString const litName("output_lit_bit");
    ::BlockState const*         state = block.getBlockType().getBlockState(litName);
    if (state == nullptr) {
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true)) {
            if (auto mod = ::ll::mod::NativeMod::current()) {
                mod->getLogger().warn(
                    "[StructFix] comparator block state 'output_lit_bit' not found; falling back to block type name"
                );
            }
        }
        return std::nullopt;
    }
    return block.getState<bool>(*state);
}

bool SilenceManager::inPlacementWindow() const {
    return g_placementDepth > 0;
}

void SilenceManager::loadConfig(std::string const& path) {
    mConfigPath = path;
    std::string content = readTextFile(path);
    if (content.empty()) {
        saveConfig();
        return;
    }
    mEnabled.store(readJsonBool(content, "enabled", true), std::memory_order_relaxed);
    int const configVersion = readJsonInt(content, "configVersion", 1);
    int       ticks         = std::clamp(readJsonInt(content, "freezeTicks", 2), 0, 400);
    if (configVersion < 3 && (ticks == 80 || ticks == 20)) {
        // v0.15 defaulted to 80 ticks and v0.16 to 20 ticks. With the virtual comparator
        // capacitor holding the signal, 2 ticks is enough; migrate old defaults to 2.
        ticks = 2;
    }
    mFreezeTicks.store(ticks, std::memory_order_relaxed);
    // v0.18: observer silence is a tick window that continues after placeInWorld returns.
    mObserverTicks.store(std::clamp(readJsonInt(content, "observerTicks", 2), 0, 400), std::memory_order_relaxed);
    mDustHold.store(readJsonBool(content, "dustHold", true), std::memory_order_relaxed);
    // v0.18 turned the proven extra-layer cleanup off by default and tried to force
    // vanilla's "Waterlog Blocks" flag on instead. That vanilla load path writes the
    // water layer at drifted positions for structures saved with the option off, so
    // restore our own cleanup as the default (configVersion < 5 migrates old files).
    // The user-facing switch is "/structfix rule load waterclean". Accept the old
    // "waterlogFallback" key from v0.19 configs, but the default stays ON.
    bool waterlog = readJsonBool(content, "waterlog", readJsonBool(content, "waterlogFallback", true));
    if (configVersion < 5) {
        waterlog = true;
    }
    mWaterlog.store(waterlog, std::memory_order_relaxed);
    mConstructs.store(readJsonBool(content, "constructs", true), std::memory_order_relaxed);
    // "feedback" replaces "announce"; accept the old key so existing
    // configs keep their choice, and saveConfig rewrites it as "feedback".
    mFeedback.store(readJsonBool(content, "feedback", readJsonBool(content, "announce", true)), std::memory_order_relaxed);
    // The active observer-input mute is transient by design: always load as Off so a
    // stale mute never carries into a new world. The default scope rule is persistent.
    mObserverMuteScope.store(ObserverMuteScope::Off, std::memory_order_relaxed);
    mObserverMuteRule.store(
        readJsonString(content, "obmuteRule", "chunk") == "world"
            ? ObserverMuteRule::World
            : ObserverMuteRule::Chunk,
        std::memory_order_relaxed
    );
    // v0.5.3-v19.8: smooth piston animation duration (game ticks, 0 = off).
    // Shared key "pistonDuration" in config.json; applied to the preview
    // module's visual clock (PistonArmPreview::setPistonAnimDuration).
    {
        float dur = 4.0f;
        std::size_t vp = 0;
        if (findJsonValuePos(content, "pistonDuration", vp)) {
            try {
                char const* begin = content.c_str() + vp;
                char*       end   = nullptr;
                double      v     = std::strtod(begin, &end);
                if (end != begin) dur = static_cast<float>(v);
            } catch (...) {
            }
        }
        // configVersion < 15: old defaults were 2 gt and smoothLight = false;
        // migrate old configs to the new defaults (4 gt, smoothLight on).
        if (configVersion < 15) dur = 4.0f;
        if (dur < 0.0f) dur = 0.0f;
        if (dur > 4.0f) dur = 4.0f; // range 0..4 ticks
        ::structfix::max_preview::setPistonAnimDuration(dur);
    }
    // Per-vertex ambient occlusion ("smooth lighting").  Default true
    // (configVersion < 15 migrates old configs from the historical false).
    // (The retired "directionLight" key is ignored if still present in an old
    // config.json -- the switch itself was removed on 2027-01-02 after
    // measurement showed both modes rendered identically.)
    {
        bool on = readJsonBool(content, "smoothLight", true);
        if (configVersion < 15) on = true;
        ::structfix::max_preview::setSmoothLight(on);
    }
    // Preview rule toggles persist too, so "/structfix rule preview ..." choices
    // survive a game restart. Defaults mirror the globals in MaxPreview.cpp.
    ::structfix::max_preview::setPreviewEnabled(readJsonBool(content, "previewEnabled", true));
    ::structfix::max_preview::setBboxInF10(readJsonBool(content, "bboxInF10", false));
    ::structfix::max_preview::setResetViewOnExit(readJsonBool(content, "resetViewOnExit", true));
    ::structfix::max_preview::setShotSupersample(readJsonBool(content, "shotSupersample", false));
    saveConfig();
}

void SilenceManager::saveConfig() const {
    if (mConfigPath.empty()) {
        return;
    }
    std::error_code ec;
    auto const      parent = std::filesystem::path(mConfigPath).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream out(mConfigPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        return;
    }
    out << "{\n"
        << "  \"configVersion\": 15,\n"
        << "  \"enabled\": " << (filterEnabled() ? "true" : "false") << ",\n"
        << "  \"freezeTicks\": " << freezeTicks() << ",\n"
        << "  \"observerTicks\": " << observerTicks() << ",\n"
        << "  \"dustHold\": " << (dustHoldEnabled() ? "true" : "false") << ",\n"
        << "  \"waterlog\": " << (waterlogEnabled() ? "true" : "false") << ",\n"
        << "  \"constructs\": " << (constructsBlocked() ? "true" : "false") << ",\n"
        << "  \"obmuteRule\": \"" << (observerMuteRule() == ObserverMuteRule::World ? "world" : "chunk") << "\",\n"
        << "  \"feedback\": " << (feedbackEnabled() ? "true" : "false") << ",\n"
        << "  \"pistonDuration\": " << ::structfix::max_preview::pistonAnimDuration() << ",\n"
        << "  \"smoothLight\": " << (::structfix::max_preview::smoothLight() ? "true" : "false") << ",\n"
        << "  \"previewEnabled\": " << (::structfix::max_preview::previewEnabled() ? "true" : "false") << ",\n"
        << "  \"bboxInF10\": " << (::structfix::max_preview::bboxInF10() ? "true" : "false") << ",\n"
        << "  \"resetViewOnExit\": " << (::structfix::max_preview::resetViewOnExit() ? "true" : "false") << ",\n"
        << "  \"shotSupersample\": " << (::structfix::max_preview::shotSupersample() ? "true" : "false") << "\n"
        << "}\n";
}

void SilenceManager::setFilterEnabled(bool enable) {
    mEnabled.store(enable, std::memory_order_relaxed);
    if (!enable) {
        std::lock_guard lock(mMutex);
        mSilencePendingLevels.clear();
    }
    saveConfig();
}

void SilenceManager::setFreezeTicks(int ticks) {
    int const value = std::clamp(ticks, 0, 400);
    mFreezeTicks.store(value, std::memory_order_relaxed);
    if (value == 0) {
        clearFreezeZones();
    }
    saveConfig();
}

void SilenceManager::setObserverTicks(int ticks) {
    int const value = std::clamp(ticks, 0, 400);
    mObserverTicks.store(value, std::memory_order_relaxed);
    if (value == 0) {
        mObserverTicksLeft.store(0, std::memory_order_relaxed);
        mObserverLevel.store(nullptr, std::memory_order_relaxed);
    }
    saveConfig();
}

void SilenceManager::setWaterlog(bool enable) {
    mWaterlog.store(enable, std::memory_order_relaxed);
    saveConfig();
}

void SilenceManager::setConstructs(bool enable) {
    mConstructs.store(enable, std::memory_order_relaxed);
    saveConfig();
}

void SilenceManager::setFeedbackEnabled(bool enable) {
    mFeedback.store(enable, std::memory_order_relaxed);
    saveConfig();
}

bool SilenceManager::observerWindowActive() const {
    if (!filterEnabled()) {
        return false;
    }
    return g_placementDepth > 0 || mObserverTicksLeft.load(std::memory_order_relaxed) > 0;
}

void SilenceManager::setPlacementRange(int dim, ::BlockPos const& min, ::BlockPos const& max) {
    mRangeDim.store(dim, std::memory_order_relaxed);
    mRangeMinX.store(std::min(min.x, max.x), std::memory_order_relaxed);
    mRangeMinY.store(std::min(min.y, max.y), std::memory_order_relaxed);
    mRangeMinZ.store(std::min(min.z, max.z), std::memory_order_relaxed);
    mRangeMaxX.store(std::max(min.x, max.x), std::memory_order_relaxed);
    mRangeMaxY.store(std::max(min.y, max.y), std::memory_order_relaxed);
    mRangeMaxZ.store(std::max(min.z, max.z), std::memory_order_relaxed);
    mRangeValid.store(true, std::memory_order_relaxed);
}

bool SilenceManager::inPlacementRange(::BlockSource const& region, ::BlockPos const& pos) const {
    if (!mRangeValid.load(std::memory_order_relaxed)) {
        return false;
    }
    if (static_cast<int>(region.getDimensionId()) != mRangeDim.load(std::memory_order_relaxed)) {
        return false;
    }
    return pos.x >= mRangeMinX.load(std::memory_order_relaxed) && pos.x <= mRangeMaxX.load(std::memory_order_relaxed)
        && pos.y >= mRangeMinY.load(std::memory_order_relaxed) && pos.y <= mRangeMaxY.load(std::memory_order_relaxed)
        && pos.z >= mRangeMinZ.load(std::memory_order_relaxed) && pos.z <= mRangeMaxZ.load(std::memory_order_relaxed);
}

bool SilenceManager::torchHoldWindowActive() const {
    if (!filterEnabled()) {
        return false;
    }
    return g_placementDepth > 0 || mTorchHoldTicksLeft.load(std::memory_order_relaxed) > 0;
}

int SilenceManager::holdLoadingTorchBurnout(::BlockSource& region) {
    if (!torchHoldWindowActive()) {
        return 0;
    }
    if (!mRangeValid.load(std::memory_order_relaxed)) {
        return 0;
    }
    if (static_cast<int>(region.getDimensionId()) != mRangeDim.load(std::memory_order_relaxed)) {
        return 0;
    }
    ::Dimension&     dim    = region.mDimension;
    ::CircuitSystem* system = dim.mCircuitSystem.get();
    if (system == nullptr) {
        return 0;
    }
    int held = 0;
    std::lock_guard lock(mMutex);
    for (auto const& entry : system->mSceneGraph->mAllComponents) {
        auto const& pos = entry.first;
        if (!inPlacementRange(region, pos)) {
            continue;
        }
        ::BaseCircuitComponent* component = entry.second.get();
        if (component == nullptr) {
            continue;
        }
        if (component->getCircuitComponentType() != ::CircuitComponentType::RedstoneTorchCapacitor) {
            continue;
        }
        ::Block const&    block    = region.getBlock(pos);
        std::string const typeName = block.getTypeName();
        if (typeName.find("redstone_torch") == std::string::npos) {
            continue;
        }
        bool const unlit = typeName.find("unlit_redstone_torch") != std::string::npos;
        auto*      torch = static_cast<::RedstoneTorchCapacitor*>(component);

        TorchHold* rec = nullptr;
        for (auto& r : mTorchHolds) {
            if (r.x == pos.x && r.y == pos.y && r.z == pos.z) {
                rec = &r;
                break;
            }
        }

        // Lit again (e.g. relit by an external update): nothing left to hold.
        if (!unlit) {
            if (rec != nullptr) {
                rec->resolved = true;
            }
            continue;
        }

        if (rec == nullptr) {
            // Only unlit torches inside the placement range are held, and only when
            // their counter sits below the burnout threshold (a freshly loaded
            // capacitor starts at 0). A torch already past 17 or re-ignitable is left
            // alone: it is not about to replay the half-pulse burst.
            if (torch->mSelfPowerCount >= 17 || torch->mCanReigniteFromBurnout) {
                continue;
            }
            TorchHold r{};
            r.x            = pos.x;
            r.y            = pos.y;
            r.z            = pos.z;
            r.originCount  = torch->mSelfPowerCount;
            r.clampTick    = mWorldTick;
            r.clamped      = true;
            torch->mSelfPowerCount         = 17;
            torch->mCanReigniteFromBurnout = false;
            mTorchHolds.push_back(r);
            ++held;
            mTorchHeld.fetch_add(1, std::memory_order_relaxed);
            if (mTorchLogBudget > 0) {
                --mTorchLogBudget;
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    mod->getLogger().info(
                        "[StructFix] torch burnout held at ({},{},{}) selfPowerCount {} -> 17 (unlit)",
                        pos.x, pos.y, pos.z, r.originCount
                    );
                }
            }
            continue;
        }

        if (rec->resolved) {
            continue;
        }

        int const  countNow    = torch->mSelfPowerCount;
        bool const reigniteNow = torch->mCanReigniteFromBurnout;

        if (countNow > 17 || reigniteNow) {
            // The counter keeps moving on its own: self-powered burned-out torch.
            // Let it walk to 33 (re-ignitable) and then stop; it stays dark and silent.
            // Let it walk to 33 (re-ignitable) and then stop; it stays dark and silent.
            rec->selfPowered = true;
            mTorchSelfPowered.store(true, std::memory_order_relaxed);
            if (countNow >= 33 || reigniteNow) {
                rec->resolved = true;
            }
            continue;
        }

        if (!rec->selfPowered && (mWorldTick - rec->clampTick) >= 2) {
            // A full redstone tick passed without any self-driven increment: the
            // circuit keeps resetting this torch to 0 because an external signal holds
            // it off. Not self-powered -> undo the hold (restore its original counter)
            // so it keeps normal behaviour, and stop tracking it.
            if (rec->clamped && countNow != rec->originCount) {
                torch->mSelfPowerCount         = rec->originCount;
                torch->mCanReigniteFromBurnout = false;
            }
            rec->clamped  = false;
            rec->resolved = true;
            continue;
        }

        // Hold still in effect: an externally suppressed torch has its counter reset
        // to 0 by every circuit pass, so re-apply 17 until classification completes.
        if (countNow < 17) {
            torch->mSelfPowerCount         = 17;
            torch->mCanReigniteFromBurnout = false;
            if (rec->selfPowered) {
                // Unexpected reset of a self-powered torch mid-hold: restart its
                // silent walk and make sure the fallback cap covers it.
                rec->clampTick = mWorldTick;
                int const left = mTorchHoldTicksLeft.load(std::memory_order_relaxed);
                if (left < 36) {
                    mTorchHoldTicksLeft.store(36, std::memory_order_relaxed);
                }
            }
        }
    }

    bool allResolved = !mTorchHolds.empty();
    for (auto const& r : mTorchHolds) {
        if (!r.resolved) {
            allResolved = false;
            break;
        }
    }
    if (allResolved) {
        endTorchHold(&region.getLevel(), "classified");
    }
    return held;
}

void SilenceManager::endTorchHold(::Level* level, char const* reason) {
    if (mTorchHoldTicksLeft.exchange(0, std::memory_order_relaxed) <= 0) {
        return;
    }
    int const held = mTorchHeld.load(std::memory_order_relaxed);
    if (auto mod = ::ll::mod::NativeMod::current()) {
        mod->getLogger().info("[StructFix] torch burnout hold ended: {} torch(es) held ({})", held, reason);
    }
    if (held > 0 && mTorchSelfPowered.load(std::memory_order_relaxed)) {
        mTorchEndLevel.store(level, std::memory_order_relaxed);
        mTorchEndPending.store(true, std::memory_order_relaxed);
    }
}

bool SilenceManager::isObserverSilencedAt(::BlockSource const& region, ::BlockPos const& pos) const {
    if (!filterEnabled()) {
        return false;
    }
    if (observerWindowActive() && inPlacementRange(region, pos)) {
        return true;
    }
    return isObserverMutedAt(region, pos);
}

bool SilenceManager::isObserverSilencedBy(
    ::BlockSource const& region,
    ::BlockPos const&   observerPos,
    ::BlockPos const&   sourcePos
) const {
    if (!filterEnabled()) {
        return false;
    }
    if (observerWindowActive()) {
        if (inPlacementRange(region, observerPos) || inPlacementRange(region, sourcePos)) {
            return true;
        }
    }
    return isObserverMutedAt(region, observerPos);
}

void SilenceManager::broadcastLocalized(
    ::Level*           level,
    std::string const& chinese,
    std::string const& english,
    std::string const& suffixChinese,
    std::string const& suffixEnglish
) const {
    if (!feedbackEnabled() || level == nullptr) {
        return;
    }
    // Keep the candidate texts alive across the whole loop: loc::tr returns a
    // string_view, so binding it to temporaries from `chinese + suffixChinese`
    // leaves a dangling view when the full-expression ends.
    std::string const zhText = chinese + suffixChinese;
    std::string const enText = english + suffixEnglish;
    level->forEachPlayer([&](::Player& player) {
        auto const content = loc::tr(player.getLocaleCode(), zhText, enText);
        player.sendMessage(fmt::format("[StructFix] {}", content));
        return true;
    });
}

bool SilenceManager::isObserverMutedAt(::BlockSource const& region, ::BlockPos const& pos) const {
    auto const scope = observerMuteScope();
    if (scope == ObserverMuteScope::Off) {
        return false;
    }
    if (scope == ObserverMuteScope::World) {
        return true;
    }
    // Chunk scope: match the recorded dimension and 16x16 chunk.
    if (static_cast<int>(region.getDimensionId()) != mObserverMuteDim.load(std::memory_order_relaxed)) {
        return false;
    }
    return (pos.x >> 4) == mObserverMuteChunkX.load(std::memory_order_relaxed)
        && (pos.z >> 4) == mObserverMuteChunkZ.load(std::memory_order_relaxed);
}

void SilenceManager::setObserverMuteRule(ObserverMuteRule rule) {
    mObserverMuteRule.store(rule, std::memory_order_relaxed);
    saveConfig();
}

void SilenceManager::setObserverMute(
    ObserverMuteScope  scope,
    int                dim,
    int                chunkX,
    int                chunkZ,
    std::string const& actor,
    std::string const& noteZh,
    std::string const& noteEn
) {
    auto const previous = mObserverMuteScope.exchange(scope, std::memory_order_relaxed);
    if (scope != ObserverMuteScope::Off) {
        mObserverMuteDim.store(dim, std::memory_order_relaxed);
        mObserverMuteChunkX.store(chunkX, std::memory_order_relaxed);
        mObserverMuteChunkZ.store(chunkZ, std::memory_order_relaxed);
    }
    if (previous == scope) {
        return;
    }
    if (filterEnabled()) {
        bool const off = scope == ObserverMuteScope::Off;
        auto const suffix = [](std::string const& who, std::string const& where) {
            std::string s;
            if (!who.empty()) s = " · " + who;
            if (!where.empty()) s += " · " + where;
            return s;
        };
        broadcastLocalized(
            mLastLevel.load(std::memory_order_relaxed),
            off ? "侦测器屏蔽：关" : "侦测器屏蔽：开",
            off ? "Observer mute: false" : "Observer mute: true",
            off ? std::string{} : suffix(actor, noteZh),
            off ? std::string{} : suffix(actor, noteEn)
        );
    }
}

void SilenceManager::clearObserverMute() {
    mObserverMuteScope.store(ObserverMuteScope::Off, std::memory_order_relaxed);
}

void SilenceManager::clearObserverMuteOnExit() {
    clearObserverMute();
    mLastLevel.store(nullptr, std::memory_order_relaxed);
    mObserverLevel.store(nullptr, std::memory_order_relaxed);
    mObserverTicksLeft.store(0, std::memory_order_relaxed);
    mTorchHoldTicksLeft.store(0, std::memory_order_relaxed);
    mTorchHeld.store(0, std::memory_order_relaxed);
    mTorchSelfPowered.store(false, std::memory_order_relaxed);
    mTorchEndPending.store(false, std::memory_order_relaxed);
    mTorchHintPending.store(false, std::memory_order_relaxed);
    mTorchEndLevel.store(nullptr, std::memory_order_relaxed);
    {
        std::lock_guard lock(mMutex);
        mTorchHolds.clear();
    }
    mRangeValid.store(false, std::memory_order_relaxed);
    clearFreezeZones();
}

void SilenceManager::enterPlacement(
    ::BlockSource&             region,
    ::BlockPos const&          position,
    ::StructureSettings const& settings
) {
    if (g_placementDepth != 0) {
        ++g_placementDepth;
        return;
    }
    ++g_placementDepth;
    g_currentZoneId = 0;
    g_placedComparators.clear();
    g_placementLevel = &region.getLevel();
    // The fallback hold timer opens at placement so the circuit hooks that run right
    // after placeInWorld can still clamp the freshly loaded torches; it is ended early
    // as soon as every held torch is classified (no self-powered torch: ends together
    // with the observer/comparator windows) and stays quiet when nothing was held.
    mTorchHoldTicksLeft.store(40, std::memory_order_relaxed);
    mTorchHeld.store(0, std::memory_order_relaxed);
    mTorchSelfPowered.store(false, std::memory_order_relaxed);
    mTorchLogBudget = 12;
    mTorchEndPending.store(false, std::memory_order_relaxed);
    mTorchHintPending.store(false, std::memory_order_relaxed);
    mTorchEndLevel.store(nullptr, std::memory_order_relaxed);
    {
        std::lock_guard lock(mMutex);
        mTorchHolds.clear();
    }

    if (!filterEnabled()) {
        return;
    }
    // Record the placement range first: every observer inside the loaded structure
    // is silenced for the window; observers outside it stay live (the window is no
    // longer a global switch). The range is tightened to the written cells in
    // finishPlacement/tightenCurrentZoneBounds.
    {
        ::BlockPos const& size0   = settings.mStructureSize.get();
        ::BlockPos const& offset0 = settings.mStructureOffset.get();
        int sx0 = size0.x != 0 ? std::abs(size0.x) : 16;
        int sy0 = size0.y != 0 ? std::abs(size0.y) : 16;
        int sz0 = size0.z != 0 ? std::abs(size0.z) : 16;
        // 90/270-degree rotations (rot=1/3) swap the X and Z footprint.
        if ((static_cast<unsigned char>(settings.mRotation) & 1u) != 0) {
            std::swap(sx0, sz0);
        }
        ::BlockPos const baseMin{std::min(position.x, position.x + offset0.x),
                                 std::min(position.y, position.y + offset0.y),
                                 std::min(position.z, position.z + offset0.z)};
        ::BlockPos const baseMax{std::max(position.x, position.x + offset0.x) + sx0,
                                 std::max(position.y, position.y + offset0.y) + sy0,
                                 std::max(position.z, position.z + offset0.z) + sz0};
        setPlacementRange(static_cast<int>(region.getDimensionId()), baseMin, baseMax);
    }
    int const freeze   = freezeTicks();
    int const observer = observerTicks();
    // Vanilla's "Waterlog Blocks" toggle is forced on by the placeInWorld hook; the
    // observer window covers water/waterlogged and redstone-dust transients that are
    // delivered a few ticks after the synchronous placement finished.
    {
        std::lock_guard lock(mMutex);
        // A new placement restarts the completion notice for this level.
        mSilencePendingLevels.erase(
            std::remove(mSilencePendingLevels.begin(), mSilencePendingLevels.end(), g_placementLevel),
            mSilencePendingLevels.end()
        );
        mObserverLevel.store(g_placementLevel, std::memory_order_relaxed);
        int const current = mObserverTicksLeft.load(std::memory_order_relaxed);
        mObserverTicksLeft.store(std::max(current, observer), std::memory_order_relaxed);
    }
    // v0.25: no start notice. The single user-facing notice is emitted when all
    // structure-load silence windows have ended (see tick()).
    if (freeze <= 0) {
        return;
    }

    ::BlockPos const& size   = settings.mStructureSize.get();
    ::BlockPos const& offset = settings.mStructureOffset.get();
    int               sx     = size.x != 0 ? std::abs(size.x) : 16;
    int               sy     = size.y != 0 ? std::abs(size.y) : 16;
    int               sz     = size.z != 0 ? std::abs(size.z) : 16;
    unsigned char const rot  = static_cast<unsigned char>(settings.mRotation);
    // 90/270-degree rotations (rot=1/3) swap the X and Z footprint.
    bool const          swapXZ = (rot & 1u) != 0;
    if (swapXZ) {
        std::swap(sx, sz);
    }
    // Tight structure AABB (no margin), tightened further to the actual written cells.
    int const baseMinX = std::min(position.x, position.x + offset.x);
    int const baseMinY = std::min(position.y, position.y + offset.y);
    int const baseMinZ = std::min(position.z, position.z + offset.z);
    int const baseMaxX = std::max(position.x, position.x + offset.x);
    int const baseMaxY = std::max(position.y, position.y + offset.y);
    int const baseMaxZ = std::max(position.z, position.z + offset.z);

    FreezeZone zone{};
    zone.minX      = baseMinX;
    zone.minY      = baseMinY;
    zone.minZ      = baseMinZ;
    zone.maxX      = baseMaxX + sx;
    zone.maxY      = baseMaxY + sy;
    zone.maxZ      = baseMaxZ + sz;
    zone.dim       = static_cast<int>(region.getDimensionId());
    zone.ticksLeft = freeze;
    zone.startTick = mWorldTick;
    zone.id        = ++mNextZoneId;
    zone.region    = &region;
    zone.level     = &region.getLevel();

    {
        std::lock_guard lock(mMutex);
        if (mZones.size() >= 16) {
            mZones.erase(mZones.begin());
        }
        mZones.push_back(std::move(zone));
        int active = 0;
        for (auto const& entry : mZones) {
            if (entry.ticksLeft > 0) {
                ++active;
            }
        }
        mActiveZones.store(active, std::memory_order_relaxed);
        g_currentZoneId = mZones.back().id;
        mCapLogBudget   = 16;
    }
}

void SilenceManager::tightenCurrentZoneBounds(::BlockPos const& min, ::BlockPos const& max) {
    // The tightened bounds (cells actually written) are also the observer-silence
    // range of this load, even when no comparator zone exists.
    mRangeMinX.store(std::min(min.x, max.x), std::memory_order_relaxed);
    mRangeMinY.store(std::min(min.y, max.y), std::memory_order_relaxed);
    mRangeMinZ.store(std::min(min.z, max.z), std::memory_order_relaxed);
    mRangeMaxX.store(std::max(min.x, max.x), std::memory_order_relaxed);
    mRangeMaxY.store(std::max(min.y, max.y), std::memory_order_relaxed);
    mRangeMaxZ.store(std::max(min.z, max.z), std::memory_order_relaxed);
    mRangeValid.store(true, std::memory_order_relaxed);
    if (g_currentZoneId == 0) {
        return;
    }
    std::lock_guard lock(mMutex);
    for (auto& zone : mZones) {
        if (zone.id == g_currentZoneId) {
            zone.minX = min.x;
            zone.minY = min.y;
            zone.minZ = min.z;
            zone.maxX = max.x;
            zone.maxY = max.y;
            zone.maxZ = max.z;
            return;
        }
    }
}

void SilenceManager::noteComparatorPlaced(::BlockPos const& pos) {
    if (g_placementDepth <= 0) {
        return;
    }
    if (g_placedComparators.size() >= 512) {
        return;
    }
    for (auto const& existing : g_placedComparators) {
        if (existing.x == pos.x && existing.y == pos.y && existing.z == pos.z) {
            return;
        }
    }
    g_placedComparators.push_back(pos);
}

void SilenceManager::finishPlacement(::BlockSource& region) {
    if (g_placementDepth != 1) {
        return;
    }
    std::vector<ComparatorSnapshot> snapshots;
    snapshots.reserve(g_placedComparators.size());
    for (auto const& pos : g_placedComparators) {
        ::Block const& block = region.getBlock(pos);
        if (!isComparatorBlock(block)) {
            continue;
        }
        auto const lit = comparatorLit(block);
        // Only lit comparators can produce the harmful negative pulse (lit -> unlit -> lit).
        if (!lit.value_or(false)) {
            continue;
        }
        int           output     = 0;
        bool          actorFound = false;
        ::BlockActor* actor      = region.getBlockEntity(pos);
        if (actor != nullptr && actor->getType() == ::BlockActorType::Comparator) {
            output     = static_cast<::ComparatorBlockActor*>(actor)->mOutput;
            actorFound = true;
        }
        // output == 0 here means "not known yet" (container data not loaded); the
        // freeze will learn the real strength once the comparator recomputes.
        snapshots.push_back(ComparatorSnapshot{pos.x, pos.y, pos.z, true, output > 0 ? output : 0});
        if (auto mod = ::ll::mod::NativeMod::current()) {
            mod->getLogger().info(
                "[StructFix] comparator captured at ({},{},{}) lit=1 actor={} rawOutput={} pinned={}",
                pos.x, pos.y, pos.z, actorFound ? 1 : 0, output, output > 0 ? output : 1
            );
        }
    }
    g_placedComparators.clear();

    std::size_t captured  = 0;
    int         minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0, ticksLeft = 0, zoneDim = 0;
    ::Level*    zoneLevel = nullptr;
    int         comparatorCount = 0;
    {
        std::lock_guard lock(mMutex);
        for (auto it = mZones.begin(); it != mZones.end(); ++it) {
            if (it->id != g_currentZoneId) {
                continue;
            }
            if (snapshots.empty()) {
                // No lit comparator was placed: nothing needs pinning, so drop the
                // zone immediately instead of reporting a comparator silence window.
                mZones.erase(it);
                int active = 0;
                for (auto const& entry : mZones) {
                    if (entry.ticksLeft > 0) {
                        ++active;
                    }
                }
                mActiveZones.store(active, std::memory_order_relaxed);
                break;
            }
            captured = snapshots.size();
            it->comparators.insert(it->comparators.end(), snapshots.begin(), snapshots.end());
            minX = it->minX; minY = it->minY; minZ = it->minZ;
            maxX = it->maxX; maxY = it->maxY; maxZ = it->maxZ;
            ticksLeft = it->ticksLeft;
            zoneDim = it->dim;
            zoneLevel = it->level;
            comparatorCount = static_cast<int>(it->comparators.size());
            break;
        }
    }
    if (captured > 0) {
        if (auto mod = ::ll::mod::NativeMod::current()) {
            auto const& first = snapshots.front();
            mod->getLogger().info(
                "[StructFix] captured {} comparator(s); first at ({},{},{}) lit={} output={}",
                captured, first.x, first.y, first.z, first.lit ? 1 : 0, first.output
            );
        }
    }
    if (!snapshots.empty()) {
        std::lock_guard lock(mMutex);
        for (auto const& snapshot : snapshots) {
            ::BlockPos const center{snapshot.x, snapshot.y, snapshot.z};
            WatchEntry        w{};
            w.region    = &region;
            w.level     = &region.getLevel();
            w.dim       = static_cast<int>(region.getDimensionId());
            w.x         = snapshot.x;
            w.y         = snapshot.y;
            w.z         = snapshot.z;
            w.startTick = mWorldTick;
            w.endTick   = mWorldTick + 240;
            w.lit       = snapshot.lit;
            int rawOutput = 0;
            if (auto const* actor = region.getBlockEntity(center)) {
                if (actor->getType() == ::BlockActorType::Comparator) {
                    rawOutput = static_cast<::ComparatorBlockActor const*>(actor)->mOutput;
                }
            }
            w.output    = rawOutput;
            w.nearTypes = snapshotNearTypes(region, center);
            mWatch.push_back(std::move(w));
        }
        if (mWatch.size() > 32) {
            mWatch.erase(mWatch.begin(), mWatch.begin() + static_cast<std::ptrdiff_t>(mWatch.size() - 32));
        }
    }
    if (ticksLeft > 0 && zoneLevel != nullptr) {
        auto& logger = ::ll::mod::NativeMod::current()->getLogger();
        logger.info(
            "[StructFix] comparator container window ({},{},{}) ~ ({},{},{}) dim={} ticks={} comparators={}",
            minX, minY, minZ, maxX, maxY, maxZ, zoneDim, ticksLeft, comparatorCount
        );
    }
}

void SilenceManager::leavePlacement() {
    if (g_placementDepth > 0) {
        --g_placementDepth;
        if (g_placementDepth == 0) {
            g_currentZoneId = 0;
            g_placedComparators.clear();
            // The observer window deliberately outlives the synchronous placement;
            // its "end" announcement is emitted by tick() when the ticks run out.
            g_placementLevel = nullptr;
        }
    }
}

bool SilenceManager::pinComparatorCapacitor(::BlockSource& region, ComparatorSnapshot& snapshot, int tickOffset) {
    if (!snapshot.lit) {
        return false;
    }
    int const target = snapshot.output > 0 ? snapshot.output : 1;
    ::BlockPos const        pos{snapshot.x, snapshot.y, snapshot.z};
    ::ComparatorCapacitor*  cap = findComparatorCapacitor(region, pos);
    if (cap == nullptr) {
        return false;
    }
    snapshot.capacitorPinned = true;
    int const  rearTarget  = virtualRearAnalog(*cap, target);
    int const  oldAnalog   = static_cast<int>(cap->mRearAnalogStrength);
    bool const oldHasAnalog = static_cast<bool>(cap->mHasAnalogBeenSet);
    bool       changed     = false;
    if (oldAnalog < rearTarget) {
        cap->mRearAnalogStrength   = rearTarget;
        snapshot.capVirtualAnalog  = std::max(snapshot.capVirtualAnalog, rearTarget);
        changed                    = true;
    }
    if (!oldHasAnalog) {
        cap->mHasAnalogBeenSet = true;
        changed                = true;
    }
    if (changed) {
        if (mCapLogBudget > 0) {
            --mCapLogBudget;
            if (auto mod = ::ll::mod::NativeMod::current()) {
                mod->getLogger().info(
                    "[StructFix] capPin +{}t pos=({},{},{}) mode={} rearAnalog={}->{} rearSig={} side={} strength={} next={} hasAnalog={}->1 target={}",
                    tickOffset,
                    snapshot.x, snapshot.y, snapshot.z,
                    cap->mMode == ::ComparatorCapacitor::Mode::SubtractMode ? 1 : 0,
                    oldAnalog, static_cast<int>(cap->mRearAnalogStrength),
                    static_cast<int>(cap->mRearStrength),
                    static_cast<int>(cap->mSideStrengths),
                    static_cast<int>(cap->mStrength),
                    static_cast<int>(cap->mNextStrength),
                    oldHasAnalog ? 1 : 0,
                    target
                );
            }
        }
    }
    return changed;
}

void SilenceManager::pinComparatorCapacitors(::BlockSource& region) {
    if (!filterEnabled() || mActiveZones.load(std::memory_order_relaxed) == 0) {
        return;
    }
    int const       dim = static_cast<int>(region.getDimensionId());
    std::lock_guard lock(mMutex);
    for (auto& zone : mZones) {
        if (zone.dim != dim || zone.ticksLeft <= 0) {
            continue;
        }
        int const tickOffset = mWorldTick - zone.startTick;
        for (auto& snapshot : zone.comparators) {
            if (snapshot.lit) {
                pinComparatorCapacitor(region, snapshot, tickOffset);
            }
        }
    }
}

void SilenceManager::verifyComparatorCapacitors(::BlockSource& region) {
    if (!filterEnabled() || mActiveZones.load(std::memory_order_relaxed) == 0) {
        return;
    }
    int const       dim = static_cast<int>(region.getDimensionId());
    std::lock_guard lock(mMutex);
    for (auto& zone : mZones) {
        if (zone.dim != dim || zone.ticksLeft <= 0) {
            continue;
        }
        int const tickOffset = mWorldTick - zone.startTick;
        for (auto& snapshot : zone.comparators) {
            if (!snapshot.lit) {
                continue;
            }
            int const target = snapshot.output > 0 ? snapshot.output : 1;
            ::BlockPos const        pos{snapshot.x, snapshot.y, snapshot.z};
            ::ComparatorCapacitor*  cap = findComparatorCapacitor(region, pos);
            if (cap == nullptr) {
                continue;
            }
            int const  strengthNow = static_cast<int>(cap->mStrength);
            int const  nextNow     = static_cast<int>(cap->mNextStrength);
            bool       repaired    = false;
            if (strengthNow < target) {
                cap->mStrength = target;
                repaired       = true;
            }
            if (nextNow < target) {
                cap->mNextStrength = target;
                repaired           = true;
            }
            if (repaired) {
                if (mCapLogBudget > 0) {
                    --mCapLogBudget;
                    if (auto mod = ::ll::mod::NativeMod::current()) {
                        mod->getLogger().warn(
                            "[StructFix] capAfter +{}t pos=({},{},{}) strength {}->{} next {}->{} rearAnalog={} rearSig={} side={} hasAnalog={} target={}",
                            tickOffset, snapshot.x, snapshot.y, snapshot.z,
                            strengthNow, static_cast<int>(cap->mStrength),
                            nextNow, static_cast<int>(cap->mNextStrength),
                            static_cast<int>(cap->mRearAnalogStrength),
                            static_cast<int>(cap->mRearStrength),
                            static_cast<int>(cap->mSideStrengths),
                            static_cast<bool>(cap->mHasAnalogBeenSet) ? 1 : 0,
                            target
                        );
                    }
                }
            }
            // Dependencies may have refreshed the analog input after our pre-pin;
            // re-apply the virtual container value for the next redstone tick.
            pinComparatorCapacitor(region, snapshot, tickOffset);
        }
    }
}

void SilenceManager::releaseZoneCapacitors(FreezeZone& zone) {
    if (zone.region == nullptr) {
        return;
    }
    for (auto& snapshot : zone.comparators) {
        if (!snapshot.capacitorPinned || !snapshot.lit) {
            continue;
        }
        ::BlockPos const       pos{snapshot.x, snapshot.y, snapshot.z};
        ::ComparatorCapacitor* cap = findComparatorCapacitor(*zone.region, pos);
        if (cap == nullptr) {
            continue;
        }
        // Withdraw the virtual container value: drop it back to neutral and mark the
        // analog cache as unset so the next dependency update re-reads the real
        // container (or relies on the redstone signal, which has no delay).
        int const analogNow = static_cast<int>(cap->mRearAnalogStrength);
        if (snapshot.capVirtualAnalog > 0 && analogNow <= snapshot.capVirtualAnalog) {
            cap->mRearAnalogStrength = 0;
        }
        cap->mHasAnalogBeenSet = false;
        snapshot.capacitorPinned = false;
        snapshot.capVirtualAnalog = 0;
    }
}

void SilenceManager::pinZone(FreezeZone& zone) {
    // Virtual container feed only: re-apply the captured analog rear input so the
    // comparator keeps emitting the signal its container had before loading.
    if (zone.region == nullptr) {
        return;
    }
    int const tickOffset = mWorldTick - zone.startTick;
    for (auto& snapshot : zone.comparators) {
        if (snapshot.lit) {
            pinComparatorCapacitor(*zone.region, snapshot, tickOffset);
        }
    }
}

void SilenceManager::tick(::Level* level) {
    mLastLevel.store(level, std::memory_order_relaxed);
    ++mWorldTick;

    if (mTorchHoldTicksLeft.load(std::memory_order_relaxed) > 0) {
        if (mTorchHoldTicksLeft.fetch_sub(1, std::memory_order_relaxed) == 1) {
            int const held = mTorchHeld.load(std::memory_order_relaxed);
            if (held > 0) {
                if (auto mod = ::ll::mod::NativeMod::current()) {
                    mod->getLogger().info("[StructFix] torch burnout hold ended: {} torch(es) held (timeout)", held);
                }
                if (mTorchSelfPowered.load(std::memory_order_relaxed)) {
                    mTorchEndLevel.store(level, std::memory_order_relaxed);
                    mTorchEndPending.store(true, std::memory_order_relaxed);
                }
            }
        } else if (mTorchHintPending.load(std::memory_order_relaxed)
                   && mTorchSelfPowered.load(std::memory_order_relaxed)
                   && mTorchHeld.load(std::memory_order_relaxed) > 0) {
            // The silence notice ran before the self-powered classification settled;
            // fire the deferred hint now that all three conditions hold.
            if (filterEnabled()) {
                broadcastLocalized(level, "烧火把保持中...", "Torch burnout hold in progress...");
            }
            mTorchHintPending.store(false, std::memory_order_relaxed);
        }
    } else if (mTorchHintPending.exchange(false, std::memory_order_relaxed)) {
        // Hold ended before the classification could confirm self-powered: the
        // "hold ended" notice (or silence) already covers the outcome, drop the hint.
    }
    if (mTorchEndPending.exchange(false, std::memory_order_relaxed)) {
        ::Level* torchLevel = mTorchEndLevel.exchange(nullptr, std::memory_order_relaxed);
        {
            std::lock_guard lock(mMutex);
            mTorchHolds.clear();
        }
        if (mTorchHeld.load(std::memory_order_relaxed) > 0 && mTorchSelfPowered.load(std::memory_order_relaxed)) {
            broadcastLocalized(torchLevel != nullptr ? torchLevel : level, "烧火把保持结束", "Torch burnout hold ended");
        }
    }

    ::Level* observerEnded = nullptr;
    if (mObserverTicksLeft.load(std::memory_order_relaxed) > 0) {
        if (mObserverTicksLeft.fetch_sub(1, std::memory_order_relaxed) == 1) {
            observerEnded = mObserverLevel.exchange(nullptr, std::memory_order_relaxed);
        }
    }

    std::vector<::Level*> expiredLevels;
    std::vector<::Level*> activeLevels;
    {
        std::lock_guard lock(mMutex);
        if (!mZones.empty()) {
            int activeAfter = 0;
            for (auto it = mZones.begin(); it != mZones.end();) {
                if (it->ticksLeft > 0 && (level == nullptr || it->level == level)) {
                    pinZone(*it);
                    --it->ticksLeft;
                    if (it->ticksLeft <= 0) {
                        releaseZoneCapacitors(*it);
                        if (it->level != nullptr) {
                            expiredLevels.push_back(it->level);
                        }
                        it = mZones.erase(it);
                        continue;
                    }
                }
                if (it->ticksLeft > 0) {
                    ++activeAfter;
                }
                ++it;
            }
            mActiveZones.store(activeAfter, std::memory_order_relaxed);
        }

        // Levels that still hold an active comparator window. Together with the
        // observer window flag below this decides whether the single completion
        // notice can be emitted now.
        for (auto const& zone : mZones) {
            if (zone.ticksLeft > 0 && zone.level != nullptr) {
                activeLevels.push_back(zone.level);
            }
        }

        // Post-placement watchdog: keeps sampling each captured comparator (state, output
        // strength and the 3x3x3 neighbourhood) for 240 ticks so any delayed pulse and the
        // block that reacted are timestamped in the log and counted in stats.
        if (!mWatch.empty()) {
            static int s_watchLogCount = 0;
            auto&      logger          = ::ll::mod::NativeMod::current()->getLogger();
            for (auto it = mWatch.begin(); it != mWatch.end();) {
                auto& w = *it;
                if (level != nullptr && w.level != level) {
                    ++it;
                    continue;
                }
                if (mWorldTick > w.endTick || w.region == nullptr) {
                    it = mWatch.erase(it);
                    continue;
                }
                ::BlockPos const center{w.x, w.y, w.z};
                int const        offset = mWorldTick - w.startTick;
                auto const       litNow = comparatorLit(w.region->getBlock(center));
                if (litNow && *litNow != w.lit) {
                    w.lit = *litNow;
                    if (s_watchLogCount < 40) {
                        ++s_watchLogCount;
                        logger.warn(
                            "[StructFix] watch +{}t comparator LIT {} -> {} at ({},{},{})",
                            offset, w.lit ? 0 : 1, w.lit ? 1 : 0, w.x, w.y, w.z
                        );
                    }
                }
                if (auto* actor = w.region->getBlockEntity(center)) {
                    if (actor->getType() == ::BlockActorType::Comparator) {
                        int const outNow = static_cast<::ComparatorBlockActor*>(actor)->mOutput;
                        if (outNow != w.output) {
                            int const oldOutput = w.output;
                            w.output            = outNow;
                            if (s_watchLogCount < 40) {
                                ++s_watchLogCount;
                                logger.warn(
                                    "[StructFix] watch +{}t comparator OUTPUT {} -> {} at ({},{},{})",
                                    offset, oldOutput, outNow, w.x, w.y, w.z
                                );
                            }
                        }
                    }
                }
                auto nearNow = snapshotNearTypes(*w.region, center);
                if (nearNow != w.nearTypes) {
                    int idx = 0;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            for (int dz = -1; dz <= 1; ++dz, ++idx) {
                                if (idx >= static_cast<int>(w.nearTypes.size())
                                    || idx >= static_cast<int>(nearNow.size())
                                    || nearNow[idx] == w.nearTypes[idx]) {
                                    continue;
                                }
                                if (s_watchLogCount < 40) {
                                    ++s_watchLogCount;
                                    logger.warn(
                                        "[StructFix] watch +{}t block at ({},{},{}) {} -> {}",
                                        offset, w.x + dx, w.y + dy, w.z + dz,
                                        w.nearTypes[idx], nearNow[idx]
                                    );
                                }
                            }
                        }
                    }
                    w.nearTypes = std::move(nearNow);
                }
                ++it;
            }
        }
    }
    // v0.25: structure-load silence has one notice, emitted only after both the
    // observer and comparator windows are over. Whichever window finishes first
    // waits in mSilencePendingLevels for the other one.
    std::vector<::Level*> candidates;
    if (observerEnded != nullptr) {
        candidates.push_back(observerEnded);
    }
    for (::Level* level : expiredLevels) {
        if (std::find(candidates.begin(), candidates.end(), level) == candidates.end()) {
            candidates.push_back(level);
        }
    }
    bool const observerStillActive = mObserverTicksLeft.load(std::memory_order_relaxed) > 0
        || mObserverLevel.load(std::memory_order_relaxed) != nullptr;
    for (::Level* level : candidates) {
        bool const comparatorStillActive = std::find(activeLevels.begin(), activeLevels.end(), level)
            != activeLevels.end();
        bool const ready = !observerStillActive && !comparatorStillActive;
        if (ready) {
            std::lock_guard lock(mMutex);
            auto it = std::find(mSilencePendingLevels.begin(), mSilencePendingLevels.end(), level);
            if (it != mSilencePendingLevels.end()) {
                mSilencePendingLevels.erase(it);
            }
        } else {
            std::lock_guard lock(mMutex);
            if (std::find(mSilencePendingLevels.begin(), mSilencePendingLevels.end(), level)
                == mSilencePendingLevels.end()) {
                mSilencePendingLevels.push_back(level);
            }
            continue;
        }
        if (filterEnabled()) {
            broadcastLocalized(level, "静默结束", "Silence ended");
            // Hint while the torch hold outlives the silence windows. The
            // self-powered classification settles a redstone tick or two after the
            // clamp, so it may not be ready yet: defer to tick() instead of losing
            // the hint to that race. Structures without self-powered torches never
            // get the hint.
            if (torchHoldWindowActive() && torchHeldCount() > 0) {
                if (mTorchSelfPowered.load(std::memory_order_relaxed)) {
                    broadcastLocalized(level, "烧火把保持中...", "Torch burnout hold in progress...");
                } else {
                    mTorchHintPending.store(true, std::memory_order_relaxed);
                }
            }
        }
    }
}

void SilenceManager::clearFreezeZones() {
    std::lock_guard lock(mMutex);
    for (auto& zone : mZones) {
        releaseZoneCapacitors(zone);
    }
    mZones.clear();
    mSilencePendingLevels.clear();
    mActiveZones.store(0, std::memory_order_relaxed);
}

} // namespace structfix
