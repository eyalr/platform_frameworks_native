#include <ftl/small_vector.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#define SFTRACE_CALL() ((void)0)
#define SFTRACE_FORMAT_INSTANT(...) ((void)0)
#define SFTRACE_ENABLED() false
#define ALOGV(...) ((void)0)
#define ALOGW(...) ((void)0)
#define CC_UNLIKELY(value) (value)

using namespace std::chrono_literals;
using nsecs_t = int64_t;
using DisplayModeId = int;
using Fps = struct Rate {
    double value = 0;
    bool isValid() const { return value > 0; }
    double getValue() const { return value; }
    static Rate fromPeriodNsecs(nsecs_t ns) { return Rate{1e9 / ns}; }
    auto operator<=>(const Rate&) const = default;
};
constexpr Fps operator""_Hz(unsigned long long fps) { return Fps{static_cast<double>(fps)}; }
namespace fps_approx_ops {
bool operator!=(Fps lhs, Fps rhs) { return std::abs(lhs.value - rhs.value) > 0.01; }
}

enum class FrameRateCategory { Default, NoPreference, HighHint };
enum class Seamlessness { Default, SeamedAndSeamless };
enum class LayerVoteType { NoVote, Min, Max, ExplicitDefault, ExplicitExactOrMultiple, ExplicitExact,
                          ExplicitGte, ExplicitCategory, Heuristic };
struct LayerFilter { int layerStack = 0; };

struct FlagManager {
    static FlagManager getInstance() { return {}; }
    bool follower_arbitrary_refresh_rate_selection_combined() const { return true; }
    bool bugfix_force_recompute_content_requirements() const { return true; }
};

class RefreshRateSelector {
public:
    struct LayerRequirement {
        uid_t ownerUid = 0;
        LayerVoteType vote = LayerVoteType::NoVote;
        FrameRateCategory frameRateCategory = FrameRateCategory::Default;
        Seamlessness seamlessness = Seamlessness::Default;
        bool focused = false;
        bool frameRateCategorySmoothSwitchOnly = false;
        LayerFilter layerFilter;
#ifdef UPDATED
        bool preferLowerRefreshIfNoVotes = false;
#endif
    };
    struct GlobalSignals { bool touch = false; bool idle = false; bool powerOnImminent = false; };
    enum class RefreshRateOrder { Ascending, Descending };
    struct Mode {
        int id = 0;
        int group = 0;
        int getGroup() const { return group; }
        int getId() const { return id; }
        Fps getPeakFps() const { return Fps{static_cast<double>(id)}; }
    };
    struct FrameRateMode {
        Fps fps;
        const Mode* modePtr;
        bool operator==(const FrameRateMode&) const = default;
    };
    struct ScoredFrameRate { FrameRateMode frameRateMode; float score = 0; };
    using FrameRateRanking = std::vector<ScoredFrameRate>;
    struct RankedFrameRates { FrameRateRanking ranking; GlobalSignals signals; Fps pacesetterFps{}; };
    static constexpr GlobalSignals kNoSignals{false, false, false};
    bool lowRatePolicy = false;
    struct Policy {
        int defaultMode = 2;
        bool primaryRangeIsSingleRate() const { return false; }
    };
    struct ModeList {
        std::array<Mode, 4> modes{{{30, 0}, {60, 0}, {120, 0}, {60, 1}}};
        struct ModeAccess {
            const Mode* mode;
            const Mode* get() const { return mode; }
        };
        std::optional<ModeAccess> get(int index) const { return ModeAccess{&modes.at(index)}; }
    } mDisplayModes;
    LayerFilter mLayerFilter;
    FrameRateMode getActiveModeLocked() const { return {120_Hz, &mDisplayModes.modes[2]}; }
    Policy policy;
    const Policy* getCurrentPolicyLocked() const { return &policy; }
    std::array<FrameRateMode, 4> mAppRequestFrameRates{{
        {30_Hz, &mDisplayModes.modes[0]}, {60_Hz, &mDisplayModes.modes[1]},
        {120_Hz, &mDisplayModes.modes[2]}, {60_Hz, &mDisplayModes.modes[3]},
    }};
    template <typename Predicate = bool(*)(FrameRateMode)>
    FrameRateRanking rankFrameRates(std::optional<int> anchor, RefreshRateOrder order,
                                    std::optional<int> = std::nullopt,
                                    Predicate predicate = +[](FrameRateMode) { return true; }) const {
        FrameRateRanking ranking;
        for (const auto& candidate : mAppRequestFrameRates) {
            if ((!lowRatePolicy || candidate.fps <= 30_Hz) &&
                (!anchor || candidate.modePtr->getGroup() == anchor) && predicate(candidate)) {
                ranking.push_back({candidate});
            }
        }
        std::sort(ranking.begin(), ranking.end(), [order](const auto& lhs, const auto& rhs) {
            return order == RefreshRateOrder::Ascending
                    ? lhs.frameRateMode.fps < rhs.frameRateMode.fps
                    : lhs.frameRateMode.fps > rhs.frameRateMode.fps;
        });
        return ranking;
    }
    RankedFrameRates getRankedFrameRatesLocked(const std::vector<LayerRequirement>&, GlobalSignals,
                                              Fps) const;
    template <typename Layers>
    RankedFrameRates scoreSentinel(const Layers& layers, bool touch) const {
        int voteFingerprint = 0;
        for (const auto* layer : layers) {
            voteFingerprint = voteFingerprint * 13 + static_cast<int>(layer->vote);
        }
        return {{{{Fps{-static_cast<double>(voteFingerprint)}, nullptr}}}, {.touch = touch}};
    }

