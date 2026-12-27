# Exact comparison of Kawase final-pass inputs

The Vulkan replay isolates the opaque final eight-tap upsample. The `baseline` variant represents the common final pass in Android 17 QPR2 and `perf/android17-composition`. The `stamp` variant represents the opt-in scratch-seed optimization. The `exact` variant under `--exact-stamp` adds a GPU comparison before the stamped final pass.

The replay copies the previous RGBA8 input into the dead lag target and compares it with the current input using integer texel fetches. The comparison includes the logical extent and up to two guard texels on each backed axis. Successive 4×4 reductions write into alternating intermediate attachments until the mask is 1×1. Partially covered tiles clamp to the last valid texel. The final fragment shader samples that mask to select the previous lag or the ordinary eight-tap upsample for the interior. The trailing region still uses the ordinary scratch-seed stamp. The proof is eligible on fixtures with a stamp covering at least half of the physical backing. Fresh geometry models an eligible stamp without comparison. Dense, zero-radius and policy-ineligible fixtures exercise the ordinary upsample without a proof. The policy case exercises dispatch and does not render protected images or fractional-alpha blending.

The input mutation tests overwrite the same Vulkan image and leave its metadata fixed. Cases include a full change, single trailing texels, clamped edges, an alpha-only edit and a guard-only edit. The output check compares every RGBA8 byte of the physical lag against both reference draws. Diagnostic mask readback happens after the final draw and plays no part in drawing decisions.

## Reproduce

Run from the replay source directory. Set `VULKAN_INCLUDE` to the directory containing `vulkan/vulkan.h`. Select a Vulkan ICD with `VK_DRIVER_FILES` if needed. The recorded run used SwiftShader Subzero, CPUs 3 and 4, and the loader and libshaderc setup used for the other Vulkan replays.

```sh
python3 kawase-vulkan-compile.py ../blur-quad/kawase-lag-quad.frag ./spv
c++ -std=c++17 -O2 -I "$VULKAN_INCLUDE" kawase-vulkan-replay.cpp \
    -l:libvulkan.so.1 -o kawase-vulkan-replay

taskset -c 3,4 ./kawase-vulkan-replay --shaders ./spv --exact-stamp --samples 0
# This invocation must exit 1. It falsely compares the prior input with itself.
taskset -c 3,4 ./kawase-vulkan-replay --shaders ./spv --exact-stamp --exact-negative

taskset -c 3,4 ./kawase-vulkan-replay --shaders ./spv --exact-stamp \
    --samples 24 --csv final-1.csv
taskset -c 3,4 ./kawase-vulkan-replay --shaders ./spv --exact-stamp \
    --samples 24 --exact-order-seed 202703 --csv final-2.csv
python3 damage-summary.py final-1.csv --ci
python3 damage-summary.py final-2.csv --ci

taskset -c 3,4 ./kawase-vulkan-replay --shaders ./spv --exact-stamp \
    --record-cost --samples 6000 --csv record.csv

taskset -c 3,4 ./kawase-vulkan-replay --shaders ./spv --exact-small-only \
    --samples 48 --csv small.csv
python3 damage-summary.py small.csv --ci
```

The timing runs include each of the six variant orders in every block of six paired groups. Each sample submits all commands for its variant. Process CPU runs from recording through fence completion and includes SwiftShader workers. Submit-to-fence wall time and software-device timestamps are separate measurements. The recording run uses the same balanced ordering and reads `CLOCK_THREAD_CPUTIME_ID` around command-buffer reset, begin, recording and end. It does not submit commands in the timed interval or record timestamp queries.

## Results

These are median paired reductions in process CPU time. A negative reduction is a cost increase. Each row pools 48 balanced groups.

| Fixture | Versus common eight-tap pass | Versus optional stamp |
| --- | ---: | ---: |
| Held app, 600×600 lag | 72.86% | 50.54% |
| Held wallpaper crop, 748×748 lag | 79.65% | 48.27% |
| Same image overwritten, 600×600 lag | 38.36% | −12.57% |
| Fresh geometry stamp only, 600×600 lag | 45.20% | 0.32% |
| Held input, 128×128 lag | 51.62% | 27.73% |
| Changed input, 128×128 lag | 11.84% | −28.83% |
| Held input, 105×105 lag | 47.95% | 17.75% |
| Changed input, 105×105 lag | 14.47% | −29.30% |

| Recording fixture | Common eight-tap baseline | Optional stamp | Exact comparison with stamp |
| --- | ---: | ---: | ---: |
| Held app | 0.531 µs | 0.751 µs | 1.883 µs |
| Held cropped wallpaper | 0.511 µs | 0.731 µs | 1.663 µs |
| Mutating app | 0.521 µs | 0.741 µs | 1.872 µs |
| Dense changed fallback | 0.370 µs | 0.370 µs | 0.370 µs |

Seventeen main cases passed with zero differences across 42,954,840 paired byte comparisons. All four small fixtures also passed. The false-equality control left 491,396 stale bytes on the full mutation, 1,178 on the right-edge edit and 1,460 on the bottom-edge edit. The original 52-case stamp and nine-case damage suites also passed.

The fixture supplies RGBA8 images at the final 1/8 blur stage and seeds its prior input and lag before timing. It omits Android composition, actual downsampling and intermediate blur passes, Graphite recording and command submission, display timing, and power measurement. Direct Vulkan recording and SwiftShader execution on the host do not measure Android submitter cost, mobile GPU time or energy.
