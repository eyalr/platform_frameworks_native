#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <expected>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <cstdint>
#include <string_view>

#define ALOGV(...)
#define ALOGW(...)
#define SFTRACE_NAME(...)

namespace base {
using std::expected;
using std::unexpected;
struct unique_fd {
    int value = -1;
    unique_fd() = default;
    unique_fd(int fd) : value(fd) {}
};
}

namespace renderengine {
struct ExternalTexture {
    const ExternalTexture* getBuffer() const { return this; }
    unsigned getId() const { return 1; }
};
}

using nsecs_t = int64_t;
using namespace std::chrono_literals;
constexpr nsecs_t ns(std::chrono::nanoseconds duration) { return duration.count(); }

namespace sysprop {
struct SurfaceFlingerProperties {
    static std::optional<int> display_update_imminent_timeout_ms() { return std::nullopt; }
};
}

constexpr int BAD_VALUE = -22;
using FenceResult = std::expected<int, int>;
enum class Work { Cheap, Gamut, Blur, Device, Failed, NoBuffer };

struct PowerAdvisorModel {
    std::array<bool, 2> expensiveDisplays{};
    bool expensiveMode = false;
    int onRequests = 0;
    int offRequests = 0;
    int halTransitions = 0;

    void setExpensiveRenderingExpected(unsigned display, bool expected) {
        expected ? ++onRequests : ++offRequests;
        expensiveDisplays[display] = expected;
        const bool newMode = std::ranges::any_of(expensiveDisplays, [](bool active) {
            return active;
        });
        if (newMode != expensiveMode) {
            expensiveMode = newMode;
            ++halTransitions;
        }
    }
};

struct ClientDisplay {
    int outputDataspace = 0;
};

struct ClientLayer {
    int sourceDataspace = 0;
};

struct TestOutput {
    TestOutput(PowerAdvisorModel& advisor, unsigned display = 0)
          : advisor(advisor), display(display) {}

    const auto& getState() const { return mState; }

    void setExpensiveRenderingExpected(bool expected) {
        advisor.setExpensiveRenderingExpected(display, expected);
    }

    struct RenderSurface {
        bool available = true;
        std::shared_ptr<renderengine::ExternalTexture> tex =
                std::make_shared<renderengine::ExternalTexture>();
        std::shared_ptr<renderengine::ExternalTexture> dequeueBuffer(base::unique_fd*) const {
            return available ? tex : nullptr;
        }
    };

    struct State {
        bool usesClientComposition = true;
        bool flipClientTarget = false;
        bool reusedClientComposition = false;
    };

    struct Cache {
        // Cache testing repeats the same settings on the same target.
        bool exists(unsigned, ClientDisplay, const std::array<ClientLayer, 1>&) const {
            return cached;
        }
        void add(unsigned, ClientDisplay, const std::array<ClientLayer, 1>&) { cached = true; }
        void remove(unsigned) { cached = false; }
        bool cached = false;
    };

    PowerAdvisorModel& advisor;
    unsigned display;
    RenderSurface surface;
    RenderSurface* mRenderSurface = &surface;
    State mState;
    Cache cache;
    Cache* mClientCompositionRequestCache = nullptr;
    const void* mLayerRequestingBackgroundBlur = nullptr;
};

#include "power-extracted.inc"

template <typename Output, typename Scenario>
void exercise(std::string_view name, unsigned hz, std::string_view variant, Scenario scenario) {
    PowerAdvisorModel advisor;
    Output output(advisor);
    Output other(advisor, 1);
    int boostedFrames = 0;
    int totalFrames = 0;
    const auto frame = [&](Work work, Work otherWork = Work::Cheap) {
        const nsecs_t now = totalFrames * ns(1s) / hz;
        output.draw(work, now);
        other.draw(otherWork, now);
        boostedFrames += advisor.expensiveMode;
        ++totalFrames;
    };

    scenario(frame);
    std::cout << name << ',' << hz << ',' << variant << ',' << totalFrames << ',' << boostedFrames
              << ',' << advisor.onRequests << ',' << advisor.offRequests << ','
              << advisor.halTransitions << '\n';
}

template <typename Scenario>
void compare(std::string_view name, unsigned hz, Scenario scenario) {
    exercise<original::Output>(name, hz, "original", scenario);
    exercise<candidate::Output>(name, hz, "candidate", scenario);
}

