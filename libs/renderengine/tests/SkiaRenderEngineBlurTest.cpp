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

#include <android-base/properties.h>
#include <common/FlagManager.h>
#include <gtest/gtest.h>
#include <SkColor.h>
#include <SkShader.h>
#include <include/gpu/graphite/Context.h>
#include <renderengine/ExternalTexture.h>
#include <renderengine/impl/ExternalTexture.h>
#include <ui/GraphicBuffer.h>
#include <utils/Timers.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <vector>
#include "../skia/SkiaRenderEngine.h"
#include "../skia/filters/KawaseBlurDualFilterV2.h"
#include "../threaded/RenderEngineThreaded.h"
#include "RenderEngineTestUtils.h"

using namespace android::renderengine::skia;

namespace android::renderengine {

class SkiaRenderEngineBlurTest
      : public ::testing::TestWithParam<std::shared_ptr<RenderEngineFactory>> {
protected:
    static void SetUpTestSuite() { FlagManager::getMutableInstance().setUnitTestMode(); }

    void SetUp() override {
        const auto& factory = GetParam();

        // Verify that the flag is indeed enabled, otherwise skip stateful tests
        if (!FlagManager::getInstance().kawase2_off_critical_path()) {
            GTEST_SKIP()
                    << "kawase2_off_critical_path flag is not enabled, skipping stateful tests";
        }

        mRE = factory->createRenderEngine(RenderEngine::BlurAlgorithm::KawaseDualFilterV2);
        ASSERT_NE(mRE, nullptr);
        ASSERT_TRUE(mRE->isThreaded());
        auto* reThreaded = static_cast<threaded::RenderEngineThreaded*>(mRE.get());
        mSkiaRE = static_cast<SkiaRenderEngine*>(reThreaded->getWrappedRE());
        ASSERT_NE(mSkiaRE, nullptr);

        mBuffer = std::make_shared<
                impl::ExternalTexture>(sp<GraphicBuffer>::
                                               make(128u, 256u, HAL_PIXEL_FORMAT_RGBA_8888, 1u,
                                                    static_cast<uint64_t>(
                                                            GRALLOC_USAGE_SW_READ_OFTEN |
                                                            GRALLOC_USAGE_SW_WRITE_OFTEN |
                                                            GRALLOC_USAGE_HW_RENDER |
                                                            GRALLOC_USAGE_HW_TEXTURE),
                                                    "output"),
                                       *mRE,
                                       impl::ExternalTexture::Usage::READABLE |
                                               impl::ExternalTexture::Usage::WRITEABLE);
    }

    void TearDown() override {
        if (mSkiaRE) {
            getMutableActiveBlurSwapChains().clear();
        }
        mBuffer = nullptr;
        mSkiaRE = nullptr;
        mRE = nullptr;
    }

    const std::unordered_map<BlurSwapChainKey, std::shared_ptr<LayerSwapChain>,
                             BlurSwapChainKey::Hash>&
    getActiveBlurSwapChains() const NO_THREAD_SAFETY_ANALYSIS {
        return mSkiaRE->mActiveBlurSwapChains;
    }

    std::unordered_map<BlurSwapChainKey, std::shared_ptr<LayerSwapChain>, BlurSwapChainKey::Hash>&
    getMutableActiveBlurSwapChains() NO_THREAD_SAFETY_ANALYSIS {
        return mSkiaRE->mActiveBlurSwapChains;
    }

    bool isProtected() const { return mSkiaRE->isProtected(); }

    bool unchangedBlurReuseEnabled() const { return mSkiaRE->mEnableUnchangedBlurReuse; }

    RenderEngine::SkiaBackend activeBackend() const {
        mRE->getRenderEngineTid();
        return mSkiaRE->getActiveContext()->getBackend_onlyUseForCriticalWorkarounds();
    }

    static SkIRect intermediateClip(int width, int height, int surfaceWidth, int surfaceHeight) {
        return KawaseBlurDualFilterV2::getIntermediateClip(SkImageInfo::MakeN32Premul(width, height),
                                                           surfaceWidth, surfaceHeight);
    }

    static void readSurface(skgpu::graphite::Context& context, const SkSurface& surface,
                            std::vector<uint8_t>& pixels) {
        std::unique_ptr<const SkImage::AsyncReadResult> result;
        const auto info = surface.imageInfo();
        context.asyncRescaleAndReadPixels(
                &surface, info, info.bounds(), SkImage::RescaleGamma::kSrc,
                SkImage::RescaleMode::kNearest,
                [](void* ctx, std::unique_ptr<const SkImage::AsyncReadResult> readback) {
                    *static_cast<std::unique_ptr<const SkImage::AsyncReadResult>*>(ctx) =
                            std::move(readback);
                },
                &result);
        ASSERT_TRUE(context.submit(skgpu::graphite::SyncToCpu::kYes));
        ASSERT_TRUE(result);
        const size_t rowBytes = info.minRowBytes();
        const auto* data = static_cast<const uint8_t*>(result->data(0));
        pixels.resize(rowBytes * info.height());
        for (int y = 0; y < info.height(); ++y) {
            std::memcpy(pixels.data() + y * rowBytes, data + y * result->rowBytes(0), rowBytes);
        }
    }

    void drawBlurFrameAndReadPixels(const DisplaySettings& display,
                                    const std::vector<LayerSettings>& layers, bool clip,
                                    std::vector<uint8_t>& pixels, bool reuseUnchanged = false,
                                    bool exactBufferReuse = false) {
        // The render fence can signal before asynchronous propagation has completed recording.
        // Drain the threaded work queue before changing the per-filter test switch.
        mRE->getRenderEngineTid();
        auto* filter = static_cast<KawaseBlurDualFilterV2*>(mSkiaRE->mBlurFilter.get());
        filter->mEnableIntermediateClipping = clip;
        mSkiaRE->mEnableUnchangedBlurReuse = reuseUnchanged;
        mSkiaRE->mEnableExactBufferBlurReuse = exactBufferReuse;

        auto result = mRE->drawLayers(display, layers, mBuffer, base::unique_fd()).get();
        ASSERT_TRUE(result.ok());
        ASSERT_EQ(NO_ERROR, result.value()->waitForever("SkiaRenderEngineBlurTest"));
        mRE->getRenderEngineTid();

        const auto& buffer = mBuffer->getBuffer();
        void* mapped = nullptr;
        ASSERT_EQ(NO_ERROR, buffer->lock(GRALLOC_USAGE_SW_READ_OFTEN, &mapped));
        constexpr size_t kBytesPerPixel = 4;
        const size_t rowBytes = buffer->getWidth() * kBytesPerPixel;
        const size_t strideBytes = buffer->getStride() * kBytesPerPixel;
        pixels.resize(rowBytes * buffer->getHeight());
        for (size_t y = 0; y < buffer->getHeight(); ++y) {
            std::memcpy(pixels.data() + y * rowBytes,
                        static_cast<const uint8_t*>(mapped) + y * strideBytes, rowBytes);
        }
        ASSERT_EQ(NO_ERROR, buffer->unlock());
    }

    void readLatestLag(const LayerSwapChain& chain, std::vector<uint8_t>& pixels) {
        std::lock_guard lock(mSkiaRE->mRenderingMutex);
        const int lag = 4 + (chain.mIdx + 1) % 2;
        ASSERT_TRUE(chain.mUnprotectedTextures[lag]);
        const auto surface =
                chain.mUnprotectedTextures[lag]->getOrCreateSurface(chain.mCurrentOutputDataspace);
        ASSERT_TRUE(surface);
        ASSERT_NO_FATAL_FAILURE(
                readSurface(*mSkiaRE->getActiveContext()->graphiteContext(), *surface, pixels));
    }

    void readFinalInputProof(const LayerSwapChain& chain, uint8_t& equal) {
        std::lock_guard lock(mSkiaRE->mRenderingMutex);
        ASSERT_TRUE(chain.mFinalInputHistory);
        const auto dataspace = chain.mCurrentOutputDataspace;
        const auto input = chain.mUnprotectedTextures[1]->getOrCreateSurface(dataspace);
        const auto size = chain.mFinalInputHistory->inputSize;
        const auto quarter = [](int size) { return (size + 3) / 4; };
        int width = quarter(std::min(input->width(), size.width() + 2));
        int height = quarter(std::min(input->height(), size.height() + 2));
        size_t slot = 2;
        while (width > 1 || height > 1) {
            width = quarter(width);
            height = quarter(height);
            slot = slot == 2 ? 3 : 2;
        }
        std::vector<uint8_t> pixels;
        const auto mask = chain.mUnprotectedTextures[slot]->getOrCreateSurface(dataspace);
        ASSERT_NO_FATAL_FAILURE(
                readSurface(*mSkiaRE->getActiveContext()->graphiteContext(), *mask, pixels));
        ASSERT_GE(pixels.size(), 4u);
        equal = pixels[0];
    }

    bool exactBufferEffectsAvailable() const {
        const auto* filter = static_cast<const KawaseBlurDualFilterV2*>(mSkiaRE->mBlurFilter.get());
        return filter->mCompareFinalInputEffect && filter->mReduceEqualityEffect &&
                filter->mReuseFinalLagEffect;
    }

    void checkFinalReuseShaderConstruction() const {
        const auto* filter = static_cast<const KawaseBlurDualFilterV2*>(mSkiaRE->mBlurFilter.get());
        for (const SkColor verdict : {SK_ColorWHITE, SK_ColorBLACK}) {
            EXPECT_TRUE(filter->makeFinalReuseShader(
                    SkShaders::Color(SK_ColorBLUE),
                    {SkShaders::Color(SK_ColorRED), SkShaders::Color(verdict)}));
        }
        EXPECT_FALSE(filter->makeFinalReuseShader(SkShaders::Color(SK_ColorBLUE), {}));
    }

    static std::vector<LayerSettings> blurReplayLayers(size_t frame, uint32_t radius,
                                                        float blurRight) {
        const std::array colors{half3(1.0f, 0.0f, 0.0f), half3(0.0f, 1.0f, 0.0f),
                                half3(0.0f, 0.0f, 1.0f), half3(0.0f, 0.0f, 0.0f)};
        const float split = 47.0f + 13.0f * static_cast<float>(frame);
        LayerSettings background{};
        background.geometry.boundaries = FloatRect(0, 0, 128, 256);
        background.source.solidColor = colors[frame % colors.size()];
        background.alpha = 1.0f;

        LayerSettings right = background;
        right.geometry.boundaries = FloatRect(53, 0, 128, 256);
        right.source.solidColor = colors[(frame + 1) % colors.size()];

        LayerSettings bottom = background;
        bottom.geometry.boundaries = FloatRect(0, split, 128, 256);
        bottom.source.solidColor = colors[(frame + 2) % colors.size()];

        LayerSettings blur{};
        const float inset = static_cast<float>(frame % 3);
        blur.geometry.boundaries = FloatRect(5 + inset, 7 + inset, blurRight - inset, 251 - inset);
        blur.backgroundBlurRadius = radius;
        blur.uniqueLayerId = 42;
        blur.skipContentDraw = true;
        return {background, right, bottom, blur};
    }

    std::unique_ptr<RenderEngine> mRE;
    SkiaRenderEngine* mSkiaRE = nullptr;
    std::shared_ptr<ExternalTexture> mBuffer;
};

TEST_P(SkiaRenderEngineBlurTest, CascadeBoundingMathTest) {
    // Assert that passes are capped at 3 (kMaxDownscaleSurfaces - 1) across various blur radii
    // Boundary 1: Small radius (0 passes/depth/step)
    auto params = KawaseBlurDualFilterV2::calculateFilterParams(0);
    EXPECT_EQ(params.passes, 0);
    EXPECT_EQ(params.depth, 0.0f);
    EXPECT_EQ(params.step, 0.0f);

    // Boundary 2: Radius mapping to 1 pass
    params = KawaseBlurDualFilterV2::calculateFilterParams(10);
    EXPECT_GE(params.passes, 1);
    EXPECT_LE(params.passes, 3);

    // Boundary 3: Large radius, must be capped at 3 passes
    params = KawaseBlurDualFilterV2::calculateFilterParams(1000);
    EXPECT_EQ(params.passes, 3);
    EXPECT_LE(params.depth, 3.0f);
}

TEST_P(SkiaRenderEngineBlurTest, TimeBasedEvictionTest) {
    if (!FlagManager::getInstance().kawase2_off_critical_path()) {
        GTEST_SKIP() << "kawase2_off_critical_path optimization disabled; skipping test.";
    }

    // Draw a frame with blur to populate the swap chain map
    DisplaySettings display;
    display.namePlusId = "display_main";
    display.skipBlurTracking = false;
    display.physicalDisplay = Rect(0, 0, 128, 256);

    std::vector<LayerSettings> layers;
    LayerSettings layer;
    layer.geometry.boundaries = FloatRect(0, 0, 128, 256);
    layer.backgroundBlurRadius = 50;
    layer.uniqueLayerId = 42;
    layers.push_back(layer);

    auto future = mRE->drawLayers(display, layers, mBuffer, base::unique_fd());
    auto result = future.get();
    ASSERT_TRUE(result.ok());

    // Verify swap chain is in the map
    const auto& swapChains = getActiveBlurSwapChains();
    BlurSwapChainKey swapChainKey("display_main", 42, -1);
    auto it = swapChains.find(swapChainKey);
    ASSERT_NE(it, swapChains.end());

    // Verify mLastActiveTime was updated
    int64_t initialActiveTime = it->second->mLastActiveTime;
    EXPECT_GT(initialActiveTime, 0);

    // Mutate mLastActiveTime back by 95 seconds to simulate inactivity (TTL is 90s)
    auto& mutableSwapChains = getMutableActiveBlurSwapChains();
    mutableSwapChains[swapChainKey]->mLastActiveTime -= 95000000000LL; // 95 seconds in ns

    // Draw a frame WITHOUT blur to trigger the idle eviction check
    layers.clear();
    layer.backgroundBlurRadius = 0;
    layers.push_back(layer);

    future = mRE->drawLayers(display, layers, mBuffer, base::unique_fd());
    result = future.get();
    ASSERT_TRUE(result.ok());

    // Verify the swap chain has been evicted!
    const auto& postSwapChains = getActiveBlurSwapChains();
    EXPECT_EQ(postSwapChains.find(swapChainKey), postSwapChains.end());
}

TEST_P(SkiaRenderEngineBlurTest, MultiDisplayIsolationTest) {
    if (!FlagManager::getInstance().kawase2_off_critical_path()) {
        GTEST_SKIP() << "kawase2_off_critical_path optimization disabled; skipping test.";
    }

    // 1. Draw a frame on main display with blur to create a swap chain
    DisplaySettings displayMain;
    displayMain.namePlusId = "display_main";
    displayMain.skipBlurTracking = false;
    displayMain.physicalDisplay = Rect(0, 0, 128, 256);

    std::vector<LayerSettings> layers;
    LayerSettings layer;
    layer.geometry.boundaries = FloatRect(0, 0, 128, 256);
    layer.backgroundBlurRadius = 50;
    layer.uniqueLayerId = 42;
    layers.push_back(layer);

    auto future = mRE->drawLayers(displayMain, layers, mBuffer, base::unique_fd());
    auto result = future.get();
    ASSERT_TRUE(result.ok());

    // Verify swap chain for main display is active
    const auto& swapChains = getActiveBlurSwapChains();
    BlurSwapChainKey mainKey("display_main", 42, -1);
    ASSERT_NE(swapChains.find(mainKey), swapChains.end());

    // 2. Draw a frame on virtual display with skipBlurTracking = true
    DisplaySettings displayVirtual;
    displayVirtual.namePlusId = "display_virtual";
    displayVirtual.skipBlurTracking = true;
    displayVirtual.physicalDisplay = Rect(0, 0, 128, 256);

    // Draw a non-blur frame on virtual display
    layers.clear();
    layer.backgroundBlurRadius = 0;
    layers.push_back(layer);

    future = mRE->drawLayers(displayVirtual, layers, mBuffer, base::unique_fd());
    result = future.get();
    ASSERT_TRUE(result.ok());

    // Verify swap chain for main display is STILL active (not evicted by virtual display's
    // skipBlurTracking pass!)
    const auto& postSwapChains = getActiveBlurSwapChains();
    EXPECT_NE(postSwapChains.find(mainKey), postSwapChains.end());
}

TEST_P(SkiaRenderEngineBlurTest, HappyPathV2DrawingTest) {
    if (!FlagManager::getInstance().kawase2_off_critical_path()) {
        GTEST_SKIP() << "kawase2_off_critical_path optimization disabled; skipping test.";
    }

    // Let's draw a couple of layers with and without blurs to exercise the main drawing loops and
    // get high coverage
    DisplaySettings display;
    display.namePlusId = "display_main";
    display.skipBlurTracking = false;
    display.physicalDisplay = Rect(0, 0, 128, 256);

    std::vector<LayerSettings> layers;

    // Layer 1: background solid color
    LayerSettings backgroundLayer;
    backgroundLayer.geometry.boundaries = FloatRect(0, 0, 128, 256);
    backgroundLayer.source.solidColor = half3(0.2f, 0.2f, 0.2f);
    backgroundLayer.alpha = 1.0f;
    layers.push_back(backgroundLayer);

    // Layer 2: A layer requesting blur
    LayerSettings blurLayer;
    blurLayer.geometry.boundaries = FloatRect(10, 10, 110, 240);
    blurLayer.backgroundBlurRadius = 30;
    blurLayer.uniqueLayerId = 101;
    blurLayer.alpha = 0.5f;
    layers.push_back(blurLayer);

    // Frame 1: First frame (primes swap chains, sets mInitialChainAcquired = true,
    // mNeedsPropagation = false)
    auto future1 = mRE->drawLayers(display, layers, mBuffer, base::unique_fd());
    auto result1 = future1.get();
    ASSERT_TRUE(result1.ok());

    // Frame 2: Second frame (triggers subsequent lag-buffer reuse, sets mNeedsPropagation = true,
    // triggers swapChains() and waitFence())
    auto future2 = mRE->drawLayers(display, layers, mBuffer, base::unique_fd());
    auto result2 = future2.get();
    ASSERT_TRUE(result2.ok());

    // Let's check that we have a swap chain for this layer
    const auto& swapChains = getActiveBlurSwapChains();
    BlurSwapChainKey blurKey("display_main", 101, -1);
    EXPECT_NE(swapChains.find(blurKey), swapChains.end());
}

TEST_P(SkiaRenderEngineBlurTest, IntermediateClipKeepsGuardAndSkipsSmallOrNearlyFullPasses) {
    EXPECT_EQ(SkIRect::MakeWH(32, 64), intermediateClip(30, 64, 64, 64));
    EXPECT_EQ(SkIRect::MakeWH(64, 32), intermediateClip(64, 30, 64, 64));
    EXPECT_EQ(SkIRect::MakeWH(31, 62), intermediateClip(29, 60, 64, 64));
    EXPECT_TRUE(intermediateClip(31, 64, 64, 64).isEmpty());
    EXPECT_TRUE(intermediateClip(64, 64, 64, 64).isEmpty());
    EXPECT_TRUE(intermediateClip(56, 64, 64, 64).isEmpty());
    EXPECT_TRUE(intermediateClip(4, 8, 16, 16).isEmpty());
    EXPECT_TRUE(intermediateClip(0, 8, 64, 64).isEmpty());
    EXPECT_TRUE(intermediateClip(65, 8, 64, 64).isEmpty());
}

TEST_P(SkiaRenderEngineBlurTest, ClippedPipelineMatchesFullSurfaceWritesAcrossFrames) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Intermediate clipping requires Graphite";
    }
    ASSERT_EQ(activeBackend(), RenderEngine::SkiaBackend::Graphite);

    DisplaySettings optimizedDisplay;
    optimizedDisplay.namePlusId = "clipped_blur";
    optimizedDisplay.physicalDisplay = Rect(0, 0, 128, 256);
    optimizedDisplay.clip = optimizedDisplay.physicalDisplay;
    optimizedDisplay.outputDataspace = ui::Dataspace::SRGB;
    DisplaySettings referenceDisplay = optimizedDisplay;
    referenceDisplay.namePlusId = "full_surface_blur";
    const BlurSwapChainKey optimizedKey(optimizedDisplay.namePlusId, std::nullopt, -1);
    const BlurSwapChainKey referenceKey(referenceDisplay.namePlusId, std::nullopt, -1);

    const std::array colors{half3(1.0f, 0.0f, 0.0f), half3(0.0f, 1.0f, 0.0f),
                            half3(0.0f, 0.0f, 1.0f), half3(0.0f, 0.0f, 0.0f)};
    // Radius 30 has a fractional interior upsample. Radius 60 uses all three cascade levels.
    const std::array radii{60u, 30u, 60u, 17u, 30u, 60u};
    std::vector<uint8_t> referencePixels;
    std::vector<uint8_t> optimizedPixels;
    // Repeat the last input once so the preceding asynchronous write is read back.
    for (size_t replay = 0; replay <= radii.size(); ++replay) {
        SCOPED_TRACE(replay);
        const size_t frame = std::min(replay, radii.size() - 1);
        const float split = 47.0f + 13.0f * static_cast<float>(frame);
        LayerSettings background;
        background.geometry.boundaries = FloatRect(0, 0, 128, 256);
        background.source.solidColor = colors[frame % colors.size()];
        background.alpha = 1.0f;

        LayerSettings right = background;
        right.geometry.boundaries = FloatRect(53, 0, 128, 256);
        right.source.solidColor = colors[(frame + 1) % colors.size()];

        LayerSettings bottom = background;
        bottom.geometry.boundaries = FloatRect(0, split, 128, 256);
        bottom.source.solidColor = colors[(frame + 2) % colors.size()];

        LayerSettings blur;
        const float inset = static_cast<float>(frame % 3);
        blur.geometry.boundaries = FloatRect(5 + inset, 7 + inset, 123 - inset, 251 - inset);
        blur.backgroundBlurRadius = radii[frame];
        blur.uniqueLayerId = 42;
        blur.skipContentDraw = true;
        const std::vector<LayerSettings> layers{background, right, bottom, blur};

        ASSERT_NO_FATAL_FAILURE(
                drawBlurFrameAndReadPixels(referenceDisplay, layers, false, referencePixels));
        ASSERT_NO_FATAL_FAILURE(
                drawBlurFrameAndReadPixels(optimizedDisplay, layers, true, optimizedPixels));
        EXPECT_EQ(referencePixels, optimizedPixels);

        const auto& chains = getActiveBlurSwapChains();
        const auto reference = chains.find(referenceKey);
        const auto optimized = chains.find(optimizedKey);
        ASSERT_NE(reference, chains.end());
        ASSERT_NE(optimized, chains.end());
        EXPECT_TRUE(reference->second->mInitialChainAcquired);
        EXPECT_TRUE(optimized->second->mInitialChainAcquired);
        EXPECT_FALSE(reference->second->mNeedsPropagation);
        EXPECT_FALSE(optimized->second->mNeedsPropagation);
        EXPECT_EQ(reference->second->mIdx, replay % 2);
        EXPECT_EQ(optimized->second->mIdx, replay % 2);
        EXPECT_FALSE(reference->second->mClipIntermediates);
        EXPECT_EQ(optimized->second->mClipIntermediates, replay != 0);
    }
}

