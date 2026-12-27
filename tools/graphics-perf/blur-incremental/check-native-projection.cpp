// Compiled through check-native-projection.py with the Android helper extracted verbatim.
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>

struct SkIRect {
    int l, t, r, b;
    int left() const { return l; }
    int top() const { return t; }
    int right() const { return r; }
    int bottom() const { return b; }
    int width() const { return r - l; }
    int height() const { return b - t; }
    bool isEmpty() const { return l >= r || t >= b; }
    static SkIRect MakeEmpty() { return {0, 0, 0, 0}; }
    static SkIRect MakeLTRB(int l, int t, int r, int b) { return {l, t, r, b}; }
    bool intersect(const SkIRect& that) {
        const auto i = MakeLTRB(std::max(l, that.l), std::max(t, that.t),
                                std::min(r, that.r), std::min(b, that.b));
        if (i.isEmpty()) return false;
        *this = i;
        return true;
    }
    void join(const SkIRect& that) {
        if (that.isEmpty()) return;
        *this = isEmpty() ? that
                          : MakeLTRB(std::min(l, that.l), std::min(t, that.t),
                                     std::max(r, that.r), std::max(b, that.b));
    }
    bool contains(const SkIRect& that) const {
        return that.isEmpty() || (!isEmpty() && l <= that.l && t <= that.t &&
                                  that.r <= r && that.b <= b);
    }
};
struct SkPoint {
    float a, b;
    float x() const { return a; }
    float y() const { return b; }
};
struct SkImageInfo {
    int w, h;
    int width() const { return w; }
    int height() const { return h; }
    SkIRect bounds() const { return {0, 0, w, h}; }
};
struct KawaseBlurDualFilterV2 {
    static constexpr int kMaxDownscaleSurfaces = 4;
    static constexpr float kInputScale = 0.25f;
    struct FilterParams { int passes; float depth; float step; };
    static FilterParams calculateFilterParams(uint32_t blurRadius);
    static SkIRect getFinalLagDamage(const SkIRect&, const SkIRect&, const SkPoint&,
                                    const SkImageInfo[], const SkImageInfo&, const FilterParams&);
};

#include "native-helper.inc"

enum class Pass { Quarter, Half, Up, Copy };

std::array<int, 2> projectAxis(int dirtyMin, int dirtyMax, int srcMin, int srcMax, int dstMax,
                               double scale, double origin, Pass pass, double radius,
                               bool yAxis) {
    std::array<double, 8> offsets{};
    int count = 1;
    if (pass == Pass::Quarter || pass == Pass::Half) {
        offsets[0] = pass == Pass::Quarter ? 0.25 : 0.5;
        offsets[1] = -offsets[0];
        count = 2;
    } else if (pass == Pass::Up) {
        constexpr std::array<double, 8> xs = {0, 1, .623489802, -.222520934, -.900968868,
                                              .900968868, -.222520934, -.623489802};
        constexpr std::array<double, 8> ys = {0, 0, .781831482, .974927912, .433883739,
                                             -.433883739, -.974927912, -.781831482};
        offsets = yAxis ? ys : xs;
        count = offsets.size();
        for (auto& offset : offsets) offset *= radius;
    }
    const double midpoint = (srcMin + srcMax) / 2.0;
    const double low = std::min(midpoint, srcMin + .5001);
    const double high = std::max(midpoint, srcMax - .5001);
    std::array<int, 2> result = {dstMax, 0};
    for (int i = 0; i < dstMax; ++i) {
        for (int tap = 0; tap < count; ++tap) {
            const double sample = std::clamp((i + .5 + offsets[tap]) / scale + origin,
                                             low, high) - .5;
            const int base = static_cast<int>(std::floor(sample));
            const bool lo = dirtyMin <= base && base < dirtyMax;
            const bool hi = sample > base && dirtyMin <= base + 1 && base + 1 < dirtyMax;
            if (lo || hi) {
                result[0] = std::min(result[0], i);
                result[1] = i + 1;
                break;
            }
        }
    }
    return result;
}

SkIRect trace(SkIRect dirty, SkIRect src, const SkImageInfo& out, double scale,
              SkPoint origin, Pass pass, double radius = 0) {
    if (!dirty.intersect(src)) return SkIRect::MakeEmpty();
    // Independent projections permit extra x/y combinations without
    // depending on the native guard.
    auto x = projectAxis(dirty.l, dirty.r, src.l, src.r, out.w, scale, origin.x(), pass, radius, false);
    auto y = projectAxis(dirty.t, dirty.b, src.t, src.b, out.h, scale, origin.y(), pass, radius, true);
    return {x[0], y[0], x[1], y[1]};
}

