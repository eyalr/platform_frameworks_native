# Android 17 blur reuse for app and wallpaper buffers

**Version note.** This page describes the earlier trusted-producer experiment. The [new RenderEngine branch](exact-buffer-results.md) compares actual GPU inputs without an app declaration or UID list.

The [buffer reuse branch](https://github.com/eyalr/platform_frameworks_native/tree/perf/kawase-buffer-reuse) extends the [previous combined work](https://github.com/eyalr/platform_frameworks_native/commit/d68ddee9a967d78f814782004d08db6e124f4354). The [Android 17 QPR2 control](https://github.com/aosp-mirror-neo/platform_frameworks_native/commit/593e3052380a5890d9c5fcefcda1e7275f6a2c01) and previous branch remain available for comparison. The new experiment defaults off.

The useful case is foreground motion above a held app or wallpaper texture. RenderEngine still draws the current scene, honors the normal fence path and presents the ready lag. On a confirmed hit it can skip the input downsample, asynchronous blur work, lag write and rotation. The next changed frame follows the ordinary lag schedule. A continuously resubmitting app gets no reuse hits.

## Changes and boundaries

1. [libgui](https://github.com/eyalr/platform_frameworks_native/commit/3a20a01433ccd46fded1405dfeb5764f136d6c4c) records whether the queue allocated an ordinary, nonshared slot and returned it in a live acquire. BLAST passes a declaration on that specific transaction payload. Imported buffers, stale items, synthetic acquires, shared slots even without auto-refresh, and generic setBuffer callers lack that declaration. The local BufferItem marker does not travel in its parcel. The transaction uses a bit of an existing flags field.
2. [RenderEngine](https://github.com/eyalr/platform_frameworks_native/commit/6a38476c7a8d27742ea838fd3689d2a7045e6987) checks the ordered lower sources, geometry, filtering, sampled transform, opacity, alpha, color state, texture identity and compositor-issued token. It retains no application textures or fences. It rejects unsupported formats, protected content, front buffers, dynamic tone mapping and incompatible effects. This targets the warm unprotected asynchronous Graphite Kawase V2 path with one blur and at most four eligible lower layers. The small solid-edit path can still work over a matching buffer background.
3. [SurfaceFlinger](https://github.com/eyalr/platform_frameworks_native/commit/2acac760981cf23653e95e2e9eba984a19112b12) restricts declarations to selected Binder callers. A qualifying buffer assignment gets a new compositor ID even when the producer repeats the buffer ID, frame number or damage rectangle. A new submission with empty or missing damage cannot reuse the previous result. Unselected or unsupported submissions clear eligibility. Release, disconnect signals and incompatible source changes clear the token. Synthetic merged snapshots do not inherit it. The client composition cache also checks the token before it can skip rendering.

**Ownership assumption.** Binder identifies the immediate sender. The selected sender must respect BufferQueue ownership and keep a submitted buffer unchanged while it is in use. A forwarding process is checked by its own UID. The UID check cannot independently observe hidden writes or authenticate how that sender produced a buffer. Use only cooperating senders on a test build. The experiment deliberately avoids inferring equality between separate app submissions from damage hints.

## Pixel checks

The [GLES replay](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/blur-buffer) produced zero differing bytes over **3,064,897,152 RGBA8 byte comparisons** across 192 frames with 48 candidate hits. It checked presented pixels and selected and newly ready lag textures, including physical slot preservation across reuse. A second run reproduced the same decisions and comparisons. The fixtures included a changing foreground, app and wallpaper textures, repeated identities, changed alpha and sampling, mixed solid edits, odd orientations, fractional geometry, crossfade, gaps and re-priming.

Five deliberate errors produced 14,900 to 20,172 differing lag bytes. Trusting only producer IDs let 20,172 bytes go stale on a replacement with empty damage. Two additional controls detected forbidden reuse on protected input and after a frame gap. The earlier 96-frame solid and 950-frame incremental replays also passed. The unchanged edge helper passed 250,000 generated geometries and the projection helper passed 12,003 cases.

The [source-key checks](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/blur-buffer-keys) compile the production key, damage comparison, history and Android FTL containers with host stand-ins for platform dependencies. The [ownership checks](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/blur-provenance) also exercise the acquire predicate, sender selection, token updates and cache comparisons. These checks passed. AddressSanitizer and UndefinedBehaviorSanitizer passed on the extracted key tests with leak detection disabled because the host could not run LeakSanitizer.

## Measured CPU cost

The timing workload was a deterministic 1081 × 2401 textured UI replay on Linux x86-64 with Mesa 25.0.7 llvmpipe, two rendering threads, CPUs 2 and 3. Two runs reversed resource allocation order. Each used 96 paired groups per workload, balancing the six possible execution orders. These are median paired reductions in time. Brackets give 95% block-bootstrap intervals against the previous branch.

| Workload | Hits after warmup | Process CPU saved vs QPR2 | Process CPU saved vs previous | Wall time saved vs previous |
| --- | ---: | ---: | ---: | ---: |
| Static app behind an animated panel | 192/192 | 29.41% | 19.56% [19.16, 20.40] | 20.75% |
| Held wallpaper, cropped blur | 192/192 | 32.91% | 26.67% [26.10, 27.12] | 27.25% |
| Mixed navigation and relatches | 120/192 | 25.37% | 16.40% [13.08, 18.21] | 18.33% |
| New buffer on every frame | 0/192 | 12.02% | 0.66% [0.24, 1.40] | 0.68% |

The timer includes the foreground, background, blur and completion through glFinish. Process CPU includes Mesa worker threads. Texture creation and readback are outside the timing window. The scenarios deliberately exercise known hit and miss patterns. Their frequencies do not estimate user behavior.

**Continuous updates.** The streaming paths issued the same modeled blur writes on the candidate and previous branch. Treat the small measured difference as a control. A 48-group pilot showed increased submitter time. The final harness removed redundant Python key construction while keeping the actual comparison in the timed loop. Against the previous branch the pooled submitter change was −16.8 µs [−48.4, +8.3]. Against QPR2 the submitter still used **148.9 µs more** [115.3, 180.7], despite the process CPU saving. The prior branch also includes extra final-pass sharing commands. This host result includes Python, driver and scheduling work.

**Cost of eligibility.** Across two runs of 20 pairs with 500,000 frames per sample, the extracted production key and history checks added a median 191 ns per held frame and 259 ns per relatching frame relative to the previous early rejection. The untrusted and feature-off buffer checks became about 24 ns cheaper. Solid-only inputs had a paired +16 ns change [−1, +21 ns] across both runs, with one run showing a slowdown. The retained layout inlines one buffer entry. A second inline entry in an optional container added about 13 ns to single-buffer hits and offered no clear two-buffer CPU gain. Multiple buffers may still allocate. The tested alternative was left out.

The isolated SurfaceFlinger token update added about 1.8 to 2.8 ns per qualifying update across runs. That excludes transaction unmarshalling, UID selection, BLAST and the full compositor. The default-off producer still computes the queue marker. None of these microbenchmarks measures whole-phone CPU.

## GPU and energy

The [SwiftShader Vulkan control](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/vulkan-replay/README-damage.md) passed 52 stamp, 52 quad and nine damage cases. The two deliberate stale and padding failures were detected. The 18-group isolated shader test submitted no final-pass work for an unchanged input. SwiftShader runs on the CPU and tests the existing last-pass mechanism independently of the Android buffer handoff. Its timestamps cannot predict phone GPU time.

No phone, physical GPU, full Android platform build or power instrumentation was available. The new Android tests have not been built or executed. The replays establish host equivalence for these fixtures only. Device energy depends on reuse frequency, display power, GPU scheduling and the remaining composition work. No battery-life percentage follows from these timings.

## Device verification

Use matched userdebug builds of QPR2, the previous combined revision and the candidate. Run the new libgui, SurfaceFlinger, CompositionEngine and RenderEngine tests in that tree. Confirm the Graphite Vulkan test executes with asynchronous Kawase V2 enabled (`kawase2_off_critical_path`). A skipped test leaves the question open.

| Control | Setting for a matched trial |
| --- | --- |
| `debug.renderengine.kawase2_final_lag_sharing` | true on both optimized builds |
| `debug.renderengine.kawase2_reuse_unchanged` | true on both optimized builds |
| `debug.renderengine.kawase2_incremental_blur` | true on both optimized builds |
| `debug.renderengine.kawase2_buffer_reuse` | compare false and true on the candidate |
| `debug.sf.kawase2_buffer_uids` | on the candidate, select only cooperating immediate Binder sender UIDs as comma-separated decimal integers. Empty and malformed lists allow none |

Use the actual sender UIDs on the test device. Restart SurfaceFlinger on the test build after setting cached properties. Check that identity changes, shared mode, missing declarations, cache hits, alpha, rotation, and an allowed-to-disallowed transition produce the same frames as the previous build.

The [capture tools](https://github.com/eyalr/platform_frameworks_native/tree/perf/graphics-validation/tools/graphics-perf/device) record the settings, enable graphics tracing and produce blur-slices.csv. The buffer-only slice is nested under the general reuse slice. Avoid adding the two counts. The tests here used fixtures for adb and SQL. On hardware, alternate the builds at fixed brightness and thermal state. Measure hit counts, completed frames, missed deadlines, CPU time, GPU stages and energy per complete interaction. Verify power-rail coverage independently or use an external meter. Include the streaming case and isolate any effect from the compositor's expensive-rendering hint.
