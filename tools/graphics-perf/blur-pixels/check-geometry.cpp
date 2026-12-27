/*
 * Copyright 2025 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */


#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
struct SkImageInfo {
    int w, h;
    int width() const {return w;}
    int height() const {return h;}
};
struct SkIRect {
    int w, h;
    static SkIRect MakeEmpty() {return {0,0};}
    static SkIRect MakeWH(int w, int h) {return {w,h};}
    bool isEmpty() const {return w <= 0 || h <= 0;}
};
struct KawaseBlurDualFilterV2 {
    static SkIRect getIntermediateClip(const SkImageInfo&, int, int);
};
SkIRect KawaseBlurDualFilterV2::getIntermediateClip(const SkImageInfo& logicalOutput,
                                                   int surfaceWidth, int surfaceHeight) {
    const int width = logicalOutput.width();
    const int height = logicalOutput.height();
    if (width <= 0 || height <= 0 || width > surfaceWidth || height > surfaceHeight) {
        return SkIRect::MakeEmpty();
    }

    // Intermediate reads clamp to logical bounds before linear filtering.
    constexpr int kGuardTexels = 2;
    const int clipWidth = width + std::min(kGuardTexels, surfaceWidth - width);
    const int clipHeight = height + std::min(kGuardTexels, surfaceHeight - height);
    const int64_t fullArea = int64_t{surfaceWidth} * surfaceHeight;
    const int64_t clipArea = int64_t{clipWidth} * clipHeight;

    // A partial write can incur a load that a full overwrite avoids. Limit
    // the partial area to half of the backing surface and skip small savings.
    constexpr int64_t kMinSavedPixels = 256;
    if (clipArea > fullArea / 2 || fullArea - clipArea < kMinSavedPixels) {
        return SkIRect::MakeEmpty();
    }
    return SkIRect::MakeWH(clipWidth, clipHeight);
}

int main() {
    using Filter = KawaseBlurDualFilterV2;
    for (int extent = 1; extent <= 192; ++extent) {
        for (int w = 1; w <= extent; ++w) {
            for (int h = 1; h <= extent; ++h) {
                const auto rect = Filter::getIntermediateClip({w, h}, extent, extent);
                const int guardedW = std::min(w + 2, extent);
                const int guardedH = std::min(h + 2, extent);
                const int area = extent * extent;
                const int saving = area - guardedW * guardedH;
                assert(rect.isEmpty() == (saving < 256 || 2 * (area - saving) > area));
                assert(rect.isEmpty() || (rect.w == guardedW && rect.h == guardedH));
            }
        }
    }
    assert(Filter::getIntermediateClip({0,8},64,64).isEmpty());
    assert(Filter::getIntermediateClip({65,8},64,64).isEmpty());
    constexpr int m = std::numeric_limits<int>::max();
    assert(Filter::getIntermediateClip({m,m},m,m).isEmpty());
    const auto extreme = Filter::getIntermediateClip({m,1},m,m);
    assert(extreme.w == m && extreme.h == 3);
    std::cout << "Extracted clip arithmetic: 2,377,760 valid shapes plus invalid/large cases passed.\n";
}