TEST_P(SkiaRenderEngineBlurTest, UnchangedWarmLagMatchesTheReferenceAcrossInvalidations) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Unchanged lag reuse requires Graphite";
    }
    ASSERT_EQ(activeBackend(), RenderEngine::SkiaBackend::Graphite);
    EXPECT_EQ(unchangedBlurReuseEnabled(),
              base::GetBoolProperty("debug.renderengine.kawase2_reuse_unchanged", true));

    using DimmingStage = aidl::android::hardware::graphics::composer3::DimmingStage;
    struct Frame {
        uint32_t radius;
        int background;
        bool hit;
        bool offscreen = false;
        bool multiBlur = false;
        bool rotated = false;
        bool dimmed = false;
        bool buffered = false;
    };
    const Frame frames[] = {
            {60, 0, false}, // Synchronous prime.
            {60, 0, false}, // First warm submission.
            {60, 0, true},
            {60, 0, true},
            {60, 1, false}, // The old background must still be displayed inside the blur.
            {60, 1, true},  // Show the warm result for the changed background.
            {12, 1, false}, // Fractional final blend.
            {12, 1, true},
            {2, 1, false}, // Small radius with composition offscreen.
            {2, 1, true},
            {2, 1, false, true}, // Offscreen pass skips tracking.
            {2, 1, false},
            {2, 1, true},
            {60, 1, false, false, true}, // Additional blur uses swap-chain scratch.
            {60, 1, false},
            {60, 1, true},
            {60, 1, false, false, false, true}, // Display orientation changes.
            {60, 1, true, false, false, true},
            {60, 1, false, false, false, true, true}, // Foreground controls scene white point.
            {60, 1, true, false, false, true, true},
            {60, 1, false, false, false, true, true, true}, // Buffered backdrop uses warm updates.
            {60, 1, false, false, false, true, true, true},
            {60, 1, false, false, false, true, true}, // Returning to solids needs a new proof.
            {60, 1, true, false, false, true, true},
    };

    const auto inputBuffer = sp<GraphicBuffer>::make(
            8u, 8u, HAL_PIXEL_FORMAT_RGBA_8888, 1u,
            static_cast<uint64_t>(GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_HW_TEXTURE),
            "unchanged-blur-input");
    ASSERT_EQ(NO_ERROR, inputBuffer->initCheck());
    void* pixels = nullptr;
    ASSERT_EQ(NO_ERROR, inputBuffer->lock(GRALLOC_USAGE_SW_WRITE_OFTEN, &pixels));
    std::memset(pixels, 255, inputBuffer->getStride() * inputBuffer->getHeight() * 4u);
    ASSERT_EQ(NO_ERROR, inputBuffer->unlock());
    const auto inputTexture = std::make_shared<impl::ExternalTexture>(
            inputBuffer, *mRE, impl::ExternalTexture::Usage::READABLE);

    DisplaySettings reference;
    reference.namePlusId = "reuse_reference";
    reference.physicalDisplay = Rect(0, 0, 128, 256);
    reference.clip = reference.physicalDisplay;
    reference.outputDataspace = ui::Dataspace::SRGB;
    reference.targetLuminanceNits = 200.f;
    reference.dimmingStage = DimmingStage::GAMMA_OETF;
    DisplaySettings test = reference;
    test.namePlusId += "_candidate";
    const BlurSwapChainKey testKey(test.namePlusId, std::nullopt, -1);
    const BlurSwapChainKey referenceKey(reference.namePlusId, std::nullopt, -1);
    std::vector<uint8_t> referencePixels, testPixels, priorPixels;

    uint8_t priorSlot = 0;
    for (size_t i = 0; i < std::size(frames); ++i) {
        SCOPED_TRACE(i);
        const auto& frame = frames[i];
        auto layers = blurReplayLayers(frame.background, frame.radius, 75.0f);
        if (frame.buffered) {
            auto& input = layers.front().source.buffer;
            input.buffer = inputTexture;
            input.fence = Fence::NO_FENCE;
            input.isOpaque = true;
        }
        LayerSettings foreground{};
        foreground.geometry.boundaries = FloatRect(0, 0, 13, 13);
        foreground.alpha = 1.f;
        foreground.source.solidColor = i % 2 ? half3(1.f, 1.f, 1.f) : half3(0.f, 0.f, 1.f);
        foreground.whitePointNits = frame.dimmed ? 70.f : -1.f;
        layers.push_back(foreground);
        if (frame.multiBlur) {
            LayerSettings secondary{};
            secondary.uniqueLayerId = 43;
            secondary.geometry.boundaries = FloatRect(94, 12, 124, 42);
            secondary.backgroundBlurRadius = 28;
            secondary.skipContentDraw = true;
            layers.push_back(secondary);
        }
        test.skipBlurTracking = reference.skipBlurTracking = frame.offscreen;
        test.orientation = reference.orientation =
                frame.rotated ? ui::Transform::ROT_180 : ui::Transform::ROT_0;
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(reference, layers, true, referencePixels));
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(test, layers, true, testPixels, true));
        EXPECT_EQ(referencePixels, testPixels);
        if (!priorPixels.empty() && frame.hit) {
            EXPECT_NE(priorPixels, testPixels); // Foreground still changes on a hit.
        }
        priorPixels = testPixels;

        const auto& chains = getActiveBlurSwapChains();
        ASSERT_TRUE(chains.contains(testKey));
        ASSERT_TRUE(chains.contains(referenceKey));
        const auto& chain = *chains.at(testKey);
        if (frame.hit) {
            EXPECT_EQ(priorSlot, chain.mIdx);
            ASSERT_NO_FATAL_FAILURE(readLatestLag(*chains.at(referenceKey), referencePixels));
            ASSERT_NO_FATAL_FAILURE(readLatestLag(chain, testPixels));
            EXPECT_EQ(referencePixels, testPixels);
        } else if (i != 0 && !frame.offscreen) {
            EXPECT_NE(priorSlot, chain.mIdx);
        }
        EXPECT_FALSE(chain.mNeedsPropagation);
        priorSlot = chain.mIdx;
    }
}

