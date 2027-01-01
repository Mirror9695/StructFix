#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

class Block;
class BlockPos;
class BlockSource;
class Level;
class StructureSettings;

namespace structfix {

// Targeted structure-load repair:
//  - during StructureTemplate::placeInWorld, neighbour-update flags are stripped and
//    neighbour notifications to observers are suppressed (observer silence window);
//  - after placement, comparators placed by the structure are fed a virtual container
//    value (analog rear input) via the redstone circuit graph until the container
//    block entity has finished loading, so the captured signal is not lost;
//  - observer mute is a separate persistent switch that suppresses neighbour updates
//    entering observers, using the same proven mechanism as structure-load silence.
//  (Redstone "pause/freeze" was removed; only observer mute + virtual container feed.)
class SilenceManager {
public:
    static SilenceManager& getInstance();

    enum class RedstoneRole : std::uint8_t {
        None,
        Signal,
        Consumer,
    };

    // Scope of the persistent observer-input mute.
    enum class ObserverMuteScope : std::uint8_t {
        Off,
        World,   // mute observers everywhere
        Chunk,   // mute observers only in the recorded chunk
    };

    // Persistent default scope used by `/structfix obmute on`. The active mute itself
    // remains transient and is cleared when leaving a world.
    enum class ObserverMuteRule : std::uint8_t {
        Chunk,
        World,
    };

    static bool isComparatorBlock(::Block const& block);
    static RedstoneRole redstoneRole(::Block const& block);
    static bool isRedstoneComponent(::Block const& block);
    // Observers, redstone wire and every consumer component (pistons, dispensers,
    // lamps, doors, ...) stay live during the comparator freeze: observers need their
    // own pulse timers, redstone dust refreshes its render/power block state from the
    // circuit, and consumers must react to external activation immediately.
    static bool isFreezeExemptBlock(::Block const& block);
    static bool isObserverBlock(::Block const& block);
    // Input/source components whose own timers (e.g. button release) must keep running.
    static bool isInputSource(::Block const& block);
    static std::optional<bool> comparatorLit(::Block const& block);

    void loadConfig(std::string const& path);
    void saveConfig() const;
    std::string const& configPath() const { return mConfigPath; }

    bool filterEnabled() const { return mEnabled.load(std::memory_order_relaxed); }
    int  freezeTicks() const { return mFreezeTicks.load(std::memory_order_relaxed); }
    int  observerTicks() const { return mObserverTicks.load(std::memory_order_relaxed); }
    int  observerTicksLeft() const { return mObserverTicksLeft.load(std::memory_order_relaxed); }
    bool dustHoldEnabled() const { return mDustHold.load(std::memory_order_relaxed); }
    bool waterlogEnabled() const { return mWaterlog.load(std::memory_order_relaxed); }
    bool constructsBlocked() const { return mConstructs.load(std::memory_order_relaxed); }
    bool feedbackEnabled() const { return mFeedback.load(std::memory_order_relaxed); }
    void setFeedbackEnabled(bool enable);
    void setFilterEnabled(bool enable);
    void setFreezeTicks(int ticks);
    void setObserverTicks(int ticks);
    void setWaterlog(bool enable);
    void setConstructs(bool enable);

