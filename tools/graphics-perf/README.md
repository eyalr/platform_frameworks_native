# Android graphics performance experiments

The code in this directory is for testing. The two Android changes are on independent branches based on [Android 17 QPR2](https://github.com/aosp-mirror-neo/platform_frameworks_native/commit/593e3052380a5890d9c5fcefcda1e7275f6a2c01).

| Subject | Change | Validation |
| --- | --- | --- |
| CompositionEngine clean-layer damage | [SurfaceFlinger patch](https://github.com/eyalr/platform_frameworks_native/commit/0cd0f223522e4f139bbb69d1c5cea339f51085f7) | [Host differential and CPU test](surfaceflinger/README.md) and `atest libcompositionengine_test` |
| Clipping warm Graphite intermediates | [RenderEngine patch](https://github.com/eyalr/platform_frameworks_native/commit/c3bdee8c4ef1413754a8c08f8156e87b78113c0c) | GLES replay below and `atest librenderengine_test` |
| Device profiling | [Perfetto tools](device/README.md) | `python3 device/test_smoke.py` uses fixtures |

For the native tests, apply the relevant commit in a matching Android build. Verify that the Graphite Vulkan test actually runs with `kawase2_off_critical_path` enabled. A skipped case leaves the comparison open. The primary render fence can precede async propagation. Include both submissions in traces.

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

- The half-resolution shader exchanges one sample between neighbors. The final upsample exchanges four only where all eight taps clamp along a common axis for both partners. The other pixels keep the eight-tap path. Two axis choices explain the two sets of four swap instructions. Require complete fragment quads, subgroup basic and quad operations, `shaderQuadControl`, single-sample pixel-rate rendering, uniform source and transform, and explicit LOD 0. Use the ordinary path wherever these prerequisites fail.
- For an opaque final upsample, the GLES padding experiment computes through a constant row and column with a guard and then replicates the saturated edges with nearest texel fetches. The reference is the clipped pipeline. Check the extra pass, attachment writes and color handling on hardware before adoption.

The shaders adapt an idea from [Collaborative Texture Filtering, HPG 2025](https://research.nvidia.com/labs/rtr/publication/akeninemoller2025collaborative/). See also [Vulkan quad control](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_shader_quad_control.html) and [Khronos tile rendering guidance](https://docs.vulkan.org/guide/latest/tile_based_rendering_best_practices.html). Actual performance depends on cache behavior, branch divergence, exchange operations and attachment loads and stores.
