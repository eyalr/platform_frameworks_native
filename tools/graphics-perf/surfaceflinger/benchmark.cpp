#include <ui/Region.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <random>
#include <string_view>
#include <time.h>
#include <vector>

using android::Rect;
using android::Region;

struct Layer {
    Region visible;
    Region covered;
    Region aboveOpaque;
    Region oldVisible;
    Region oldCovered;
    bool contentDirty;
};

Layer makeLayer(const Region& footprint, const Region& aboveCovered, const Region& aboveOpaque,
                const Region& oldFootprint, const Region& oldAboveCovered,
                const Region& oldAboveOpaque, bool contentDirty = false) {
    return {footprint - aboveOpaque, footprint & aboveCovered, aboveOpaque,
            oldFootprint - oldAboveOpaque, oldFootprint & oldAboveCovered, contentDirty};
}

#include "damage.inc"

using DamageFn = Region (*)(const Layer&);
constexpr std::array<DamageFn, 3> functions = {baseline, baselineControl, candidate};
constexpr std::array<std::string_view, 3> names = {"baseline", "baseline_control", "candidate"};

bool inside(const Region& r, int x, int y) {
    return std::any_of(r.begin(), r.end(), [&](const Rect& rect) {
        return rect.left <= x && x < rect.right && rect.top <= y && y < rect.bottom;
    });
}

void verify(const Layer& l, bool pixelCheck) {
    const Region expected = baseline(l);
    for (size_t variant = 1; variant < functions.size(); ++variant) {
        const Region actual = functions[variant](l);
        if (!actual.hasSameRects(expected)) {
            std::cerr << "Rectangle comparison failed for " << names[variant] << '\n';
            std::exit(1);
        }
    }
    if (!pixelCheck) return;
    for (int y = -8; y < 24; ++y) {
        for (int x = -8; x < 24; ++x) {
            const bool v = inside(l.visible, x, y);
            const bool c = inside(l.covered, x, y);
            const bool o = inside(l.aboveOpaque, x, y);
            const bool vOld = inside(l.oldVisible, x, y);
            const bool cOld = inside(l.oldCovered, x, y);
            const bool dirty = !o && (l.contentDirty ? v || vOld
                                                    : v && (cOld || (!c && !vOld)));
            if (dirty != inside(expected, x, y)) {
                std::cerr << "Independent pixel check failed at " << x << ',' << y << '\n';
                std::exit(1);
            }
        }
    }
}

Region randomRegion(std::mt19937& random) {
    std::uniform_int_distribution count(0, 11);
    std::uniform_int_distribution coordinate(-8, 12);
    std::uniform_int_distribution length(0, 12);
    Region result;
    for (int i = count(random); i > 0; --i) {
        const int x = coordinate(random);
        const int y = coordinate(random);
        result.orSelf(Rect(x, y, x + length(random), y + length(random)));
    }
    return result;
}

void verifyRandom() {
    std::mt19937 random(0x5a17f11);
    for (size_t i = 0; i < 12000; ++i) {
        const Region current = randomRegion(random);
        const Region currentOpaque = randomRegion(random);
        const Region currentCovered = randomRegion(random) | currentOpaque;
        const Region old = i % 4 == 0 ? current : randomRegion(random);
        const Region oldOpaque = i % 4 == 0 ? currentOpaque : randomRegion(random);
        const Region oldCovered = randomRegion(random) | oldOpaque;
        verify(makeLayer(current, currentCovered, currentOpaque, old, oldCovered,
                         oldOpaque, i % 8 == 0), true);
    }
}

Region strips(int count, bool vertical, int length, int offset = 0) {
    Region result;
    for (int i = 0; i < count; ++i) {
        const int p = i * 4 + offset;
        result.orSelf(vertical ? Rect(p, 0, p + 2, length) : Rect(0, p, length, p + 2));
    }
    return result;
}

struct Scenario {
    std::string_view name;
    std::vector<Layer> layers;
    int iterations;
};

