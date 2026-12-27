# Android 17 QPR2 graphics and battery experiments

The [combined build candidate](https://github.com/eyalr/platform_frameworks_native/commit/d68ddee9a967d78f814782004d08db6e124f4354) merges the RenderEngine and SurfaceFlinger branches for device testing. Host replays found exact RGBA8 matches and less CPU work in the intended blur workloads. The refresh change can choose 60 Hz instead of 120 Hz when the only activity is sustained small damage. Its energy impact depends on how often a device encounters that case and how the panel and compositor respond.

**Measurement boundary.** This environment had no connected phone, hardware GPU, Android platform build tree or power monitor. The Android native tests were added but could not be built or run here. The CPU replays and policy simulations below cannot establish phone GPU time, display energy, jank, battery life or full Android pixel equivalence.

## Revision audit

At the initial check the fork and mirror shared the same main head, 4f463a6b1de9. The fork already contained separate clean-damage and blur heads. Final-pass sharing included intermediate clipping. Neither series had been merged into the shared [Android 17 QPR2 control](https://github.com/aosp-mirror-neo/platform_frameworks_native/commit/593e3052380a5890d9c5fcefcda1e7275f6a2c01). The experiment uses that newer release base, preserving the earlier heads and both default and release branches. No upstream pull request was opened.

| Series | Earlier control | New commits in order |
| --- | --- | --- |
| RenderEngine | [Clip intermediate draws](https://github.com/eyalr/platform_frameworks_native/commit/c3bdee8c4ef1413754a8c08f8156e87b78113c0c), [share final-pass samples](https://github.com/eyalr/platform_frameworks_native/commit/84fba935d40c7eb7e26d3347151ba8e4c0825ea3) | [Reuse unchanged background](https://github.com/eyalr/platform_frameworks_native/commit/58b266e98c81a67ae870d428eed00f4ee1ba37a4), [limit the final write to damaged pixels](https://github.com/eyalr/platform_frameworks_native/commit/d66da87d8fbc4fc22c93cf281097cdf848d4858c) |
| SurfaceFlinger | [Clean-layer damage](https://github.com/eyalr/platform_frameworks_native/commit/0cd0f223522e4f139bbb69d1c5cea339f51085f7) | [Small-damage refresh fallback](https://github.com/eyalr/platform_frameworks_native/commit/0e62921889f376a1743f124ced0e9cec10ee426c), [reuse the inactive-layer iterator](https://github.com/eyalr/platform_frameworks_native/commit/6bbf0431711848aea05ac0815f778c178d2558fb) |

Both series were checked against their parents, then the two-parent merge was checked against each side and QPR2. All 26 affected Git blob identifiers matched the expected contents. The SurfaceFlinger control changes CompositionEngine output and its test. The scheduler routines compared here are identical in that control and QPR2.

## Which pixels can be reused

[Unchanged background](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/blur-reuse) compares the complete source key for a warm, single background blur on unprotected Graphite Kawase V2. Up to four simple solid layers may contribute. The foreground can keep animating. A hit reads the ready texture and skips updating or rotating the lag buffers. Initial priming, missed submissions, incompatible effects and resets prevent reuse. Buffer-backed apps, video and wallpaper are excluded. Repeated frame identifiers alone cannot establish pixel identity.

[Incremental updates](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/blur-incremental) compare the key for the physical slot being overwritten. A small color or alpha change at fixed geometry can limit writes to the final lag. The region includes filter footprints, clamped padding and fractional blending dependencies. Intermediate passes still populate scratch surfaces. The partial path requires at most one quarter of the final texture and at least 4,096 untouched texels. Larger or unproven updates follow the earlier rendering path.

## Pixel checks

| Host replay | Positive checks | Negative controls |
| --- | --- | --- |
| GLES reuse | 96 composed frames including 42 hits, 1,755,728,128 matched RGBA8 byte pairs against both controls | Ignoring source changes and prematurely accepting the prime exposed 30,000 and 21,900 channel differences |
| GLES incremental | 950 frames, 9,500 full-slot comparisons, 1,383,808,000 matched byte pairs. A separate two-hit sequence added 14 comparisons and 4,235,000 pairs | A stale slot caused 1,385 channel differences |
| Vulkan final shader | Nine cases, 26,434,248 matched byte pairs, including ragged dimensions, fractional offsets, clamps and a one-texel edit | Stale data and clipped padding were detected |

The native projection helper passed 12,003 host cases with undefined-behavior checking. These included 8,645 partial updates, 6,020 of which touched clamped padding. History checks exercised 18 transitions and four frame-order guards. The prior edge checks and older Vulkan stamp and quad comparisons were repeated. The existing CompositionEngine damage test also passed 12,000 random and 686 corner cases, 160 benchmark cases and 384 composite frames.

## CPU cost of the blur replays

These are median paired reductions in whole-process CPU on x86-64 Linux with GLES on Mesa llvmpipe 25.0.7. Positive numbers mean less CPU time. The previous branch is clipping plus final-pass sharing. Rows have different timing boundaries and cannot be added together.

| Workload | Against QPR2 | Against previous branch | 95% interval against previous | Wall time saved against previous |
| --- | ---: | ---: | ---: | ---: |
| Stable portrait, radius 60 | 43.86% | 30.80% | 30.34 to 31.18% | 31.71% |
| Stable inset, radius 12 | 45.20% | 37.35% | 37.13 to 37.54% | 37.77% |
| Small portrait edit | 64.23% | 39.55% | 38.81 to 39.96% | 38.07% |
| Small landscape edit | 64.43% | 40.30% | 39.47 to 40.84% | 39.08% |
| Fractional offset edit | 87.32% | 82.73% | 82.51 to 82.92% | 79.16% |

The first two rows cover the composed replay, with 192 paired samples per scene. The edit rows time blur plus synchronization, excluding scene setup and foreground composition. They pool two runs of 144 pairs with reversed resource allocation order. The small solid edits reduced modeled pass writes by 55.23% for the portrait and landscape cases and 91.26% for the fractional case. Pass writes do not measure memory traffic.

**Fallback controls.** With continuously changing input, the reuse replay saved 0.40% (95% interval −0.14 to 1.05%). The untrusted full-motion incremental control saved 0.05% (−0.50 to 0.86%). The dense solid fallback used **1.67% more CPU** (0.28 to 2.50%) and 1.64% more wall time in the pooled run. A separate crossover switched the treatment on the same two persistent pipelines, randomized ABBA and BAAB, and included an A/A control. Preflight found identical draw sequences, 54 draws and 7,478,815 pass writes per pipeline with 26,856,192 matching byte pairs. Over 240 blocks the candidate saved 0.07% CPU (−2.49 to 2.54%) and −0.71% wall time (−2.51 to 1.47%). The A/A CPU result was −0.55% (−1.31 to 0.56%). A small fallback cost remains possible.

## Isolated Vulkan checks

The [Vulkan replay](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/vulkan-replay/README-damage.md) runs an isolated final shader on SwiftShader, a CPU renderer. The baseline evaluates eight taps and the prior variant stamps the shared edge. The table reports paired process CPU reductions from command recording through the fence, with 18 groups per case.

| Edit | Against eight taps | Against sharing |
| --- | ---: | ---: |
| Portrait clamp | 94.83% | 90.97% |
| Landscape clamp | 94.22% | 88.30% |
| Interior | 98.68% | 97.53% |
| Fractional | 97.70% | 94.17% |
| Odd extent | 91.05% | 83.03% |

Unchanged input skipped submission. The timing fields for skipped work are empty. The dense control initially used 1.54% more CPU than sharing. In a 144-group repeat, savings were −0.52% (−2.22 to 1.64%) against eight taps and 0.14% (−1.81 to 2.82%) against sharing. SwiftShader timestamps describe software execution only. These large percentages apply to the final pass alone.

## SurfaceFlinger

[LayerHistory](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/hidden-history) reuses the source iterator when moving records between active and inactive maps. That removes a second linear search while preserving the order of maps, visibility, clears, timestamps and history counts. The QPR2 activity test already excludes invisible layers from votes. The patch does not suppress enqueue-time resets of the display idle timer or drop any frame.

The extracted routines used the QPR2 FTL containers and synthetic layer events, with 18 paired samples of 120 batches of 200 frames. The compared function bodies are identical across the QPR2 and earlier clean-damage controls. The extracted functions from the final integration also matched the timed code byte for byte. Ordered history signatures agreed on all workloads.

| Layer history workload | Paired CPU reduction | 95% interval |
| --- | ---: | ---: |
| Six visible and 96 hidden producers | 19.96% | 18.56 to 22.37% |
| One hidden producer alongside six visible | 4.80% | −0.14 to 16.36% |
| Steady visible layers | 12.24% | 11.17 to 14.40% |
| Visibility transitions | 10.75% | 3.39 to 22.68% |

[Small-damage refresh](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/refresh) requires a per-package small-area threshold, 90 consecutive explicit small untimed buffer updates, and an existing small-damage NoVote classification. An eligible single physical display can select a lower policy rate of at least 60 Hz in the current group when no other votes remain. Real votes, touch, idle, power-on and other priority signals keep their policy paths. A second active output, including a virtual follower, prevents hints during summary creation and invalidates them at cached dispatch.

The 18-workload host replay exercises extracted Android code with stand-ins for platform dependencies. It checks the inputs reaching ordinary scoring without running the full scorer. With synthetic 60 and 120 Hz modes, **157 of 250** sustained small-damage updates moved from the 120 Hz fallback to 60 Hz. The other 93 went to ordinary scoring. Full damage cancelled the hint on that update. Active physical and virtual followers retained the original decisions. A midstream display activation allowed 57 earlier low decisions, then restored the higher fallback for the remaining 100. Actual frame presentation requires device measurements.

The original prototype built and then discarded hints on ineligible displays. A comparison with QPR2 had shown 1.69% extra CPU in the physical follower case. The revised path checks topology under the display lock while determining switchability and skips creating those hints. It also retains the independent cached-dispatch guard for hotplug.

Two final runs of 24 paired samples each used 1,000 repetitions of a 250-update trace. The first run and the independent repeat had different host variability. The table pools both runs. These costs include the host harness and exclude the full scheduler, panel and system services.

| Refresh replay | Paired CPU reduction vs QPR2 | 95% interval |
| --- | ---: | ---: |
| Sustained small damage | 1.74% | 0.00 to 8.60% |
| Full damage | 3.40% | 0.71 to 6.12% |
| Physical follower | 2.84% | −0.41 to 5.00% |
| Virtual follower | 2.19% | 0.99 to 4.85% |
| Midstream topology change | −0.54% | −3.89 to 4.20% |
| Property disabled | 4.98% | 2.89 to 8.70% |

The transition result is inconclusive. Individual repeat medians varied. No pooled 95% interval across the 18 host workloads showed a clear slowdown. For LayerHistory and refresh, the statistic is the median of paired CPU reductions. The 95% intervals resample adjacent alternating-order pairs in blocks over 5,000 draws. The median of paired ratios differs from a ratio of separate medians. Intervals describe the samples without adjustment for multiple comparisons.

## What to measure on a phone

1. Use matched Android 17 QPR2 userdebug builds on the same hardware. Run the native RenderEngine, SurfaceFlinger and CompositionEngine tests, including the new cases. Confirm that Graphite Vulkan and the asynchronous Kawase V2 path (`kawase2_off_critical_path`) are active and that the relevant tests actually execute.
2. Compare QPR2, the prior branches and the combined build. Enable `debug.renderengine.kawase2_final_lag_sharing` on both the previous sharing and new builds for the matched comparison. Test `debug.renderengine.kawase2_reuse_unchanged` and `debug.renderengine.kawase2_incremental_blur` separately and together. For the refresh trial, supply an allowlisted small-area test package and toggle `debug.sf.lower_refresh_for_small_damage`. The three new properties default to false. Restart SurfaceFlinger on the test device after changing cached properties. The iterator change is unconditional.
3. Compare deterministic RGBA output frame by frame, including primes, cancellations, hit-to-miss transitions, fractional blending, capture, protected content and multi-display changes. Check the trace for eligible frames and measure hit rates over actual UI sessions with buffer-backed content as a control.
4. Alternate build order at fixed brightness, thermal state and workload duration. Use the [device capture scripts](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/device) to compare frame deadlines, SurfaceFlinger CPU, GPU work where available, real display modes and supported power rails. Verify rail coverage. For whole-device energy, measure joules per complete scenario with suitable instrumentation. Repeat with foreground scrolling, video, idle, display switching and sustained damage. Report uncertainty and keep these paths opt-in until device regressions and energy are understood.

The capture and analysis scripts passed fixture smoke tests. No device trace was captured here.
