#!/usr/bin/env python3
"""Build the actual final lag rectangle helper with Skia size/rect stand-ins."""

import argparse
import os
import subprocess
import tempfile
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("implementation", type=Path, help="path to KawaseBlurDualFilterV2.cpp")
IMPLEMENTATION = parser.parse_args().implementation
SOURCE = IMPLEMENTATION.read_text()
START = SOURCE.index("bool KawaseBlurDualFilterV2::isPipelineAreaSparse")
SHARED_EDGE = SOURCE.index("SkIRect KawaseBlurDualFilterV2::getFinalLagSharedEdge", START)
END = SOURCE.index("\n}", SHARED_EDGE) + 2

PREFIX = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>

struct SkISize {
    int w, h;
    int width() const { return w; }
    int height() const { return h; }
    bool isEmpty() const { return w <= 0 || h <= 0; }
};
struct SkIRect {
    int left, top, right, bottom;
    static SkIRect MakeEmpty() { return {0, 0, 0, 0}; }
    static SkIRect MakeLTRB(int l, int t, int r, int b) { return {l, t, r, b}; }
    bool isEmpty() const { return left >= right || top >= bottom; }
};
struct KawaseBlurDualFilterV2 {
    static bool isPipelineAreaSparse(const SkISize&, const SkISize&);
    static SkIRect getFinalLagSharedEdge(const SkISize&, const SkISize&,
                                        const SkISize&, float radius);
};
"""

HARNESS = r"""
using Filter = KawaseBlurDualFilterV2;
constexpr std::array offsetsX{0.0f, 1.0f, 0.623489802f, -0.222520934f, -0.900968868f,
                              0.900968868f, -0.222520934f, -0.623489802f};
constexpr std::array offsetsY{0.0f, 0.0f, 0.781831482f, 0.974927912f, 0.433883739f,
                              -0.433883739f, -0.974927912f, -0.781831482f};

// Compute both potential tail starts with an independent, wide-precision lower bound.
int firstTailPixel(int logicalIn, int logicalOut, int backing, float radius, float scale) {
    const long double start = (logicalIn + 0.5L) * scale + radius - 0.5L;
    const long double original = std::clamp(std::ceil(start),
                                           static_cast<long double>(logicalOut),
                                           static_cast<long double>(backing));
    return static_cast<int>(original);
}

bool verify(SkISize input, SkISize output, SkISize backing, float radius) {
    const auto stamp = Filter::getFinalLagSharedEdge(input, output, backing, radius);
    const float scale = static_cast<float>(output.w) / input.w;
    const int x = firstTailPixel(input.w, output.w, backing.w, radius, scale);
    const int y = firstTailPixel(input.h, output.h, backing.h, radius, scale);
    const int64_t tailX = int64_t{backing.w - x} * backing.h;
    const int64_t tailY = int64_t{backing.h - y} * backing.w;
    const int64_t total = int64_t{backing.w} * backing.h;
    const bool horizontal = tailX >= tailY;
    const int span = horizontal ? backing.h : backing.w;
    const int64_t tail = horizontal ? tailX : tailY;
    assert(stamp.isEmpty() == (2 * tail < total || tail - span < 256));
    const bool sparse = Filter::isPipelineAreaSparse(output, backing);
    assert(sparse == (int64_t{output.w} * output.h <= total / 2));
    if (!sparse) {
        assert(stamp.isEmpty());
        for (int divisor : {1, 2, 4, 8}) {
            const int levelW = std::max(1, backing.w / divisor);
            const int levelH = std::max(1, backing.h / divisor);
            const int guardedW = std::min(levelW, std::max(1, output.w / divisor) + 2);
            const int guardedH = std::min(levelH, std::max(1, output.h / divisor) + 2);
            assert(int64_t{guardedW} * guardedH > int64_t{levelW} * levelH / 2);
        }
    }
    if (stamp.isEmpty()) return false;
    if (horizontal) {
        assert(stamp.left == x && stamp.top == 0 && stamp.right == x + 1 &&
               stamp.bottom == backing.h);
    } else {
        assert(stamp.left == 0 && stamp.top == y && stamp.right == backing.w &&
               stamp.bottom == y + 1);
    }

    // Validate the clamp with fused and unfused float32 evaluation. Check the
    // first, second and last coordinate. All taps are monotone in this axis.
    const int sourceExtent = horizontal ? input.w : input.h;
    const int first = horizontal ? x : y;
    const int end = horizontal ? backing.w : backing.h;
    const float high = sourceExtent == 1 ? 0.5f : sourceExtent - 0.5001f;
    const auto& offsets = horizontal ? offsetsX : offsetsY;
    const float inverseFromMatrix = 1.0f / scale;
    const float inverseFromDimensions = static_cast<float>(input.w) / output.w;
    for (int pixel : {first, std::min(first + 1, end - 1), end - 1}) {
        const float center = static_cast<float>(pixel) + 0.5f;
        for (float offset : offsets) {
            for (float inverse : {inverseFromMatrix, inverseFromDimensions}) {
                // One-texel input is clamped to its center regardless of position.
                assert(sourceExtent == 1 || (center + radius * offset) * inverse >= high);
                assert(sourceExtent == 1 || std::fma(radius, offset, center) * inverse >= high);
            }
        }
    }
    return true;
}

