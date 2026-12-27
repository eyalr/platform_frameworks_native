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
#include <include/gpu/graphite/Context.h>
#include <include/gpu/graphite/Recorder.h>
#include <include/gpu/graphite/Recording.h>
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

    std::array<bool, 4> blurReuseOptions() const {
        return {mSkiaRE->mEnableUnchangedBlurReuse, mSkiaRE->mEnableIncrementalBlur,
                mSkiaRE->mEnableBufferBlurReuse, mSkiaRE->mEnableBufferUnchangedBlurReuse};
    }

    RenderEngine::SkiaBackend activeBackend() const {
        mRE->getRenderEngineTid();
        return mSkiaRE->getActiveContext()->getBackend_onlyUseForCriticalWorkarounds();
    }

    static SkIRect intermediateClip(int width, int height, int surfaceWidth, int surfaceHeight) {
        return KawaseBlurDualFilterV2::getIntermediateClip(SkImageInfo::MakeN32Premul(width, height),
                                                           surfaceWidth, surfaceHeight);
    }

    static SkIRect finalLagSharedEdge(SkISize input, SkISize output, SkISize backing, float radius) {
        return KawaseBlurDualFilterV2::getFinalLagSharedEdge(input, output, backing, radius);
    }

    static bool pipelineAreaSparse(SkISize logical, SkISize backing) {
        return KawaseBlurDualFilterV2::isPipelineAreaSparse(logical, backing);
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

    void compareFinalLag(SkISize logicalInput, SkISize logicalOutput, float radius,
                         bool expectShared, ui::Dataspace dataspace = ui::Dataspace::SRGB) {
        // The recorder is idle and used serially while the RenderEngine is drained.
        mRE->getRenderEngineTid();
        std::lock_guard lock(mSkiaRE->mRenderingMutex);
        auto* context = mSkiaRE->getActiveContext();
        auto* filter = static_cast<KawaseBlurDualFilterV2*>(mSkiaRE->mBlurFilter.get());
        const auto textures = filter->allocateBuffers(context, ui::Size(384, 384), false);
        ASSERT_EQ(textures.size(), kMaxSurfaces);
        auto scratch = textures[0]->getOrCreateSurface(dataspace);
        auto source = textures[1]->getOrCreateSurface(dataspace);
        auto reference = textures[4]->getOrCreateSurface(dataspace);
        auto candidate = textures[5]->getOrCreateSurface(dataspace);
        ASSERT_TRUE(source && scratch && reference && candidate);
        const auto backing = reference->imageInfo();
        ASSERT_EQ(backing.colorType(), kRGBA_8888_SkColorType);
        auto* canvas = source->getCanvas();
        canvas->clear(SK_ColorMAGENTA);
        SkPaint paint;
        paint.setBlendMode(SkBlendMode::kSrc);
        for (int y = 0; y < logicalInput.height(); ++y) {
            for (int x = 0; x < logicalInput.width(); ++x) {
                paint.setColor(SkColorSetRGB((x * 31 + y * 13) % 256, (x * 7 + y * 89) % 256,
                                             (x * 73 + y * 3) % 256));
                canvas->drawIRect(SkIRect::MakeXYWH(x, y, 1, 1), paint);
            }
        }
        scratch->getCanvas()->clear(SK_ColorCYAN);
        candidate->getCanvas()->clear(SK_ColorYELLOW);
        const auto inputInfo = backing.makeWH(logicalInput.width(), logicalInput.height());
        const auto outputInfo = backing.makeWH(logicalOutput.width(), logicalOutput.height());
        const auto image = source->makeTemporaryImage();
        ASSERT_TRUE(image);
        const auto renderReference = [&](const sk_sp<SkSurface>& target) {
            filter->blurInto(target, outputInfo.width(), image, inputInfo.bounds(), true, radius,
                             1.0f, filter->mUpSampleBlurEffect, "LagSharingReference");
        };
        renderReference(reference);
        const bool shared = filter->shareFinalLag(candidate, scratch, image, inputInfo, outputInfo,
                                                  radius);
        ASSERT_EQ(shared, expectShared);
        if (!shared) renderReference(candidate);

        auto recording = context->graphiteRecorder()->snap();
        ASSERT_TRUE(recording);
        auto graphite = context->graphiteContext();
        skgpu::graphite::InsertRecordingInfo recordingInfo;
        recordingInfo.fRecording = recording.get();
        ASSERT_TRUE(graphite->insertRecording(recordingInfo));
        std::vector<uint8_t> referencePixels;
        std::vector<uint8_t> candidatePixels;
        ASSERT_NO_FATAL_FAILURE(readSurface(*graphite, *reference, referencePixels));
        ASSERT_NO_FATAL_FAILURE(readSurface(*graphite, *candidate, candidatePixels));
        ASSERT_EQ(referencePixels.size(), candidatePixels.size());
        for (size_t alpha = 3; alpha < referencePixels.size(); alpha += 4) {
            ASSERT_EQ(referencePixels[alpha], 255);
        }
        EXPECT_EQ(referencePixels, candidatePixels);
    }

    void drawBlurFrameAndReadPixels(const DisplaySettings& display,
                                    const std::vector<LayerSettings>& layers, bool clip,
                                    std::vector<uint8_t>& pixels, bool shareFinalLag = false,
                                    bool reuseUnchanged = false, bool incremental = false,
                                    bool reuseBuffers = false) {
        // The render fence can signal before asynchronous propagation has completed recording.
        // Drain the threaded work queue before changing the per-filter test switch.
        mRE->getRenderEngineTid();
        auto* filter = static_cast<KawaseBlurDualFilterV2*>(mSkiaRE->mBlurFilter.get());
        filter->mEnableIntermediateClipping = clip;
        filter->mEnableFinalLagSharing = shareFinalLag;
        mSkiaRE->mEnableUnchangedBlurReuse = reuseUnchanged;
        mSkiaRE->mEnableIncrementalBlur = incremental;
        mSkiaRE->mEnableBufferBlurReuse = reuseBuffers;
        mSkiaRE->mEnableBufferUnchangedBlurReuse = reuseUnchanged && reuseBuffers;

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

TEST_P(SkiaRenderEngineBlurTest, FinalLagSharingRequiresSaturatedPaddingAndEnoughReuse) {
    const auto backing = SkISize::Make(96, 96);
    EXPECT_TRUE(pipelineAreaSparse(SkISize::Make(48, 96), backing));
    EXPECT_FALSE(pipelineAreaSparse(SkISize::Make(49, 96), backing));
    EXPECT_FALSE(pipelineAreaSparse(SkISize::Make(1, 97), backing));
    EXPECT_EQ(SkIRect::MakeLTRB(39, 0, 40, 96),
              finalLagSharedEdge(SkISize::Make(17, 45), SkISize::Make(35, 91), backing, 2.5f));
    EXPECT_EQ(SkIRect::MakeLTRB(0, 38, 96, 39),
              finalLagSharedEdge(SkISize::Make(45, 17), SkISize::Make(91, 35), backing, 2.5f));
    EXPECT_TRUE(finalLagSharedEdge(SkISize::Make(48, 48), backing, backing, 2.5f).isEmpty());
    EXPECT_TRUE(finalLagSharedEdge(SkISize::Make(17, 45), SkISize::Make(35, 91), backing, 0.0f)
                        .isEmpty());
    EXPECT_TRUE(finalLagSharedEdge(SkISize::Make(2, 7), SkISize::Make(4, 14),
                                   SkISize::Make(16, 16), 2.5f)
                        .isEmpty());
}

TEST_P(SkiaRenderEngineBlurTest, SharedFinalLagMatchesEveryBackingPixel) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Final lag sharing requires Graphite Vulkan";
    }
    ASSERT_EQ(activeBackend(), RenderEngine::SkiaBackend::Graphite);
    ASSERT_NO_FATAL_FAILURE(
            compareFinalLag(SkISize::Make(17, 45), SkISize::Make(35, 91), 2.5f, true));
    ASSERT_NO_FATAL_FAILURE(
            compareFinalLag(SkISize::Make(45, 17), SkISize::Make(91, 35), 2.5f, true,
                            ui::Dataspace::DISPLAY_P3));
    ASSERT_NO_FATAL_FAILURE(
            compareFinalLag(SkISize::Make(1, 37), SkISize::Make(1, 75), 3.5f, true));
    ASSERT_NO_FATAL_FAILURE(
            compareFinalLag(SkISize::Make(48, 48), SkISize::Make(96, 96), 2.5f, false));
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

    // Radius 30 has a fractional interior upsample. Radius 60 uses all three cascade levels.
    const std::array radii{60u, 30u, 60u, 17u, 30u, 60u};
    std::vector<uint8_t> referencePixels;
    std::vector<uint8_t> optimizedPixels;
    // Repeat the last input once so the preceding asynchronous write is read back.
    for (size_t replay = 0; replay <= radii.size(); ++replay) {
        SCOPED_TRACE(replay);
        const size_t frame = std::min(replay, radii.size() - 1);
        const auto layers = blurReplayLayers(frame, radii[frame], 123.0f);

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

TEST_P(SkiaRenderEngineBlurTest, SharedFinalLagMatchesClippedPipelineAcrossFrames) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Final lag sharing requires Graphite Vulkan";
    }
    ASSERT_EQ(activeBackend(), RenderEngine::SkiaBackend::Graphite);

    DisplaySettings candidateDisplay;
    candidateDisplay.namePlusId = "shared_final_lag";
    candidateDisplay.physicalDisplay = Rect(0, 0, 128, 256);
    candidateDisplay.clip = candidateDisplay.physicalDisplay;
    candidateDisplay.outputDataspace = ui::Dataspace::SRGB;
    DisplaySettings referenceDisplay = candidateDisplay;
    referenceDisplay.namePlusId = "unshared_final_lag";
    const BlurSwapChainKey candidateKey(candidateDisplay.namePlusId, std::nullopt, -1);
    const BlurSwapChainKey referenceKey(referenceDisplay.namePlusId, std::nullopt, -1);

    const std::array radii{60u, 60u, 12u, 30u};
    std::vector<uint8_t> referencePixels;
    std::vector<uint8_t> candidatePixels;
    for (size_t replay = 0; replay <= radii.size(); ++replay) {
        SCOPED_TRACE(replay);
        const size_t frame = std::min(replay, radii.size() - 1);
        const auto layers = blurReplayLayers(frame, radii[frame], 85.0f);
        ASSERT_NO_FATAL_FAILURE(
                drawBlurFrameAndReadPixels(referenceDisplay, layers, true, referencePixels));
        ASSERT_NO_FATAL_FAILURE(
                drawBlurFrameAndReadPixels(candidateDisplay, layers, true, candidatePixels, true));
        EXPECT_EQ(referencePixels, candidatePixels);

        const auto& chains = getActiveBlurSwapChains();
        const auto reference = chains.find(referenceKey);
        const auto candidate = chains.find(candidateKey);
        ASSERT_NE(reference, chains.end());
        ASSERT_NE(candidate, chains.end());
        const auto& ref = *reference->second;
        const auto& opt = *candidate->second;
        EXPECT_TRUE(ref.mInitialChainAcquired && opt.mInitialChainAcquired);
        EXPECT_FALSE(ref.mNeedsPropagation || opt.mNeedsPropagation);
        EXPECT_EQ(ref.mIdx, replay % 2);
        EXPECT_EQ(opt.mIdx, replay % 2);
        EXPECT_EQ(ref.mClipIntermediates, replay != 0);
        EXPECT_EQ(opt.mClipIntermediates, replay != 0);
        EXPECT_FALSE(ref.mAllowFinalLagSharing);
        EXPECT_EQ(opt.mAllowFinalLagSharing, replay != 0);
        ASSERT_GT(opt.mFilterPasses, 0);
        EXPECT_EQ(opt.mFilterDepth < 1.0f, radii[frame] == 12u);
        // All frames have shareable padding, including the fractional fallback.
        EXPECT_FALSE(finalLagSharedEdge(opt.mCurrentImageInfos[1].dimensions(),
                                        opt.mCurrentImageInfos[0].dimensions(),
                                        SkISize::Make(64, 64), opt.mStep)
                             .isEmpty());
        ASSERT_NO_FATAL_FAILURE(readLatestLag(ref, referencePixels));
        ASSERT_NO_FATAL_FAILURE(readLatestLag(opt, candidatePixels));
        EXPECT_EQ(referencePixels, candidatePixels);
    }
}

