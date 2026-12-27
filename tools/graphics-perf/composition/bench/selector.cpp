#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <expected>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

#define SFTRACE_CALL()
#define SFTRACE_NAME(...)
#define ALOGV(...)

namespace base {
using std::expected;
using std::unexpected;
using unique_fd = int;
}
using FenceResult = std::expected<int, int>;
constexpr int NO_ERROR = 0;
static int fenceStatus(const FenceResult& result) {
    return result.has_value() ? NO_ERROR : result.error();
}

namespace ui {
using LayerStack = int;
}

template <typename T>
struct Tracked {
    T value{};
    T get() const { return value; }
};

struct BlurRegion {
    uint32_t blurRadius;
};

namespace compositionengine {

struct CompositionRefreshArgs {
    bool updatingGeometryThisFrame = true;
    int internalDisplayRotationFlags = 0;
    std::unordered_set<ui::LayerStack> forcedClientCompositionLayerStacks;
};

struct LayerFECompositionState {
    const void* sidebandStream = nullptr;
    Tracked<bool> hasProtectedContent;
    bool isOpaque = true;
    Tracked<int> backgroundBlurRadius;
    std::vector<BlurRegion> blurRegions;
    bool isTextureSamplingBehind = false;
};

struct LayerFE {
    const LayerFECompositionState* getCompositionState() const { return &state; }
    LayerFECompositionState state;
};

struct LayerState {
    bool ignoreBlur = false;
    bool forced = false;
};

struct OutputState {
    bool isEnabled = true;
    bool reusedClientComposition = false;
    struct {
        ui::LayerStack layerStack = 1;
    } layerFilter;
};

struct Output {
    const OutputState& getState() const { return outputState; }
    OutputState& editState() { return outputState; }
    OutputState outputState;
};

struct OutputLayer {
    const LayerFE& getLayerFE() const { return fe; }
    const Output& getOutput() const { return *out; }
    const LayerState& getState() const { return state; }
    void updateCompositionState(bool includeGeometry, bool forceClientComposition, int,
                                std::optional<int>) {
        if (includeGeometry) state.forced = false;
        state.forced |= forceClientComposition;
    }
    LayerFE fe;
    LayerState state;
    const Output* out = nullptr;
};

} // namespace compositionengine

struct TestOutput : compositionengine::Output {
    explicit TestOutput(size_t count) : layers(count) {
        layerPointers.reserve(count);
        for (auto& layer : layers) {
            layer.out = this;
            layerPointers.push_back(&layer);
        }
    }
    void commitPictureProfilesToCompositionState() {}
    void setExpensiveRenderingExpected(bool) {}
    const auto& getOutputLayersOrderedByZ() const { return layerPointers; }
    struct OverlaySupport {
        std::optional<int> lutProperties;
    };
    const OverlaySupport* getOverlaySupport() const { return nullptr; }
    struct Engine {
        const Engine& getRenderEngine() const { return *this; }
        bool supportsProtectedContent() const { return supportsProtected; }
        bool supportsProtected = false;
    };
    const Engine& getCompositionEngine() const { return engine; }

    struct Target {
        const Target* getBuffer() const { return this; }
        uint64_t getId() const { return 7; }
    };

    struct SingleEntryCache {
        // Every draw in this harness uses the same target and composition settings.
        bool exists(uint64_t, int, const std::vector<int>&) const { return cached; }
        void add(uint64_t, int, const std::vector<int>&) { cached = true; }
        void remove(uint64_t) { cached = false; }
        bool cached = false;
    };

    std::vector<compositionengine::OutputLayer> layers;
    std::vector<compositionengine::OutputLayer*> layerPointers;
    Engine engine;
    SingleEntryCache cache;
    SingleEntryCache* mClientCompositionRequestCache = &cache;
    Target target;
    int draws = 0;
};

#include "extracted.inc"

template <typename Output>
int forcedCount(Output& output,
                const compositionengine::CompositionRefreshArgs& refreshArgs = {}) {
    output.updateCompositionState(refreshArgs);
    return std::count_if(output.layers.begin(), output.layers.end(),
                         [](const auto& layer) { return layer.getState().forced; });
}

template <typename Output>
void makeBackgroundBlur(Output& output, size_t index) {
    output.layers[index].fe.state.isOpaque = false;
    output.layers[index].fe.state.backgroundBlurRadius.value = 10;
}

template <typename Output>
void makeBlurRegions(Output& output, size_t index, std::vector<BlurRegion> regions) {
    output.layers[index].fe.state.isOpaque = false;
    output.layers[index].fe.state.blurRegions = regions;
}

template <typename Scenario>
void check(std::string_view name, Scenario scenario, int expectedOriginal, int expectedCandidate) {
    original::Output before(32);
    candidate::Output after(32);
    const int originalCount = scenario(before);
    const int candidateCount = scenario(after);
    assert(originalCount == expectedOriginal);
    assert(candidateCount == expectedCandidate);
    std::cout << name << ',' << originalCount << ',' << candidateCount << '\n';
}

