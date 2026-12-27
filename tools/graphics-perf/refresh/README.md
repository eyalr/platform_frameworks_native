# SurfaceFlinger small-damage refresh validation

The small-damage classifier can emit `NoVote` for an allowlisted application that repeatedly updates a small region. With no remaining votes, the QPR2 selector used the fastest policy rate. The opt-in setting `debug.sf.lower_refresh_for_small_damage` lets that existing no-vote case select a lower rate of at least 60 Hz in the active mode group. The candidate must also stay at or below the physical peak of the normal fallback. The selector keeps its other policy-ranked rates available.

The hint requires 90 consecutive untimed buffers with explicitly supplied small damage and the existing small-damage classification. Omitting damage or supplying a larger or timed update cancels the hint on that buffer. The existing app threshold, explicit votes, animation and front-buffer priority still apply. Markers from a mirrored layer are discarded. Each remaining marker applies only to the layer's output stack and is removed before scoring and frame-rate overrides. SurfaceFlinger requires the selector's layer stack to match the snapshot's stack exactly. Scheduler emits the preference into a summary only for a powered-on physical pacesetter with no active followers, including virtual outputs. It rechecks eligibility before sending cached layer requirements to selectors because a follower can inherit the pacesetter rate before considering its own votes.

The existing activity test excludes invisible layers from content votes. Enqueue-time display idle timer resets are a separate activity signal. A continuously producing invisible layer can still reset the timer. This experiment focuses on the vote-free fallback and does not exercise or change idle timer scheduling.

## Host differential

Pass the unmodified QPR2 SurfaceFlinger source as the baseline and the final patched source as the updated revision. The baseline must include the QPR2 FTL headers in its `include/ftl` tree. Run on an idle host and pin both revisions to the same CPU.

```sh
taskset -c 6 tools/graphics-perf/refresh/run.sh /path/to/baseline /path/to/updated > refresh.csv
python3 tools/graphics-perf/refresh/summarize.py refresh.csv
```

`SAMPLES` defaults to seven paired samples per workload, alternating revision order. `BATCH_REPEATS` defaults to 2,000 repeats of a 250-update trace per timed sample. Setting both to one is useful for a smoke test. `CXX` selects the host C++20 compiler. The CSV includes per-update wall and process CPU time, fallback decision counts, and a fingerprint of inputs delegated to scoring. The 18-workload comparison checks that the sustained single-display small-damage case lowers the fallback, a full-damage update cancels it, and stale hints cannot lower the rate once a follower is active.

The harness compiles the relevant functions from both source revisions and provides host implementations for Android dependencies. It exercises LayerInfo admission and voting plus the selector through the no-vote, touch, idle, power-on and category branches. Scoring branches beyond that prefix record the inputs that they receive. The physical-display and virtual-follower controls model fresh summary collection in both revisions. The updated run uses the extracted topology check before it adds a hint to the summary. During the topology transition, the extracted Scheduler dispatch guard receives the previous cached summary without a new layer update. The panel policy and its available modes are synthetic. Host timing exercises uncached selector calls and includes harness overhead. The full SurfaceFlinger pipeline, panel mode residency, compositor GPU time, power, and dropped or late frames require device measurement.

## AOSP native tests and device check

Run `libsurfaceflinger_unittest` with the filter
`LayerInfoTest.*SmallDamage*:LayerInfoTest.smallDamage*:LayerInfoTest.invisibleLayerStaysInactiveWhileSubmittingBuffers:LayerLifecycleManagerTest.distinguishesRepeatedBufferDamageFromOmittedDamage:*RefreshRateSelectorTest.smallDamage*:SchedulerTest.smallDamageFallbackTracksPhysicalDisplayPowerWithCachedRequirements`
on a test build. The test matrix covers repeated and omitted damage, visible motion resuming, explicit and implicit timing, front buffers, animation, output scoping, a below-floor policy, the NoPreference category, frame-rate overrides, global signals, and powering a follower on or off without refreshing the layer summary.

Use a dedicated userdebug test device for the display comparison. Supply the existing small-area app allowlist threshold for the test application. Set `debug.sf.lower_refresh_for_small_damage` to `0` for the control and `1` for the candidate before SurfaceFlinger starts. Run the same UI workload and keep display policy, brightness, thermal conditions, and app content constant. Compare display-mode residency, FrameTimeline missed or late frames, SurfaceFlinger and RenderEngine CPU and GPU time, and power rails if exposed. Include a warmup period, sustained small damage, a transition to full damage or visible motion, timed and explicitly voted video, touch boost, and a hidden or mirrored buffer producer.
