/*
 * Copyright 2026 The Android Open Source Project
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

#pragma once

#include <array>
#include <cstdint>

namespace android::renderengine::skia {

// One sampled client buffer in the ordered blur source. The corresponding
// layer's geometry and color state are kept in the common source key.
struct BlurBufferSource {
    uint64_t contentId;
    uint64_t bufferId;
    std::array<uint32_t, 9> textureTransform;
    uint32_t layerIndex;
    uint32_t width;
    uint32_t height;
    int32_t format;
    uint32_t alpha;
    bool useTextureFiltering;
    bool usePremultipliedAlpha;
    bool isOpaque;
    bool isOpaqueWithClientRoundedCorners;

    bool operator==(const BlurBufferSource&) const = default;
};

} // namespace android::renderengine::skia
