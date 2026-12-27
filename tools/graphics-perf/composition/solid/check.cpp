#include "stubs.h"

#include <cassert>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

#include "BlurSourceHistory.h"
#include "extracted.h"

namespace {

using History = android::renderengine::skia::BlurSourceHistory<UnchangedBlurSource>;
using OptionalKey = std::optional<UnchangedBlurSource>;

struct Scene {
    std::vector<LayerSettings> layers = std::vector<LayerSettings>(5);
    DisplaySettings display;
    SkImageInfo info;
    SkSurfaceProps props;
    SkRect blurRect;
    float maxWhite = 200.f;
    float dimming = 1.f;
    bool offscreen = true;
    size_t blurIndex = 3;

    Scene() {
        layers[1].geometry.boundaries.l = 32;
        layers[2].geometry.boundaries.t = 90;
        layers[3].backgroundBlurRadius = 12;
        layers[3].skipContentDraw = true;
    }

    OptionalKey key() const {
        return makeUnchangedBlurSource(layers, layers[blurIndex], display, maxWhite, dimming, info,
                                       props, blurRect, offscreen);
    }
};

void check() {
    const Scene scene;
    const auto key = scene.key();
    assert(key && key->layerCount == 3);
    assert(scene.key() == key);
    size_t changes = 0;
    size_t fallbacks = 0;
    const auto change = [&](auto mutate) {
        auto candidate = scene;
        mutate(candidate);
        const auto changed = candidate.key();
        assert(changed && changed != key);
        ++changes;
    };
    const auto fallback = [&](auto mutate) {
        auto candidate = scene;
        mutate(candidate);
        assert(!candidate.key());
        ++fallbacks;
    };
    change([](Scene& s) { s.layers[0].source.solidColor.r = .8f; });
    change([](Scene& s) { s.layers[0].alpha = .5f; });
    change([](Scene& s) { s.layers[1].geometry.boundaries.l = 33.f; });
    change([](Scene& s) { s.layers[1].geometry.positionTransform.values[3][0] = 7.f; });
    change([](Scene& s) { s.layers[0].disableBlending = true; });
    change([](Scene& s) { s.layers[2].skipContentDraw = true; });
    change([](Scene& s) { std::swap(s.layers[0], s.layers[1]); });
    change([](Scene& s) { s.layers[3].backgroundBlurRadius = 24; });
    change([](Scene& s) { s.display.orientation = 3; });
    change([](Scene& s) { s.display.clip.l = 1; });
    change([](Scene& s) { s.display.physicalDisplay.l = 1; });
    change([](Scene& s) { s.display.colorTransform.values[0][0] = .8f; });
    change([](Scene& s) { s.display.targetLuminanceNits = 173.f; });
    change([](Scene& s) { s.maxWhite = 190.f; });
    change([](Scene& s) { s.dimming = .96f; });
    change([](Scene& s) { s.layers[0].whitePointNits = 150.f; });
    change([](Scene& s) { s.blurRect.r = 111.f; });
    change([](Scene& s) { s.offscreen = false; });
    change([](Scene& s) { s.info.rect.r = 140; });
    change([](Scene& s) { s.props.flags = 1; });

    fallback([](Scene& s) { s.layers[0].source.buffer.buffer = std::make_shared<Texture>(); });
    fallback([](Scene& s) { s.layers[2].source.buffer.buffer = std::make_shared<Texture>(); });
    fallback([](Scene& s) { s.layers[0].shadow.length = 1.f; });
    fallback([](Scene& s) { s.layers[0].borderSettings.strokeWidth = 1.f; });
    fallback([](Scene& s) { s.layers[0].boxShadowSettings.boxShadows.push_back(1); });
    fallback([](Scene& s) { s.layers[0].geometry.roundedCornersRadii.empty = false; });
    fallback([](Scene& s) { s.layers[0].geometry.clientDrawnCornersRadii.empty = false; });
    fallback([](Scene& s) { s.layers[0].colorTransform.values[0][0] = .8f; });
    fallback([](Scene& s) { s.layers[1].ooprCache = true; });
    fallback([](Scene& s) { s.layers[1].renderCommandBufferFrameId = true; });
    fallback([](Scene& s) { s.layers[1].renderCommandBufferConsumer = true; });
    fallback([](Scene& s) { s.layers[1].luts = true; });
    fallback([](Scene& s) { s.layers[1].sourceDataspace = ui::Dataspace::HDR; });
    fallback([](Scene& s) { s.layers[1].sourceDataspace = ui::Dataspace::RANGE_EXTENDED; });
    fallback([](Scene& s) { s.layers[3].blurThrottlingTargetFps = 20; });
    fallback([](Scene& s) { s.layers[3].blurRegions.push_back(4); });
    fallback([](Scene& s) { s.layers[4].backgroundBlurRadius = 5; });
    fallback([](Scene& s) {
        s.layers[4].postProcessEffect = true;
        s.layers[4].postProcessTarget = LayerSettings::SampleTarget::Behind;
    });
    fallback([](Scene& s) {
        s.layers.insert(s.layers.begin(), 2, LayerSettings{});
        s.blurIndex += 2;
    });
    fallback([](Scene& s) { s.display.clip.r = 0; });
    fallback([](Scene& s) { s.blurRect.r = std::numeric_limits<float>::infinity(); });
    fallback([](Scene& s) {
        s.layers[1].source.solidColor.r = std::numeric_limits<float>::quiet_NaN();
    });
    fallback([](Scene& s) {
        s.display.dimmingStage = DimmingStage::NONE;
        s.dimming = .5f;
    });

    auto foreground = scene;
    foreground.layers.back().source.solidColor.b = .25f;
    foreground.layers.back().source.buffer.buffer = std::make_shared<Texture>();
    assert(foreground.key() == key);
    auto modified = scene;
    modified.layers.front().source.solidColor.g = .1f;
    const auto different = modified.key();
    assert(different && different != key);

    History previous;
    assert(!previous.matches(1, *key));
    previous.finishFrame(1, *key, false, false); // Synchronous prime is not a warm submission.
    assert(!previous.matches(2, *key));
    previous.finishFrame(2, *key, false, true);
    assert(previous.matches(3, *key));
    assert(!previous.matches(3, *different));
    assert(!previous.matches(2, *key));
    assert(!previous.matches(4, *key));
    previous.finishFrame(3, *key, true, true);
    assert(previous.matches(4, *key));
    // The ineligible fourth frame skips history updates.
    assert(!previous.matches(5, *key));
    previous.finishFrame(5, *different, false, true);
    assert(previous.matches(6, *different));
    previous.finishFrame(6, *different, true, false);
    assert(!previous.matches(7, *different));
    previous.finishFrame(7, *key, false, true);
    previous.reset();
    assert(!previous.matches(8, *key));

    std::cout << "PASS " << changes << " solid key changes, " << fallbacks
              << " fallbacks, foreground exclusion, and history checks\n";
}

enum class Workload { HeldSolid, ChangingSolid, FirstBuffer, LowerBuffer };
enum class Outcome { Fallback, NewKey, Hit };

// A common placeholder for the original fallback call. It has no rendering work.
__attribute__((noipa)) unsigned fallbackWork(const Scene& scene, uint64_t frame) {
    return static_cast<unsigned>(scene.layers[scene.blurIndex].backgroundBlurRadius) ^
            static_cast<unsigned>(frame);
}
__attribute__((noipa)) Outcome frameStep(const Scene& scene, History& history, uint64_t frame,
                                       bool enabled, unsigned& fallbackChecksum) {
    if (enabled) {
        const auto key = scene.key();
        if (key) {
            const bool reused = history.matches(frame, *key);
            if (!reused) {
                fallbackChecksum += fallbackWork(scene, frame);
            }
            // Model a successful warm submission on a miss and successful drawing on a hit.
            history.finishFrame(frame, *key, reused, true);
            return reused ? Outcome::Hit : Outcome::NewKey;
        }
    }
    fallbackChecksum += fallbackWork(scene, frame);
    return Outcome::Fallback;
}

double threadCpuNs() {
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) {
        throw std::runtime_error("clock_gettime failed");
    }
    return static_cast<double>(ts.tv_sec) * 1e9 + static_cast<double>(ts.tv_nsec);
}