std::vector<Scenario> scenarios() {
    std::vector<Scenario> out = {
            {"cold_start", {}, 100000},
            {"static_uncovered", {}, 100000},
            {"static_covered", {}, 100000},
            {"moving_small", {}, 100000},
            {"moving_4k", {}, 100000},
            {"dirty_4k_occluded", {}, 100000},
            {"fragmented_36", {}, 16000},
            {"fragmented_128", {}, 5000},
            {"crosshatch_32", {}, 2500},
            {"crosshatch_128", {}, 4},
    };
    for (int n = 0; n < 16; ++n) {
        const Region small(Rect(0, 0, 120 + n, 80));
        const Region large(Rect(0, 0, 3840 - n, 2160));
        const Region priorLarge(Rect(12 + n, 0, 3852, 2160));
        const Region smallCovered(Rect(0, 0, 30, 20 + n));
        const Region largeOpaque(Rect(0, 0, 320, 2160));
        const Region oldLargeOpaque(Rect(12, 0, 400, 2160));
        const Region oldLargeCovered(Rect(12, 0, 600, 2160));
        const Region oldSmall(Rect(10 + n, 10, 130 + n, 90));
        out[0].layers.push_back(makeLayer(small, smallCovered, {}, {}, {}, {}));
        out[1].layers.push_back(makeLayer(small, {}, {}, small, {}, {}));
        out[2].layers.push_back(makeLayer(small, smallCovered, {}, small, smallCovered, {}));
        out[3].layers.push_back(makeLayer(small, smallCovered, {}, oldSmall, smallCovered, {}));
        out[4].layers.push_back(makeLayer(large, largeOpaque, largeOpaque, priorLarge,
                                         oldLargeCovered, oldLargeOpaque));
        out[5].layers.push_back(makeLayer(large, largeOpaque, largeOpaque, priorLarge,
                                         oldLargeCovered, oldLargeOpaque, true));
        for (int j = 0; j < 2; ++j) {
            const int count = j == 0 ? 36 : 128;
            const int size = 4 * count + 16;
            const Region full(Rect(0, 0, size, size + n));
            const Region old(Rect(n + 1, 0, size, size));
            const Region nowOpaque = strips(count, true, size + n);
            const Region oldOpaque = strips(count, true, size, n % 4);
            const Region oldC = oldOpaque | Region(Rect(0, 0, size, 10 + n));
            out[6 + j].layers.push_back(makeLayer(full, nowOpaque, nowOpaque, old, oldC, oldOpaque));
        }
        for (int j = 0; j < 2; ++j) {
            const int count = j == 0 ? 32 : 128;
            const int size = 4 * count + 16;
            const Region full(Rect(0, 0, size, size + n));
            const Region horizontal = strips(count, false, size, n % 3);
            const Region vertical = strips(count, true, size);
            // Their union has quadratic span complexity. Use the horizontal region
            // as the old layer footprint and translucent vertical strips as coverage.
            out[8 + j].layers.push_back(makeLayer(full, vertical, {}, horizontal, {}, {}));
        }
    }
    return out;
}

void verifyCorners() {
    const Region a(Rect(-8, -8, 4, 4));
    const Region b(Rect(4, -8, 12, 4));
    const Region c(Rect(-3, -3, 6, 12));
    const Region shapes[] = {Region(), a, b, c, a | b, a | c, a - c};
    for (const auto& current : shapes) {
        for (const auto& old : shapes) {
            for (const auto& opaque : shapes) {
                for (bool dirty : {false, true}) {
                    verify(makeLayer(current, opaque | b, opaque, old, a | c, a, dirty), true);
                }
            }
        }
    }
}

uint64_t threadNanos() {
    timespec t{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0) std::abort();
    return uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}

struct PaintLayer {
    Region shape;
    uint8_t color;
    uint8_t alpha;
};