    // Structure-load observer silence window. True during the synchronous placement
    // AND for observerTicks game ticks afterwards so water/redstone-dust transients
    // that resolve a few ticks after the write cannot pulse an observer. The window
    // is scoped to the loaded structure's bounding box (see enterPlacement): only
    // observers inside that range are silenced; observers elsewhere stay live.
    bool observerWindowActive() const;
    // True when an observer at `pos` must be silenced: inside the placement range
    // during the window, or covered by the persistent observer mute.
    bool isObserverSilencedAt(::BlockSource const& region, ::BlockPos const& pos) const;
    // True when an observer at `observerPos` that is *reacting* to a change at
    // `sourcePos` must be silenced. Either position inside the loaded structure
    // range counts: an observer fed by a block the structure wrote is part of the
    // transient even when it sits just outside the box.
    bool isObserverSilencedBy(::BlockSource const& region, ::BlockPos const& observerPos, ::BlockPos const& sourcePos) const;
    // Record the tight bounding box of a structure load (called at enterPlacement,
    // tightened to the cells actually written).
    void setPlacementRange(int dim, ::BlockPos const& min, ::BlockPos const& max);
    // Structure-load torch silence: Bedrock burns out a self-powered redstone torch
    // after its counter passes 16 (the 16 toggles / 1.6 s half-pulse burst). A freshly
    // loaded torch gets a brand-new circuit capacitor at count 0, so a torch saved
    // burned out (unlit) starts the whole half-pulse burst again. Unlit redstone
    // torches inside the placement range are held at the "just burned out" counter
    // value (17) while the circuit classifies them:
    //  - a torch that keeps counting past 17 after the hold is self-powered (burned
    //    out); it is left to walk up to 33 (re-ignitable) silently - dark, no output;
    //  - a torch whose counter stays at 17 (the circuit keeps resetting it to 0
    //    because an external signal keeps it off) is not self-powered; the hold on it
    //    is undone (original counter restored) and once every torch is classified the
    //    hold ends, i.e. together with the observer/comparator windows.
    // Returns how many torches were clamped on this call.
    int  holdLoadingTorchBurnout(::BlockSource& region);
    bool torchHoldWindowActive() const;
    int  torchHeldCount() const { return mTorchHeld.load(std::memory_order_relaxed); }
    // True when `pos` is inside the currently recorded placement range.
    bool inPlacementRange(::BlockSource const& region, ::BlockPos const& pos) const;

    // Persistent observer-input mute (structure-load style). Suppresses only neighbour
    // updates entering observers; never touches evaluate, capacitor fields or ticks.
    ObserverMuteScope observerMuteScope() const {
        return mObserverMuteScope.load(std::memory_order_relaxed);
    }
    bool observerMuteActive() const { return observerMuteScope() != ObserverMuteScope::Off; }
    ObserverMuteRule observerMuteRule() const {
        return mObserverMuteRule.load(std::memory_order_relaxed);
    }
    void setObserverMuteRule(ObserverMuteRule rule);
    // True when the persistent observer mute applies at pos. World scope covers all
    // positions; Chunk scope covers only the chunk recorded when the mute was enabled.
    bool isObserverMutedAt(::BlockSource const& region, ::BlockPos const& pos) const;
    void setObserverMute(
        ObserverMuteScope scope,
        int               dim,
        int               chunkX,
        int               chunkZ,
        std::string const& actor   = {},
        std::string const& noteZh  = {},
        std::string const& noteEn  = {}
    );
    void clearObserverMute();
    // Persist Off and drop transient windows when the client leaves a world, so a stale
    // mute never carries into the next world/session.
    void clearObserverMuteOnExit();

    bool inPlacementWindow() const;
    void enterPlacement(::BlockSource& region, ::BlockPos const& position, ::StructureSettings const& settings);
    void tightenCurrentZoneBounds(::BlockPos const& min, ::BlockPos const& max);
    void finishPlacement(::BlockSource& region);
    void leavePlacement();
    void noteComparatorPlaced(::BlockPos const& pos);

    // Virtual container: writes the known-good analog input (rear container strength)
    // directly onto the ComparatorCapacitor in the redstone circuit graph, so the
    // circuit keeps emitting the captured signal while the container block entity is
    // still loading. Redstone-powered comparators already have their rear signal from
    // the graph, so removing the virtual value later does not delay them.
    void pinComparatorCapacitors(::BlockSource& region);
    // Re-checks ComparatorCapacitor strength right after CircuitSystem::evaluate and
    // repairs any dip back to the captured output.
    void verifyComparatorCapacitors(::BlockSource& region);

    int activeZoneCount() const { return mActiveZones.load(std::memory_order_relaxed); }

    void tick(::Level* level);
    void clearFreezeZones();

private:
    SilenceManager() = default;

    void broadcastLocalized(
        ::Level*           level,
        std::string const& chinese,
        std::string const& english,
        std::string const& suffixChinese = {},
        std::string const& suffixEnglish = {}
    ) const;

    struct ComparatorSnapshot {
        int  x;
        int  y;
        int  z;
        bool lit;
        // Best known output strength (>0). 0 means not known yet; when the comparator
        // still reports a higher valid strength we learn it.
        int  output;
        // Largest virtual container analog strength written onto the circuit capacitor.
        int  capVirtualAnalog = 0;
        bool capacitorPinned  = false;
    };