TEST_P(SkiaRenderEngineBlurTest, BufferLagProofChecksPixelsEvenWhenBufferAndFenceRepeat) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Buffer lag proof requires Graphite";
    }
    if (!base::GetBoolProperty("debug.renderengine.kawase2_exact_buffer_reuse", true)) {
        GTEST_SKIP() << "Buffer lag proof is disabled";
    }
    ASSERT_EQ(activeBackend(), RenderEngine::SkiaBackend::Graphite);
    ASSERT_TRUE(exactBufferEffectsAvailable());
    ASSERT_NO_FATAL_FAILURE(checkFinalReuseShaderConstruction());

    const auto buffer = sp<GraphicBuffer>::make(
            64u, 64u, HAL_PIXEL_FORMAT_RGBA_8888, 1u,
            static_cast<uint64_t>(GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_HW_TEXTURE),
            "exact-blur-input");
    ASSERT_EQ(NO_ERROR, buffer->initCheck());
    const auto texture = std::make_shared<impl::ExternalTexture>(
            buffer, *mRE, impl::ExternalTexture::Usage::READABLE);

    DisplaySettings reference;
    reference.namePlusId = "exact_reference";
    reference.physicalDisplay = Rect(0, 0, 128, 256);
    reference.clip = reference.physicalDisplay;
    reference.outputDataspace = ui::Dataspace::SRGB;
    DisplaySettings candidate = reference;
    candidate.namePlusId = "exact_candidate";
    const BlurSwapChainKey referenceKey(reference.namePlusId, std::nullopt, -1);
    const BlurSwapChainKey candidateKey(candidate.namePlusId, std::nullopt, -1);

    struct Frame {
        uint32_t radius;
        uint8_t backdrop;
        std::optional<uint8_t> equality;
    };
    const Frame frames[] = {{60, 33, std::nullopt}, // Synchronous prime.
                            {60, 33, std::nullopt}, // First eligible async output.
                            {60, 33, 255},         // Same pixels.
                            {60, 218, 0},          // Same identity with a different input.
                            {60, 218, 255},
                            {12, 81, std::nullopt}, // Fractional final blend.
                            {60, 81, std::nullopt}, // Rebuild the paired input and lag.
                            {60, 81, 255}};
    std::vector<uint8_t> referencePixels, candidatePixels, priorLag;
    for (size_t i = 0; i < std::size(frames); ++i) {
        SCOPED_TRACE(i);
        const auto& frame = frames[i];
        void* pixels = nullptr;
        ASSERT_EQ(NO_ERROR, buffer->lock(GRALLOC_USAGE_SW_WRITE_OFTEN, &pixels));
        auto* rgba = static_cast<uint8_t*>(pixels);
        for (size_t y = 0; y < buffer->getHeight(); ++y) {
            for (size_t x = 0; x < buffer->getWidth(); ++x) {
                auto* pixel = rgba + (y * buffer->getStride() + x) * 4;
                pixel[0] = frame.backdrop;
                pixel[1] = x * 4;
                pixel[2] = y * 4;
                pixel[3] = 255;
            }
        }
        ASSERT_EQ(NO_ERROR, buffer->unlock());

        auto layers = blurReplayLayers(0, frame.radius, 75.0f);
        layers.front().source.buffer.buffer = texture;
        layers.front().source.buffer.isOpaque = true;
        layers.front().source.buffer.fence = Fence::NO_FENCE;
        layers.erase(layers.begin() + 1, layers.end() - 1);
        auto foreground = layers.front();
        foreground.geometry.boundaries = FloatRect(0, 0, 14, 12);
        foreground.source.buffer.buffer.reset();
        foreground.source.solidColor = i % 2 ? half3(1.f, 0.f, 0.f) : half3(0.f, 0.f, 1.f);
        layers.push_back(foreground);

        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(reference, layers, true, referencePixels));
        ASSERT_NO_FATAL_FAILURE(
                drawBlurFrameAndReadPixels(candidate, layers, true, candidatePixels, false, true));
        EXPECT_EQ(referencePixels, candidatePixels);

        const auto& chains = getActiveBlurSwapChains();
        ASSERT_TRUE(chains.contains(referenceKey));
        ASSERT_TRUE(chains.contains(candidateKey));
        const auto& chain = *chains.at(candidateKey);
        ASSERT_NO_FATAL_FAILURE(readLatestLag(*chains.at(referenceKey), referencePixels));
        ASSERT_NO_FATAL_FAILURE(readLatestLag(chain, candidatePixels));
        EXPECT_EQ(referencePixels, candidatePixels);
        if (frame.equality) {
            uint8_t equal = 1;
            ASSERT_NO_FATAL_FAILURE(readFinalInputProof(chain, equal));
            EXPECT_EQ(*frame.equality, equal);
            if (*frame.equality == 255) {
                EXPECT_EQ(priorLag, candidatePixels);
            } else {
                EXPECT_NE(priorLag, candidatePixels);
            }
        }
        priorLag = candidatePixels;
    }
}

