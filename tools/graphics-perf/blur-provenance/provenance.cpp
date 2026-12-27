#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <iomanip>
#include <iostream>
#include <memory>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

constexpr uint64_t AHARDWAREBUFFER_USAGE_FRONT_BUFFER = uint64_t{1} << 32;

struct layer_state_t {
    enum : uint32_t {
        eBufferChanged = 1,
        eProducerDisconnect = 2,
        eSidebandStreamChanged = 4,
        eRenderCommandBufferChanged = 8,
        eRenderCommandBufferFrameIdChanged = 16,
        eAutoRefreshChanged = 32,
        eSurfaceDamageRegionChanged = 64,
        eRenderResourceTokenChanged = 128,
    };
    uint32_t what = 0;
};

struct Texture {
    uint64_t usage = 0;
    uint64_t bufferId = 33;
    uint64_t getUsage() const { return usage; }
};

struct BufferData {
    enum class BufferDataChange { blurImmutableBuffer };
    struct {
        bool immutable = false;
        bool test(BufferDataChange) const { return immutable; }
    } flags;
    uint64_t frameNumber = 19;
};

struct RequestedLayerState {
    enum Changes { Content = 1 };
    uint32_t changes = 0;
    uint64_t blurContentId = 0;
    const Texture* externalTexture = nullptr;
    const BufferData* bufferData = nullptr;
    bool autoRefresh = false;
    bool sidebandStream = false;
    bool renderCommandBufferProducer = false;
    bool renderCommandBufferConsumer = false;
    uint64_t renderCommandBufferFrameId = 0;
    bool renderResourceToken = false;
    uint64_t transactionSerial = 0;

    __attribute__((noinline))
    void mergeCurrent(const layer_state_t& clientState, bool enableBlurBufferReuse) {
        transactionSerial += clientState.what + 1u;
@REQUESTED_STATE_DECISION@
    }

    __attribute__((noinline))
    void mergePrior(const layer_state_t& clientState, bool) {
        transactionSerial += clientState.what + 1u;
    }
};

struct Item {
    bool mIsStale = false;
    bool mQueuedBuffer = true;
    bool mImmutableUntilRelease = false;
};

struct Slot {
    struct {
        bool shared = false;
        bool isShared() const { return shared; }
    } mBufferState;
    bool mAllocatedByBufferQueue = false;
};

bool acquire(Item item, const Slot& bufferSlot) {
    constexpr int slot = 0;
    const Slot* mSlots = &bufferSlot;
    Item* outBuffer = &item;
    @QUEUE_ACQUIRE_DECISION@
    return item.mImmutableUntilRelease;
}

void check(bool result, const char* label) {
    if (!result) {
        std::cerr << label << '\n';
        std::exit(1);
    }
}

