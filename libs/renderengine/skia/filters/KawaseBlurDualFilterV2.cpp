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

#define ATRACE_TAG ATRACE_TAG_GRAPHICS

#include "KawaseBlurDualFilterV2.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#include <SkAlphaType.h>
#include <SkBlendMode.h>
#include <SkCanvas.h>
#include <SkColorType.h>
#include <SkData.h>
#include <SkImage.h>
#include <SkImageInfo.h>
#include <SkM44.h>
#include <SkPaint.h>
#include <SkRRect.h>
#include <SkRect.h>
#include <SkRuntimeEffect.h>
#include <SkSamplingOptions.h>
#include <SkShader.h>
#include <SkSize.h>
#include <SkString.h>
#include <SkSurface.h>
#include <SkTileMode.h>
#include <common/ThreadStateCrashLogger.h>
#include <common/trace.h>
#include <include/gpu/GpuTypes.h>
#include <include/gpu/ganesh/SkSurfaceGanesh.h>
#include <log/log.h>

#include <common/FlagManager.h>
#include "RuntimeEffectManager.h"
#include "renderengine/RenderEngine.h"

namespace android {
namespace renderengine {
namespace skia {

// Samples each vertex of a diamond using a total of 4 samples.
// This shader is used for the initial 4x down-sampling pass, with the sampling offset
// handpicked to minimize aliasing.

const SkString kEffectSource_KawaseBlurDualFilterV2_QuarterResDownSampleBlurEffect(R"(
    uniform shader child;

    const float2 STEP_0 = float2( 0.25, 0.25);
    const float2 STEP_1 = float2( 0.25, -0.25);
    const float2 STEP_2 = float2(-0.25, -0.25);
    const float2 STEP_3 = float2(-0.25, 0.25);

    half4 main(float2 xy) {
        half3 c = child.eval(xy + STEP_0).rgb;
        c += child.eval(xy + STEP_1).rgb;
        c += child.eval(xy + STEP_2).rgb;
        c += child.eval(xy + STEP_3).rgb;

        return half4(c * 0.25, 1.0);
    }
)");

// Samples each vertex of a diamond plus the center pixel, using a total of 5 samples.
// This shader is used for the 2x down-sampling passes after the initial pass.
const SkString kEffectSource_KawaseBlurDualFilterV2_HalfResDownSampleBlurEffect(R"(
    uniform shader child;

    const float2 STEP_0 = float2( 0.5, 0.5);
    const float2 STEP_1 = float2( 0.5, -0.5);
    const float2 STEP_2 = float2(-0.5, -0.5);
    const float2 STEP_3 = float2(-0.5, 0.5);

    half4 main(float2 xy) {
        half3 c = child.eval(xy).rgb * 4.0;
        c += child.eval(xy + STEP_0).rgb;
        c += child.eval(xy + STEP_1).rgb;
        c += child.eval(xy + STEP_2).rgb;
        c += child.eval(xy + STEP_3).rgb;

        return half4(c * 0.125, 1.0);
    }
)");

// A shader to sample each vertex of a unit regular heptagon, plus the original fragment
// coordinate, using a total of 8 samples.
const SkString kEffectSource_KawaseBlurDualFilterV2_UpSampleBlurEffect(R"(
    uniform shader child;
    uniform float in_blurOffset;
    uniform float in_crossFade;
    uniform float in_weightedCrossFade;

    const float2 STEP_0 = float2( 1.0, 0.0);
    const float2 STEP_1 = float2( 0.623489802,  0.781831482);
    const float2 STEP_2 = float2(-0.222520934,  0.974927912);
    const float2 STEP_3 = float2(-0.900968868,  0.433883739);
    const float2 STEP_4 = float2( 0.900968868, -0.433883739);
    const float2 STEP_5 = float2(-0.222520934, -0.974927912);
    const float2 STEP_6 = float2(-0.623489802, -0.781831482);

    half4 main(float2 xy) {
        half3 c = child.eval(xy).rgb;

        c += child.eval(xy + STEP_0 * in_blurOffset).rgb;
        c += child.eval(xy + STEP_1 * in_blurOffset).rgb;
        c += child.eval(xy + STEP_2 * in_blurOffset).rgb;
        c += child.eval(xy + STEP_3 * in_blurOffset).rgb;
        c += child.eval(xy + STEP_4 * in_blurOffset).rgb;
        c += child.eval(xy + STEP_5 * in_blurOffset).rgb;
        c += child.eval(xy + STEP_6 * in_blurOffset).rgb;

        return half4(c * in_weightedCrossFade, in_crossFade);
    }
)");

namespace {

constexpr int kCompareTileSize = 4;
constexpr int kIntermediateGuardTexels = 2;

const char kCompareFinalInput[] = R"(
    uniform shader current;
    uniform shader previous;
    uniform float2 lastTexel;

    half4 main(float2 xy) {
        float2 origin = floor(xy) * 4.0 + 0.5;
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                float2 sampleAt = min(origin + float2(float(x), float(y)), lastTexel);
                if (current.eval(sampleAt) != previous.eval(sampleAt)) {
                    return half4(0.0, 0.0, 0.0, 1.0);
                }
            }
        }
        return half4(1.0);
    }
)";

const char kReduceEquality[] = R"(
    uniform shader equalityMask;
    uniform float2 lastTexel;

    half4 main(float2 xy) {
        float2 origin = floor(xy) * 4.0 + 0.5;
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                float2 sampleAt = min(origin + float2(float(x), float(y)), lastTexel);
                if (equalityMask.eval(sampleAt).r != 1.0) {
                    return half4(0.0, 0.0, 0.0, 1.0);
                }
            }
        }
        return half4(1.0);
    }
)";

const char kReuseFinalLag[] = R"(
    uniform shader filtered;
    uniform shader priorLag;
    uniform shader equalityMask;

    half4 main(float2 xy) {
        if (equalityMask.eval(float2(0.5)).r == 1.0) {
            return priorLag.eval(xy);
        }
        return filtered.eval(xy);
    }
)";

