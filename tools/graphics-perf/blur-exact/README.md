# Exact final-pass Kawase replay

The surfaceless GLES replay models four Android blur pipelines on the same RGBA8 background, blur bounds and moving foreground.

| Mode | Kawase work |
| --- | --- |
| QPR2 | Full intermediate writes and the full final upsample. |
| Android 17 composition | Clipped intermediates where profitable and existing solid-only warm reuse. |
| Stamp only | The composition baseline plus an ordinary upsample seed strip and a copy of the saturated edge. |
| Candidate | Stamp-only operations plus an exact GPU comparison of the current and previous guarded final inputs when texture and fence hints predict a match. |

The candidate copies the previous final input into the inactive lag backing, writes the current intermediate cascade, compares its guarded final input with that copy, and reduces mismatch flags to one texel in scratch nodes. The final interior shader samples the previous presented lag on an exact match. A mismatch executes the ordinary upsample, and the seed strip always uses the ordinary upsample. The completed lag still rotates after the warm write. Both optimized baselines preserve the solid-only reuse path. Incremental writes are disabled in every mode. The composition baseline also disables final sharing. The candidate only attempts buffer reuse for eligible opaque-final blur geometry whose saturated edge covers at least half the backing.

The texture object used by every hidden-write fixture stays bound to the same modeled buffer identity and fence even when the producer paints into it. A front-buffer flag excludes the proof. Shared buffers exercise the exact comparison, including a hidden pixel change. Other fixtures cover protected state, repeated IDs and relatches, changed fences, unsupported frames, small-radius crossfade, mixed solid and textured layers, and failure invalidation. The failure fixture models an async submission rejection by retaining the last successfully submitted lag. It exercises proof state on that rejection and does not model device recovery. A deliberately false GPU verdict provides a negative control against full ready-lag readback.

## Running

Place this directory alongside `blur-pixels`, `blur-buffer` and the other directories in `tools/graphics-perf`. The default harness path is the parent of the replay script. A detached invocation can use `--harness-root /path/to/tools/graphics-perf`. Select available CPUs for `taskset` and run with Python 3.10 or later, NumPy and Mesa EGL/GLES 3.

```sh
replay=tools/graphics-perf/blur-exact/replay.py
candidate=tools/graphics-perf/blur-exact/exact.py
taskset -c 1,2 env LP_NUM_THREADS=2 python3 "$replay" \
    --candidate "$candidate" --edge-ablation --negative-control --pixels pixels.csv \
    --extent 1081x2401 --extent 2401x1081 --extent 431x937 --extent 137x319 --extent 137x139
taskset -c 1,2 env LP_NUM_THREADS=2 python3 "$replay" \
    --candidate "$candidate" --edge-ablation --pairs 48 --raw forward.csv
taskset -c 1,2 env LP_NUM_THREADS=2 python3 "$replay" \
    --candidate "$candidate" --edge-ablation --pairs 48 --reverse-allocation --raw reverse.csv
python3 tools/graphics-perf/blur-exact/summarize.py forward.csv reverse.csv
taskset -c 5 python3 tools/graphics-perf/blur-exact/solid-dispatch.py
```

The pixel comparison checks the full presented image, selected lag and newly ready lag against QPR2, then checks preservation of the prior physical lag slot and equality of the prime slots. Pixel checks alone read back the GPU verdict. Timing replays execute all 24 orders once per block in the four-arm ablation, with an untimed warmup. Process CPU counts llvmpipe workers and the submitter. Wall time includes `glFinish`. Submitter CPU stops before that completion wait. Proof writes count the prior-input copy and all mask-reduction fragments. Cascade writes include the seed strip and tail copy when active. Positive paired savings denote a reduction in elapsed time. A held solid hit runs the same GLES operations in composition, stamp-only and candidate. The isolated solid dispatch check measures Python overhead with no GLES calls.

Use `PROOF_TILE=8` for an alternative reduction footprint or `PROOF_EDGE=0` to examine the full-surface selector without the production shaped-edge gate. Timing covers the GLES model with software rendering. Native SurfaceFlinger and Skia behavior, Android GPU time, buffer synchronization failures and battery impact require separate measurements.