    struct FreezeZone {
        int                             minX;
        int                             minY;
        int                             minZ;
        int                             maxX;
        int                             maxY;
        int                             maxZ;
        int                             dim;
        int                             ticksLeft;
        int                             startTick;
        std::uint64_t                   id;
        ::BlockSource*                  region;
        ::Level*                        level;
        std::vector<ComparatorSnapshot> comparators;
    };

    // One unlit redstone torch tracked while the torch hold window is open.
    struct TorchHold {
        int  x{0};
        int  y{0};
        int  z{0};
        int  originCount{0};
        int  clampTick{0};
        bool clamped{false};     // counter was raised to 17 by the hold
        bool selfPowered{false}; // observed counting past 17 on its own
        bool resolved{false};    // classified and settled
    };
    std::vector<TorchHold> mTorchHolds;
    // Broadcast of "torch hold ended" is deferred to tick() so the message is never
    // sent from inside a circuit evaluation.
    std::atomic<bool>     mTorchEndPending{false};
    std::atomic<::Level*> mTorchEndLevel{nullptr};

    void endTorchHold(::Level* level, char const* reason);
    bool pinComparatorCapacitor(::BlockSource& region, ComparatorSnapshot& snapshot, int tickOffset);
    void releaseZoneCapacitors(FreezeZone& zone);
    void pinZone(FreezeZone& zone);

    std::atomic<bool> mEnabled{true};
    std::atomic<int>  mFreezeTicks{2};
    std::atomic<int>  mObserverTicks{4};
    std::atomic<int>  mObserverTicksLeft{0};
    std::atomic<int>  mTorchHoldTicksLeft{0};
    std::atomic<int>  mTorchHeld{0};
    // True when at least one held torch was classified as self-powered in the current
    // placement; only then does the hold end emit the "torch hold ended" notice.
    std::atomic<bool> mTorchSelfPowered{false};
    // "Torch burnout hold in progress..." hint deferred because the self-powered
    // classification was not yet settled when the silence notice was emitted; tick()
    // re-checks it every tick until the classification lands or the hold ends.
    std::atomic<bool> mTorchHintPending{false};
    int               mTorchLogBudget{0};
    std::atomic<bool> mDustHold{true};
    std::atomic<bool> mWaterlog{true};
    // Pattern-created mobs (snow/iron golem, wither) are suppressed while a structure
    // is loading, so a correctly arranged block layout cannot spawn one by accident.
    std::atomic<bool> mConstructs{true};
    std::atomic<ObserverMuteScope> mObserverMuteScope{ObserverMuteScope::Off};
    std::atomic<ObserverMuteRule>  mObserverMuteRule{ObserverMuteRule::Chunk};
    std::atomic<int>  mObserverMuteDim{0};
    std::atomic<int>  mObserverMuteChunkX{0};
    std::atomic<int>  mObserverMuteChunkZ{0};
    std::atomic<::Level*> mLastLevel{nullptr};
    std::atomic<::Level*> mObserverLevel{nullptr};

    struct WatchEntry {
        ::BlockSource*             region;
        ::Level*                   level;
        int                        dim;
        int                        x;
        int                        y;
        int                        z;
        int                        startTick;
        int                        endTick;
        bool                       lit;
        int                        output;
        std::vector<std::string>   nearTypes;
    };

    int                        mCapLogBudget{0};
    int                        mWorldTick{0};
    std::vector<WatchEntry>    mWatch;

    mutable std::mutex    mMutex;
    std::vector<FreezeZone> mZones;
    // A level whose observer window ended before its comparator window (or vice
    // versa) waits here, so the single completion notice is emitted only when both
    // structure-load silence windows are really over.
    std::vector<::Level*>   mSilencePendingLevels;
    std::atomic<int>      mActiveZones{0};
    std::uint64_t         mNextZoneId{0};

    // Structure-load range under which loaded observers are silenced.
    std::atomic<int> mRangeDim{0};
    std::atomic<int> mRangeMinX{0}, mRangeMinY{0}, mRangeMinZ{0};
    std::atomic<int> mRangeMaxX{0}, mRangeMaxY{0}, mRangeMaxZ{0};
    std::atomic<bool> mRangeValid{false};

    std::atomic<bool> mFeedback{true}; // global status broadcast (rule feedback), default true

    std::string mConfigPath;
};

} // namespace structfix