TEST_P(SkiaRenderEngineBlurTest, SubRegionsBlurTrackingTest) {
    if (!FlagManager::getInstance().kawase2_off_critical_path()) {
        GTEST_SKIP() << "kawase2_off_critical_path optimization disabled; skipping test.";
    }

    DisplaySettings display;
    display.namePlusId = "display_main";
    display.skipBlurTracking = false;
    display.physicalDisplay = Rect(0, 0, 128, 256);

    std::vector<LayerSettings> layers;
    LayerSettings layer;
    layer.geometry.boundaries = FloatRect(0, 0, 128, 256);
    layer.uniqueLayerId = 77;

    // Populate sub-regions with blurs
    BlurRegion region1 = {.blurRadius = 20,
                          .cornerRadiusTLX = 0.0f,
                          .cornerRadiusTLY = 0.0f,
                          .cornerRadiusTRX = 0.0f,
                          .cornerRadiusTRY = 0.0f,
                          .cornerRadiusBLX = 0.0f,
                          .cornerRadiusBLY = 0.0f,
                          .cornerRadiusBRX = 0.0f,
                          .cornerRadiusBRY = 0.0f,
                          .alpha = 1.0f,
                          .left = 0,
                          .top = 0,
                          .right = 128,
                          .bottom = 256};
    layer.blurRegions.push_back(region1);

    BlurRegion region2 = {.blurRadius = 40,
                          .cornerRadiusTLX = 0.0f,
                          .cornerRadiusTLY = 0.0f,
                          .cornerRadiusTRX = 0.0f,
                          .cornerRadiusTRY = 0.0f,
                          .cornerRadiusBLX = 0.0f,
                          .cornerRadiusBLY = 0.0f,
                          .cornerRadiusBRX = 0.0f,
                          .cornerRadiusBRY = 0.0f,
                          .alpha = 1.0f,
                          .left = 10,
                          .top = 10,
                          .right = 118,
                          .bottom = 246};
    layer.blurRegions.push_back(region2);

    layers.push_back(layer);

    auto future = mRE->drawLayers(display, layers, mBuffer, base::unique_fd());
    auto result = future.get();
    ASSERT_TRUE(result.ok());

    // Verify swap chains for both sub-regions are registered
    const auto& swapChains = getActiveBlurSwapChains();
    BlurSwapChainKey regionKey1("display_main", 77, 0);
    BlurSwapChainKey regionKey2("display_main", 77, 1);

    EXPECT_NE(swapChains.find(regionKey1), swapChains.end());
    EXPECT_NE(swapChains.find(regionKey2), swapChains.end());
}