void runRegressions() {
    for (unsigned mask = 0; mask < 16; ++mask) {
        const Item item{.mIsStale = bool(mask & 1), .mQueuedBuffer = bool(mask & 2),
                        .mImmutableUntilRelease = true};
        const Slot slot{.mBufferState = {bool(mask & 4)}, .mAllocatedByBufferQueue = bool(mask & 8)};
        check(acquire(item, slot) == (mask == 10), "queue acquisition truth table");
    }

    Texture texture;
    BufferData registered;
    registered.flags.immutable = true;
    RequestedLayerState state{.externalTexture = &texture, .bufferData = &registered};

    constexpr layer_state_t withDamage{layer_state_t::eBufferChanged |
                                        layer_state_t::eSurfaceDamageRegionChanged};
    constexpr layer_state_t withoutDamage{layer_state_t::eBufferChanged};
    state.mergeCurrent(withDamage, false);
    check(state.blurContentId == 0, "default off");

    std::set<uint64_t> contentIds;
    for (auto update : {withDamage, withDamage, withoutDamage, withoutDamage}) {
        state.mergeCurrent(update, true);
        check(state.blurContentId != 0, "ordinary marked buffer enables reuse");
        check(contentIds.insert(state.blurContentId).second,
              "new id for raw updates despite repeated buffer/frame and any damage");
        const uint64_t saved = state.blurContentId;
        state.mergeCurrent({}, true);
        state.mergeCurrent({layer_state_t::eSurfaceDamageRegionChanged}, true);
        check(state.blurContentId == saved, "unrelated updates preserve held id");
    }
    RequestedLayerState second = state;
    second.mergeCurrent(withDamage, true);
    check(contentIds.insert(second.blurContentId).second, "id independent of layer");

    for (const auto change : {layer_state_t::eProducerDisconnect, layer_state_t::eSidebandStreamChanged,
                              layer_state_t::eRenderCommandBufferChanged,
                              layer_state_t::eRenderCommandBufferFrameIdChanged,
                              layer_state_t::eRenderResourceTokenChanged,
                              layer_state_t::eAutoRefreshChanged}) {
        state.autoRefresh = false;
        state.mergeCurrent(withDamage, true);
        check(state.blurContentId != 0, "qualified before reconfiguration");
        state.changes = 0;
        state.autoRefresh = change == layer_state_t::eAutoRefreshChanged;
        state.mergeCurrent({change}, true);
        check(state.blurContentId == 0, "reconfiguration invalidates prior id");
        check(state.changes & RequestedLayerState::Content, "reconfiguration publishes invalidation");
        state.autoRefresh = false;
        state.mergeCurrent({}, true);
        check(state.blurContentId == 0, "reconfiguration requires new submission");
    }
    for (unsigned mask = 0; mask < 256; ++mask) {
        state.renderCommandBufferProducer = bool(mask & 1);
        state.renderCommandBufferConsumer = bool(mask & 2);
        state.renderCommandBufferFrameId = (mask & 4) != 0 ? 1 : 0;
        state.renderResourceToken = bool(mask & 8);
        state.sidebandStream = bool(mask & 16);
        state.autoRefresh = bool(mask & 32);
        registered.flags.immutable = !(mask & 64);
        texture.usage = (mask & 128) ? AHARDWAREBUFFER_USAGE_FRONT_BUFFER : 0;
        state.mergeCurrent(withoutDamage, true);
        check((state.blurContentId != 0) == (mask == 0), "submission eligibility truth table");
    }
    state.externalTexture = nullptr;
    state.mergeCurrent(withoutDamage, true);
    check(state.blurContentId == 0, "release clears id");
    std::cout << "All extracted provenance regressions pass\n";
}

namespace composition_cache {

namespace renderengine {
struct Buffer {
    std::shared_ptr<int> buffer;
    std::shared_ptr<int> fence;
    bool useTextureFiltering = false;
    int textureTransform = 0;
    bool usePremultipliedAlpha = false;
    bool isOpaque = false;
    float maxLuminanceNits = 0;
    uint64_t blurContentId = 0;
};

struct LayerSettings {
    int geometry = 0;
    int alpha = 0;
    int sourceDataspace = 0;
    int colorTransform = 0;
    bool disableBlending = false;
    int shadow = 0;
    int backgroundBlurRadius = 0;
    int backgroundBlurScale = 0;
    int stretchEffect = 0;
    int edgeExtensionEffect = 0;
    int whitePointNits = 0;
    int blurRegions = 0;
    struct {
        int solidColor = 0;
        Buffer buffer;
    } source;
};

struct DisplaySettings {
    bool operator==(const DisplaySettings&) const = default;
};
} // namespace renderengine

struct LayerFE {
    struct LayerSettings : renderengine::LayerSettings {
        uint64_t bufferId = 42;
        uint64_t frameNumber = 7;
        uint64_t renderCommandBufferFrameId = 0;
    };
};

@REQUEST_CACHE_DECLARATION@

@REQUEST_CACHE_IMPLEMENTATION@

void runRegressions() {
    ClientCompositionRequestCache cache(2);
    constexpr uint64_t target = 100;
    const renderengine::DisplaySettings display;
    std::vector<LayerFE::LayerSettings> layers(1);
    auto& source = layers[0].source.buffer;
    source.buffer = std::make_shared<int>(1);
    source.fence = std::make_shared<int>(2);
    source.blurContentId = 1;
    cache.add(target, display, layers);
    check(source.buffer.use_count() == 1 && source.fence.use_count() == 1,
          "new cache snapshot releases buffer and fence references");
    check(cache.exists(target, display, layers), "identical request hits");
    source.blurContentId = 2;
    check(!cache.exists(target, display, layers), "new token with repeated identity misses");
    cache.add(target, display, layers);
    check(source.buffer.use_count() == 1 && source.fence.use_count() == 1,
          "replaced cache snapshot releases buffer and fence references");
    check(cache.exists(target, display, layers), "same replacement token hits");
    source.blurContentId = 0;
    check(!cache.exists(target, display, layers), "dropping token misses");
    cache.add(target, display, layers);
    check(cache.exists(target, display, layers), "unchanged ineligible request hits");
}

} // namespace composition_cache