sk_sp<SkRuntimeEffect> makeProofEffect(const char* source) {
    auto [effect, error] = SkRuntimeEffect::MakeForShader(SkString(source));
    if (!effect) {
        ALOGE("Could not compile the Kawase final lag comparison shader: %s", error.c_str());
    }
    return effect;
}

sk_sp<SkShader> rawNearest(SkSurface& surface) {
    const auto image = surface.makeTemporaryImage();
    return image ? image->makeRawShader(SkSamplingOptions(SkFilterMode::kNearest)) : nullptr;
}

void drawProofRect(SkSurface& surface, SkISize extent, sk_sp<SkShader> shader) {
    SkPaint paint;
    paint.setBlendMode(SkBlendMode::kSrc);
    paint.setShader(std::move(shader));
    surface.getCanvas()->drawRect(SkRect::MakeWH(extent.width(), extent.height()), paint);
}

SkISize nextProofExtent(SkISize extent) {
    const auto ceilDivide = [](int size) { return (size - 1) / kCompareTileSize + 1; };
    return SkISize::Make(ceilDivide(extent.width()), ceilDivide(extent.height()));
}

SkIRect getFinalLagSharedEdge(const SkISize& logicalInput,
                             const SkISize& logicalOutput, const SkISize& backing, float radius) {
    if (logicalInput.isEmpty() || logicalOutput.isEmpty() ||
        logicalInput.width() > logicalOutput.width() ||
        logicalInput.height() > logicalOutput.height() || logicalOutput.width() > backing.width() ||
        logicalOutput.height() > backing.height() || !std::isfinite(radius) || radius <= 0.0f) {
        return SkIRect::MakeEmpty();
    }

    constexpr int64_t kMinSavedPixels = 256;
    const int64_t area = int64_t{backing.width()} * backing.height();
    if ((logicalOutput.width() > backing.width() / 2 &&
         logicalOutput.height() > backing.height() / 2) ||
        area < kMinSavedPixels + std::min(backing.width(), backing.height())) {
        return SkIRect::MakeEmpty();
    }

    // blurInto scales both axes using the logical widths. Every tap lies
    // within radius of the fragment center. Require the closest tap to clear
    // the upper coordinate clamp by an extra source texel to cover rounding.
    const float scale = static_cast<float>(logicalOutput.width()) / logicalInput.width();
    const auto edge = [scale, radius](int src, int dst, int extent) {
        const double first = std::ceil((src + 0.5) * scale + radius - 0.5);
        return first >= extent ? extent : std::max(dst, static_cast<int>(first));
    };
    const int x = edge(logicalInput.width(), logicalOutput.width(), backing.width());
    const int y = edge(logicalInput.height(), logicalOutput.height(), backing.height());
    const int64_t reuseX = int64_t{backing.width() - x} * backing.height();
    const int64_t reuseY = int64_t{backing.height() - y} * backing.width();
    const int64_t bestReuse = std::max(reuseX, reuseY);
    const int64_t seedLength = reuseX >= reuseY ? backing.height() : backing.width();
    // The extra render pass needs a large tail to amortize the load and store.
    if (bestReuse < area - area / 2 || bestReuse - seedLength < kMinSavedPixels) {
        return SkIRect::MakeEmpty();
    }
    return reuseX >= reuseY ? SkIRect::MakeLTRB(x, 0, x + 1, backing.height())
                           : SkIRect::MakeLTRB(0, y, backing.width(), y + 1);
}

} // namespace

KawaseBlurDualFilterV2::KawaseBlurDualFilterV2(RuntimeEffectManager& effectManager,
                                               const SkiaCapture& capture,
                                               AutoBackendTexture::CleanupManager& cleanupMgr,
                                               bool enableExactBufferReuse)
      : BlurFilter(effectManager), mTextureCleanupMgr(cleanupMgr), mCapture(capture) {
    mQuarterResDownSampleBlurEffect =
            effectManager.mKnownEffects[kKawaseBlurDualFilterV2_QuarterResDownSampleBlurEffect];
    mHalfResDownSampleBlurEffect =
            effectManager.mKnownEffects[kKawaseBlurDualFilterV2_HalfResDownSampleBlurEffect];
    mUpSampleBlurEffect = effectManager.mKnownEffects[kKawaseBlurDualFilterV2_UpSampleBlurEffect];
    if (enableExactBufferReuse) {
        mCompareFinalInputEffect = makeProofEffect(kCompareFinalInput);
        mReduceEqualityEffect = makeProofEffect(kReduceEquality);
        mReuseFinalLagEffect = makeProofEffect(kReuseFinalLag);
    }
}

// Return an empty rectangle when the full-surface draw is preferable.
SkIRect KawaseBlurDualFilterV2::getIntermediateClip(const SkImageInfo& logicalOutput,
                                                   int surfaceWidth, int surfaceHeight) {
    const int width = logicalOutput.width();
    const int height = logicalOutput.height();
    if (width <= 0 || height <= 0 || width > surfaceWidth || height > surfaceHeight) {
        return SkIRect::MakeEmpty();
    }

    // Intermediate reads clamp to logical bounds before linear filtering.
    const int clipWidth = width + std::min(kIntermediateGuardTexels, surfaceWidth - width);
    const int clipHeight = height + std::min(kIntermediateGuardTexels, surfaceHeight - height);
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

void KawaseBlurDualFilterV2::blurInto(const sk_sp<SkSurface>& drawSurface, const int destWidth,
                                      const sk_sp<SkImage>& readImage, const SkIRect& srcRect,
                                      const bool inputEdgesNeedClamp, const float radius,
                                      const float alpha, const sk_sp<SkRuntimeEffect>& blurEffect,
                                      const char* label, const SkImageInfo* logicalOutput) const {
    const float scale = static_cast<float>(destWidth) / static_cast<float>(srcRect.width());
    SkMatrix blurMatrix = SkMatrix::Scale(scale, scale);
    blurInto(drawSurface,
             readImage->makeShader(SkTileMode::kClamp, SkTileMode::kClamp,
                                   SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone)),
             srcRect, blurMatrix, inputEdgesNeedClamp, radius, alpha, blurEffect, label,
             logicalOutput);
}

