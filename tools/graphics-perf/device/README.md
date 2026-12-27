# Android graphics capture and analysis

Use Python 3, adb, and a locally installed Perfetto `trace_processor`. Connect matched devices already running the upstream and candidate userdebug builds. Keep the workload, thermal and battery conditions, display setup, and interaction sequence consistent. Alternate capture order and repeat. Run the examples from this directory, using a new output directory for each capture.

```sh
./capture.py --serial UPSTREAM --out upstream-run1 --seconds 20 --warm-seconds 10
./capture.py --serial CANDIDATE --out candidate-run1 --seconds 20 --warm-seconds 10
./analyze.py upstream-run1/capture.pftrace --out upstream-run1/analysis --app com.example.workload
./analyze.py candidate-run1/capture.pftrace --out candidate-run1/analysis --app com.example.workload
```

Repeat the same interaction during the observation window. To automate a preinstalled workload, pass finite commands to `--warm-command` and `--workload-command`. The latter starts after `--lead-seconds` and should finish before capture ends. Trace and metadata files are written to the workstation. The kit uses ordinary adb shell privileges.

The capture enables the `gfx` atrace category. Configure each build's test arm before starting SurfaceFlinger, so the graphics stack reads the intended values during initialization. The capture records their post-warmup values in `properties.txt`.

| Property | Experiment control |
|---|---|
| `debug.renderengine.kawase2_final_lag_sharing` | Final-lag edge sharing |
| `debug.renderengine.kawase2_reuse_unchanged` | Unchanged warm-lag reuse |
| `debug.renderengine.kawase2_incremental_blur` | Incremental final-lag writes |
| `debug.renderengine.kawase2_buffer_reuse` | Buffer-backed sources in the reuse proof |
| `debug.sf.kawase2_buffer_uids` | Explicit allowlist of developer-selected, cooperating producer Binder UIDs. An empty list disables buffer reuse. |

The kit discovers exact GPU render-stage producer names after warmup, including vendor suffixes. You can override discovery with a repeatable `--gpu-source gpu.renderstages.mali` argument or another exact advertised name. The CLI defaults to `trace_processor query -f`; use `--legacy-cli` for standalone shells that use `-q`. See the [Perfetto GPU](https://perfetto.dev/docs/data-sources/gpu) and [Trace Processor CLI](https://perfetto.dev/docs/reference/trace-processor-cli) references.

- Inspect `trace-stats.csv`, capture stderr, and unavailable rows before comparing runs. Use the same analysis interval via `--trim-start-ms` and `--trim-end-ms`.
- CPU time sums completed scheduled intervals across cores. Wakeup traces provide scheduling context but do not measure runtime. GPU stages can overlap or include other processes.
- Per-token metrics divide by complete SurfaceFlinger display tokens. They may include activity from other displays or workloads. A static screen can yield no tokens.
- `blur-slices.csv` counts complete, in-window SurfaceFlinger thread slices. `KawaseBlur_ReuseUnchangedLag` counts all unchanged-lag hits, and `KawaseBlur_ReuseBufferLag` counts the buffer-backed subset. The candidate nests the buffer marker inside the unchanged marker. The derived `derived_solid_only_reuse` row counts unchanged markers without that child. `BackgroundBlur` scopes include both hits and ordinary blur draws. `KawaseBlur_ShareFinalLagEdge` counts the final-edge-sharing scope. These are raw event counts. A zero means no matching slices were observed, and calculating a hit rate requires an independently verified count of eligible opportunities.
- `expensive-rendering.csv` counts SurfaceFlinger process-track `ExpensiveRendering` async slices that overlap the observation window. Completed durations are clipped to the window. Unmatched starts have a separate count and elapsed time to the end of the window. That elapsed time is right-censored and can also reflect trace loss. An unmatched end is unavailable to the slice query, and `no_matching_slices` leaves duration fields blank. These intervals describe the PowerAdvisor hint observed in the trace. GPU clocks, busy time and energy require their own measurements.
- `client-composition-cache.csv` counts in-window starts of `ClientCompositionCacheHit` and `ClientCompositionCacheMiss` on SurfaceFlinger threads. Each row represents observed cache outcomes across captured displays. Frames that bypass the cache can emit neither marker.
- First inspect `power-tracks.csv`. For each track independently confirmed cumulative in microjoules, rerun analysis with `--rail-uj 'EXACT_TRACK_NAME'`. Energy deltas cover each track's first-to-last sample interval. The per-token value uses that same interval and remains blank without eligible display tokens. Track-level results include all consumers of the rail.

Run `python3 test_smoke.py` for fake adb and SQL fixture tests. Use a real device and Trace Processor to confirm platform support.

## Automatic buffer comparison

On the Android 17 exact comparison branch, use the default settings for ordinary apps and wallpapers. No sender list or transaction declaration is involved. The saved property `debug.renderengine.kawase2_exact_buffer_reuse` can be empty when using the default. Set it to `false` before starting RenderEngine for a control on the same build.

`KawaseBlur_CompareFinalInput` counts attempts recorded by RenderEngine. Its row in `blur-slices.csv` has metric `attempts`. The final shader selects saved pixels or recalculates them on the GPU. The CPU never reads that decision, so a comparison event cannot establish a hit. `KawaseBlur_ShareFinalLagEdge` counts the separate edge operation, which can occur on the same frame. The older `KawaseBlur_ReuseBufferLag` event belongs to the opt-in protocol and does not measure this new path.

Compare matched builds of QPR2, the composition baseline and the automatic buffer change with foreground animation over a held app, a held wallpaper, a rotating stream and a texture that changes in place. Report completed frame counts and deadline misses with CPU time, attributable GPU duration, and measured energy per interaction. Hold brightness, thermal conditions and refresh rate constant. Record the workload version and build revision with each capture. Verify power-counter units and coverage before using a rail. Missing counters leave energy unmeasured.