struct Sample {
    double nsPerFrame;
    unsigned fallback, newKey, hit, checksum;
};

Sample sample(Workload workload, bool enabled, unsigned frames, const std::array<Scene, 2>& scenes) {
    History history;
    unsigned ignored = 0;
    constexpr unsigned warmup = 2000;
    const auto run = [&](unsigned start, unsigned end, unsigned& checksum) {
        std::array<unsigned, 3> outcomes{};
        for (unsigned frame = start; frame < end; ++frame) {
            const bool alternate = workload == Workload::ChangingSolid && (frame & 1);
            const auto result = frameStep(scenes[alternate], history, frame, enabled, checksum);
            ++outcomes[static_cast<size_t>(result)];
        }
        return outcomes;
    };
    run(1, warmup + 1, ignored);
    unsigned checksum = 0;
    const double start = threadCpuNs();
    const auto [fallback, newKey, hit] = run(warmup + 1, warmup + 1 + frames, checksum);
    const double perFrame = (threadCpuNs() - start) / frames;
    const unsigned expectedHits = enabled && workload == Workload::HeldSolid ? frames : 0;
    const unsigned expectedNew = enabled && workload == Workload::ChangingSolid ? frames : 0;
    assert(hit == expectedHits && newKey == expectedNew && fallback == frames - hit - newKey);
    return {perFrame, fallback, newKey, hit, checksum};
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return (values[values.size() / 2] + values[(values.size() - 1) / 2]) / 2;
}