SkPaint KawaseBlurDualFilterV2::makeBlurPaint(sk_sp<SkShader> input, const SkIRect& srcRect,
                                             const SkMatrix& srcRectToInputMatrix,
                                             const bool inputEdgesNeedClamp, const float radius,
                                             const float alpha,
                                             const sk_sp<SkRuntimeEffect>& blurEffect) const {
    // Using preallocated textures that may be larger than the current blur region could lead to
    // bilinear filtering sampling beyond the desired bounds. This is prevented by insetting srcRect
    // slightly more than 0.5 texel (with a tiny epsilon to avoid rounding ambiguity on some
    // drivers. The epsilon of 0.0001 is lifted from Skia).
    if (inputEdgesNeedClamp) {
        constexpr float insetFactor = 0.5001f;
        SkRect insetRect = SkRect::Make(srcRect).makeInset(insetFactor, insetFactor);
        if (insetRect.width() < 0) {
            const float centerX = insetRect.centerX();
            insetRect.fLeft = centerX;
            insetRect.fRight = centerX;
        }
        if (insetRect.height() < 0) {
            const float centerY = insetRect.centerY();
            insetRect.fTop = centerY;
            insetRect.fBottom = centerY;
        }
        input = SkShaders::CoordClamp(input, insetRect);
    }
    input = input->makeWithLocalMatrix(srcRectToInputMatrix);

    SkPaint paint;
    if (blurEffect == mUpSampleBlurEffect) {
        if (radius == 0) {
            paint.setShader(std::move(input));
            paint.setAlphaf(alpha);
        } else {
            SkRuntimeShaderBuilder blurBuilder(blurEffect);
            blurBuilder.child("child") = std::move(input);
            if (blurEffect == mUpSampleBlurEffect) {
                blurBuilder.uniform("in_crossFade") = alpha;
                blurBuilder.uniform("in_weightedCrossFade") = alpha * 0.125f;
                blurBuilder.uniform("in_blurOffset") = radius;
            }
            paint.setShader(blurBuilder.makeShader(nullptr));
        }
    } else {
        SkRuntimeShaderBuilder blurBuilder(blurEffect);
        blurBuilder.child("child") = std::move(input);
        paint.setShader(blurBuilder.makeShader(nullptr));
    }
    paint.setBlendMode(alpha == 1.0f ? SkBlendMode::kSrc : SkBlendMode::kSrcOver);
    return paint;
}

void KawaseBlurDualFilterV2::blurInto(const sk_sp<SkSurface>& drawSurface, sk_sp<SkShader> input,
                                      const SkIRect& srcRect, const SkMatrix& srcRectToInputMatrix,
                                      const bool inputEdgesNeedClamp, const float radius,
                                      const float alpha, const sk_sp<SkRuntimeEffect>& blurEffect,
                                      const char* label, const SkImageInfo* logicalOutput) const {
    const SkPaint paint = makeBlurPaint(std::move(input), srcRect, srcRectToInputMatrix,
                                        inputEdgesNeedClamp, radius, alpha, blurEffect);
    SkiaCapture::OffscreenState captureState;
    SkCanvas* canvas = mCapture.tryOffscreenCapture(drawSurface.get(), &captureState);
    const bool captureRunning = mCapture.isCaptureRunning();
    if (CC_UNLIKELY(captureRunning)) {
        canvas->drawAnnotation(SkRect::MakeEmpty(), label, nullptr);
    }

    const SkIRect clip = logicalOutput && !captureRunning
            ? getIntermediateClip(*logicalOutput, drawSurface->width(), drawSurface->height())
            : SkIRect::MakeEmpty();
    if (!clip.isEmpty() && canvas->getLocalToDevice() == SkM44()) {
        SkAutoCanvasRestore restore(canvas, true);
        canvas->clipIRect(clip);
        canvas->drawPaint(paint);
    } else {
        canvas->drawPaint(paint);
    }

    mCapture.endOffscreenCapture(&captureState);
}

KawaseBlurDualFilterV2::FinalReuseShaders KawaseBlurDualFilterV2::compareFinalInputs(
        sk_sp<SkSurface> surfaces[], SkSurface& previousInput, SkISize extent,
        SkSurface& priorLag) const {
    SFTRACE_NAME("KawaseBlur_CompareFinalInput");
    SkISize maskExtent = nextProofExtent(extent);
    {
        SkRuntimeShaderBuilder compare(mCompareFinalInputEffect);
        auto current = rawNearest(*surfaces[1]);
        auto previous = rawNearest(previousInput);
        if (!current || !previous) return {};
        compare.child("current") = std::move(current);
        compare.child("previous") = std::move(previous);
        compare.uniform("lastTexel") = SkV2{extent.width() - 0.5f, extent.height() - 0.5f};
        auto shader = compare.makeShader();
        if (!shader) return {};
        drawProofRect(*surfaces[2], maskExtent, std::move(shader));
    }

    size_t maskSlot = 2;
    while (maskExtent.width() > 1 || maskExtent.height() > 1) {
        SkRuntimeShaderBuilder reduce(mReduceEqualityEffect);
        auto mask = rawNearest(*surfaces[maskSlot]);
        if (!mask) return {};
        reduce.child("equalityMask") = std::move(mask);
        reduce.uniform("lastTexel") =
                SkV2{maskExtent.width() - 0.5f, maskExtent.height() - 0.5f};
        auto shader = reduce.makeShader();
        if (!shader) return {};
        maskExtent = nextProofExtent(maskExtent);
        maskSlot = maskSlot == 2 ? 3 : 2;
        drawProofRect(*surfaces[maskSlot], maskExtent, std::move(shader));
    }
    return {rawNearest(priorLag), rawNearest(*surfaces[maskSlot])};
}

