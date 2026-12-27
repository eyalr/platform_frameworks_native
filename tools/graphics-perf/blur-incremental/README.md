# Kawase2 partial final-lag updates

The Android candidate adds the opt-in property `debug.renderengine.kawase2_incremental_blur` for the unprotected Graphite pipeline. It uses the unchanged-input branch's proof for a single background blur with a small, deterministic solid-color prefix. It derives damage only from color or alpha edits to solids whose geometry, transform, draw options, color space, dimming and other source metadata match. A qualified solid must map to an axis-aligned rectangle in the blur input. Unknown inputs and unsupported draws use the existing path.

The two lag textures can contain different inputs. Each physical write slot records the source that produced its last submitted async result. Comparison uses the record for the write slot, including after a non-rotating unchanged-input hit. First-frame priming, replacement of the textures and scratch writes invalidate affected records. Synchronous first-frame output can differ from the async pipeline in padding and does not establish an async record.

The dirty rectangle is projected through the quarter, half and upsample sampling footprints with a bilinear guard. If either of the two texels near a clamped edge can change, the footprint extends through the corresponding backing padding. Fractional blending includes damage from both dependencies and primes the dirty portion before blending. Updates are limited to one quarter of the final texture and must leave at least 4096 texels untouched. The intermediate surfaces still follow the existing down/up cascade and clipping. The sparse pass does not use the old tail stamp. Larger updates use the existing fallback, including final-lag sharing when eligible.

## Reproduction

The GLES replay imports the sibling `blur-final` and `blur-pixels` scripts. It uses Mesa llvmpipe by default and needs Python with NumPy, EGL and GLES. Timing rows use balanced order per workload and finish blur work before taking elapsed wall/process CPU times. Input scene and foreground animation drawing run outside these timers. The measured workload is the blur replay, including software rendering and synchronization. Fragment writes are counts of modeled work, without hardware GPU timing, memory transactions or power measurement.

```sh
taskset -c 4,5 python3 tools/graphics-perf/blur-incremental/kawase-damage.py --mode pixels
taskset -c 4,5 python3 tools/graphics-perf/blur-incremental/kawase-damage.py --mode bench --pairs 72 --raw damage.csv
python3 tools/graphics-perf/blur-incremental/summarize.py damage.csv
```

For the two controls alone, add `--workload full-motion-fallback --workload dense-solid-fallback`. The first changes the entire input without trustworthy damage. The second reports a known full-screen solid color edit. For repeated timing, preserve one CSV per run and use the same core set without another benchmark sharing those cores. Add
`--reverse-allocation` to flip pipeline resource creation order while preserving the
timing order. The summarizer accepts the incremental and reuse replay formats individually. Its percentile intervals resample blocks of consecutive paired observations.

The fixed solid portrait, landscape and fractional-offset cases draw a two-solid background plus a 72×51 solid whose color changes. The stationary case leaves those source pixels alone and animates foreground separately. The generic correctness workload supplies trustworthy damage from its own texture writes to test the geometry in more situations than the native solid-layer rule accepts. `moving-textured-wide-radius` is likewise a model workload. The stacked correctness case checks visible and newest lag textures around non-rotating reuse hits and a later write to the older slot.

The native geometry harness extracts both the implementation of `getFinalLagDamage` and `calculateFilterParams`, compiles them with UBSan and checks the partial writes against bilinear footprints enumerated from the Kawase tap coordinates. It only shims Skia geometry types.

```sh
python3 tools/graphics-perf/blur-incremental/check-native-projection.py \
  /path/to/frameworks/native/libs/renderengine/skia/filters/KawaseBlurDualFilterV2.cpp
```

Native device differential coverage is in `SkiaRenderEngineBlurTest.IncrementalFinalLagMatchesSharingForTwoFramesOfSolidEdits`. Building and running it requires the Android tree and Graphite Vulkan RenderEngine. Hardware GPU, energy and end-to-end frame effects remain to be measured on device.

## Dense GLES crossover control

```sh
taskset -c 4,5 python3 tools/graphics-perf/blur-incremental/dense-crossover.py \
  --raw dense-crossover.csv
```

The control isolates the known full-screen edit with two persistent pipeline allocations. In A/B, arm A calls the sharing methods on the same pipeline type used by arm B, which calls the damage methods. In A/A, both arms call the sharing methods. Blocks use ABBA or BAAB order, with each combination of order and resource assignment occurring once per randomized four-block group. The 95% intervals resample these four-block groups. Dispatch timing ends before `glFinish`, and total timing includes it. Scene edits happen outside both intervals. The untimed preflight (`--smoke`) compares the complete lag backings and the draw, program, viewport and scissor streams. Timed blocks also check that the pass write counts agree.
