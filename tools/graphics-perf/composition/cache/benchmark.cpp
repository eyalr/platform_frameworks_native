#include <compositionengine/impl/ClientCompositionRequestCache.h>
#include <renderengine/mock/FakeExternalTexture.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
size_t allocations = 0;
size_t allocatedBytes = 0;
}

#ifdef TRACK_ALLOCATIONS
namespace {
bool countAllocations = false;
}

void* operator new(size_t bytes) {
    if (countAllocations) {
        ++allocations;
        allocatedBytes += bytes;
    }
    if (void* ptr = std::malloc(bytes ? bytes : 1)) {
        return ptr;
    }
    throw std::bad_alloc();
}
void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, size_t) noexcept { std::free(ptr); }
#endif

using namespace android;
using namespace android::compositionengine;
using android::compositionengine::impl::ClientCompositionRequestCache;

namespace {
constexpr uint64_t kBaseTarget = 1000;
constexpr size_t kCacheSize = 3;

std::vector<LayerFE::LayerSettings> createLayers(size_t count, bool mixed) {
    std::vector<LayerFE::LayerSettings> layers(count);
    for (size_t i = 0; i < count; ++i) {
        auto& layer = layers[i];
        int top = static_cast<int>(i * 16);
        layer.geometry.boundaries = {0.0f, static_cast<float>(top), 1080.0f,
                                     static_cast<float>(top + 480)};
        layer.geometry.originalBounds = layer.geometry.boundaries;
        layer.alpha = half(1.0f);
        layer.uniqueLayerId = static_cast<uint32_t>(i + 1);
        layer.name = mixed ? "Navigation and application window layer " + std::to_string(i)
                           : "Window";
        if (!mixed || i % 3 != 1) {
            layer.bufferId = i + 1;
            layer.frameNumber = 1;
            layer.source.buffer.buffer = std::make_shared<renderengine::mock::FakeExternalTexture>(
                    1080, 480, layer.bufferId, PIXEL_FORMAT_RGBA_8888, 0);
            layer.source.buffer.fence = sp<Fence>::make();
        } else {
            layer.backgroundBlurRadius = 24;
            layer.source.solidColor = half3(0.15f, 0.15f, 0.15f);
            BlurRegion region{};
            region.blurRadius = 24;
            region.alpha = 0.8f;
            region.left = 32;
            region.top = top;
            region.right = 1048;
            region.bottom = top + 400;
            layer.blurRegions.push_back(std::move(region));
        }
    }
    return layers;
}

enum class Scenario { Hit, LookupMiss, Update, Rotate };

Scenario getScenario(std::string_view name) {
    if (name == "hit") return Scenario::Hit;
    if (name == "lookup-miss") return Scenario::LookupMiss;
    if (name == "update") return Scenario::Update;
    if (name == "rotate") return Scenario::Rotate;
    std::abort();
}

std::pair<size_t, size_t> run(Scenario scenario, ClientCompositionRequestCache& cache,
                             const renderengine::DisplaySettings& display,
                             std::vector<LayerFE::LayerSettings>& layers, size_t iterations) {
    size_t hits = 0;
    size_t replacements = 0;
    for (size_t i = 0; i < iterations; ++i) {
        if (scenario != Scenario::Hit) {
            ++layers[0].frameNumber;
        }
        const uint64_t target = kBaseTarget + i % (scenario == Scenario::Rotate ? 4 : kCacheSize);
        const bool hit = cache.exists(target, display, layers);
        hits += hit;
        if (!hit && (scenario == Scenario::Rotate || scenario == Scenario::Update)) {
            cache.add(target, display, layers);
            ++replacements;
        }
    }
    return {hits, replacements};
}
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: benchmark <hit|lookup-miss|update|rotate> <layer count> "
                            "<simple|mixed> <iterations>\n");
        return 1;
    }
    const auto scenario = getScenario(argv[1]);
    const auto layerCount = static_cast<size_t>(std::stoul(argv[2]));
    const bool mixed = std::string_view(argv[3]) == "mixed";
    const auto iterations = static_cast<size_t>(std::stoul(argv[4]));
    auto layers = createLayers(layerCount, mixed);
    renderengine::DisplaySettings display;
    display.namePlusId = mixed ? "Internal primary display Android panel" : "Panel";
    display.physicalDisplay = Rect(1080, 1920);
    display.clip = display.physicalDisplay;
    ClientCompositionRequestCache cache(kCacheSize);
    for (size_t i = 0; i < kCacheSize; ++i) {
        cache.add(kBaseTarget + i, display, layers);
    }

    run(scenario, cache, display, layers, 2048);
    const auto start = std::chrono::steady_clock::now();
#ifdef TRACK_ALLOCATIONS
    countAllocations = true;
#endif
    const auto [hits, replacements] = run(scenario, cache, display, layers, iterations);
#ifdef TRACK_ALLOCATIONS
    countAllocations = false;
#endif
    const auto end = std::chrono::steady_clock::now();
    const size_t expectedHits = scenario == Scenario::Hit ? iterations : 0;
    const size_t expectedReplacements =
            scenario == Scenario::Rotate || scenario == Scenario::Update ? iterations : 0;
    if (hits != expectedHits || replacements != expectedReplacements) {
        std::fprintf(stderr, "unexpected outcomes: %zu hits and %zu writes\n", hits, replacements);
        return 2;
    }
    const double elapsed = std::chrono::duration<double, std::nano>(end - start).count();
    std::printf("%s,%s,%s,%zu,%zu,%zu,%.3f,%.4f,%.2f\n", argv[1], argv[2], argv[3], iterations,
                hits, replacements, elapsed / iterations, static_cast<double>(allocations) / iterations,
                static_cast<double>(allocatedBytes) / iterations);
}