sk_sp<SkShader> KawaseBlurDualFilterV2::makeFinalReuseShader(sk_sp<SkShader> filtered,
                                                           const FinalReuseShaders& reuse) const {
    if (!mReuseFinalLagEffect || !filtered || !reuse.priorLag || !reuse.equal) return nullptr;
    SkRuntimeShaderBuilder selector(mReuseFinalLagEffect);
    selector.child("filtered") = std::move(filtered);
    selector.child("priorLag") = reuse.priorLag;
    selector.child("equalityMask") = reuse.equal;
    return selector.makeShader();
}

bool KawaseBlurDualFilterV2::shareFinalLag(
        SkSurface& target, SkSurface& scratch, const sk_sp<SkImage>& source,
        const SkImageInfo& logicalInput, const SkImageInfo& logicalOutput, float radius,
        const SkIRect& stamp, const FinalReuseShaders& reuse) const {
    const SkImageInfo targetInfo = target.imageInfo();
    const SkISize backing = targetInfo.dimensions();
    if (stamp.isEmpty() || !source || logicalInput.width() > source->width() ||
        logicalInput.height() > source->height() || scratch.imageInfo() != targetInfo ||
        targetInfo.colorType() != kRGBA_8888_SkColorType ||
        targetInfo.alphaType() == kUnpremul_SkAlphaType || mCapture.isCaptureRunning()) {
        return false;
    }
    SkCanvas* scratchCanvas = scratch.getCanvas();
    SkCanvas* targetCanvas = target.getCanvas();
    if (scratchCanvas->getLocalToDevice() != SkM44() ||
        targetCanvas->getLocalToDevice() != SkM44() || !scratchCanvas->isClipRect() ||
        !targetCanvas->isClipRect() || !scratchCanvas->getDeviceClipBounds().contains(stamp) ||
        targetCanvas->getDeviceClipBounds() != targetInfo.bounds()) {
        return false;
    }

    const float scale = static_cast<float>(logicalOutput.width()) / logicalInput.width();
    const SkPaint upsample = makeBlurPaint(
            source->makeShader(SkTileMode::kClamp, SkTileMode::kClamp,
                               SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone)),
            logicalInput.bounds(), SkMatrix::Scale(scale, scale), true, radius, 1.0f,
            mUpSampleBlurEffect);

    SkPaint interiorPaint = upsample;
    if (reuse.equal) {
        if (auto shader = makeFinalReuseShader(upsample.refShader(), reuse)) {
            interiorPaint.setShader(std::move(shader));
        }
    }

    // The downsample chain has consumed node 0, and the opaque final pass
    // only reads node 1. Record the seed before taking a temporary view.
    SFTRACE_NAME("KawaseBlur_ShareFinalLagEdge");
    {
        SkAutoCanvasRestore restore(scratchCanvas, true);
        scratchCanvas->clipIRect(stamp);
        scratchCanvas->drawPaint(upsample);
    }
    const auto stampedImage = scratch.makeTemporaryImage();
    if (!stampedImage) return false;
    // Both surfaces use the same encoding. Read the seed texels directly.
    auto sharedEdge = stampedImage->makeRawShader(SkTileMode::kClamp, SkTileMode::kClamp,
                                                   SkSamplingOptions(SkFilterMode::kNearest));
    if (!sharedEdge) return false;
    const SkRect texelCenters = SkRect::Make(stamp).makeInset(0.5f, 0.5f);
    SkPaint tailPaint;
    tailPaint.setBlendMode(SkBlendMode::kSrc);
    tailPaint.setShader(SkShaders::CoordClamp(std::move(sharedEdge), texelCenters));

    const bool horizontalPadding = stamp.height() == backing.height();
    const SkIRect interior =
            SkIRect::MakeWH(horizontalPadding ? stamp.fLeft : backing.width(),
                            horizontalPadding ? backing.height() : stamp.fTop);
    const SkIRect tail =
            SkIRect::MakeLTRB(stamp.fLeft, stamp.fTop, backing.width(), backing.height());
    // Graphite folds the clear into the render-pass load op. The separate
    // rects keep image sampling in uniform control flow at the seam.
    targetCanvas->clear(SK_ColorTRANSPARENT);
    {
        SkAutoCanvasRestore restore(targetCanvas, true);
        targetCanvas->clipIRect(tail);
        targetCanvas->drawPaint(tailPaint);
    }
    {
        SkAutoCanvasRestore restore(targetCanvas, true);
        targetCanvas->clipIRect(interior);
        targetCanvas->drawPaint(interiorPaint);
    }
    return true;
}

// Calculates the parameters for the multi-pass Kawase-like dual filtering blur.
KawaseBlurDualFilterV2::FilterParams KawaseBlurDualFilterV2::calculateFilterParams(
        uint32_t blurRadius) {
    const float radius = blurRadius * 0.57735f;
    const float filterDepth = std::min(kMaxDownscaleSurfaces - 1.0f, radius * kInputScale / 2.5f);
    const int filterPasses =
            std::min(kMaxDownscaleSurfaces - 1, static_cast<int>(ceil(filterDepth)));

    float sumSquaredR = 0;
    float sumSquaredStep = 0;
    for (int i = 0; i < filterPasses; i++) {
        const float alpha = std::min(1.0f, filterDepth - i);
        sumSquaredR += powf(powf(2.0f, i - 1) * alpha * M_SQRT2, 2.0f);
        sumSquaredStep += powf(powf(2.0f, i) * alpha, 2.0f);
    }
    float step = sqrt(std::max(0.0f, powf(radius * kInputScale, 2) - sumSquaredR) /
                      (sumSquaredStep == 0 ? 1.0f : sumSquaredStep));

    return {filterPasses, filterDepth, step};
}