namespace binder_sender {

struct BufferData {
    enum class BufferDataChange : uint32_t { blurImmutableBuffer = 8 };
    struct Flags {
        uint32_t bits = 0;
        uint32_t get() const { return bits; }
    } flags;
};

struct layer_state_t {
    bool changed = false;
    BufferData* bufferData = nullptr;
    bool hasBufferChanges() const { return changed; }
};

@BINDER_UID_GUARD@

void runRegressions() {
    check(parseBlurBufferReuseUids("0,1000,104567") == std::vector<int>{0, 1000, 104567},
          "parse decimal Android UIDs");
    check(parseBlurBufferReuseUids("2147483647") == std::vector<int>{2147483647},
          "largest in-range signed Binder UID");
    for (const char* malformed : {"", "*", "1000,", ",1000", "1000,,1001", " 1000", "1000, 1001",
                                  "-0", "+1000", "0x1", "2147483648"}) {
        check(parseBlurBufferReuseUids(malformed).empty(), "malformed property fails closed");
    }
    BufferData data{.flags = {0x0e}};
    layer_state_t state{.changed = false, .bufferData = &data};
    stripBlurBufferReuseProof(state);
    check(data.flags.get() == 0x0e, "unrelated transactions do not strip shared state");
    state.changed = true;
    stripBlurBufferReuseProof(state);
    check(data.flags.get() == 0x06, "unselected relatch strips the declaration only");

    Texture texture;
    ::BufferData marked;
    marked.flags.immutable = true;
    RequestedLayerState layer{.externalTexture = &texture, .bufferData = &marked};
    constexpr ::layer_state_t raw{::layer_state_t::eBufferChanged};
    layer.mergeCurrent(raw, true);
    check(layer.blurContentId != 0, "selected submission established proof");
    marked.flags.immutable =
            (data.flags.get() & static_cast<uint32_t>(BufferData::BufferDataChange::blurImmutableBuffer)) != 0;
    layer.mergeCurrent(raw, true);
    check(layer.blurContentId == 0, "unselected relatch clears previously held token");
}

} // namespace binder_sender

using Merge = void (RequestedLayerState::*)(const layer_state_t&, bool);

struct Mode {
    const char* name;
    Merge merge;
    bool enabled;
};

struct Update {
    layer_state_t clientState;
    bool immutable;
};

struct Scenario {
    const char* name;
    std::array<Update, 4> updates;
};

uint64_t threadCpuNanos() {
    timespec timestamp{};
    check(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &timestamp) == 0, "thread CPU clock");
    return static_cast<uint64_t>(timestamp.tv_sec) * 1'000'000'000 +
            static_cast<uint64_t>(timestamp.tv_nsec);
}

double measure(const Mode& mode, const Scenario& scenario) {
    constexpr uint64_t kIterations = 10'000'000;
    Texture texture;
    BufferData registered;
    registered.flags.immutable = true;
    BufferData unregistered;
    std::array<RequestedLayerState, 4> states;
    for (size_t i = 0; i < states.size(); ++i) {
        states[i].externalTexture = &texture;
        states[i].bufferData = scenario.updates[i].immutable ? &registered : &unregistered;
    }

    const uint64_t start = threadCpuNanos();
    const Merge merge = mode.merge;
    const bool enabled = mode.enabled;
    for (uint64_t i = 0; i < kIterations; ++i) {
        const unsigned index = static_cast<unsigned>(i) & 3u;
        (states[index].*merge)(scenario.updates[index].clientState, enabled);
    }
    const uint64_t elapsed = threadCpuNanos() - start;

    uint64_t observed = 0;
    for (const auto& state : states) {
        observed += state.transactionSerial + state.blurContentId;
    }
    volatile uint64_t sink = observed;
    (void)sink;
    return static_cast<double>(elapsed) / static_cast<double>(kIterations);
}

