# Final-lag damage and unchanged reuse on Vulkan

The optional `--damage` suite compares a full eight-tap final upsample, a full output produced by the existing scratch-stamp branch, and a candidate that updates only proven damage. It also checks that an unchanged input can retain the previously rendered lag without any final-pass submission. The ordinary quad and stamp replays remain available under their existing options.

These tests isolate the last opaque upsample. The edit is an exact rectangle of changed source texels **after** the preceding blur stages. Its destination scissor applies the same bound as the Android helper's last projection. It intersects the edit with the source clamp, adds two source texels and one destination texel to bound bilinear taps and float rounding, and includes all saturated padding if the changed span touches a clamped edge. The candidate falls back when it would redraw greater than one quarter of the backing or save fewer than 4,096 texels. The replay starts at the final projection with an already-seeded target. The native patch includes damage propagation through earlier levels and two-slot history selection.

For each correctness check the candidate's image is rendered in full from the older source, then the source is updated. The partial render pass uses attachment `LOAD` and `STORE` over the full area, with a dynamic dirty scissor around the eight-tap draw. The Vulkan dependency includes color attachment reads and writes. Readback checks every RGBA8 byte of the backing against a fresh full render and separately verifies the scratch-stamp branch. Coverage includes portrait and landscape padded edges, an unchanged reuse, dense fallback, an interior edit, an odd viewport origin, a fractional transform with offset clamp, and tiny-target fallback. The intentional stale and clipped-padding faults must both fail the right and bottom edge cases.

## Reproduce

Build the SPIR-V used by the original replay and use its existing Vulkan loader and header setup. To run the new suite, choose two available CPUs and select the desired ICD.

```sh
taskset -c 0,1 ./kawase-vulkan-replay --shaders ./spv --damage --samples 0
taskset -c 0,1 ./kawase-vulkan-replay --shaders ./spv --damage --samples 18 --csv damage.csv
python3 damage-summary.py damage.csv

# Isolate the full-fallback control and report block-bootstrap intervals.
taskset -c 0,1 ./kawase-vulkan-replay --shaders ./spv --damage-dense-only --samples 72 --csv dense.csv
python3 damage-summary.py --ci dense.csv

# Both commands are expected to exit with status 1 and report two mismatches.
./kawase-vulkan-replay --shaders ./spv --damage --samples 0 --damage-negative stale
./kawase-vulkan-replay --shaders ./spv --damage --samples 0 --damage-negative clip-padding
```

Every timed group executes all three variants and the six orders occur equally often.
The optional 95% intervals resample complete blocks of the six paired orders. Before each sample, the real target is restored by rendering the old source and uploading the new one. Warm-up, prior output rendering, upload, and readback are outside timing. The stamp variant uses `LOAD` for the scratch attachment. Host wall time spans submit through fence, process CPU time spans recording through fence, and the software-device timestamp covers the recorded GPU commands with query readback excluded. An unchanged candidate has no final-pass time interval. Its blank CSV fields represent zero submissions, without assigning a numeric duration. SwiftShader timing describes software Vulkan execution on the host. Handset GPU timing, Android frame time, and battery energy require separate device measurements.

## SwiftShader results

SwiftShader Subzero, Vulkan 1.3, pinned to CPUs 0 and 1. The nine damage cases compared 26,434,248 RGBA8 byte pairs with zero differences. The stale control differed in 64,573 portrait and 79,579 landscape bytes. Clipping the write at the logical edge differed in 63,859 portrait and 78,692 landscape bytes. The legacy stamp and quad suites passed 52 cases each.

The table reports median paired reductions from the 18-group run. All three timing metrics in each cell are in order of wall, process CPU, and software-device timestamp.

| Geometry | Partial fragments | Reduction vs full eight-tap | Reduction vs scratch stamp |
|---|---:|---:|---:|
| 1344×2992 portrait, right clamp | 25,260 | 94.90%, 94.83%, 94.94% | 90.89%, 90.97%, 90.95% |
| 2992×1344 landscape, bottom clamp | 30,312 | 94.17%, 94.22%, 94.21% | 87.67%, 88.30%, 87.76% |
| 1081×2401 portrait, interior | 2,080 | 98.68%, 98.68%, 98.82% | 97.34%, 97.53%, 97.45% |
| 1344×2992 fractional, offset clamp | 10,038 | 97.66%, 97.70%, 97.75% | 94.03%, 94.17%, 94.15% |
| Odd viewport edge | 11,270 | 91.82%, 91.05%, 91.88% | 84.88%, 83.03%, 85.02% |
| 2992×2992 dense, full fallback | 559,504 | −2.92%, −2.42%, −2.94% | −3.64%, −1.54%, −3.64% |

The dense control uses identical full commands in all three variants. The unchanged case reused the full prior backing in all 18 balanced groups, with zero final-pass submissions.