sk_sp<SkImage> KawaseBlurDualFilterV2::generateTemporaryImage(
        SkiaGpuContext* context, const DisplaySettings& display, const uint32_t blurRadius,
        const sk_sp<SkImage> input, const SkRect& blurRect, LayerSwapChain* swapChain) const {
    LOG_ALWAYS_FATAL_IF(input == nullptr,
                        "%s: generateTemporaryImage called with null input image!", __func__);

    const FilterParams params = calculateFilterParams(blurRadius);
    const int filterPasses = params.passes;
    const float filterDepth = params.depth;
    const float step = params.step;

    SFTRACE_INT("KawaseBlur_FilterPasses", filterPasses);
    SFTRACE_INT("KawaseBlur_RequestedRadius", blurRadius);

    // Ensure that no (partial) pixels outside the blurRect are included in the blur.
    SkIRect targetBlurRect;
    blurRect.roundIn(&targetBlurRect);

    auto makeSurface = [&](float scale, const char* label) -> sk_sp<SkSurface> {
        const int newW =
                std::max(1, static_cast<int>(static_cast<float>(targetBlurRect.width()) / scale));
        const int newH =
                std::max(1, static_cast<int>(static_cast<float>(targetBlurRect.height()) / scale));
        sk_sp<SkSurface> surface =
                context->createRenderTarget(input->imageInfo().makeWH(newW, newH), label);
        if (!surface) {
            ALOGE("KDV2: Failed to create surface for blurring! (scale=%f, label=%s)", scale,
                  label);
        }
        return surface;
    };

    auto makeImageInfo = [&](float scale) -> SkImageInfo {
        const int newW =
                std::max(1, static_cast<int>(static_cast<float>(targetBlurRect.width()) / scale));
        const int newH =
                std::max(1, static_cast<int>(static_cast<float>(targetBlurRect.height()) / scale));
        return input->imageInfo().makeWH(newW, newH);
    };

    const bool isProtected =
            swapChain ? swapChain->mCurrentIsProtected : context->supportsProtectedContent();
    const bool isGraphite = context->getBackend_onlyUseForCriticalWorkarounds() ==
            RenderEngine::SkiaBackend::Graphite;

    // Preallocate on Graphite (always) or Ganesh (protected context only)
    bool usesPreallocatedTextures = swapChain != nullptr && (isGraphite || isProtected);

    std::array<std::shared_ptr<AutoBackendTexture::LocalRef>, kMaxSurfaces> localTextures;
    if (usesPreallocatedTextures) {
        const auto& textures =
                isProtected ? swapChain->mProtectedTextures : swapChain->mUnprotectedTextures;
        if (textures[0] == nullptr) {
            ALOGW("Preallocated textures are missing. Falling back to synchronous rendering.");
            usesPreallocatedTextures = false;
        } else {
            if (!swapChain->mScratchModeOnly) {
                for (int i = 0; i < kMaxSurfaces; i++) {
                    localTextures[i] = textures[i];
                }
            } else {
                // In scratch mode (secondary blurs during multi-blur), borrow the 4 idle surfaces
                // without touching index 0 (primary blur's downscaled input) or index
                // 4 + ((mIdx + 1) % 2) (primary blur's active readback lag buffer).
                // Crucially, use the dead lag buffer (4 + mIdx) as localTextures[0] because it is
                // scaled at 4x, matching the exact resolution needed for full-screen windows!
                localTextures[0] = textures[4 + swapChain->mIdx];
                localTextures[1] = textures[1];
                localTextures[2] = textures[2];
                localTextures[3] = textures[3];
                localTextures[4] = nullptr;
                localTextures[5] = nullptr;
            }
        }
    }

    // Pipeline (async off-critical-path rendering) only if the flag is enabled
    // and not in scratch mode
    const bool usesPipelinedRendering = usesPreallocatedTextures && !swapChain->mScratchModeOnly &&
            !display.skipBlurTracking && supportsPipelining();
    if (swapChain && (!usesPipelinedRendering || !swapChain->mInitialChainAcquired)) {
        // Scratch and priming can write node 1 without leaving a matching async lag.
        swapChain->mFinalInputHistory.reset();
    }
    SFTRACE_INT("KawaseBlur_Pipelined", usesPipelinedRendering ? 1 : 0);

    // Render into surfaces downscaled by 1x, 2x, 4x and 8x from the initial downscale.
    sk_sp<SkSurface> surfaces[kMaxSurfaces];
    SkImageInfo imageInfos[kMaxSurfaces];
    const int requiredSurfaces =
            usesPreallocatedTextures ? (usesPipelinedRendering ? 6 : 4) : (filterPasses + 1);

    if (!usesPreallocatedTextures) {
        for (int i = 0; i < kMaxSurfaces; i++) {
            surfaces[i] = filterPasses >= i
                    ? makeSurface(kScales[i], "DualKawaseV2_NonPreallocBlurStep")
                    : nullptr;
            imageInfos[i] = surfaces[i] != nullptr ? surfaces[i]->imageInfo() : SkImageInfo();
        }
    } else {
        for (int i = 0; i < kMaxSurfaces; i++) {
            if (i < requiredSurfaces) {
                LOG_ALWAYS_FATAL_IF(!localTextures[i],
                                    "KDV2: Required preallocated texture at index %d is null!", i);
                surfaces[i] = localTextures[i]->getOrCreateSurface(display.outputDataspace);
            } else {
                surfaces[i] = nullptr;
            }
            imageInfos[i] = makeImageInfo(kScales[i]);
        }
    }

    for (int i = 0; i < requiredSurfaces; i++) {
        LOG_ALWAYS_FATAL_IF(!surfaces[i],
                            "KDV2: Failed to create or retrieve required surface at index %d for "
                            "blurring!",
                            i);
    }

    const bool clipIntermediates = usesPipelinedRendering && isGraphite && !isProtected &&
            swapChain->mInitialChainAcquired && !targetBlurRect.isEmpty() &&
            !mCapture.isCaptureRunning() && mEnableIntermediateClipping;

    // Start by downscaling and doing the first blur pass
    {
        // For sampling Skia's API expects the inverse of what logically seems appropriate. In this
        // case one may expect Translate(blurRect.fLeft, blurRect.fTop) * Scale(kInverseInputScale)
        // but instead we must do the inverse.
        SkMatrix blurMatrix = SkMatrix::Translate(-blurRect.fLeft, -blurRect.fTop);
        blurMatrix.postScale(kInputScale, kInputScale);
        const auto sourceShader =
                input->makeShader(SkTileMode::kClamp, SkTileMode::kClamp,
                                  SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone));
        blurInto(surfaces[0], std::move(sourceShader), targetBlurRect, blurMatrix,
                 usesPreallocatedTextures,
                 0, // unused blur radius. The blur effect hardcodes the radius.
                 1.0f, mQuarterResDownSampleBlurEffect, "QuarterResDownsample",
                 clipIntermediates ? &imageInfos[0] : nullptr);
    }

    // Relocate tracking variables across async barriers. If we are not running asynchronously,
    // execute synchronously to save memory/latency.
    if (!usesPipelinedRendering) {
        executeCascadeBlur(surfaces, imageInfos, filterPasses, filterDepth, step,
                           usesPreallocatedTextures);
        return surfaces[0]->makeTemporaryImage();
    }

    // Update configuration state variables to be consumed by the async swap chains.
    {
        auto& chain = *swapChain;
        chain.mFilterPasses = filterPasses;
        chain.mFilterDepth = filterDepth;
        chain.mStep = step;
        chain.mCurrentIsProtected = isProtected;
        chain.mCurrentOutputDataspace = display.outputDataspace;
        for (int k = 0; k < kMaxSurfaces; ++k) {
            chain.mCurrentImageInfos[k] = imageInfos[k];
        }
        chain.mClipIntermediates = clipIntermediates;
        chain.mNeedsPropagation = true;
    }

    // Prime both trailing lag textures on the first frame to avoid rendering empty black blurs.
    auto& chain = *swapChain;
    if (!chain.mInitialChainAcquired) {
        executeCascadeBlur(surfaces, imageInfos, filterPasses, filterDepth, step,
                           usesPreallocatedTextures);

        // Prime both double-buffered trailing lag textures with the first frame's blur.
        blurInto(surfaces[4], imageInfos[0].width(), surfaces[0]->makeTemporaryImage(),
                 imageInfos[0].bounds(), true, 0, 1.0f, mUpSampleBlurEffect, "UpsamplePriming1");
        blurInto(surfaces[5], imageInfos[0].width(), surfaces[0]->makeTemporaryImage(),
                 imageInfos[0].bounds(), true, 0, 1.0f, mUpSampleBlurEffect, "UpsamplePriming2");

        chain.mInitialChainAcquired = true;
        chain.mNeedsPropagation = false; // Avoid duplicate work on swap chains this round
        const uint8_t safeLagId = (chain.mIdx + 1) % 2;
        return surfaces[4 + safeLagId] ? surfaces[4 + safeLagId]->makeTemporaryImage()
                                       : surfaces[0]->makeTemporaryImage();
    }

    // Return the safe alternating read-back frame slot to bypass the current
    // frame's composition wait.
    uint8_t safeLagId = (chain.mIdx + 1) % 2;
    sk_sp<SkImage> readyTex = surfaces[4 + safeLagId]
            ? surfaces[4 + safeLagId]->makeTemporaryImage()
            : surfaces[0]->makeTemporaryImage();

    return readyTex;
}