TEST_P(SkiaRenderEngineBlurTest, DefaultReusesStableSolidLag) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Unchanged lag reuse requires Graphite";
    }
    if (!base::GetProperty("debug.renderengine.kawase2_reuse_unchanged", "").empty() ||
        base::GetBoolProperty("debug.renderengine.kawase2_incremental_blur", false)) {
        GTEST_SKIP() << "Requires the default reuse and incremental settings";
    }
    const auto [defaultReuse, incremental, bufferReuse, bufferUnchangedReuse] =
            blurReuseOptions();
    ASSERT_TRUE(defaultReuse);
    ASSERT_FALSE(incremental);
    ASSERT_FALSE(bufferReuse);
    ASSERT_FALSE(bufferUnchangedReuse);

    DisplaySettings reference;
    reference.namePlusId = "solid_reuse_disabled";
    reference.physicalDisplay = Rect(0, 0, 128, 256);
    reference.clip = reference.physicalDisplay;
    reference.outputDataspace = ui::Dataspace::SRGB;
    DisplaySettings candidate = reference;
    candidate.namePlusId = "solid_reuse_default";
    const BlurSwapChainKey referenceKey(reference.namePlusId, std::nullopt, -1);
    const BlurSwapChainKey candidateKey(candidate.namePlusId, std::nullopt, -1);

    auto layers = blurReplayLayers(0, 12, 75.f);
    std::vector<uint8_t> referencePixels, candidatePixels;
    int previousSlot = -1;
    for (int i = 0; i < 5; ++i) {
        SCOPED_TRACE(i);
        if (i == 4) {
            layers[0].source.solidColor = half3(0.f, 0.f, 1.f);
        }
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(reference, layers, true,
                                                          referencePixels));
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(candidate, layers, true,
                                                          candidatePixels, false, defaultReuse));
        EXPECT_EQ(referencePixels, candidatePixels);

        const auto& chains = getActiveBlurSwapChains();
        const auto& chain = *chains.at(candidateKey);
        if (i == 2 || i == 3) {
            EXPECT_EQ(previousSlot, chain.mIdx);
            ASSERT_NO_FATAL_FAILURE(readLatestLag(*chains.at(referenceKey), referencePixels));
            ASSERT_NO_FATAL_FAILURE(readLatestLag(chain, candidatePixels));
            EXPECT_EQ(referencePixels, candidatePixels);
        } else {
            EXPECT_NE(previousSlot, chain.mIdx);
        }
        previousSlot = chain.mIdx;
    }
}

