# Android graphics performance experiments

[Automatic app and wallpaper blur reuse](exact-buffer-results.md) describes the GPU pixel check, default eligibility and measurements on held and changing textures.

[Default Android 17 composition changes](composition-results.md) covers the clean review branch, combined branch, host comparisons and device checks.

[Buffer-backed blur results and controls](buffer-results.md) cover held app and wallpaper inputs, the producer contract, pixel checks, host measurements and device verification.

[Android 17 battery experiments and results](battery-results.md) covers background reuse, incremental blur, layer history and display refresh policy, with links to the combined candidate and device checks.

These tests target [Android 17 QPR2](https://github.com/aosp-mirror-neo/platform_frameworks_native/commit/593e3052380a5890d9c5fcefcda1e7275f6a2c01). The SurfaceFlinger and initial blur patches are independent. Final-pass sharing builds on the intermediate clipping commit.

| Subject | Change | Validation |
| --- | --- | --- |
| CompositionEngine clean-layer damage | [SurfaceFlinger patch](https://github.com/eyalr/platform_frameworks_native/commit/0cd0f223522e4f139bbb69d1c5cea339f51085f7) | [Host differential and CPU test](surfaceflinger/README.md) and `atest libcompositionengine_test` |
| Clipping warm Graphite intermediates | [RenderEngine patch](https://github.com/eyalr/platform_frameworks_native/commit/c3bdee8c4ef1413754a8c08f8156e87b78113c0c) | GLES replay below and `atest librenderengine_test` |
| Sharing saturated final-pass samples | [Opt-in Graphite implementation](https://github.com/eyalr/platform_frameworks_native/tree/perf/kawase-share-final-pass) | [Native tests and setup](blur-final/native-final-lag-sharing.md) and [three-way GLES replay](blur-final/README.md) |
| Isolated final upsample | [Vulkan replay](vulkan-replay/README.md) | Compare the common eight-tap baseline with either neighboring fragment exchanges or scratch texture reuse |
| Device profiling | [Perfetto tools](device/README.md) | `python3 device/test_smoke.py` uses fixtures |

For the native tests, apply the relevant commit in a matching Android build. Verify that the Graphite Vulkan test actually runs with `kawase2_off_critical_path` enabled. A skipped case leaves the comparison open. The primary render fence can precede async propagation. Include both submissions in traces.

## Final-pass comparisons

See the [software benchmark results and device limitations](blur-final/results.md).

Use separate checkouts for the validation tools and the Android change. Compare the pinned upstream, the intermediate clipping commit and the final-pass branch with `debug.renderengine.kawase2_final_lag_sharing=true`. The property defaults to false and is read at filter construction. Independently verify which path executes in each capture.

The Android change computes a fully clamped edge once and reuses it through Graphite. The standalone Vulkan program exercises that idea using `--stamp`. It also implements a separate four-tap shader that exchanges samples with its neighbor using subgroup quad operations. The Android code does not inject the standalone SPIR-V into Skia.

The GLES replay measures the full blur cascade. The Vulkan replay isolates its final opaque upsample, for which upstream and the intermediate clipping commit have identical work given the same source. Use `--measure-shared` to time the candidate. Software device timestamps on a CPU renderer cannot measure handset GPU time or energy. For those, use the [device capture tools](device/README.md) on matched hardware and check for GPU and power counters before comparing.

## Host replay

Run from `tools/graphics-perf` on Linux with Python 3.10+, NumPy, Mesa EGL/GLES and a C++20 compiler with UBSan. Keep CPU affinity consistent between runs.

```sh
g++ -std=c++20 -O1 -g -fsanitize=undefined -fno-sanitize-recover=all blur-pixels/check-geometry.cpp -o check-geometry
./check-geometry
python3 blur-pixels/kawase-v2-gles-host.py --profitable --samples 48 --raw replay.csv
```

The C++ test isolates the arithmetic of the clip helper using stand-in types. The GLES program ports the sampling operations in [KawaseBlurDualFilterV2.cpp](https://github.com/aosp-mirror-neo/platform_frameworks_native/blob/593e3052380a5890d9c5fcefcda1e7275f6a2c01/libs/renderengine/skia/filters/KawaseBlurDualFilterV2.cpp). It compares full RGBA8 lag textures before and after propagation and leaves contrasting colors outside the valid area. The negative control cuts into that area. Use `--profitable` for the proposed half-area and 256-pixel thresholds. Timed runs exclude texture creation, readback and poisoning. The host test measures software rendering. The Android Graphite test exercises the native Skia path.

## Experiments beyond the patches

```sh
python3 blur-quad/kawase-quad-compile.py
python3 blur-quad/kawase-half-quad-model.py
python3 blur-quad/kawase-lag-quad-model.py
python3 blur-padding/kawase-v2-lag-tail-lab.py --mode both --pairs 30 --raw tail.csv
```

The compiler probe uses `libshaderc.so.1` to emit SPIR-V for Vulkan 1.3. It checks static instruction counts across all branches. The NumPy models test sample identities and addition order. Neither executes the shaders on a Vulkan device.

- The original half-resolution shader exchanges one sample between neighbors. The original conditional final shader swaps four values when all eight taps clamp along a common axis. These prototypes use `layout(full_quads)`. The [Vulkan replay](vulkan-replay/README.md) also builds a core-subgroup variant and separate horizontal and vertical shaders for the clamped region. Use the original conditional shader as a timing control.
- For an opaque final upsample, the GLES padding experiment computes through a constant row and column with a guard and then replicates the saturated edges with nearest texel fetches. The reference is the clipped pipeline. Check the extra pass, attachment writes and color handling on hardware before adoption.

The shaders adapt an idea from [Collaborative Texture Filtering, HPG 2025](https://research.nvidia.com/labs/rtr/publication/akeninemoller2025collaborative/). See also [Vulkan quad control](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_shader_quad_control.html) and [Khronos tile rendering guidance](https://docs.vulkan.org/guide/latest/tile_based_rendering_best_practices.html). Actual performance depends on cache behavior, branch divergence, exchange operations and attachment loads and stores.