SkIRect reference(SkIRect dirty, SkIRect clamp, SkPoint origin, const SkImageInfo logical[],
                  SkImageInfo backing, KawaseBlurDualFilterV2::FilterParams params) {
    SkIRect down[4];
    down[0] = trace(dirty, clamp, logical[0], 0.25, origin, Pass::Quarter);
    for (int i = 1; i <= params.passes; ++i) {
        const double scale = static_cast<float>(logical[i].w) / logical[i - 1].w;
        down[i] = trace(down[i - 1], logical[i - 1].bounds(), logical[i], scale, {0, 0}, Pass::Half);
    }
    const auto seed = trace(down[0], logical[0].bounds(), backing, 1, {0, 0}, Pass::Copy);
    if (params.passes == 0) return seed;
    SkIRect current = down[params.passes];
    for (int i = params.passes - 1; i >= 0; --i) {
        const double scale = static_cast<float>(logical[i].w) / logical[i + 1].w;
        current = trace(current, logical[i + 1].bounds(), i ? logical[i] : backing, scale,
                        {0, 0}, params.step == 0 ? Pass::Copy : Pass::Up, params.step);
        if (params.depth - i < 1) current.join(i ? down[i] : seed);
    }
    return current;
}

int main() {
    int partial = 0, fallback = 0, partialAtClamp = 0;
    auto run = [&](SkIRect dirty, SkIRect clamp, SkPoint origin, SkImageInfo backing,
                   KawaseBlurDualFilterV2::FilterParams params, bool expected = false) {
        SkImageInfo logical[4];
        for (int i = 0; i < 4; ++i) {
            logical[i] = {std::max(1, clamp.width() / (4 << i)),
                          std::max(1, clamp.height() / (4 << i))};
        }
        const auto rect = KawaseBlurDualFilterV2::getFinalLagDamage(dirty, clamp, origin,
                                                                    logical, backing, params);
        if (rect.isEmpty()) {
            assert(!expected);
            ++fallback;
            return;
        }
        ++partial;
        if (dirty.l < clamp.l + 2 || dirty.t < clamp.t + 2 ||
            dirty.r > clamp.r - 2 || dirty.b > clamp.b - 2) ++partialAtClamp;
        assert(backing.bounds().contains(rect));
        const int full = backing.w * backing.h;
        const int changed = rect.width() * rect.height();
        assert(changed <= full / 4 && full - changed >= 4096);
        assert(rect.contains(reference(dirty, clamp, origin, logical, backing, params)));
    };
    // Native Graphite test geometry with the production solid-bounds guard.
    run({369, 742, 419, 785}, {31, 81, 752, 1516}, {30.25f, 80.5f}, {384, 384},
        KawaseBlurDualFilterV2::calculateFilterParams(18), true);
    run({369, 742, 419, 785}, {31, 81, 752, 1516}, {30.25f, 80.5f}, {384, 384},
        KawaseBlurDualFilterV2::calculateFilterParams(12), true);
    run({390, 12, 391, 32}, {0, 0, 392, 305}, {0, 0}, {512, 512},
        {1, .7f, 0.75f}, true);
    std::mt19937 rng(98413);
    constexpr int kCases = 12000;
    for (int i = 0; i < kCases; ++i) {
        const int w = 7 + rng() % 2145;
        const int h = 7 + rng() % 2145;
        const int l = rng() % 23;
        const int t = rng() % 59;
        const int backing = std::max(w, h) / 4 + 1 + rng() % 83;
        const int mode = i % 6;
        const int x = l + (mode == 0 ? 0 : mode == 1 ? w - 2 : rng() % w);
        const int y = t + (mode == 2 ? 1 : mode == 3 ? h - 2 : rng() % h);
        const int r = x + 1 + rng() % 19;
        const int b = y + 1 + rng() % 23;
        const int passes = i % 4;
        const float depth = passes ? passes - (i % 3 ? 0.25f : 0.0f) : 0;
        const float step = i % 13 ? 0.1f + (rng() % 155) / 10.f : 60.f;
        run({x, y, r, b}, {l, t, l + w, t + h},
            {l - 0.25f, t - 0.5f}, {backing, backing}, {passes, depth, step});
    }
    assert(partial > 1000 && fallback > 1000 && partialAtClamp > 100);
    std::cout << "PASS native projection, " << kCases + 3 << " cases, " << partial
              << " partial, " << partialAtClamp << " partial with clamped edge damage, "
              << fallback << " fallbacks\n";
}