sk_sp<SkImage> KawaseBlurDualFilterV2::readPipelinedBlur(
        SkiaGpuContext* context, const DisplaySettings& display,
        const LayerSwapChain& chain) const {
    if (!supportsPipelining() || display.skipBlurTracking || chain.mScratchModeOnly ||
        chain.mCurrentIsProtected || context->supportsProtectedContent() ||
        context->getBackend_onlyUseForCriticalWorkarounds() !=
                RenderEngine::SkiaBackend::Graphite ||
        !chain.mInitialChainAcquired || chain.mNeedsPropagation ||
        chain.mCurrentOutputDataspace != display.outputDataspace || mCapture.isCaptureRunning()) {
        return nullptr;
    }
    const auto& texture = chain.mUnprotectedTextures[4 + (chain.mIdx + 1) % 2];
    const auto surface = texture ? texture->getOrCreateSurface(display.outputDataspace) : nullptr;
    return surface ? surface->makeTemporaryImage() : nullptr;
}

void KawaseBlurDualFilterV2::firstFrame(LayerSwapChain* swapChain) {
    if (!swapChain) return;
    swapChain->mBlurSourceHistory.reset();
    swapChain->mBlurBufferHint.reset();
    swapChain->mFinalInputHistory.reset();
    swapChain->mInitialChainAcquired = false;
    swapChain->mClipIntermediates = false;
}

