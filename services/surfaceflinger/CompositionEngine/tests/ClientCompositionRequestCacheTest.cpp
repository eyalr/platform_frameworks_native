/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include <utility>

#include <compositionengine/impl/ClientCompositionRequestCache.h>
#include <gtest/gtest.h>
#include <renderengine/mock/FakeExternalTexture.h>
#include <ui/Fence.h>

namespace android::compositionengine::impl {
namespace {

TEST(ClientCompositionRequestCacheTest, ReplacesDisplayAndLayerSnapshot) {
    ClientCompositionRequestCache cache(2);
    renderengine::DisplaySettings display;
    std::vector<LayerFE::LayerSettings> layers(2);
    layers[0].bufferId = 1;
    layers[1].bufferId = 2;
    cache.add(100, display, layers);
    EXPECT_TRUE(cache.exists(100, display, layers));

    auto newDisplay = display;
    newDisplay.clip = Rect(64, 64);
    std::vector<LayerFE::LayerSettings> newLayers{layers[1]};
    ++newLayers[0].frameNumber;
    cache.add(100, newDisplay, newLayers);
    EXPECT_FALSE(cache.exists(100, display, layers));
    EXPECT_FALSE(cache.exists(100, display, newLayers));
    EXPECT_FALSE(cache.exists(100, newDisplay, layers));
    EXPECT_TRUE(cache.exists(100, newDisplay, newLayers));

    newLayers.push_back(layers[0]);
    cache.add(100, newDisplay, newLayers);
    EXPECT_TRUE(cache.exists(100, newDisplay, newLayers));
    std::swap(newLayers[0], newLayers[1]);
    EXPECT_FALSE(cache.exists(100, newDisplay, newLayers));
}

TEST(ClientCompositionRequestCacheTest, UpdatingPreservesEvictionOrder) {
    ClientCompositionRequestCache cache(2);
    const renderengine::DisplaySettings display;
    std::vector<LayerFE::LayerSettings> layers(1);
    cache.add(100, display, layers);
    cache.add(200, display, layers);

    ++layers[0].frameNumber;
    cache.add(100, display, layers);
    EXPECT_TRUE(cache.exists(100, display, layers));

    --layers[0].frameNumber;
    cache.add(300, display, layers);
    EXPECT_TRUE(cache.exists(200, display, layers));
    EXPECT_TRUE(cache.exists(300, display, layers));
    ++layers[0].frameNumber;
    EXPECT_FALSE(cache.exists(100, display, layers));

    cache.remove(200);
    --layers[0].frameNumber;
    EXPECT_FALSE(cache.exists(200, display, layers));
    EXPECT_TRUE(cache.exists(300, display, layers));
}

TEST(ClientCompositionRequestCacheTest, SnapshotsReleaseBuffersAndFences) {
    ClientCompositionRequestCache cache(2);
    const renderengine::DisplaySettings display;
    std::vector<LayerFE::LayerSettings> layers(1);
    auto& buffer = layers[0].source.buffer;
    for (uint64_t frameNumber : {1u, 2u}) {
        layers[0].bufferId = 1;
        layers[0].frameNumber = frameNumber;
        buffer.buffer = std::make_shared<renderengine::mock::FakeExternalTexture>(
                64, 64, layers[0].bufferId, PIXEL_FORMAT_RGBA_8888, 0);
        buffer.fence = sp<Fence>::make();
        std::weak_ptr<renderengine::ExternalTexture> texture = buffer.buffer;
        const auto initialFenceRefCount = buffer.fence->getStrongCount();

        cache.add(100, display, layers);
        EXPECT_TRUE(cache.exists(100, display, layers));
        ASSERT_NE(nullptr, buffer.fence.get());
        EXPECT_EQ(initialFenceRefCount, buffer.fence->getStrongCount());

        buffer.buffer.reset();
        buffer.fence.clear();
        EXPECT_TRUE(texture.expired());
        EXPECT_TRUE(cache.exists(100, display, layers));
    }
}

} // namespace
} // namespace android::compositionengine::impl