void testSelection() {
    std::cout << "case,original_forced_layers,candidate_forced_layers\n";
    check("no_blur", [](auto& output) { return forcedCount(output); }, 0, 0);
    check("visible_blur", [](auto& output) {
        makeBackgroundBlur(output, 24);
        return forcedCount(output);
    }, 25, 25);
    check("opaque_blur", [](auto& output) {
        makeBackgroundBlur(output, 24);
        output.layers[24].fe.state.isOpaque = true;
        return forcedCount(output);
    }, 0, 0);
    check("ignored_blur_only", [](auto& output) {
        makeBackgroundBlur(output, 24);
        output.layers[24].state.ignoreBlur = true;
        return forcedCount(output);
    }, 25, 0);
    check("ignored_region_only", [](auto& output) {
        makeBlurRegions(output, 24, {{6}});
        output.layers[24].state.ignoreBlur = true;
        return forcedCount(output);
    }, 25, 0);
    check("zero_radii_only", [](auto& output) {
        makeBlurRegions(output, 24, {{0}, {0}});
        return forcedCount(output);
    }, 25, 0);
    check("one_positive_region", [](auto& output) {
        makeBlurRegions(output, 24, {{0}, {6}, {0}});
        return forcedCount(output);
    }, 25, 25);
    check("positive_below_ignored", [](auto& output) {
        makeBackgroundBlur(output, 20);
        makeBackgroundBlur(output, 24);
        output.layers[24].state.ignoreBlur = true;
        return forcedCount(output);
    }, 25, 21);
    check("positive_below_zero", [](auto& output) {
        makeBackgroundBlur(output, 20);
        makeBlurRegions(output, 24, {{0}, {0}});
        return forcedCount(output);
    }, 25, 21);
    check("behind_effect_with_ignored_blur", [](auto& output) {
        makeBackgroundBlur(output, 24);
        output.layers[24].state.ignoreBlur = true;
        output.layers[24].fe.state.isTextureSamplingBehind = true;
        return forcedCount(output);
    }, 25, 25);
    check("sideband_above_blur", [](auto& output) {
        makeBackgroundBlur(output, 24);
        output.layers[31].fe.state.sidebandStream = &output;
        return forcedCount(output);
    }, 0, 0);
    check("unsupported_protected_content", [](auto& output) {
        makeBackgroundBlur(output, 24);
        output.layers[31].fe.state.hasProtectedContent.value = true;
        return forcedCount(output);
    }, 0, 0);
    check("supported_protected_content", [](auto& output) {
        makeBackgroundBlur(output, 24);
        output.layers[31].fe.state.hasProtectedContent.value = true;
        output.engine.supportsProtected = true;
        return forcedCount(output);
    }, 25, 25);
    check("independent_forced_stack", [](auto& output) {
        makeBlurRegions(output, 24, {{0}, {0}});
        compositionengine::CompositionRefreshArgs args;
        args.forcedClientCompositionLayerStacks.insert(output.getState().layerFilter.layerStack);
        return forcedCount(output, args);
    }, 32, 32);
    check("reconfigured_positive_to_zero_with_geometry", [](auto& output) {
        makeBlurRegions(output, 24, {{8}});
        assert(forcedCount(output) == 25);
        output.layers[24].fe.state.blurRegions[0].blurRadius = 0;
        return forcedCount(output);
    }, 25, 0);
    check("reconfigured_zero_to_positive_without_geometry", [](auto& output) {
        makeBlurRegions(output, 24, {{0}});
        forcedCount(output);
        output.layers[24].fe.state.blurRegions[0].blurRadius = 8;
        compositionengine::CompositionRefreshArgs args;
        args.updatingGeometryThisFrame = false;
        return forcedCount(output, args);
    }, 25, 25);
}

template <typename Output>
void checkCache(std::string_view variant, bool correct) {
    Output output(0);
    auto first = output.composeCacheBlock(-22, 456);
    assert(!first.has_value() && first.error() == -22);
    assert(output.draws == 1 && !output.getState().reusedClientComposition);
    auto retry = output.composeCacheBlock(0, 456);
    assert(retry.has_value());
    const bool reusedAfterFailure = output.getState().reusedClientComposition;
    assert(reusedAfterFailure != correct);
    assert(output.draws == (correct ? 2 : 1));
    const auto cacheHit = output.composeCacheBlock(0, 456);
    assert(cacheHit.has_value() && output.getState().reusedClientComposition);
    std::cout << variant << ',' << output.draws << ',' << reusedAfterFailure << '\n';
}

template <typename Output>
double timeSelector(const Output& output, int iterations) {
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < iterations; ++i) {
        const auto layer = output.findLayerRequestingBackgroundComposition();
        asm volatile("" : : "g"(layer) : "memory");
    }
    const auto duration = std::chrono::steady_clock::now() - started;
    return std::chrono::duration<double, std::nano>(duration).count() / iterations;
}

template <typename Scenario>
void measure(std::string_view name, Scenario scenario) {
    original::Output before(32);
    candidate::Output after(32);
    scenario(before);
    scenario(after);
    constexpr int iterations = 300000;
    timeSelector(before, iterations);
    timeSelector(after, iterations);
    for (int pair = 1; pair <= 12; ++pair) {
        double original;
        double candidate;
        if (pair % 2 == 1) {
            original = timeSelector(before, iterations);
            candidate = timeSelector(after, iterations);
        } else {
            candidate = timeSelector(after, iterations);
            original = timeSelector(before, iterations);
        }
        std::cout << name << ',' << pair << ',' << original << ',' << candidate << '\n';
    }
}

int main(int argc, char**) {
    if (argc == 1) {
        testSelection();
        std::cout << "cache_version,draw_attempts,false_hit_after_failure\n";
        checkCache<original::Output>("original", false);
        checkCache<candidate::Output>("candidate", true);
        return 0;
    }

    std::cout << std::setprecision(6) << "case,pair,original_ns,candidate_ns\n";
    measure("no_blur", [](auto&) {});
    measure("visible_blur", [](auto& output) { makeBackgroundBlur(output, 24); });
    measure("ignored_blur", [](auto& output) {
        makeBackgroundBlur(output, 24);
        output.layers[24].state.ignoreBlur = true;
    });
    measure("two_zero_radius_regions", [](auto& output) {
        makeBlurRegions(output, 24, {{0}, {0}});
    });
}