TEST_P(SkiaRenderEngineBlurTest, UnchangedWarmLagMatchesTheReferenceAcrossInvalidations) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Unchanged lag reuse requires Graphite";
    }
    ASSERT_EQ(activeBackend(), RenderEngine::SkiaBackend::Graphite);

    using DimmingStage = aidl::android::hardware::graphics::composer3::DimmingStage;
    struct Frame {
        uint32_t radius;
        int background;
        bool hit;
        bool offscreen = false;
        bool multiBlur = false;
        bool rotated = false;
        bool dimmed = false;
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
    };

    for (const bool shareFinalLag : {false, true}) {
        SCOPED_TRACE(shareFinalLag);
        DisplaySettings reference;
        reference.namePlusId = shareFinalLag ? "reuse_shared_reference" : "reuse_reference";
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
            ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(reference, layers, true,
                                                              referencePixels, shareFinalLag));
            ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(test, layers, true, testPixels,
                                                              shareFinalLag, true));
            EXPECT_EQ(referencePixels, testPixels);
            if (!priorPixels.empty() && frame.hit) {
                EXPECT_NE(priorPixels, testPixels); // Foreground still changes on a hit.
            }
            priorPixels = testPixels;

            const auto& chains = getActiveBlurSwapChains();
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
}

TEST_P(SkiaRenderEngineBlurTest, IncrementalFinalLagMatchesSharingForTwoFramesOfSolidEdits) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Incremental final-lag damage requires Graphite";
    }
    ASSERT_EQ(activeBackend(), RenderEngine::SkiaBackend::Graphite);

    constexpr int kWidth = 768;
    constexpr int kHeight = 1536;
    mBuffer = std::make_shared<impl::ExternalTexture>(
            sp<GraphicBuffer>::make(kWidth, kHeight, HAL_PIXEL_FORMAT_RGBA_8888, 1u,
                                    static_cast<uint64_t>(GRALLOC_USAGE_SW_READ_OFTEN |
                                                          GRALLOC_USAGE_SW_WRITE_OFTEN |
                                                          GRALLOC_USAGE_HW_RENDER |
                                                          GRALLOC_USAGE_HW_TEXTURE),
                                    "incremental-blur-output"),
            *mRE, impl::ExternalTexture::Usage::READABLE | impl::ExternalTexture::Usage::WRITEABLE);

    DisplaySettings ref;
    ref.namePlusId = "incremental_blur_reference";
    ref.physicalDisplay = Rect(0, 0, kWidth, kHeight);
    ref.clip = ref.physicalDisplay;
    ref.outputDataspace = ui::Dataspace::SRGB;
    DisplaySettings candidate = ref;
    candidate.namePlusId = "incremental_blur_candidate";
    const BlurSwapChainKey refKey(ref.namePlusId, std::nullopt, -1);
    const BlurSwapChainKey candidateKey(candidate.namePlusId, std::nullopt, -1);

    LayerSettings background{};
    background.geometry.boundaries = FloatRect(0, 0, kWidth, kHeight);
    background.source.solidColor = half3(0.2f, 0.4f, 0.8f);
    background.alpha = 1.f;

    LayerSettings left = background;
    left.geometry.boundaries = FloatRect(371, 744, 394, 764);
    LayerSettings right = background;
    right.geometry.boundaries = FloatRect(394, 763, 417, 783);

    LayerSettings blur{};
    blur.geometry.boundaries = FloatRect(30.25f, 80.5f, 752.5f, 1516.25f);
    blur.uniqueLayerId = 42;
    blur.skipContentDraw = true;

    std::vector<uint8_t> referencePixels, candidatePixels;
    for (size_t frame = 0; frame < 14; ++frame) {
        SCOPED_TRACE(frame);
        blur.backgroundBlurRadius = frame < 7 ? 18 : 12;
        if (frame % 2 == 0) {
            left.source.solidColor = half3(0.f, 1.f, static_cast<float>(frame) / 14.f);
        } else {
            right.source.solidColor = half3(static_cast<float>(frame) / 14.f, 0.f, 1.f);
        }
        // This changes a dense, but still provable, rectangle for the current
        // frame and the following one because the next write slot lags by two.
        if (frame == 11) {
            background.source.solidColor = half3(0.7f, 0.1f, 0.5f);
        }
        const std::vector layers{background, left, right, blur};
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(ref, layers, true, referencePixels, true));
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(candidate, layers, true, candidatePixels,
                                                          true, false, true));
        EXPECT_EQ(referencePixels, candidatePixels);

        const auto& chains = getActiveBlurSwapChains();
        ASSERT_TRUE(chains.contains(refKey));
        ASSERT_TRUE(chains.contains(candidateKey));
        const auto& refChain = *chains.at(refKey);
        const auto& candidateChain = *chains.at(candidateKey);
        EXPECT_EQ(refChain.mIdx, candidateChain.mIdx);
        const bool expectPartial = (frame >= 3 && frame <= 6) || frame == 9 ||
                frame == 10 || frame == 13;
        EXPECT_EQ(expectPartial, !candidateChain.mFinalLagDamage.isEmpty());
        ASSERT_NO_FATAL_FAILURE(readLatestLag(refChain, referencePixels));
        ASSERT_NO_FATAL_FAILURE(readLatestLag(candidateChain, candidatePixels));
        EXPECT_EQ(referencePixels, candidatePixels);
    }

    // Use fresh chains for the combined path. The right edit only reaches
    // the newest slot before the two reuse hits. Updating the older slot
    // must pick up that edit as well as the current left edit.
    ref.namePlusId = "incremental_reuse_reference";
    candidate.namePlusId = "incremental_reuse_candidate";
    const BlurSwapChainKey reuseRefKey(ref.namePlusId, std::nullopt, -1);
    const BlurSwapChainKey reuseCandidateKey(candidate.namePlusId, std::nullopt, -1);
    left.source.solidColor = right.source.solidColor = background.source.solidColor;
    right.geometry.boundaries = FloatRect(500, 820, 523, 840);
    LayerSettings foreground{};
    foreground.geometry.boundaries = FloatRect(0, 0, 13, 13);
    foreground.alpha = 1.f;
    uint8_t priorIndex = 0;
    for (size_t frame = 0; frame < 7; ++frame) {
        SCOPED_TRACE(frame);
        if (frame == 1) {
            left.source.solidColor = half3(0.f, 1.f, 0.f);
        } else if (frame == 2) {
            right.source.solidColor = half3(0.f, 0.f, 1.f);
        } else if (frame == 5) {
            left.source.solidColor = half3(1.f, 1.f, 0.f);
        }
        foreground.source.solidColor = frame % 2 ? half3(1.f, 1.f, 1.f) : half3(0.f, 0.f, 0.f);
        const std::vector layers{background, left, right, blur, foreground};
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(ref, layers, true, referencePixels, true));
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(candidate, layers, true, candidatePixels,
                                                          true, true, true));
        EXPECT_EQ(referencePixels, candidatePixels);

        const auto& chains = getActiveBlurSwapChains();
        ASSERT_TRUE(chains.contains(reuseRefKey));
        ASSERT_TRUE(chains.contains(reuseCandidateKey));
        const auto& refChain = *chains.at(reuseRefKey);
        const auto& candidateChain = *chains.at(reuseCandidateKey);
        if (frame == 3 || frame == 4 || frame == 6) {
            EXPECT_EQ(priorIndex, candidateChain.mIdx);
        } else if (frame == 5) {
            EXPECT_NE(priorIndex, candidateChain.mIdx);
            EXPECT_FALSE(candidateChain.mFinalLagDamage.isEmpty());
        }
        priorIndex = candidateChain.mIdx;
        ASSERT_NO_FATAL_FAILURE(readLatestLag(refChain, referencePixels));
        ASSERT_NO_FATAL_FAILURE(readLatestLag(candidateChain, candidatePixels));
        EXPECT_EQ(referencePixels, candidatePixels);
    }
}

