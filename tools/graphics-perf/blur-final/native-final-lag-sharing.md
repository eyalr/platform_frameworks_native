# Android Graphite Vulkan final lag sharing

This change builds on frameworks/native `c3bdee8c4ef1413754a8c08f8156e87b78113c0c`. Warm asynchronous Kawase V2 can shade one saturated edge row or column into cascade node 0 and sample that strip with nearest filtering when filling the final lag buffer. The remainder of the lag buffer uses the existing eight-tap upsample. Two disjoint clipped draws cover the physical lag backing.

The candidate is opt-in through `debug.renderengine.kawase2_final_lag_sharing`, read when RenderEngine constructs the blur filter. On a device built with the candidate, set the property to `true` and restart RenderEngine or SurfaceFlinger for a measurement. Set it to `false` and restart to obtain the same branch's reference. The `KawaseBlur_ShareFinalLagEdge` trace slice identifies attempted sharing draws.

Only warm frames in the existing asynchronous unprotected Graphite path are eligible. The final pass must be opaque, use a positive finite step, have matching RGBA8 lag and scratch surfaces, and have enough right or bottom padding. The selected axis must cover at least half the lag backing and save at least 256 eight-tap fragments after accounting for the seed. Priming, zero-pass updates, fractional-alpha lag blending, capture and protected frames use the original path.

A logical rectangle within the quarter-resolution backing that covers greater than half of it bypasses both per-pass optimizations. The guarded logical coverage fraction cannot drop below that at a subsequent level because both backing dimensions round down and the guard covers rounding of the logical dimensions. Neither padded axis has enough coverage for final-pass sharing in that case. An oversized logical rectangle keeps the per-level clipping checks because rounding can make it fit a later level.

## Geometry and ordering

The last upsample uses the same inverse scale on both axes, derived from the logical widths. A pixel's center is `i + 0.5`. Every tap's signed offset is bounded in magnitude by the step. The first eligible coordinate is the ceiling of `(sourceExtent + 0.5) * scale + step - 0.5`, bounded below by the logical output extent. The roughly one-source-texel margin beyond the upper clamp covers ordinary float rounding. Each tap's clamped coordinate on the sharing axis is identical across the seed and entire tail. The coordinates along the other axis and the accumulation order are unchanged.

The previous cascade has already consumed node 0 before the opaque last pass, which samples node 1. Graphite uses the originating Recorder's image dependencies to flush reads of node 0 ahead of a later write, and flush the seed write ahead of the lag fill. The temporary seed image stays within the final-pass call. The seed and lag share a color type, alpha type and color space. The nearest raw shader reads the stored RGBA8 seed without a second color-space conversion.

The lag target starts with a full clear, which Graphite records as a render-pass clear operation on a full unclipped target. Covering the two rectangles with independent shaders keeps implicit-LOD texture sampling out of a divergent branch at the seam. Skia's `SkRuntimeEffect` API on this branch offers child shader sampling but no Vulkan subgroup operations. The native edge-sharing candidate uses the existing Skia Graphite Vulkan backend. It has no Vulkan extension requirement or additional texture allocation.

## Verification

- The host check extracts the actual C++ geometry helpers and builds them with undefined-behavior sanitization. It checks 250,000 generated shapes, including 169,043 eligible cases, plus fixed, invalid and integer-limit cases. It checks both tap-clamp axes with fused and unfused float arithmetic and verifies the dense-frame reject against each guarded level.
- `SkiaRenderEngineBlurTest.FinalLagSharingRequiresSaturatedPaddingAndEnoughReuse` checks bounds, size, and radius rejection.
- `SkiaRenderEngineBlurTest.SharedFinalLagMatchesEveryBackingPixel` forces the native baseline and candidate on actual Kawase AHardwareBuffers, asserts that eligible inputs execute sharing and the square selects fallback, and compares every backing pixel via Graphite readback. It covers both axes, odd logical dimensions, a one-texel input dimension, sRGB and Display P3, and poisoned source/scratch padding and lag. The test does not require the debug property. The prior async intermediate-clipping regression test explicitly disables final lag sharing.
- `SkiaRenderEngineBlurTest.SharedFinalLagMatchesClippedPipelineAcrossFrames` runs both variants through the threaded render path using independent display keys and intermediate clipping on both. It compares the screen output and the complete latest lag buffer on each frame and verifies priming, rotation, eligibility and fractional-alpha fallback at radius 12. Repeating the final input exposes its lag result to the compositor.
- The Android tests require a built Android 17 QPR2 RenderEngine with Graphite Vulkan. No device run or native Android build was available in the workspace. Actual render-pass traffic, shader compilation behavior, GPU execution time and energy require hardware checks. Keep the property off by default.

```sh
python3 tools/graphics-perf/blur-final/check-final-lag-edge.py \
    /path/to/frameworks/native/libs/renderengine/skia/filters/KawaseBlurDualFilterV2.cpp
atest librenderengine_test -- --test-arg \
    'com.android.tradefed.testtype.GTest:native-test-flag:--gtest_filter=*SkiaRenderEngineBlurTest.*FinalLag*:*SkiaRenderEngineBlurTest.ClippedPipeline*'
```