constexpr int screenWidth = 64;
constexpr int screenHeight = 48;
using Frame = std::vector<PaintLayer>;
using Pixels = std::array<uint8_t, screenWidth * screenHeight>;

Frame defaultFrame() {
    return {
            {Region(Rect(0, 0, 64, 48)), 10, 255},
            {Region(Rect(4, 8, 52, 43)), 70, 255},
            {Region(Rect(0, 0, 64, 7)), 120, 255},
            {Region(Rect(25, 25, 56, 46)), 200, 64},
            {strips(5, true, 20, 36), 240, 255},
    };
}

Frame animate(int frame, std::mt19937& random) {
    auto next = defaultFrame();
    const int slide = int(random() % 9) - 4;
    if (frame % 4 != 0) next[1].shape.translateSelf(slide, 0);
    if (frame % 5 != 0) next[2].color = uint8_t(random());
    if (frame % 3 != 0) {
        next[3].shape.translateSelf(-slide, 0);
        next[3].alpha = uint8_t(30 + random() % 200);
    }
    if (frame % 7 == 0) next[4].shape.translateSelf(0, slide + 4);
    return next;
}

std::vector<Layer> frameInputs(const Frame& old, const Frame& current) {
    std::vector<Layer> inputs;
    Region aboveCovered, oldAboveCovered;
    Region aboveOpaque, oldAboveOpaque;
    for (std::size_t i = current.size(); i-- > 0;) {
        const auto& now = current[i];
        const auto& prior = old[i];
        const bool contentDirty = !now.shape.hasSameRects(prior.shape) || now.color != prior.color ||
                                  now.alpha != prior.alpha;
        auto layer = makeLayer(now.shape, aboveCovered, aboveOpaque, prior.shape, oldAboveCovered,
                               oldAboveOpaque, contentDirty);
        if (layer.visible.isEmpty() || layer.oldVisible.isEmpty()) {
            std::cerr << "Illustrative stack unexpectedly has a layer with no visibility\n";
            std::abort();
        }
        inputs.push_back(layer);
        aboveCovered.orSelf(now.shape);
        oldAboveCovered.orSelf(prior.shape);
        if (now.alpha == 255) aboveOpaque.orSelf(now.shape);
        if (prior.alpha == 255) oldAboveOpaque.orSelf(prior.shape);
    }
    return inputs;
}

uint8_t composedPixel(const Frame& frame, int x, int y) {
    unsigned value = 0;
    for (const auto& layer : frame) {
        if (inside(layer.shape, x, y)) {
            value = (layer.color * layer.alpha + value * (255 - layer.alpha) + 127) / 255;
        }
    }
    return static_cast<uint8_t>(value);
}

Pixels compose(const Frame& frame) {
    Pixels colors{};
    for (int y = 0; y < screenHeight; ++y) {
        for (int x = 0; x < screenWidth; ++x) colors[y * screenWidth + x] = composedPixel(frame, x, y);
    }
    return colors;
}

bool referenceDamage(const Frame& old, const Frame& current, int x, int y) {
    bool covered = false, opaque = false;
    bool oldCovered = false, oldOpaque = false;
    bool damaged = false;

    for (std::size_t i = current.size(); i-- > 0;) {
        const auto& now = current[i];
        const auto& prior = old[i];
        const bool dirtyContent = !prior.shape.hasSameRects(now.shape) || now.color != prior.color ||
                                  now.alpha != prior.alpha;
        const bool hit = inside(now.shape, x, y);
        const bool hitOld = inside(prior.shape, x, y);
        const bool visible = hit && !opaque;
        const bool visibleOld = hitOld && !oldOpaque;
        const bool thisDamage = dirtyContent ? !opaque && (visible || visibleOld)
                : visible && ((hitOld && oldCovered) || (!covered && !visibleOld));
        damaged = damaged || thisDamage;
        covered = covered || hit;
        oldCovered = oldCovered || hitOld;
        opaque = opaque || (hit && now.alpha == 255);
        oldOpaque = oldOpaque || (hitOld && prior.alpha == 255);
    }
    return damaged;
}

