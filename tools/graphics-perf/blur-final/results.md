# Kawase final-pass sharing results

The [Android change](https://github.com/eyalr/platform_frameworks_native/commit/84fba935d40c7eb7e26d3347151ba8e4c0825ea3) reuses an edge on the existing scratch surface. It keeps the new rendering path off by default. The next decision is whether to enable it on a particular Android GPU. That requires a native build, device pixel checks and measurements of both the render and async propagation submissions.

## Full blur cascade

The [GLES replay](README.md) compared a port of [upstream](https://github.com/aosp-mirror-neo/platform_frameworks_native/commit/593e3052380a5890d9c5fcefcda1e7275f6a2c01), the [intermediate clipping branch](https://github.com/eyalr/platform_frameworks_native/commit/c3bdee8c4ef1413754a8c08f8156e87b78113c0c) and clipping plus edge reuse. The table gives median paired time reductions. Each workload used 192 groups across two runs. The small control had another 480 groups. Each block of six groups balances all execution orders. Mesa llvmpipe used two rendering threads on an AMD EPYC 9V74 host. Process CPU counts all threads. Wall time includes waiting for rendering to finish.

| Workload | CPU vs upstream | CPU vs clipping | Wall vs upstream | Wall vs clipping |
| --- | ---: | ---: | ---: | ---: |
| 1344 × 2992, radius 60 | 40.79% | 22.70% | 39.46% | 20.95% |
| 2992 × 1344, radius 60 | 40.06% | 22.72% | 38.90% | 21.20% |
| Offset partial rectangle, radius 60 | 67.83% | 45.87% | 66.41% | 42.43% |
| 1081 × 2401, radius 60 | 39.38% | 21.70% | 38.02% | 20.42% |
| 1344 × 2992, radius 800 | 39.73% | 20.11% | 38.08% | 19.44% |

The five fallback workloads exercised fractional alpha, a zero radius, near-dense coverage, a full square and a small square. Compared with clipping, their median CPU changes ranged from 0.38% slower to 0.81% faster. No 95% block-bootstrap interval for the final tests showed a slowdown against either baseline. Small effects remain possible. For example, the small square was 0.37% slower on CPU than upstream with a 95% interval from 1.02% slower to 0.24% faster. Earlier measurements showed a larger cost and motivated skipping clip calculations for dense frames.

The replay compared the visible result and both lag slots across 444 frames. All 1,708,625,664 RGBA8 byte pairs matched, including 149 passes using edge reuse. Copying prematurely at the logical edge produced 420 differing channels. The [host geometry check](check-final-lag-edge.py) passed 250,000 generated shapes plus boundary cases under UBSan.

## Vulkan final pass

The [Vulkan replay](../vulkan-replay/README.md) runs the common final eight-tap shader for both baselines on identical input. It tests the edge-reuse algorithm in raw Vulkan and a separate subgroup implementation. Each result below is a reduction against the matching eight-tap baseline across 80 pairs per orientation. Timestamps come from the SwiftShader CPU Vulkan device. Process CPU includes command recording, submission and work through fence completion.

| Variant | Geometry | Process CPU | Software Vulkan timestamp |
| --- | --- | ---: | ---: |
| Edge reuse | Portrait | 46.1% | 46.5% |
| Edge reuse | Landscape | 46.4% | 46.5% |
| Edge reuse, full scratch load | Portrait | 45.3% | 47.8% |
| Edge reuse, full scratch load | Landscape | 46.3% | 41.7% |
| Quad exchange | Portrait | 21.7% | 25.8% |
| Quad exchange | Landscape | 20.4% | 21.2% |

On the 748 × 748 portrait lag surface, the clamped region covers 305,932 texels. The Android algorithm shades 748 seed texels, then uses one nearest fetch per repeated pixel. The direct Vulkan shader exchanges four samples with its neighbor and retains the original order of addition. A single shader with a conditional exchange regressed on SwiftShader. Using a separate scissor and specialized shader for the clamped region removed that regression.

Both candidates matched all 52 cases. The quad test checked 11,798,972 RGBA8 bytes and separately tagged shared fragments. The scratch test checked 20,750,128 bytes including a second frame with changed input for every eligible case. A wrong tap failed 13 cases. A displaced seed read failed 10. The driver ran core quad operations and did not expose the optional full-quads extension.

## Limits

The baseline and candidate runs use software devices. Neither replay executes Android's Graphite scheduler or a complete SurfaceFlinger frame. The scratch replay uses a strip-sized render area by default. The optional `--stamp --load-scratch` test preserves the full scratch attachment. A hardware tile renderer may handle these draws differently. The [native Android tests](native-final-lag-sharing.md), physical GPU duration and power measurements remain open. The [Perfetto tools](../device/README.md) require a device with the corresponding data sources.
