#include "stubs.h"

#include <cassert>
#include <chrono>
#include <iostream>
#include <utility>

#include <time.h>

#include "BlurBufferSource.h"
#include "BlurSourceHistory.h"
using android::renderengine::skia::BlurBufferSource;
using android::renderengine::skia::BlurSourceHistory;

#include "renderengine_keys.inc"

struct Fixture {
    std::vector<LayerSettings> layers;
    DisplaySettings display;
    SkMatrix device;
    SkImageInfo info;
    SkSurfaceProps props;
    Fixture(bool hasBuffer) : layers(4) {
        layers[2].backgroundBlurRadius = 18;
        layers[1].geometry.boundaries = {30.f, 40.f, 44.f, 54.f};
        if (hasBuffer) {
            layers[0].source.buffer.buffer = std::make_shared<Texture>();
            layers[0].source.buffer.blurContentId = 17;
        }
    }
    auto previous() const {
        return previous::makeUnchangedBlurSource(layers, layers[2], display, 200, 1, info, props,
                                                 {}, false, &device);
    }
    auto candidate(std::optional<uint64_t> output = 90) const {
        return candidate::makeUnchangedBlurSource(layers, layers[2], display, 200, 1, info, props,
                                                  {}, false, &device, output);
    }
};

static void verify() {
    Fixture fixture(true);
    assert(!fixture.previous() && !fixture.candidate(std::nullopt));
    const auto base = fixture.candidate();
    assert(base && base->buffers.size() == 1);
    BlurSourceHistory<candidate::UnchangedBlurSource> history;
    history.finishFrame(1, *base, false, true);
    fixture.layers[3].alpha = 0.5f;
    assert(history.matches(2, *fixture.candidate()));
    assert(!history.matches(3, *fixture.candidate()));

    auto& layer = fixture.layers[0];
    auto& item = layer.source.buffer;
    auto& texture = *item.buffer;
    const auto fullDamageWhenChanged = [&]<typename T>(T& value, T replacement) {
        auto saved = std::exchange(value, replacement);
        auto changed = fixture.candidate();
        assert(changed && base != changed);
        assert(candidate::findSolidColorDamage(*base, *changed).isEmpty());
        value = saved;
    };
    fullDamageWhenChanged(item.blurContentId, uint64_t{18});
    fullDamageWhenChanged(texture.id, uint64_t{12});
    fullDamageWhenChanged(texture.width, uint32_t{200});
    fullDamageWhenChanged(texture.height, uint32_t{202});
    fullDamageWhenChanged(texture.format, ui::PixelFormat::BGRA_8888);
    fullDamageWhenChanged(item.textureTransform.values[3][0], 0.25f);
    fullDamageWhenChanged(item.useTextureFiltering, true);
    fullDamageWhenChanged(item.usePremultipliedAlpha, false);
    fullDamageWhenChanged(item.isOpaque, true);
    fullDamageWhenChanged(layer.isOpaqueWithClientRoundedCorners, true);
    fullDamageWhenChanged(layer.alpha, half(.5f));
    fullDamageWhenChanged(layer.geometry.boundaries.r, 127.f);
    fullDamageWhenChanged(layer.sourceDataspace, ui::Dataspace::DISPLAY_P3);
    fullDamageWhenChanged(layer.disableBlending, true);
    fullDamageWhenChanged(layer.skipContentDraw, true);
    fullDamageWhenChanged(fixture.display.orientation, 1u);
    fullDamageWhenChanged(fixture.display.deviceHandlesColorTransform, true);
    std::swap(fixture.layers[0], fixture.layers[1]);
    assert(base != fixture.candidate());
    std::swap(fixture.layers[0], fixture.layers[1]);

    const auto rejected = [&]<typename T>(T& value, T replacement) {
        auto saved = std::exchange(value, replacement);
        assert(!fixture.candidate());
        value = saved;
    };
    rejected(item.blurContentId, uint64_t{0});
    rejected(texture.usage, GRALLOC_USAGE_HW_TEXTURE | GRALLOC_USAGE_PROTECTED);
    rejected(texture.usage, GRALLOC_USAGE_HW_TEXTURE | AHARDWAREBUFFER_USAGE_FRONT_BUFFER);
    rejected(texture.usage, uint64_t{0});
    rejected(texture.id, uint64_t{90});
    rejected(texture.format, ui::PixelFormat::RGBA_F16);
    rejected(item.maxLuminanceNits, 400.f);
    rejected(layer.sourceDataspace, ui::Dataspace::HDR);
    rejected(fixture.display.outputDataspace, ui::Dataspace::HDR);
    rejected(layer.luts, true);
    rejected(layer.stretchEffect.enabled, true);
    rejected(layer.edgeExtensionEffect.enabled, true);
    rejected(layer.geometry.roundedCornersRadii.empty, false);
    rejected(layer.geometry.clientDrawnCornersRadii.empty, false);
    rejected(fixture.layers[3].backgroundBlurRadius, 12);

    fixture.layers[1].source.solidColor.r = 0.7f;
    auto changed = fixture.candidate();
    const SkIRect expectedDamage{{28, 38, 46, 56}};
    assert(changed && candidate::findSolidColorDamage(*base, *changed) == expectedDamage);
    ++item.blurContentId;
    assert(candidate::findSolidColorDamage(*base, *fixture.candidate()).isEmpty());

    fixture.layers[1].source.buffer.buffer = std::make_shared<Texture>();
    fixture.layers[1].source.buffer.blurContentId = 19;
    const auto twoBuffers = fixture.candidate();
    assert(twoBuffers && twoBuffers->buffers.size() == 2);
    assert(twoBuffers == fixture.candidate());

    Fixture solids(false);
    const auto previousSolids = solids.previous();
    const auto candidateSolids = solids.candidate(std::nullopt);
    assert(previousSolids && candidateSolids && candidateSolids->buffers.empty());
    solids.layers[1].source.solidColor.r = 0.7f;
    assert(previous::findSolidColorDamage(*previousSolids, *solids.previous()) == expectedDamage);
    assert(candidate::findSolidColorDamage(*candidateSolids, *solids.candidate()) == expectedDamage);
}