void verifyComposition(std::vector<Scenario>& cases) {
    std::mt19937 random(0x18219);
    Frame old = defaultFrame();
    Pixels previous = compose(old);
    Scenario mixed{"mixed_stack", {}, 4096};
    for (int frame = 0; frame < 384; ++frame) {
        auto current = animate(frame, random);
        auto inputs = frameInputs(old, current);
        const auto committed = compose(current);
        auto increment = previous;
        Region dirty;
        for (const auto& layer : inputs) {
            verify(layer, false);
            dirty.orSelf(candidate(layer));
        }
        for (int y = 0; y < screenHeight; ++y) {
            for (int x = 0; x < screenWidth; ++x) {
                const bool changed = inside(dirty, x, y);
                if (changed != referenceDamage(old, current, x, y)) {
                    std::cerr << "Composite truth mask mismatch at frame " << frame << '\n';
                    std::exit(1);
                }
                if (changed) increment[y * screenWidth + x] = composedPixel(current, x, y);
            }
        }
        if (increment != committed) {
            std::cerr << "Full and incremental repaint differ at frame " << frame << '\n';
            std::exit(1);
        }
        old = current;
        previous = committed;
        if (frame < 26) mixed.layers.insert(mixed.layers.end(), inputs.begin(), inputs.end());
    }
    // Use 128 inputs in the timed loop to cheaply advance across layers and frames.
    mixed.layers.resize(128);
    cases.push_back(mixed);
}

double timeScenario(const Scenario& scenario, DamageFn fn, int iterations) {
    uint64_t checksum = 0;
    const size_t mask = scenario.layers.size() - 1;
    const auto start = threadNanos();
    for (int i = 0; i < iterations; ++i) {
        const auto result = fn(scenario.layers[size_t(i) & mask]);
        checksum += uint64_t(result.getBounds().width()) + uint64_t(result.end() - result.begin());
        asm volatile("" : "+r"(checksum) : : "memory");
    }
    return double(threadNanos() - start) / iterations;
}

int main(int argc, char** argv) {
    const bool testOnly = argc == 2 && std::string_view(argv[1]) == "--test-only";
    auto cases = scenarios();
    verifyCorners();
    verifyRandom();
    for (const auto& scenario : cases) {
        for (const auto& layer : scenario.layers) verify(layer, false);
    }
    verifyComposition(cases);
    std::cerr << "Verified 12000 random, 686 corner, and 160 benchmark cases, plus 384 composite frames.\n";
    if (testOnly) return 0;

    std::mt19937 random(0x52af);
    std::cout << "scenario,pair,block,variant,iterations,ns_per_call\n" << std::fixed
              << std::setprecision(2);
    for (const auto& scenario : cases) {
        const int calibration = std::max(4, std::min(scenario.iterations, 4096));
        for (auto fn : functions) timeScenario(scenario, fn, calibration);
        const double perCall = timeScenario(scenario, baseline, calibration);
        const int iterations = std::clamp(static_cast<int>(650000 / perCall), 4, 65536);
        for (int pair = 0; pair < 31; ++pair) {
            std::array<size_t, 2> opponents = {1, 2};
            if (random() & 1) std::swap(opponents[0], opponents[1]);
            for (const size_t opponent : opponents) {
                const bool originalFirst = random() & 1;
                const size_t first = originalFirst ? 0 : opponent;
                const size_t second = originalFirst ? opponent : 0;
                const std::array<size_t, 4> order = {first, second, second, first};
                for (size_t i = 0; i < order.size(); ++i) {
                    const auto variant = order[i];
                    const double nanos = timeScenario(scenario, functions[variant], iterations);
                    std::cout << scenario.name << ',' << pair + 1 << ','
                              << names[opponent] << ',' << names[variant] << ','
                              << iterations << ',' << nanos << '\n';
                }
            }
        }
    }
}