void checks() {
    PowerAdvisorModel advisor;
    candidate::Output tested(advisor);
    assert(tested.draw(Work::Gamut, 0).has_value() && advisor.expensiveMode);
    tested.draw(Work::Cheap, ns(79ms));
    assert(advisor.expensiveMode);
    assert(!tested.draw(Work::Failed, ns(85ms)).has_value());
    tested.draw(Work::Cheap, ns(164ms));
    assert(advisor.expensiveMode);
    assert(!tested.draw(Work::NoBuffer, ns(165ms)).has_value());
    assert(advisor.expensiveMode);
    tested.draw(Work::Cheap, ns(165ms));
    assert(!advisor.expensiveMode && advisor.halTransitions == 2);
    tested.draw(Work::Cheap, ns(200ms));
    assert(advisor.halTransitions == 2);

    tested.draw(Work::Blur, ns(300ms));
    tested.draw(Work::Device, ns(301ms));
    assert(!advisor.expensiveMode && advisor.halTransitions == 4);
    tested.draw(Work::Cheap, ns(500ms));
    assert(advisor.offRequests == 2);

    tested.mClientCompositionRequestCache = &tested.cache;
    tested.draw(Work::Blur, ns(600ms));
    tested.draw(Work::Blur, ns(601ms));
    assert(!advisor.expensiveMode && advisor.halTransitions == 6);
    assert(tested.mState.reusedClientComposition);
    tested.mClientCompositionRequestCache = nullptr;
    tested.draw(Work::Cheap, ns(700ms));
    assert(advisor.offRequests == 3);

    candidate::Output other(advisor, 1);
    other.draw(Work::Blur, ns(800ms));
    tested.draw(Work::Blur, ns(790ms));
    tested.draw(Work::Cheap, ns(870ms));
    assert(!advisor.expensiveDisplays[0] && advisor.expensiveMode);
    other.draw(Work::Cheap, ns(880ms));
    assert(!advisor.expensiveMode && advisor.halTransitions == 8);

    for (auto timeout : {0ms, -1ms}) {
        tested.setExpensiveRenderingExpected(true);
        tested.updateExpensiveRenderingHintAfterDraw(true, true, ns(900ms), timeout);
        tested.updateExpensiveRenderingHintAfterDraw(false, true, ns(1500ms), timeout);
        assert(advisor.expensiveMode);
        tested.setExpensiveRenderingExpected(false);
    }
}

void traces() {
    checks();
    std::cout << "case,hz,variant,total_frames,boosted_frames,true_notices,false_notices,hal_changes\n";
    for (unsigned hz : {60, 120}) {
        compare("one_expensive_then_120_cheap", hz, [](auto frame) {
            frame(Work::Gamut);
            for (int i = 0; i < 120; ++i) frame(Work::Cheap);
        });
        compare("alternating", hz, [](auto frame) {
            for (int i = 0; i < 60; ++i) {
                frame(Work::Blur);
                frame(Work::Cheap);
            }
        });
        compare("repeated_expensive_then_three_cheap", hz, [](auto frame) {
            for (int i = 0; i < 30; ++i) {
                frame(Work::Blur);
                for (int j = 0; j < 3; ++j) frame(Work::Cheap);
            }
        });
        compare("repeated_expensive_then_12_cheap", hz, [](auto frame) {
            for (int i = 0; i < 10; ++i) {
                frame(Work::Blur);
                for (int j = 0; j < 12; ++j) frame(Work::Cheap);
            }
        });
        compare("failed_draw_extends_hold", hz, [](auto frame) {
            frame(Work::Blur);
            frame(Work::Cheap);
            frame(Work::Failed);
            frame(Work::Cheap);
            frame(Work::NoBuffer);
            for (int i = 0; i < 12; ++i) frame(Work::Cheap);
        });
        compare("second_display_exits_expensive_later", hz, [](auto frame) {
            frame(Work::Blur, Work::Gamut);
            for (int i = 0; i < 5; ++i) frame(Work::Cheap, Work::Gamut);
            for (int i = 0; i < 15; ++i) frame(Work::Cheap, Work::Cheap);
        });
    }
}

template <typename Output>
double timing(bool alternating) {
    PowerAdvisorModel advisor;
    Output output(advisor);
    constexpr int iterations = 2000000;
    const auto started = std::chrono::steady_clock::now();
    if (!alternating) output.draw(Work::Blur, 0);
    for (int i = 0; i < iterations; ++i) {
        const auto result = output.draw(alternating && (i & 1) ? Work::Blur : Work::Cheap,
                                        i * ns(1s) / 120);
        asm volatile("" : : "g"(result.has_value()) : "memory");
    }
    const auto duration = std::chrono::steady_clock::now() - started;
    return std::chrono::duration<double, std::nano>(duration).count() / iterations;
}

void bench() {
    std::cout << std::setprecision(6) << "case,pair,original_ns,candidate_ns\n";
    for (bool alternating : {false, true}) {
        timing<original::Output>(alternating);
        timing<candidate::Output>(alternating);
        for (int pair = 1; pair <= 12; ++pair) {
            double originalNs;
            double candidateNs;
            if (pair % 2 == 1) {
                originalNs = timing<original::Output>(alternating);
                candidateNs = timing<candidate::Output>(alternating);
            } else {
                candidateNs = timing<candidate::Output>(alternating);
                originalNs = timing<original::Output>(alternating);
            }
            std::cout << (alternating ? "alternating" : "steady_cheap") << ',' << pair << ','
                      << originalNs << ',' << candidateNs << '\n';
        }
    }
}

int main(int argc, char**) {
    if (argc == 1) {
        traces();
    } else {
        bench();
    }
}