static int64_t threadCpuNanos() {
    timespec time{};
    assert(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) == 0);
    return time.tv_sec * 1000000000LL + time.tv_nsec;
}

struct Measurement {
    double wallNanos;
    double cpuNanos;
    size_t hits;
};

template <typename T, typename Make, typename Damage>
Measurement measure(Fixture& fixture, const Make& make, const Damage& damage, bool changing) {
    constexpr int frames = 500000;
    BlurSourceHistory<T> history;
    auto lastWrite = make();
    size_t hits = 0;
    const auto beginCpu = threadCpuNanos();
    const auto begin = std::chrono::steady_clock::now();
    for (int frame = 1; frame <= frames; ++frame) {
        fixture.layers[3].alpha = (frame % 2 == 0) ? 0.5f : 1.f;
        if (changing) {
            fixture.layers[0].source.buffer.blurContentId = uint64_t(frame);
        }
        auto current = make();
        if (!current) continue;
        if (history.matches(frame, *current)) {
            ++hits;
            history.finishFrame(frame, *current, true, true);
        } else {
            if (lastWrite) {
                hits += !damage(*lastWrite, *current).isEmpty();
            }
            history.finishFrame(frame, *current, false, true);
            lastWrite = std::move(current);
        }
    }
    const auto end = std::chrono::steady_clock::now();
    const auto endCpu = threadCpuNanos();
    return {std::chrono::duration<double, std::nano>(end - begin).count() / frames,
            double(endCpu - beginCpu) / frames, hits};
}

int main(int argc, char** argv) {
    (void)argv;
    verify();
    if (argc == 1) {
        std::cout << "Production blur key/history/damage checks passed\n";
        return 0;
    }
    std::cout << "case,version,pair,wall_ns_per_frame,cpu_ns_per_frame,hits\n";
    constexpr const char* cases[] = {
            "solids", "buffer_off", "untrusted_buffer", "stable_buffer", "relatching_buffer",
    };
    for (size_t test = 0; test < std::size(cases); ++test) {
        Fixture fixture(test != 0);
        if (test == 2) {
            fixture.layers[0].source.buffer.blurContentId = 0;
        }
        const auto previousData = [&] { return fixture.previous(); };
        const auto candidateData = [&] {
            return fixture.candidate(test < 2 ? std::nullopt : std::optional<uint64_t>(90));
        };
        for (int repeat = 0; repeat < 20; ++repeat) {
            const auto record = [&](const char* version, Measurement sample) {
                std::cout << cases[test] << ',' << version << ',' << repeat << ','
                          << sample.wallNanos << ',' << sample.cpuNanos << ',' << sample.hits << '\n';
            };
            const auto runPrevious = [&] {
                record("previous", measure<previous::UnchangedBlurSource>(
                                           fixture, previousData, previous::findSolidColorDamage,
                                           test == 4));
            };
            const auto runCandidate = [&] {
                record("candidate", measure<candidate::UnchangedBlurSource>(
                                            fixture, candidateData, candidate::findSolidColorDamage,
                                            test == 4));
            };
            if (repeat % 2 == 0) {
                runPrevious();
                runCandidate();
            } else {
                runCandidate();
                runPrevious();
            }
        }
    }
}
