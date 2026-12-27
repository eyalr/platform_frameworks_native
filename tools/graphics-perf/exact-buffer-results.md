# Automatic blur reuse for app and wallpaper buffers

[perf/android17-exact-buffer-blur](https://github.com/eyalr/platform_frameworks_native/commit/f31edab402cbdc0b41e804d1884850704c87024b) runs by default on eligible inputs. It builds on [perf/android17-composition](https://github.com/eyalr/platform_frameworks_native/commit/cd0063e4abc13e530574101d0ecfbad962fe5f98) and [Android 17 QPR2](https://github.com/aosp-mirror-neo/platform_frameworks_native/commit/593e3052380a5890d9c5fcefcda1e7275f6a2c01). It requires no app changes, sender declarations, UID lists, changes to BLAST or new transaction fields. The host checks passed. Android builds, device pixels, physical GPU time, deadlines and energy still need device validation.

## How reuse works

A held texture can change even when its buffer ID, frame metadata and acquire fence are unchanged. The [earlier opt-in experiment](buffer-results.md) relied on cooperating producers to avoid submitting an entire blur. This branch keeps normal submission and lag rotation for buffers and reuses the result of the final eight-tap upsample where the GPU can establish equality.

1. RenderEngine draws the current scene and displays the ready blur on schedule. Buffer and fence identities only help decide whether a comparison is likely to pay off. The algorithm uses no producer damage claim.
2. Before the async cascade overwrites its one-eighth-resolution surface, copy that surface's previous final input into the inactive lag slot. This uses existing memory.
3. Run the current cascade. Compare the old and new RGBA8 inputs using raw nearest samples over the logical extent and up to two guard texels per backed axis. Reduce exact equality over successive 4 × 4 groups using two idle surfaces. Partial groups clamp to the last valid texel. There is no hash, tolerance or CPU readback.
4. If the input, dimensions, output dataspace and filter step match, sample the prior completed lag for the interior. A mismatch executes the original upsample shader. Both paths update the normal write slot.
5. At the clamped edge, compute one ordinary row or column and copy it across the repeated region. This saves work on misses and on new or rotating buffers. The implementation retains no client texture or fence for its history and adds no persistent GPU surfaces.

The path requires unprotected pipelined Graphite Kawase V2, a single unthrottled background blur, one to four participating buffered layers, suitable RGBA8 surfaces and an opaque final pass. The clamped region must cover at least half of the backing and save at least 256 fragments after its seed strip. Dense geometry, protected and explicitly front-buffer inputs, fractional final blends, capture and unsupported layouts fall back. The first prime cannot establish reusable history. Gaps, session changes, scratch draws, failed submissions and dropped work invalidate the comparison. A shared texture without a front-buffer flag still goes through the pixel check. Whole-frame cache hits that bypass RenderEngine are outside this change.

## Scene measurements

The [GLES replay](blur-exact/README.md) renders 1081 × 2401 app and wallpaper fixtures with foreground motion, on Mesa 25.0.7 llvmpipe using two workers on CPUs 1 and 2. Each workload has 96 paired groups across two allocation orders. Each block balances all 24 orders of four variants. Timing includes composition, the blur pipeline, foreground and completion. Positive numbers are median paired reductions. Brackets show 95% block-bootstrap intervals for process CPU against the prior branch. With only four complete blocks, these intervals are descriptive.

| Workload | CPU vs QPR2 | CPU vs composition | Wall vs composition | Comparisons attempted |
| --- | ---: | ---: | ---: | ---: |
| Held app, radius 60 | 14.98% | 8.73% [8.55, 8.99] | 7.94% | 96 |
| Held wallpaper crop, radius 28 | 25.76% | 14.60% [14.08, 14.84] | 13.35% | 96 |
| Mixed navigation | 14.87% | 7.56% [6.93, 9.05] | 6.92% | 60 |
| Rotating buffers | 10.19% | 5.03% [4.19, 5.39] | 4.90% | 0 |
| Same texture rewritten every frame | 10.09% | 4.73% [3.67, 5.37] | 3.59% | 96 |
| Held solid control | 50.92% | −0.49% [−4.03, 2.08] | −0.49% | 0 |

Rotating buffers benefit from edge sharing. The solid control issues identical modeled blur work on the composition and candidate builds. Its savings against QPR2 come from the earlier solid shortcut. These workloads do not estimate how often real apps qualify.

**Costs.** A pilot with the full-surface selector increased process CPU on same-texture rewrites by 3.8% versus composition. Limiting comparisons to profitable padded shapes and sharing the edge eliminated that slowdown in the tested scenes. The Python GLES submitter still used 30.54% more CPU on the held app and 35.03% more on hidden writes. The measurement includes Python and driver calls. Total process CPU includes that thread and the rendering workers and fell on all five buffered scenes.

The fourth arm uses edge sharing alone. Relative to that arm, enabling the pixel check saved 4.15% on the held app and 2.28% on the held wallpaper. Rewriting the same texture every frame cost 1.26% more than edge sharing alone, with an interval spanning zero. The isolated Vulkan comparison shows a clearer miss cost.

## Isolated Vulkan measurements

The [SwiftShader replay](vulkan-replay/README-exact.md) starts at the one-eighth-resolution input. QPR2 and the composition branch share the same ordinary final pass. Timing includes the prior input copy, comparison, reduction, edge sharing and final selector. It excludes earlier stages. Each timed case uses 48 paired groups. SwiftShader runs on the CPU. Its Vulkan timestamps measure software execution.

| Final pass | CPU saved vs ordinary | Software timestamp reduction | CPU saved vs edge sharing alone |
| --- | ---: | ---: | ---: |
| Held app | 72.86% | 73.82% | 50.54% |
| Held wallpaper crop | 79.65% | 81.18% | 48.27% |
| Rewritten app, same identity | 38.36% | 38.96% | −12.57% |

Recording native Vulkan commands took a median 1.883 µs for the held app versus 0.531 µs for the ordinary pass. The wallpaper crop took 1.663 µs versus 0.511 µs. The dense changed fallback took 0.370 µs on both. This separate run used 6,000 recording samples per arm without submission. Android Graphite recording cost requires a native trace.

## Verification

- The scene replay checked 260 frames across five extents. All 5,144,678,112 RGBA8 byte pairs matched across four arms, including displayed output, full lag backings and slot checks. It observed 71 equal and 24 unequal GPU comparisons, plus 10 existing solid hits. Forcing a false match corrupted 18,009 lag bytes and was detected.
- SwiftShader matched 17 main and four small cases. The main matrix checked 42,954,840 byte pairs. Deliberate false matches corrupted 491,396 bytes for a full mutation, 1,178 for a right-edge edit and 1,460 for a bottom-edge edit. The existing 52 edge, 52 quad and nine damage cases also passed.
- Both Skia 144.1 raster and EGL/Ganesh on llvmpipe executed the production SkSL. Each passed 25 comparisons and two controls using a deliberately incorrect prior image. The native hint, solid key, frame history and edge arithmetic checks also passed.

## Reproduction and remaining device work

See the linked GLES and Vulkan instructions for timings. Set `ANDROID_NATIVE` to an absolute path to the new frameworks/native checkout and run these commands from `tools/graphics-perf` on the validation branch. The shader checks use NumPy and skia-python 144.1. The EGL check also uses Mesa EGL and GLES.

```sh
src="$ANDROID_NATIVE/libs/renderengine/skia"
filter="$src/filters/KawaseBlurDualFilterV2.cpp"
python3 blur-exact/check-hints.py "$src"
python3 blur-exact/check-runtime-effects.py "$filter"
python3 blur-exact/check-runtime-effects.py "$filter" --egl-harness blur-pixels/kawase-v2-gles-host.py
python3 composition/solid/run.py "$ANDROID_NATIVE"
python3 device/test_smoke.py
```

Build matched QPR2, composition and candidate userdebug images. Run `atest librenderengine_test libcompositionengine_test` and confirm `BufferLagProofChecksPixelsEvenWhenBufferAndFenceRepeat` runs with Graphite and `kawase2_off_critical_path` enabled. For a same-build control, set `debug.renderengine.kawase2_exact_buffer_reuse=false` before RenderEngine starts.

Use the [device capture kit](device/README.md) to compare deadlines, CPU, physical GPU intervals and energy per interaction at fixed brightness, thermal state and refresh policy. `KawaseBlur_CompareFinalInput` measures attempts only. The GPU chooses the result. Verify power-rail units and coverage independently or use an external meter. The capture and analysis tests here used fixtures.
