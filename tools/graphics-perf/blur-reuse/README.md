# Reuse unchanged Kawase V2 lag on Android

**Version note.** The opt-in instructions below describe the original experiment. On the [new Android 17 branches](../composition-results.md), exact solid-background reuse is enabled by default. Set `debug.renderengine.kawase2_reuse_unchanged=false` to disable it. Buffered backgrounds are excluded on the clean branch.

This experiment builds on frameworks/native commit `84fba935d40c7eb7e26d3347151ba8e4c0825ea3`. RenderEngine reads the opt-in property `debug.renderengine.kawase2_reuse_unchanged` when constructing the filter. `KawaseBlur_ReuseUnchangedLag` marks hits in the RenderEngine trace.

A hit skips the quarter-resolution input pass, the asynchronous cascade, the lag write, the corresponding GPU submission and lag-slot rotation. Composition still clears the destination, draws the lower layers, applies the blur using the latest read slot, and draws the current foreground. The current unblurred input remains available for small-radius crossfade. The path allocates no additional GPU textures.

The candidate covers unprotected Graphite output on the asynchronous Kawase V2 pipeline with one background blur on a named display. A source key requires at most four deterministic solid layers. It compares the ordered layer geometry, transforms, alpha, colors, blend and visibility state. It also includes the display projection, input image layout, blur rectangle and radius, scene white point and display dimming inputs. Buffers, OOPR, lower shadows or outlines, lower linear runtime effects, capture, throttling, blur regions and secondary blurs use the regular path. General layer equality cannot prove that a buffer's pixels are unchanged across frames. The key retains no client-buffer or acquire-fence references.

The prime cannot establish reusable history. It copies a clamped image into both slots, whereas the warm asynchronous path writes the final upsample directly. The implementation records a source key after successful main and warm async submissions. A hit keeps the read slot fixed in RenderEngine's serialized Graphite work and advances the proof to the just-drawn frame. On a change, the regular draw reads the existing slot and submits the new lag for the next draw. Missed or unsupported draws break continuity. Session and texture resets clear the proof.

## Host checks

Set `ANDROID_NATIVE` to the patched frameworks/native checkout. Run the following in the lab checkout.

```sh
g++ -std=c++20 -Wall -Wextra -Werror -O2 -fsanitize=undefined \
    -fno-sanitize-recover=all -I "$ANDROID_NATIVE/libs/renderengine/skia/filters" \
    tools/graphics-perf/blur-reuse/history-test.cpp -o /tmp/kawase-source-history-test
/tmp/kawase-source-history-test

taskset -c 2,3 python3 tools/graphics-perf/blur-reuse/kawase-reuse-gles.py \
    --stamp-harness tools/graphics-perf/blur-final/kawase-final-stamp.py \
    --pairs 48 --raw kawase-reuse-raw.csv
```

The C++ check exercises the actual history template. The GLES model compares upstream full writes, the branch's clipping and final-lag sharing, and the branch plus unchanged reuse. It checks the composed output and complete selected lag before propagation, then checks the complete latest lag after propagation. It covers foreground motion, changing solids, geometry and radius changes, fractional blending, crossfade, reseed and ineligibility. Negative controls ignore a source change and incorrectly treat the prime as warm history.

Mesa 25.0.7 llvmpipe and LLVM 19.1.7, pinned to two CPUs with two rendering threads. The history check passed 18 transitions and 4 frame-order cases with UBSan. The GLES replay compared 1,755,728,128 RGBA8 byte pairs across 96 frames and 42 hits without differences. The stale-source and prime-reuse controls differed in 30,000 and 21,900 RGBA8 channels, respectively.

| Workload | Median branch process CPU per frame | Median reuse process CPU per frame | Median paired CPU reduction |
|---|---:|---:|---:|
| Portrait, stable lower content, radius 60 | 121.83 ms | 88.25 ms | 30.27% |
| Sparse region, stable lower content, radius 12 | 61.14 ms | 37.79 ms | 37.80% |
| Portrait, lower content changes every frame, radius 60 | 112.16 ms | 111.76 ms | −0.32% |

Each workload runs 48 timed groups, one sample per variant per group, with all six execution orders occurring equally often. Timing includes current background, blur and foreground draws, any lag work, and completion through `glFinish`. Percentage reductions use the median of within-group ratios. These numbers describe the CPU software renderer and GLES model. Android RenderEngine CPU overhead, physical GPU timing and battery energy require hardware measurements.

## Android check

The native test compares threaded Graphite output with and without unchanged reuse, with final-lag sharing enabled and disabled. It checks every screen output, checks complete lag contents on hits, and verifies that foreground pixels still change while the slot index stays fixed.

```sh
atest librenderengine_test -- --test-arg \
    'com.android.tradefed.testtype.GTest:native-test-flag:--gtest_filter=*SkiaRenderEngineBlurTest.UnchangedWarmLagMatchesTheReferenceAcrossInvalidations'
```

The patch was checked against the exact base files. An Android build and device were unavailable for the native test and hardware measurements.
