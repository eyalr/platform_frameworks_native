# Final lag edge reuse on Mesa GLES

See the [measurement summary](results.md), [native Android setup](native-final-lag-sharing.md) and [standalone Vulkan runner](../vulkan-replay/README.md).

The host model runs the full pipelined Kawase cascade with upstream full draws, with intermediate clipping, and with clipping plus final lag edge reuse. The last variant follows the Graphite implementation. It renders one row or column of fully clamped pixels into a scratch texture, preserving the original eight-tap sum and the RGBA8 format of the lag target.

The final pass clears the lag target, then draws the reused region and the eight-tap interior as disjoint rectangles. This split keeps texture sampling outside a per-fragment branch. Eligibility requires the repeated area to cover at least half the backing texture and reuse at least 256 more texels than the scratch strip contains. The optional `--variant fused` measures the prior shader-branch experiment.

The pixel mode compares the visible lag texture before propagation and both physical lag textures afterward. It cycles through changing scenes, landscape and portrait backings, offset partial rectangles, odd dimensions, radius transitions, reseeding and reuse fallbacks. The test poisons unused intermediate writes and the scratch image. The deliberately premature logical-edge replication must produce a mismatch.

The timed interval covers frame submission and completion through `glFinish` after warming the pipelines. It excludes scene construction and pixel comparison. Each group exercises the same warm workload in all three variants. The six execution orders repeat evenly, and process CPU time accounts for the submitting thread and Mesa's rendering threads. The script reports the median of per-group relative reductions. Positive values mean less time. Writes and reuse counts describe covered draw fragments. The timed split path includes the target clear.

These are software-rendering measurements and pixel checks on the GLES model. Android Graphite scheduling, its generated SkSL/Vulkan shaders, the effect of tile load/store operations, physical GPU time, and energy require separate on-device measurement. The model covers RGBA8 with identical encodings. Mesa llvmpipe on the tested host exposes no GLES quad/subgroup extension.

## Run

Run in a checkout containing the adjacent `blur-pixels` reference harness. The dependencies are Python 3, NumPy, EGL and GLES libraries, and a Mesa software renderer. Select two CPUs available on the host.

```sh
taskset -c 4,5 python3 tools/graphics-perf/blur-final/kawase-final-stamp.py \
    --pairs 48 --raw kawase-final-stamp-raw.csv
```

Pass `--workload` more than once to time a subset. The summary script resamples contiguous six-group blocks to keep the execution orders balanced.

```sh
python3 tools/graphics-perf/blur-final/summarize.py kawase-final-stamp-raw.csv
```