TEST_P(SkiaRenderEngineBlurTest, BufferSourceReuseMatchesPreviousBlurAcrossDamage) {
    if (GetParam()->skiaBackend() != RenderEngine::SkiaBackend::Graphite) {
        GTEST_SKIP() << "Buffer-backed lag reuse requires Graphite";
    }
    ASSERT_EQ(activeBackend(), RenderEngine::SkiaBackend::Graphite);

    constexpr int kWidth = 768;
    constexpr int kHeight = 1536;
    constexpr int kInputSize = 16;
    constexpr uint64_t kOutputUsage = GRALLOC_USAGE_SW_READ_OFTEN | GRALLOC_USAGE_HW_RENDER |
            GRALLOC_USAGE_HW_TEXTURE;
    mBuffer = std::make_shared<impl::ExternalTexture>(
            sp<GraphicBuffer>::make(kWidth, kHeight, HAL_PIXEL_FORMAT_RGBA_8888, 1u, kOutputUsage,
                                    "buffer-blur-output"),
            *mRE, impl::ExternalTexture::Usage::READABLE | impl::ExternalTexture::Usage::WRITEABLE);
    const auto input = sp<GraphicBuffer>::make(kInputSize, kInputSize, HAL_PIXEL_FORMAT_RGBA_8888, 1u,
                                               GRALLOC_USAGE_SW_WRITE_OFTEN |
                                                       GRALLOC_USAGE_HW_TEXTURE,
                                               "buffer-blur-source");
    ASSERT_EQ(NO_ERROR, input->initCheck());
    const auto paintInput = [&](const sp<GraphicBuffer>& source, bool repaint) {
        void* mapped = nullptr;
        ASSERT_EQ(NO_ERROR, source->lock(GRALLOC_USAGE_SW_WRITE_OFTEN, &mapped));
        auto* pixels = static_cast<uint8_t*>(mapped);
        for (int y = 0; y < kInputSize; ++y) {
            for (int x = 0; x < kInputSize; ++x) {
                auto* texel = pixels + (y * source->getStride() + x) * 4;
                texel[0] = repaint ? 255 - x * 16 : x * 16;
                texel[1] = y * 16;
                texel[2] = (x ^ y) * 16;
                texel[3] = 255;
            }
        }
        ASSERT_EQ(NO_ERROR, source->unlock());
    };
    ASSERT_NO_FATAL_FAILURE(paintInput(input, false));

    DisplaySettings reference;
    reference.namePlusId = "buffer_blur_previous";
    reference.physicalDisplay = Rect(0, 0, kWidth, kHeight);
    reference.clip = reference.physicalDisplay;
    reference.outputDataspace = ui::Dataspace::SRGB;
    DisplaySettings candidate = reference;
    candidate.namePlusId = "buffer_blur_candidate";
    const BlurSwapChainKey referenceKey(reference.namePlusId, std::nullopt, -1);
    const BlurSwapChainKey candidateKey(candidate.namePlusId, std::nullopt, -1);

    LayerSettings background{};
    background.geometry.boundaries = FloatRect(0, 0, kWidth, kHeight);
    background.source.buffer.buffer = std::make_shared<impl::ExternalTexture>(
            input, *mRE, impl::ExternalTexture::Usage::READABLE);
    background.source.buffer.blurContentId = 1;
    background.source.buffer.isOpaque = true;
    background.sourceDataspace = ui::Dataspace::SRGB;
    background.alpha = 1.f;

    const auto appInput =
            sp<GraphicBuffer>::make(kInputSize, kInputSize, HAL_PIXEL_FORMAT_RGBA_8888, 1u,
                                    GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_HW_TEXTURE,
                                    "buffer-blur-app-source");
    ASSERT_EQ(NO_ERROR, appInput->initCheck());
    ASSERT_NO_FATAL_FAILURE(paintInput(appInput, true));
    LayerSettings app = background;
    app.geometry.boundaries = FloatRect(200, 200, 430, 550);
    app.source.buffer.buffer = std::make_shared<impl::ExternalTexture>(
            appInput, *mRE, impl::ExternalTexture::Usage::READABLE);
    app.source.buffer.blurContentId = 3;

    LayerSettings solid{};
    solid.geometry.boundaries = FloatRect(370, 745, 392, 768);
    solid.alpha = 1.f;
    solid.source.solidColor = half3(0.f, 0.f, 1.f);

    LayerSettings blur{};
    blur.geometry.boundaries = FloatRect(30.25f, 80.5f, 752.5f, 1516.25f);
    blur.uniqueLayerId = 42;
    blur.backgroundBlurRadius = 18;
    blur.skipContentDraw = true;

    LayerSettings foreground{};
    foreground.geometry.boundaries = FloatRect(0, 0, 13, 13);
    foreground.alpha = 1.f;
    std::vector<uint8_t> referencePixels, candidatePixels;
    uint8_t priorSlot = 0;
    for (size_t frame = 0; frame < 27; ++frame) {
        SCOPED_TRACE(frame);
        switch (frame) {
            case 2:
                solid.source.solidColor = half3(0.f, 1.f, 0.f);
                break;
            case 4:
                solid.source.solidColor = half3(1.f, 1.f, 0.f);
                break;
            case 6:
                ASSERT_NO_FATAL_FAILURE(paintInput(input, true));
                // Same allocation and fence, with new pixels and a new latch token.
                ++background.source.buffer.blurContentId;
                break;
            case 8:
                background.source.buffer.useTextureFiltering = true;
                break;
            case 10:
                background.source.buffer.textureTransform =
                        mat4::translate(vec4(0.15f, 0.f, 0.f, 1.f));
                break;
            case 12:
                background.alpha = 0.8f;
                break;
            case 14:
                background.source.buffer.blurContentId = 0;
                break;
            case 16:
                background.source.buffer.blurContentId = 2;
                break;
            case 18:
                background.source.buffer.maxLuminanceNits = 100.f;
                break;
            case 20:
                background.source.buffer.maxLuminanceNits = 0.f;
                break;
            case 25:
                ASSERT_NO_FATAL_FAILURE(paintInput(appInput, false));
                ++app.source.buffer.blurContentId;
                break;
            default:
                break;
        }
        foreground.source.solidColor = frame % 2 ? half3(1.f, 1.f, 1.f) : half3(0.f, 0.f, 0.f);
        const std::vector layers = frame < 23 ? std::vector{background, solid, blur, foreground}
                                              : std::vector{background, app, solid, blur, foreground};
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(reference, layers, true, referencePixels,
                                                           true, true, true));
        ASSERT_NO_FATAL_FAILURE(drawBlurFrameAndReadPixels(candidate, layers, true, candidatePixels,
                                                           true, true, true, true));
        EXPECT_EQ(referencePixels, candidatePixels);

        const auto& chains = getActiveBlurSwapChains();
        ASSERT_TRUE(chains.contains(referenceKey));
        ASSERT_TRUE(chains.contains(candidateKey));
        const auto& referenceChain = *chains.at(referenceKey);
        const auto& candidateChain = *chains.at(candidateKey);
        const bool expectHit = frame == 3 || frame == 5 || frame == 7 || frame == 9 ||
                frame == 11 || frame == 13 || frame == 17 || frame == 21 ||
                frame == 22 || frame == 24 || frame == 26;
        if (frame != 0) {
            EXPECT_EQ(expectHit, priorSlot == candidateChain.mIdx);
        }
        if (!expectHit) {
            EXPECT_EQ(frame == 4, !candidateChain.mFinalLagDamage.isEmpty());
        }
        priorSlot = candidateChain.mIdx;
        ASSERT_NO_FATAL_FAILURE(readLatestLag(referenceChain, referencePixels));
        ASSERT_NO_FATAL_FAILURE(readLatestLag(candidateChain, candidatePixels));
        EXPECT_EQ(referencePixels, candidatePixels);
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
