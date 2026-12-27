# Android 17 composition and blur defaults

**Start with [perf/android17-composition](https://github.com/eyalr/platform_frameworks_native/commit/cd0063e4abc13e530574101d0ecfbad962fe5f98).** This branch contains [intermediate clipping](https://github.com/eyalr/platform_frameworks_native/commit/c3bdee8c4ef1413754a8c08f8156e87b78113c0c) and six changes on [Android 17 QPR2](https://github.com/aosp-mirror-neo/platform_frameworks_native/commit/593e3052380a5890d9c5fcefcda1e7275f6a2c01). The changes run automatically on eligible inputs. They require no app declarations, UID list or debug settings. The branch excludes the app-buffer protocol, partial writes, final-pass sharing and refresh-rate experiments. It is a review candidate pending Android device testing.

[perf/android17-graphics-defaults](https://github.com/eyalr/platform_frameworks_native/commit/e4187f1ee7103dbe7691c53511cdfda3bd82a31a) applies the same changes to the [previous combined branch](https://github.com/eyalr/platform_frameworks_native/commit/2acac760981cf23653e95e2e9eba984a19112b12). In this build, buffer-backed reuse still requires explicit opt-in and permission checks. The partial damage and final-pass sharing switches remain off by default. The separate [perf/android17-rendering-hint](https://github.com/eyalr/platform_frameworks_native/commit/f65a4848e0d144ae9e3b6659990b76af8448b9f4) adds one power policy change to the clean build. Test that change independently.

## Which work disappears

- **Ordinary client composition.** Replacing a cache entry reuses the existing vector and layer storage. Inserting an entry builds it directly in the cache. Input textures and fences are released after copying. Cache size, eviction order and hit criteria are unchanged. A failed draw now removes its provisional entry before returning the error. Previously an identical retry could skip drawing and display stale data.
- **Plain layers.** Layers without shadows, box shadows or borders skip the canvas save, parent crop and geometry work used exclusively for those effects. Content still follows its usual clipping rules.
- **Inactive blur.** A zero-radius region contributes no blur to the draw loop. It no longer triggers a full-resolution offscreen copy or forces lower layers into client composition. The selector also respects the output's blur suppression. Positive regions, independent backdrop shaders, security rules and blur quotas remain in force. A later backdrop effect retains an immutable snapshot while writing the destination, which can add a copy in multi-effect scenes. Existing forced layer state can persist until a geometry update. Hardware Composer still chooses the final strategy.
- **Unchanged solid backgrounds.** On an already active asynchronous Graphite Kawase V2 pipeline, at most four simple solid layers may provide the input to one background blur. A matching consecutive frame reuses the last successful warm result. The foreground is redrawn and the asynchronous blur submission and lag rotation are skipped. The first prime cannot qualify. Changes to inputs, transforms, display state, radius or session cause re-evaluation. The clean version rejects every buffered background. Set `debug.renderengine.kawase2_reuse_unchanged=false` before RenderEngine starts to disable the path for an A/B comparison.

## Measurements

All times below are host measurements. The models cover different portions of a frame. Their percentages cannot be added. No Android platform build, adb device, hardware GPU or power rails were available. Changes in energy, battery life, missed deadlines, physical GPU time and actual device pixels remain unmeasured.

### Composition request cache

The [cache benchmark](composition/cache/README.md) compiles the real cache source with Android service stand-ins and checked-out RenderEngine types. Three target slots cycle through requests. The resident replacement scenario changes the first layer's frame number. The rotation scenario cycles through four targets and evicts the oldest. The table gives median paired CPU savings for the clean build, 21 rounds on CPU 2. Allocation counts are per resident replacement after warmup.

| Layers | CPU saved vs QPR2 | CPU saved vs previous | Rotation CPU saved vs QPR2 | Allocations before → after |
| --- | ---: | ---: | ---: | ---: |
| 3 simple | 64.2% | 66.3% | 56.0% | 1 → 0 |
| 12 mixed | 74.1% | 74.8% | 59.7% | 18 → 0 |
| 32 mixed | 72.9% | 74.6% | 56.6% | 45 → 0 |

A 12-layer replacement took a median 325 ns in the clean host test, down from 1,287 ns on QPR2. The percentages use paired ratios. The absolute effect on a full frame is small. A separate 15-round run of the combined version on CPU 5 saved 66.1–73.4% against its parent on replacement. Lookup-only results varied in both directions. A 4.2% slower 12-layer clean hit versus QPR2 shrank to 0.5% on a dedicated 21-round repeat. The earlier 13.9% increase on 12-layer lookup misses in a pilot with allocation instrumentation did not repeat with uninstrumented timing. The lookup and equality methods had identical relocatable instructions within each parent/candidate pair. We count no lookup speedup.

### Solid backgrounds and inactive effects

The [GLES replay](blur-reuse/kawase-reuse-gles.py) uses Mesa 25.0.7 llvmpipe on x86-64, two workers pinned to CPUs 1 and 2. Final-pass sharing is disabled, so the prior default pipeline clips intermediates only. The timer covers background, blur, foreground and completion through glFinish. Each workload has 192 paired groups, 96 per resource allocation order, balanced across all six execution orders. Brackets are 95% block-bootstrap intervals versus the prior default.

| Scene | Process CPU saved vs QPR2 | Process CPU saved vs previous | Wall time saved vs previous |
| --- | ---: | ---: | ---: |
| Stable portrait, radius 60 | 43.20% | 36.59% [36.14, 37.07] | 37.30% |
| Stable inset, radius 12 | 44.40% | 36.21% [34.79, 36.90] | 36.88% |
| New solid colors every frame | 9.45% | 0.87% [−0.49, 2.73] | 1.30% |

The changing control performs exactly the same modeled blur writes on both optimized pipelines. The reduction against QPR2 in this row comes from the earlier clipping work. The stable replays deliberately hold the background fixed and do not estimate hit frequency in ordinary apps.

The [solid-key benchmark](composition/solid/README.md) measures the cost omitted by the replay. It compiles the clean key builder and history with host types. In 21 paired rounds of 600,000 frames per sample on an AMD EPYC 9V74, the median added thread CPU was 221 ns for a held three-solid backdrop, 229 ns for a changing one, 4.8 ns for a first-layer buffer and 145 ns for a buffer reached after two solids. These are differences against a minimal dispatch control, without drawing or GPU submission. UBSan checks passed for 20 changes to key fields, 23 fallback cases, foreground exclusion and frame history.

A separate [inactive-region GLES model](composition/render/zero-radius-gles.py) removed a single 4,021,248-pixel blit at 1344 × 2992. Its small synthetic scene used 79.96% less process CPU in portrait and 79.91% less in landscape across 48 pairs. The no-blur control used 0.01% more. These percentages are specific to a scene dominated by that copy. The 32-layer selector fixture went from 25 forced client layers to zero with an isolated inactive request, and from 25 to 21 with a real request below it.

The [Cairo proxy](composition/render/outset-cairo.cpp) used 22.23% less CPU on 64 plain layers and 14.44% less when eight layers needed outset effects. The all-effects control changed by 0.56%. This measures a simplified canvas operation sequence. Skia performance on an Android GPU requires a separate trace.

## Correctness

| Host check | Observations |
| --- | --- |
| Solid replay | 96 frames, 42 hits, 1,755,728,128 exact RGBA8 byte pairs across display, selected lag and newly ready lag. Both allocation runs passed. Both deliberate stale-source and premature-prime faults were detected. |
| Inactive regions | 27 GLES fixtures, 290,825,892 exact byte pairs, including mixed radii and overlapping backdrop consumers. |
| Plain layers | Three Cairo fixtures, 147,456 exact byte pairs. |
| Cache and composition | Three cache GoogleTests on the host. Sixteen selector scenarios. The failed draw reproduced a false hit before the fix and retried successfully afterward. |
| Decision logic | UBSan passed 331,776 render predicate comparisons, 27 property configurations, 18 history transitions, four frame-order cases and the extracted composition checks. |
| Existing options | 192 buffer frames, 950 incremental frames, 12,003 projection checks, and existing ownership and key checks passed. All seven intentionally incorrect buffer controls were detected. |
| Software Vulkan | 52 stamp, 52 quad and 9 damage checks passed on SwiftShader. Both stale and padding faults were detected. The isolated unchanged case submitted no final-pass work. |

The clean and combined production series were reapplied to their original source snapshots and the resulting Git trees matched. These host checks do not execute the full Android compositor. The native platform tests still need an Android build.

## Why the power change stays separate

The previous policy can keep requesting expensive rendering while a stream of simple client draws continues after a blur or color conversion. The separate policy releases the request after a successful cheap draw once the display-update idle interval has elapsed, normally 80 ms. It uses the existing submission timestamp. No new wakeup timer is scheduled. Failures extend a live hold and cache hits or device composition still release it immediately.

The model uses the extracted output logic and simulates per-display aggregation. With one expensive draw followed by 120 cheap draws, the number of frame ends with the hint asserted fell from 121 to 5 at 60 Hz and to 10 at 120 Hz. Alternating expensive/cheap and repeating one expensive plus three cheap draws both kept a single mode transition. An initial three-draw policy made 60 transitions in the second workload and was discarded.

**Remaining tradeoff.** With one expensive draw followed by 12 cheap draws in each cycle, the 80 ms version produced 20 mode changes over 130 frames versus one previously. A requested mode does not establish the actual clocks, deadline impact or energy cost. Keep this commit separate until the power and scheduling tradeoff is measured on device.

## Device checks

Build the pinned QPR2, previous, clean and power-hint revisions with identical settings. Run `atest libcompositionengine_test librenderengine_test`. Confirm the Graphite tests actually execute with `kawase2_off_critical_path` enabled. Check multi-effect clipping, failed draws, changing solid inputs and normal buffered apps. Compare real panel motion, plain UI, continuous video, color conversion followed by simple animation, and periodic expensive effects. Alternate build order with fixed brightness, refresh policy and thermal conditions.

Use the [Perfetto kit](device/README.md) to inspect completed frames, CPU, GPU stages, cache outcomes, reuse and expensive rendering hint spans. Incomplete spans and missing traces are distinct from measured zero. Compare energy per completed interaction with verified power rails or an external meter. Capture SQL and adb orchestration were tested with fixtures.

## Reproducing the host checks

Run from `tools/graphics-perf` in a writable validation checkout on Linux. Set `UPSTREAM_SOURCE`, `FORK_SOURCE`, `CANDIDATE_SOURCE`, `CLEAN` and `HINT` to absolute paths to the five frameworks/native trees linked above, respectively QPR2, the previous combined build, the updated combined build, the clean build and the power variant. The commands use GCC 14, Python 3, Mesa EGL/GLES, Cairo and util-linux. Adjust CPU IDs for the available machine.

```sh
export UPSTREAM_SOURCE FORK_SOURCE CANDIDATE_SOURCE CLEAN HINT
export BENCH_BUILD_ROOT="$(mktemp -d)"
(
    cd composition/cache
    ./build.sh upstream
    ./build.sh fork
    ./build.sh candidate
    python3 run.py --cpu 5 --repetitions 15 --output combined.csv
    FORK_SOURCE="$UPSTREAM_SOURCE" CANDIDATE_SOURCE="$CLEAN" ./build.sh candidate
    python3 run.py --cpu 2 --repetitions 21 --output clean.csv
    python3 run.py --cpu 2 --repetitions 21 --controls-only --output controls.csv
)
ce=services/surfaceflinger/CompositionEngine
python3 composition/bench/extract.py "$UPSTREAM_SOURCE/$ce/src/Output.cpp" "$CLEAN/$ce/src/Output.cpp"
python3 composition/bench/extract-power.py "$CLEAN/$ce" "$HINT/$ce"
for name in selector power
do
    g++ -std=c++23 -O2 -Wall -Wextra -Werror -pedantic -fsanitize=undefined -fno-sanitize-recover=all "composition/bench/$name.cpp" -o "$BENCH_BUILD_ROOT/$name"
    "$BENCH_BUILD_ROOT/$name"
done
python3 composition/solid/run.py "$CLEAN" --cpu 5 --pairs 21 --frames 600000 --raw solid-key-overhead.csv
python3 composition/render/check-decisions.py "$CANDIDATE_SOURCE/libs/renderengine/skia/SkiaRenderEngine.cpp"
taskset -c 6,7 env LP_NUM_THREADS=2 python3 composition/render/zero-radius-gles.py --gles-model blur-pixels/kawase-v2-gles-host.py --pairs 48 --raw zero.csv
g++ -std=c++20 -O2 composition/render/outset-cairo.cpp -l:libcairo.so.2 -o "$BENCH_BUILD_ROOT/outset"
taskset -c 6 "$BENCH_BUILD_ROOT/outset" >outset.csv
taskset -c 1,2 env LP_NUM_THREADS=2 python3 blur-reuse/kawase-reuse-gles.py --stamp-harness blur-final/kawase-final-stamp.py --no-sharing --pairs 96 --raw forward.csv
taskset -c 1,2 env LP_NUM_THREADS=2 python3 blur-reuse/kawase-reuse-gles.py --stamp-harness blur-final/kawase-final-stamp.py --no-sharing --pairs 96 --reverse-allocation --raw reverse.csv
python3 blur-incremental/summarize.py --bootstrap 10000 forward.csv reverse.csv
python3 device/test_smoke.py
```

The second candidate build uses QPR2 headers because the clean branch omits the earlier buffer provenance fields. The decision checker needs the updated combined build to exercise all three switches. Set `GTEST_SOURCE` as described in the [cache instructions](composition/cache/README.md) to run the host cache tests too. The [Vulkan replay instructions](vulkan-replay/README.md) cover the standalone shader controls.