bool KawaseBlurDualFilterV2::swapChains(LayerSwapChain* swapChain) {
    if (!swapChain) return false;
    auto& chain = *swapChain;
    if (!chain.mNeedsPropagation) return false;

    auto previous = std::exchange(chain.mFinalInputHistory, std::nullopt);

    sk_sp<SkSurface> cascadeNodes[kMaxSurfaces];
    const auto& texBlocks =
            chain.mCurrentIsProtected ? chain.mProtectedTextures : chain.mUnprotectedTextures;
    for (int i = 0; i < kMaxSurfaces; i++) {
        if (texBlocks[i]) {
            cascadeNodes[i] = texBlocks[i]->getOrCreateSurface(chain.mCurrentOutputDataspace);
        }
    }

    if (!cascadeNodes[0]) return false;

    uint8_t writeId = 4 + chain.mIdx;
    const bool clipIntermediates = chain.mClipIntermediates && chain.mInitialChainAcquired &&
            !chain.mCurrentIsProtected;

    bool compareFinalInput = false;
    SkISize compareExtent = SkISize::MakeEmpty();
    const uint8_t readId = 4 + (chain.mIdx + 1) % 2;
    const auto inputSize = chain.mCurrentImageInfos[1].dimensions();
    const auto outputSize = chain.mCurrentImageInfos[0].dimensions();
    const bool canShareFinalLag = chain.mBlurBufferHint && mCompareFinalInputEffect &&
            mReduceEqualityEffect && mReuseFinalLagEffect && chain.mInitialChainAcquired &&
            !chain.mCurrentIsProtected && !chain.mScratchModeOnly && !mCapture.isCaptureRunning() &&
            chain.mFilterPasses > 0 && chain.mFilterDepth >= 1.0f && cascadeNodes[writeId];
    SkIRect stamp = canShareFinalLag
            ? getFinalLagSharedEdge(inputSize, outputSize,
                                    cascadeNodes[writeId]->imageInfo().dimensions(), chain.mStep)
            : SkIRect::MakeEmpty();
    if (!stamp.isEmpty() &&
        std::all_of(cascadeNodes, cascadeNodes + kMaxSurfaces, [](const auto& node) {
            if (!node || node->imageInfo().colorType() != kRGBA_8888_SkColorType ||
                node->imageInfo().alphaType() != kPremul_SkAlphaType) {
                return false;
            }
            const SkCanvas* canvas = node->getCanvas();
            return canvas->getLocalToDevice() == SkM44() && canvas->isClipRect() &&
                    canvas->getDeviceClipBounds() == node->imageInfo().bounds();
        })) {
        const auto& write = *cascadeNodes[writeId];
        const auto& input = *cascadeNodes[1];
        const auto contains = [](const SkSurface& surface, SkISize size) {
            return !size.isEmpty() && size.width() <= surface.width() &&
                    size.height() <= surface.height();
        };
        if (contains(input, inputSize) && cascadeNodes[readId]->imageInfo() == write.imageInfo()) {
            // Include the two guard texels written by clipped intermediate passes.
            compareExtent = SkISize::Make(
                    inputSize.width() +
                            std::min(input.width() - inputSize.width(), kIntermediateGuardTexels),
                    inputSize.height() +
                            std::min(input.height() - inputSize.height(), kIntermediateGuardTexels));
            const auto maskSize = nextProofExtent(compareExtent);
            if (contains(write, compareExtent) && contains(*cascadeNodes[2], maskSize) &&
                contains(*cascadeNodes[3], nextProofExtent(maskSize))) {
                chain.mFinalInputHistory = LayerSwapChain::FinalInputHistory{
                        *chain.mBlurBufferHint, inputSize, outputSize, chain.mCurrentOutputDataspace,
                        chain.mStep};
                const auto& current = *chain.mFinalInputHistory;
                if (previous && previous->hint == current.hint &&
                    previous->dataspace == current.dataspace && previous->step == current.step &&
                    previous->inputSize == current.inputSize &&
                    previous->outputSize == current.outputSize) {
                    if (auto prior = rawNearest(*cascadeNodes[1])) {
                        // Composition only reads readId. Keep the old input in the dead slot
                        // until the final draw replaces the entire slot with this frame's lag.
                        drawProofRect(*cascadeNodes[writeId], compareExtent, std::move(prior));
                        compareFinalInput = true;
                    }
                }
            }
        }
    } else {
        stamp = SkIRect::MakeEmpty();
    }

    // Perform the full cascade blur execution asynchronously, completely outside
    // of the critical path.
    for (int i = 0; i < chain.mFilterPasses; i++) {
        if (!cascadeNodes[i] || !cascadeNodes[i + 1]) break;
        blurInto(cascadeNodes[i + 1], chain.mCurrentImageInfos[i + 1].width(),
                 cascadeNodes[i]->makeTemporaryImage(), chain.mCurrentImageInfos[i].bounds(), true,
                 0, 1.0f, mHalfResDownSampleBlurEffect, "HalfResDownsampleAsync",
                 clipIntermediates ? &chain.mCurrentImageInfos[i + 1] : nullptr);
    }

    // If filterPasses == 0 (e.g., during fade-out animations to radius 0), neither loop executes.
    // Ensure the trailing lag buffer is updated with the current frame's unblurred input instead of
    // freezing.
    if (chain.mFilterPasses == 0) {
        if (cascadeNodes[writeId] && cascadeNodes[0]) {
            blurInto(cascadeNodes[writeId], chain.mCurrentImageInfos[0].width(),
                     cascadeNodes[0]->makeTemporaryImage(), chain.mCurrentImageInfos[0].bounds(),
                     true, 0, 1.0f, mUpSampleBlurEffect, "ZeroPassLagPrimeAsync");
        }
    }

    for (int i = chain.mFilterPasses - 1; i >= 0; i--) {
        if (!cascadeNodes[i] || !cascadeNodes[i + 1]) break;

        // Redirect the final upsample step directly to the target trailing lag buffer slot to
        // save an extra GPU copy pass.
        sk_sp<SkSurface> targetSurface = (i == 0) ? cascadeNodes[writeId] : cascadeNodes[i];
        LOG_ALWAYS_FATAL_IF(!targetSurface,
                            "KDV2: Target surface for upsample is null (writeId=%u, idx=%u)!",
                            writeId, chain.mIdx);

        const float alpha = std::min(1.0f, chain.mFilterDepth - i);

        // When redirecting the final upsample pass (i == 0) to the trailing lag buffer (writeId),
        // if alpha < 1.0f, blurInto selects SkBlendMode::kSrcOver. Because writeId contains stale
        // blur data from 2 frames ago, blending over it without clearing causes progressive
        // ghosting. To prevent this, prime writeId with the current frame's unblurred input
        // (cascadeNodes[0]) first!
        if (i == 0 && alpha < 1.0f && cascadeNodes[0]) {
            blurInto(targetSurface, chain.mCurrentImageInfos[0].width(),
                     cascadeNodes[0]->makeTemporaryImage(), chain.mCurrentImageInfos[0].bounds(),
                     true, 0, 1.0f, mUpSampleBlurEffect, "UpsampleLagPrimeAsync");
        }

        const auto source = cascadeNodes[i + 1]->makeTemporaryImage();
        if (i == 0 && !stamp.isEmpty()) {
            const auto reuse = compareFinalInput
                    ? compareFinalInputs(cascadeNodes, *targetSurface, compareExtent,
                                         *cascadeNodes[readId])
                    : FinalReuseShaders{};
            if (shareFinalLag(*targetSurface, *cascadeNodes[0], source, chain.mCurrentImageInfos[1],
                              chain.mCurrentImageInfos[0], chain.mStep, stamp, reuse)) {
                continue;
            }
        }
        blurInto(targetSurface, chain.mCurrentImageInfos[i].width(), source,
                 chain.mCurrentImageInfos[i + 1].bounds(), true, chain.mStep, alpha,
                 mUpSampleBlurEffect, "UpsampleAsync",
                 clipIntermediates && i > 0 ? &chain.mCurrentImageInfos[i] : nullptr);
    }

    chain.mIdx = (chain.mIdx + 1) % 2;
    chain.mNeedsPropagation = false;
    return true;
}

