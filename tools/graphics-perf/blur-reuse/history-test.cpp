#include "BlurSourceHistory.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>

using android::renderengine::skia::BlurSourceHistory;

namespace {
void require(bool value, const char* test) {
    if (!value) {
        std::cerr << "FAIL " << test << '\n';
        std::exit(EXIT_FAILURE);
    }
}

struct SourceKey {
    std::array<uint32_t, 4> lowerColors;
    uint32_t radius;
    uint32_t display;
    bool operator==(const SourceKey&) const = default;
};

struct Frame {
    SourceKey source;
    bool eligible;
    bool prime;
    bool submitted;
    bool hit;
};

void checkHistory() {
    const SourceKey a{{4, 8, 2, 9}, 60, 0};
    const SourceKey b{{4, 8, 2, 7}, 60, 0};
    const SourceKey c{{4, 8, 2, 7}, 12, 0};
    const SourceKey d{{4, 8, 2, 7}, 12, 1};
    const Frame frames[]{
            {a, true, true, true, false},
            {a, true, false, true, false},
            {a, true, false, true, true},
            {a, true, false, true, true},
            {b, true, false, true, false},
            {b, true, false, true, true},
            {c, true, false, true, false},
            {c, true, false, true, true},
            {c, true, false, false, true}, // Display submission failed on a hit.
            {c, true, false, false, false}, // Deferred submission also failed.
            {c, true, false, true, false},
            {c, false, false, true, false}, // Bypass/cache hit/no usable source.
            {c, true, false, true, false},
            {d, true, false, true, false},
            {d, true, false, true, true},
            {d, true, true, true, false}, // Re-prime after texture/session reset.
            {d, true, false, true, false},
            {d, true, false, true, true},
    };

    BlurSourceHistory<SourceKey> history;
    uint64_t frameId = 0;
    for (const auto& frame : frames) {
        ++frameId;
        if (frame.prime) {
            history.reset();
        }
        const bool hit = frame.eligible && history.matches(frameId, frame.source);
        require(hit == frame.hit, "reuse transition");
        if (frame.eligible) {
            history.finishFrame(frameId, frame.source, hit, frame.submitted && !frame.prime);
        }
    }

    require(!history.matches(frameId, d), "reject repeated frame");
    require(!history.matches(frameId - 1, d), "reject reversed frame");
    require(!history.matches(frameId + 2, d), "reject missed frame");
    history.finishFrame(UINT64_MAX, a, false, true);
    require(!history.matches(0, a), "reject wrapped frame");
    std::cout << "PASS 18 state transitions and 4 frame order guards\n";
}
} // namespace

int main() {
    checkHistory();
}