TEST_P(SkiaRenderEngineBlurTest, DisplaySizeChangePreallocationTest) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Preallocation is Graphite only; skipping test on Ganesh.";
    }
    if (!FlagManager::getInstance().kawase2_off_critical_path()) {
        GTEST_SKIP() << "kawase2_off_critical_path optimization disabled; skipping test.";
    }

    // Call 1: Trigger initial preallocation
    mRE->onActiveDisplaySizeChanged(ui::Size(256, 512));
    // Note: getRenderEngineTid() is a synchronous call that blocks on a future internally.
    // Invoking it here acts as a flush barrier, forcing the test thread to wait until
    // the RenderEngine threaded FIFO queue has fully processed the preceding asynchronous
    // size change command.
    mRE->getRenderEngineTid();

    // Call 2: Trigger with a smaller size (hits 'areBuffersPreallocated == true' path, skips
    // reallocation)
    mRE->onActiveDisplaySizeChanged(ui::Size(128, 256));
    // Sync flush barrier
    mRE->getRenderEngineTid();

    // Call 3: Trigger with a larger size (hits 'areBuffersPreallocated == false' path, triggers
    // reallocation resize)
    mRE->onActiveDisplaySizeChanged(ui::Size(512, 1024));
    // Sync flush barrier
    mRE->getRenderEngineTid();

    // Verify the preallocated swap chain is registered inside the map
    const auto& swapChains = getActiveBlurSwapChains();
    const BlurSwapChainKey preallocKey = {.displayId = "",
                                          .uniqueLayerId = std::nullopt,
                                          .regionIndex = -1};
    auto it = swapChains.find(preallocKey);
    ASSERT_NE(it, swapChains.end());

    // Verify sizes match the largest requested size
    if (GetParam()->skiaBackend() == RenderEngine::SkiaBackend::Graphite) {
        EXPECT_GE(it->second->mUnprotectedDisplaySize.width, 1024);
        EXPECT_GE(it->second->mUnprotectedDisplaySize.height, 1024);
    }
}