void benchmark(unsigned pairs, unsigned frames, const char* path) {
    std::ofstream output(path);
    if (!output) throw std::runtime_error("could not open timings CSV");
    output << "workload,pair,order,mode,ns_per_frame,frames,fallback,new_key,hit,checksum\n";
    std::cout << std::fixed << std::setprecision(2);
    output << std::fixed << std::setprecision(3);
    for (auto [workload, label] : {std::pair{Workload::HeldSolid, "held-solid"},
                                  {Workload::ChangingSolid, "changing-solid"},
                                  {Workload::FirstBuffer, "buffer-first"},
                                  {Workload::LowerBuffer, "buffer-after-solid"}}) {
        std::array<Scene, 2> scenes;
        scenes[1].layers[0].source.solidColor.r = .4f;
        if (workload == Workload::FirstBuffer || workload == Workload::LowerBuffer) {
            scenes[0].layers[workload == Workload::FirstBuffer ? 0 : 2].source.buffer.buffer =
                    std::make_shared<Texture>();
        }
        std::array<std::vector<double>, 2> timings;
        std::vector<double> delta;
        for (unsigned pair = 0; pair < pairs; ++pair) {
            for (unsigned order = 0; order < 2; ++order) {
                const bool enabled = (pair + order) % 2;
                const auto s = sample(workload, enabled, frames, scenes);
                timings[enabled].push_back(s.nsPerFrame);
                output << label << ',' << pair << ',' << order << ',' << (enabled ? "reuse" : "off")
                       << ',' << s.nsPerFrame << ',' << frames << ',' << s.fallback << ',' << s.newKey
                       << ',' << s.hit << ',' << s.checksum << '\n';
            }
            delta.push_back(timings[1].back() - timings[0].back());
        }
        std::cout << label << " ns/frame: control " << median(timings[0]) << ", reuse "
                  << median(timings[1]) << ", paired overhead " << median(delta) << '\n';
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        check();
        return 0;
    }
    if (argc != 4) return 1;
    const unsigned pairs = std::stoul(argv[1]);
    const unsigned frames = std::stoul(argv[2]);
    if (pairs == 0 || frames == 0 || frames > std::numeric_limits<unsigned>::max() - 2001) return 1;
    benchmark(pairs, frames, argv[3]);
}