void runBenchmark() {
    constexpr Update qualified{{layer_state_t::eBufferChanged}, true};
    constexpr Update unqualified{{layer_state_t::eBufferChanged}, false};
    constexpr Update idle{{}, true};
    constexpr std::array<Mode, 3> modes{{
            {"prior", &RequestedLayerState::mergePrior, false},
            {"off", &RequestedLayerState::mergeCurrent, false},
            {"on", &RequestedLayerState::mergeCurrent, true},
    }};
    constexpr std::array<Scenario, 4> scenarios{{
            {"qualified", {qualified, qualified, qualified, qualified}},
            {"unqualified", {unqualified, unqualified, unqualified, unqualified}},
            {"idle", {idle, idle, idle, idle}},
            {"mixed", {qualified, idle, unqualified, idle}},
    }};
    constexpr std::array<std::array<size_t, 3>, 6> orders{{
            {0, 1, 2}, {1, 2, 0}, {2, 0, 1}, {0, 2, 1}, {2, 1, 0}, {1, 0, 2},
    }};
    constexpr size_t kRounds = 24;
    std::array<std::array<std::array<double, modes.size()>, scenarios.size()>, kRounds> samples{};

    for (const auto& scenario : scenarios) {
        for (const auto& mode : modes) {
            measure(mode, scenario);
        }
    }

    std::cout << std::fixed << std::setprecision(4);
    std::cout << "round,scenario,mode_order,prior_ns,off_ns,on_ns,off_minus_prior_ns,on_minus_prior_ns\n";
    for (size_t round = 0; round < kRounds; ++round) {
        for (size_t offset = 0; offset < scenarios.size(); ++offset) {
            const size_t scenarioIndex = (round + offset) % scenarios.size();
            const auto& scenario = scenarios[scenarioIndex];
            const auto& order = orders[(round + scenarioIndex) % orders.size()];
            auto& sample = samples[round][scenarioIndex];
            for (size_t modeIndex : order) {
                sample[modeIndex] = measure(modes[modeIndex], scenario);
            }
            std::cout << round + 1 << ',' << scenario.name << ',' << modes[order[0]].name << '-'
                      << modes[order[1]].name << '-' << modes[order[2]].name << ',' << sample[0]
                      << ',' << sample[1] << ',' << sample[2] << ',' << sample[1] - sample[0]
                      << ',' << sample[2] - sample[0] << '\n';
        }
    }

    const auto median = [](auto values) {
        std::sort(values.begin(), values.end());
        return (values[values.size() / 2 - 1] + values[values.size() / 2]) / 2;
    };
    std::cout << "scenario,prior_median_ns,off_median_ns,on_median_ns,median_paired_off_delta_ns,"
                 "median_paired_on_delta_ns\n";
    for (size_t scenario = 0; scenario < scenarios.size(); ++scenario) {
        std::array<double, kRounds> prior{}, off{}, on{}, offDelta{}, onDelta{};
        for (size_t round = 0; round < kRounds; ++round) {
            const auto& row = samples[round][scenario];
            prior[round] = row[0];
            off[round] = row[1];
            on[round] = row[2];
            offDelta[round] = row[1] - row[0];
            onDelta[round] = row[2] - row[0];
        }
        std::cout << scenarios[scenario].name << ',' << median(prior) << ',' << median(off) << ','
                  << median(on) << ',' << median(offDelta) << ',' << median(onDelta) << '\n';
    }
}

int main(int argc, char** argv) {
    runRegressions();
    composition_cache::runRegressions();
    binder_sender::runRegressions();
    std::cout << "All extracted Binder sender guard regressions pass\n";
    std::cout << "All extracted composition request comparison regressions pass\n";
    if (argc > 1 && std::string_view(argv[1]) == "--bench") runBenchmark();
}
