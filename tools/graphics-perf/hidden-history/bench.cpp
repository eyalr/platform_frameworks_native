#include <ftl/small_map.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <memory>
#include <mutex>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#define SFTRACE_CALL() ((void)0)
#define ALOGV(...) ((void)0)
#define CC_UNLIKELY(value) (value)

using nsecs_t = int64_t;

enum class LayerVoteType { NoVote };
enum class LayerUpdateType { Buffer };
struct LayerProps { bool visible; };
struct Layer {};

struct LayerInfo {
    bool visible = false;
    unsigned historySize = 0;
    nsecs_t lastUpdate = 0;
    nsecs_t validSince = 0;

    void setLastPresentTime(nsecs_t presentTime, nsecs_t now, LayerUpdateType, bool,
                            const LayerProps& props) {
        visible = props.visible;
        lastUpdate = std::max(presentTime, now);
        historySize = std::min(historySize + 1, 90u);
    }

    void setProperties(const LayerProps& props) { visible = props.visible; }
    bool isVisible() const { return visible; }
    bool isLayerActive(nsecs_t threshold) const { return visible && lastUpdate >= threshold; }
    void onLayerInactive(nsecs_t now) { validSince = now; }

    void clearHistory(nsecs_t now) {
        onLayerInactive(now);
        historySize = 0;
    }
};

nsecs_t systemTime() { return 2'000'000'000; }
nsecs_t getActiveLayerThreshold(nsecs_t now) { return now - 1'200'000'000; }
void trace(const LayerInfo&, LayerVoteType, int) {}

class LayerHistory {
public:
    using LayerPair = std::pair<Layer*, std::unique_ptr<LayerInfo>>;
    using LayerInfos = android::ftl::SmallMap<int32_t, LayerPair, 64>;
    enum class LayerStatus { NotFound, LayerInActiveMap, LayerInInactiveMap };

    void record(int32_t, const LayerProps&, nsecs_t, nsecs_t, LayerUpdateType);
    void setLayerProperties(int32_t, const LayerProps&);
    void clear();
    void partitionLayers(nsecs_t);
#ifdef UPDATED
    std::pair<LayerStatus, LayerInfos::iterator> findLayer(int32_t);
#else
    std::pair<LayerStatus, LayerPair*> findLayer(int32_t);
#endif

    std::mutex mLock;
    LayerInfos mActiveLayerInfos;
    LayerInfos mInactiveLayerInfos;
    bool mModeChangePending = false;
    bool mTraceEnabled = false;
};

#include "production.inc"

struct Schedule {
    int idleLayers = 120;
    int hiddenLayers = 0;
    int visibleLayers = 6;
    bool reconfigure = false;
};

constexpr int kFrames = 200;

template <bool Verify>
uint64_t run(const Schedule& schedule) {
    LayerHistory history;
    const int layers = schedule.visibleLayers + schedule.hiddenLayers + schedule.idleLayers;
    std::vector<Layer> entries(layers);
    for (int id = 0; id < layers; ++id) {
        history.mInactiveLayerInfos.try_emplace(id, &entries[id], std::make_unique<LayerInfo>());
    }

    uint64_t signature = 0;
    nsecs_t now = 5'000'000'000;
    for (int frame = 0; frame < kFrames; ++frame) {
        now += 8'333'333;
        // Record hidden surfaces before the visible surfaces to exercise mixed map order.
        for (int index = 0; index < schedule.hiddenLayers; ++index) {
            const int id = schedule.idleLayers + index;
            const bool visible = schedule.reconfigure && frame % 2 != 0;
            history.record(id, {visible}, now, now, LayerUpdateType::Buffer);
            if (schedule.reconfigure) history.setLayerProperties(id, {visible});
        }
        for (int index = 0; index < schedule.visibleLayers; ++index) {
            const int id = schedule.idleLayers + schedule.hiddenLayers + index;
            if (schedule.reconfigure && frame % 2 != 0) {
                // With no buffer this frame, setLayerProperties uses its own activation path.
                history.setLayerProperties(id, {true});
            }
            history.record(id, {true}, now, now, LayerUpdateType::Buffer);
            if (schedule.reconfigure && frame % 2 == 0) history.setLayerProperties(id, {false});
        }
        if (frame % 41 == 0) history.clear();
        history.partitionLayers(now);
        if constexpr (Verify) {
            const int expectedActive = schedule.reconfigure
                    ? (frame % 2 == 0 ? 0 : schedule.visibleLayers + schedule.hiddenLayers)
                    : schedule.visibleLayers;
            if (history.mActiveLayerInfos.size() != static_cast<size_t>(expectedActive) ||
                history.mInactiveLayerInfos.size() != static_cast<size_t>(layers - expectedActive)) {
                std::abort();
            }
            for (const auto* map : {&history.mActiveLayerInfos, &history.mInactiveLayerInfos}) {
                for (const auto& [id, entry] : *map) {
                    const auto& info = *entry.second;
                    signature = signature * 31 + id;
                    signature = signature * 31 + info.visible;
                    signature = signature * 31 + info.lastUpdate;
                    signature = signature * 31 + info.validSince;
                    signature = signature * 31 + info.historySize;
                }
            }
        }
    }
    if constexpr (Verify) return signature;
    return history.mInactiveLayerInfos.size();
}

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    std::string_view workload = argv[2];
    const auto batches = std::stoul(argv[4]);
    Schedule schedule;
    if (workload == "hidden-one") schedule.hiddenLayers = 1;
    if (workload == "hidden-many") schedule.hiddenLayers = 96;
    if (workload == "visibility-change") {
        schedule.hiddenLayers = 3;
        schedule.reconfigure = true;
    }
    const auto signature = run<true>(schedule);
    timespec cpuStart{}, cpuEnd{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpuStart) != 0) return 2;
    const auto wallStart = std::chrono::steady_clock::now();
    unsigned checksum = 0;
    for (unsigned i = 0; i < batches; ++i) checksum += run<false>(schedule);
    const auto wallNs =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - wallStart).count();
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpuEnd) != 0 || checksum == 0) return 2;
    const auto cpuNs = (cpuEnd.tv_sec - cpuStart.tv_sec) * 1e9 + cpuEnd.tv_nsec - cpuStart.tv_nsec;
    const int recordCalls = schedule.visibleLayers + schedule.hiddenLayers;
    const int propertyCalls = schedule.reconfigure ? recordCalls : 0;
    std::cout << argv[1] << ',' << workload << ',' << argv[3] << ',' << recordCalls << ','
              << propertyCalls << ',' << wallNs / (kFrames * batches) << ','
              << cpuNs / (kFrames * batches) << ',' << signature << '\n';
}