    static bool isNoVote(LayerVoteType vote) { return vote == LayerVoteType::NoVote; }
};
struct LayerHistory {
    enum class LayerUpdateType { AnimationTX, SetFrameRate, Buffer };
    static constexpr auto kMaxPeriodForHistory = 1s;
    using LayerVoteType = ::LayerVoteType;
    using Summary = std::vector<RefreshRateSelector::LayerRequirement>;
};
struct LayerProps {
    bool visible = true;
    bool isSmallDirty = false;
#ifdef UPDATED
    bool isSmallDirtyForLowRefresh = false;
#endif
    bool isFrontBuffered = false;
    RefreshRateSelector* refreshRateSelector = nullptr;
};
class LayerInfo {
public:
    struct LayerVote {
        LayerVoteType type = LayerVoteType::Heuristic;
        Fps fps;
        Seamlessness seamlessness = Seamlessness::Default;
        FrameRateCategory category = FrameRateCategory::Default;
        bool categorySmoothSwitchOnly = false;
#ifdef UPDATED
        bool preferLowerRefreshIfNoVotes = false;
#endif
    };
    using RefreshRateVotes = android::ftl::SmallVector<LayerVote, 2>;
    using LayerUpdateType = LayerHistory::LayerUpdateType;
    struct FrameTimeData {
        nsecs_t presentTime;
        nsecs_t queueTime;
        bool pendingModeChange;
        bool isSmallDirty;
    };
    struct Frequent {
        bool isFrequent;
        bool clearHistory;
        bool isConclusive;
        bool isSmallDirty = false;
    };
    void setLastPresentTime(nsecs_t, nsecs_t, LayerUpdateType, bool, const LayerProps&);
    void setProperties(const LayerProps&);
    bool isFrameTimeValid(const FrameTimeData&) const;
    Frequent isFrequent(nsecs_t) const;
    bool isAnimating(nsecs_t) const;
    bool isLayerActive(nsecs_t) const;
    bool isVisible() const { return mLayerProps->visible; }
    struct Bounds { bool isEmpty() const { return false; } };
    Bounds getBounds() const { return {}; }
    struct FrameRate {
        bool isValid() const { return false; }
        bool isNoVote() const { return false; }
        bool isVoteValidForMrr(bool) const { return true; }
    };
    FrameRate getSetFrameRateVote() const { return {}; }
    bool isVrrDisplay() const { return false; }
    nsecs_t getLastUpdatedTime() const { return mLastUpdatedTime; }
    bool hasEnoughDataForHeuristic() const;
    std::optional<nsecs_t> calculateAverageFrameTime() const;
    std::optional<Fps> calculateRefreshRateIfPossible(nsecs_t);
    RefreshRateVotes getRefreshRateVote(nsecs_t);
    void clearHistory(nsecs_t now) {
        mFrameTimeValidSince = std::chrono::steady_clock::time_point{std::chrono::nanoseconds(now)};
        mLastRefreshRate = {};
        mIsFrequencyConclusive = true;
#ifdef UPDATED
        mConsecutiveSmallDirtyBuffers = 0;
#endif
        mFrameTimes.clear();
    }
    bool isFrontBuffered() const { return mLayerProps->isFrontBuffered; }
    nsecs_t getActiveLayerThreshold(nsecs_t now) const { return now - 1'200'000'000; }
    static constexpr size_t HISTORY_SIZE = 90;
    static constexpr auto HISTORY_DURATION = LayerHistory::kMaxPeriodForHistory;
    static constexpr size_t kFrequentLayerWindowSize = 4;
    static constexpr auto kMaxPeriodForFrequentLayerNs = std::chrono::nanoseconds(101ms);
    static constexpr size_t kNumSmallDirtyThreshold = 2;
    static constexpr nsecs_t kMinPeriodBetweenFrames = 4'166'666;
    static constexpr nsecs_t kMaxPeriodBetweenFrames = 100'000'000;
    static constexpr nsecs_t kMinPeriodBetweenSmallDirtyFrames = 16'666'666;
    struct {
        bool infrequent = false;
        bool animating = false;
        Fps calculated;
        Fps reported;
    } mLastRefreshRate;
    struct {
        Fps add(Fps fps, nsecs_t, const RefreshRateSelector&) { return fps; }
    } mRefreshRateHistory;
    LayerVote mLayerVote{LayerVoteType::Heuristic, {}};
    std::string mName = "benchmark";
    mutable int32_t mLastSmallDirtyCount = 0;
#ifdef UPDATED
    size_t mConsecutiveSmallDirtyBuffers = 0;
#endif
    bool mIsFrequencyConclusive = true;
    nsecs_t mLastUpdatedTime = 0;
    nsecs_t mLastAnimationTime = 0;
    std::chrono::steady_clock::time_point mFrameTimeValidSince;
    std::deque<FrameTimeData> mFrameTimes;
    std::unique_ptr<LayerProps> mLayerProps = std::make_unique<LayerProps>();
};

namespace hal {
enum class PowerMode { OFF, ON };
}
#ifdef UPDATED
std::optional<int> asPhysicalDisplayId(int id) {
    return id > 0 ? std::optional<int>{id} : std::nullopt;
}
#endif
class Scheduler {
public:
    struct Display {
        int displayId;
        hal::PowerMode powerMode;
    };
    std::vector<std::pair<int, Display>> mDisplays{{1, {1, hal::PowerMode::ON}}};
    std::optional<std::reference_wrapper<const Display>> pacesetterDisplayLocked() const {
        return std::cref(mDisplays.front().second);
    }
    bool canUseSmallDamageFallbackLocked() const;
    const LayerHistory::Summary& contentRequirementsForModeSelectionLocked(
            LayerHistory::Summary& filtered) const;
    struct Policy {
        LayerHistory::Summary contentRequirementsWithFix;
        LayerHistory::Summary contentRequirementsBuggy;
    } mPolicy;
};

namespace android::scheduler {
using ::LayerProps;
}
namespace ftl = android::ftl;
#include "production.inc"

struct Workload {
    bool damage = true;
    bool qualifyingDamage = true;
    bool fullDamageResume = false;
    bool explicitVideo = false;
    bool timedVideo = false;
    bool category = false;
    bool motion = false;
    bool hidden = false;
    bool lowRatePolicy = false;
    bool multiDisplay = false;
    bool virtualFollower = false;
    bool topologyChange = false;
    int layerStack = 0;
    RefreshRateSelector::GlobalSignals signals;
};

static int run(const Workload& workload, unsigned& high, unsigned& low, unsigned& scored,
               uint64_t& scoreSignature) {
    RefreshRateSelector selector;
    std::optional<Scheduler> scheduler;
    if (workload.multiDisplay || workload.virtualFollower || workload.topologyChange) {
        scheduler.emplace();
        const int followerId = workload.virtualFollower ? -2 : 2;
        scheduler->mDisplays.push_back({followerId, {followerId, hal::PowerMode::OFF}});
        scheduler->mPolicy.contentRequirementsWithFix.reserve(3);
    }
    selector.lowRatePolicy = workload.lowRatePolicy;
    LayerInfo layer;
    LayerProps props;
    props.isSmallDirty = workload.damage;
    props.visible = !workload.hidden;
    props.refreshRateSelector = &selector;
    if (workload.explicitVideo) {
        layer.mLayerVote = {LayerVoteType::ExplicitExactOrMultiple, 30_Hz};
    }
    std::vector<RefreshRateSelector::LayerRequirement> requirements;
    requirements.reserve(3);
    constexpr int frames = 250;
    nsecs_t now = 5'000'000'000;
    for (int frame = 0; frame < frames; ++frame) {
        constexpr auto period = 8'333'333;
        now += period;
        if (workload.fullDamageResume && frame >= 150) props.isSmallDirty = false;
#ifdef UPDATED
        props.isSmallDirtyForLowRefresh = props.visible && props.isSmallDirty && workload.qualifyingDamage;
#endif
        const nsecs_t present = workload.timedVideo ? now : 0;
        layer.setLastPresentTime(present, now, LayerInfo::LayerUpdateType::Buffer, false, props);
        const auto votes = layer.isLayerActive(layer.getActiveLayerThreshold(now))
                ? layer.getRefreshRateVote(now)
                : LayerInfo::RefreshRateVotes{};
        requirements.clear();
        if (scheduler && (workload.multiDisplay || workload.virtualFollower || frame >= 150)) {
            scheduler->mDisplays.back().second.powerMode = hal::PowerMode::ON;
        }
#ifdef UPDATED
        const bool includeSmallDamageHints = !scheduler ||
                scheduler->canUseSmallDamageFallbackLocked();
#endif
        for (const auto& vote : votes) {
            if (vote.type != LayerVoteType::NoVote
#ifdef UPDATED
                || (includeSmallDamageHints && vote.preferLowerRefreshIfNoVotes)
#endif
            ) {
                requirements.push_back({.vote = vote.type,
                                        .frameRateCategory = vote.category,
                                        .layerFilter = {.layerStack = workload.layerStack},
#ifdef UPDATED
                                        .preferLowerRefreshIfNoVotes = vote.preferLowerRefreshIfNoVotes,
#endif
                                        });
            }
        }
        if (workload.motion) {
            requirements.push_back({.vote = LayerVoteType::Max, .layerFilter = {}});
        }
        if (workload.category) {
            requirements.push_back({.vote = LayerVoteType::ExplicitCategory,
                                    .frameRateCategory = FrameRateCategory::NoPreference,
                                    .layerFilter = {}});
        }
#ifdef UPDATED
        LayerHistory::Summary filtered;
#endif
        const auto* modeRequirements = &requirements;
        if (scheduler) {
            auto& cached = scheduler->mPolicy.contentRequirementsWithFix;
            if (frame != 150 || !workload.topologyChange) {
                // Model the scheduler's ingestion of a fresh layer summary in both revisions.
                // The transition skips ingestion for one frame so a cached hint reaches dispatch.
                std::swap(cached, requirements);
            }
#ifdef UPDATED
            modeRequirements = &scheduler->contentRequirementsForModeSelectionLocked(filtered);
#else
            modeRequirements = &cached;
#endif
        }
        const auto result =
                selector.getRankedFrameRatesLocked(*modeRequirements, workload.signals, Fps{});
        const auto rate = result.ranking.front().frameRateMode.fps.value;
        if (rate > 60) ++high;
        if (rate > 0 && rate <= 60) ++low;
        if (rate < 0) {
            ++scored;
            scoreSignature += static_cast<uint64_t>(-rate);
        }
        if (workload.fullDamageResume && frame >= 150 && rate > 0 && rate <= 60) {
            std::cerr << "Full damage retained the small-damage fallback at frame " << frame << '\n';
            return 1;
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    const std::string name = argv[2];
    const Workload workload{
            .damage = name != "full-damage",
            .qualifyingDamage = name != "unknown-damage" && name != "off",
            .fullDamageResume = name == "full-damage-resume",
            .explicitVideo = name == "explicit-video",
            .timedVideo = name == "timed-video",
            .category = name == "category",
            .motion = name == "same-stack-motion",
            .hidden = name == "hidden",
            .lowRatePolicy = name == "floor-only",
            .multiDisplay = name == "multi-display",
            .virtualFollower = name == "virtual-follower",
            .topologyChange = name == "topology-change",
            .layerStack = name == "other-stack" ? 1 : 0,
            .signals = {.touch = name == "touch",
                        .idle = name == "idle",
                        .powerOnImminent = name == "power-on"}};
    const auto repeats = std::stoul(argv[4]);
    unsigned high = 0, low = 0, scored = 0;
    uint64_t scoreSignature = 0;
    timespec cpuStart{}, cpuEnd{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpuStart) != 0) return 2;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned repeat = 0; repeat < repeats; ++repeat) {
        if (run(workload, high, low, scored, scoreSignature) != 0) return 1;
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpuEnd) != 0) return 2;
    const auto wallNs = std::chrono::duration<double, std::nano>(elapsed).count();
    const auto cpuNs = (cpuEnd.tv_sec - cpuStart.tv_sec) * 1e9 + cpuEnd.tv_nsec - cpuStart.tv_nsec;
    if (high % repeats != 0 || low % repeats != 0 || scored % repeats != 0 ||
        scoreSignature % repeats != 0) {
        return 1;
    }
    std::cout << argv[1] << ',' << name << ',' << argv[3] << ',' << high / repeats << ','
              << low / repeats << ',' << scored / repeats << ',' << scoreSignature / repeats << ','
              << wallNs / (repeats * 250) << ',' << cpuNs / (repeats * 250) << '\n';
}