int main() {
    const SkISize backing{96, 96};
    assert(verify({17, 45}, {35, 91}, backing, 2.5f));
    assert(verify({45, 17}, {91, 35}, backing, 2.5f));
    assert(verify({1, 37}, {1, 75}, backing, 3.5f));
    assert(!verify({48, 48}, backing, backing, 2.5f));
    assert(Filter::getFinalLagSharedEdge({0, 8}, {16, 16}, backing, 1.0f).isEmpty());
    assert(Filter::getFinalLagSharedEdge({8, 8}, {97, 16}, backing, 1.0f).isEmpty());
    assert(!Filter::isPipelineAreaSparse({1, 97}, backing));
    assert(Filter::getFinalLagSharedEdge({8, 8}, {16, 16}, backing, 0.0f).isEmpty());
    assert(Filter::getFinalLagSharedEdge({8, 8}, {16, 16}, backing, -1.0f).isEmpty());
    assert(Filter::getFinalLagSharedEdge({8, 8}, {16, 16}, backing,
                                       std::numeric_limits<float>::quiet_NaN()).isEmpty());
    assert(Filter::getFinalLagSharedEdge({8, 8}, {16, 16}, backing,
                                       std::numeric_limits<float>::infinity()).isEmpty());

    constexpr int max = std::numeric_limits<int>::max();
    assert(Filter::getFinalLagSharedEdge({max, max}, {max, max}, {max, max}, 1.0f).isEmpty());
    assert(Filter::getFinalLagSharedEdge({1, 1}, {2, 2}, {max, max},
                                       std::numeric_limits<float>::max()).isEmpty());
    const auto wide = Filter::getFinalLagSharedEdge({1, 20}, {3, 40}, {max, max}, 2.5f);
    assert(wide.left == 7 && wide.right == 8 && wide.bottom == max);

    std::mt19937 rng(0x4B445632);
    constexpr int cases = 250000;
    int shared = 0;
    for (int i = 0; i < cases; ++i) {
        const int w = static_cast<int>(rng() % 8192) + 1;
        const int h = static_cast<int>(rng() % 8192) + 1;
        const int dw = static_cast<int>(rng() % w) + 1;
        const int dh = static_cast<int>(rng() % h) + 1;
        const int sw = std::max(1, dw / 2);
        const int sh = std::max(1, dh / 2);
        const float radius = (static_cast<float>(rng() % 8192) + 1.0f) / 32.0f;
        shared += verify({sw, sh}, {dw, dh}, {w, h}, radius);
    }
    assert(shared > cases / 2);
    std::cout << cases << " generated geometries (" << shared
              << " eligible) plus fixed, invalid and integer-limit cases passed.\n";
}
"""

with tempfile.TemporaryDirectory(prefix="final-lag-edge-") as tmp:
    directory = Path(tmp)
    source = directory / "check.cpp"
    exe = directory / "check"
    source.write_text(PREFIX + SOURCE[START:END] + HARNESS)
    subprocess.run(
        [
            os.environ.get("CXX", "c++"),
            "-std=c++17",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-ffp-contract=off",
            "-fsanitize=undefined",
            "-fno-sanitize-recover=undefined",
            source,
            "-o",
            exe,
        ],
        check=True,
    )
    subprocess.run([exe], check=True)