bool KawaseBlurDualFilterV2::areBuffersPreallocated(const SkiaGpuContext* context,
                                                    ui::Size displaySize,
                                                    LayerSwapChain* chain) const {
    if (chain == nullptr) return false;
    const bool isProtected = context->supportsProtectedContent();

    // Lie about buffers be preallocated if on the unprotected context in GaneshGL, so that callers
    // don't need to be aware of this nuance of not being supported.
    if (!isProtected &&
        context->getBackend_onlyUseForCriticalWorkarounds() == RenderEngine::SkiaBackend::Ganesh) {
        return true;
    }

    const auto& preallocatedTextures =
            isProtected ? chain->mProtectedTextures : chain->mUnprotectedTextures;
    if (preallocatedTextures[0] == nullptr) {
        return false;
    }

    const ui::Size preallocatedDisplaySize =
            isProtected ? chain->mProtectedDisplaySize : chain->mUnprotectedDisplaySize;
    return displaySize.width <= preallocatedDisplaySize.width &&
            displaySize.height <= preallocatedDisplaySize.height;
}

std::vector<std::shared_ptr<AutoBackendTexture::LocalRef>> KawaseBlurDualFilterV2::allocateBuffers(
        SkiaGpuContext* context, ui::Size size, bool isProtected) {
    std::vector<std::shared_ptr<AutoBackendTexture::LocalRef>> textures;
    if (!isProtected &&
        context->getBackend_onlyUseForCriticalWorkarounds() == RenderEngine::SkiaBackend::Ganesh) {
        return textures;
    }

    const uint64_t usageFlags = isProtected ? kProtectedUsageFlags : kUnprotectedUsageFlags;
    const int32_t side = std::max(size.width, size.height);

    const PixelFormat format = PIXEL_FORMAT_RGBA_8888;

    textures.reserve(kMaxSurfaces);
    size_t totalBytes = 0;
    for (int i = 0; i < kMaxSurfaces; i++) {
        const int newW = std::max(1, static_cast<int>(static_cast<float>(side) / kScales[i]));
        const int newH = std::max(1, static_cast<int>(static_cast<float>(side) / kScales[i]));

        sp<GraphicBuffer> buffer = sp<GraphicBuffer>::make(newW, newH, format, 1, usageFlags,
                                                           "KawaseBlurDualFilterV2");
        if (buffer == nullptr || buffer->initCheck() != OK) {
            ALOGE("Failed to allocate GraphicBuffer for blur pass %d!", i);
            return {};
        }
        std::unique_ptr<SkiaBackendTexture> backendTexture =
                context->makeBackendTexture(buffer->toAHardwareBuffer(), true);
        if (backendTexture == nullptr) {
            ALOGE("Failed to create backend texture for blur pass %d!", i);
            return {};
        }
        auto localRef = std::make_shared<AutoBackendTexture::LocalRef>(std::move(backendTexture),
                                                                       mTextureCleanupMgr);
        textures.push_back(std::move(localRef));
        totalBytes += newW * newH * bytesPerPixel(format);
    }
    ALOGD("Lazily (re)allocated %zu bytes of %s memory for intermediate blur surfaces (%dx%d "
          "display)",
          totalBytes, isProtected ? "protected" : "unprotected", size.width, size.height);
    return textures;
}

void KawaseBlurDualFilterV2::executeCascadeBlur(sk_sp<SkSurface> surfaces[],
                                                const SkImageInfo imageInfos[],
                                                const int filterPasses, const float filterDepth,
                                                const float step,
                                                const bool usesPreallocatedTextures) const {
    for (int i = 0; i < filterPasses; i++) {
        if (!surfaces[i + 1]) break;
        blurInto(surfaces[i + 1], imageInfos[i + 1].width(), surfaces[i]->makeTemporaryImage(),
                 imageInfos[i].bounds(), usesPreallocatedTextures, 0, 1.0f,
                 mHalfResDownSampleBlurEffect, "HalfResDownsample");
    }
    for (int i = filterPasses - 1; i >= 0; i--) {
        if (!surfaces[i] || !surfaces[i + 1]) break;
        blurInto(surfaces[i], imageInfos[i].width(), surfaces[i + 1]->makeTemporaryImage(),
                 imageInfos[i + 1].bounds(), usesPreallocatedTextures, step,
                 std::min(1.0f, filterDepth - i), mUpSampleBlurEffect, "Upsample");
    }
}

} // namespace skia
} // namespace renderengine
} // namespace android