TEST_P(SkiaRenderEngineBlurTest, ProtectedContextRestorationTest) {
    if (!mSkiaRE->supportsProtectedContent()) {
        GTEST_SKIP() << "Protected context not supported; skipping test.";
    }

    // Ensure we start in unprotected
    mSkiaRE->useProtectedContext(false);
    mRE->getRenderEngineTid();
    EXPECT_FALSE(isProtected());

    // Trigger onActiveDisplaySizeChanged (should preallocate both and restore to unprotected)
    mRE->onActiveDisplaySizeChanged(ui::Size(256, 512));
    mRE->getRenderEngineTid();
    EXPECT_FALSE(isProtected());

    // Manually switch to protected
    mSkiaRE->useProtectedContext(true);
    mRE->getRenderEngineTid();
    EXPECT_TRUE(isProtected());

    // Trigger onActiveDisplaySizeChanged (should restore to protected)
    mRE->onActiveDisplaySizeChanged(ui::Size(128, 256));
    mRE->getRenderEngineTid();
    EXPECT_TRUE(isProtected());

    // Restore to unprotected
    mSkiaRE->useProtectedContext(false);
    mRE->getRenderEngineTid();
}

INSTANTIATE_TEST_SUITE_P(
        BlurTests, SkiaRenderEngineBlurTest,
        ::testing::Values(
                std::make_shared<RenderEngineFactory>("SkiaGLGanesh", RenderEngine::GraphicsApi::GL,
                                                      RenderEngine::SkiaBackend::Ganesh),
                std::make_shared<RenderEngineFactory>("SkiaVkGraphite",
                                                      RenderEngine::GraphicsApi::Vk,
                                                      RenderEngine::SkiaBackend::Graphite)),
        [](const ::testing::TestParamInfo<std::shared_ptr<RenderEngineFactory>>& info) {
            return info.param->name();
        });

} // namespace android::renderengine
