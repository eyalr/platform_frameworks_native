# Kawase reuse for held buffer layers

This Mesa GLES replay compares QPR2 stock Kawase with full intermediate draws, the combined d68ddee branch (intermediate clipping, final-lag sharing, solid-only unchanged reuse and solid-only incremental updates), and the branch extended with reuse for trusted held buffer latches. It uses the existing GLES shader and damage projection harnesses. RenderEngine, SurfaceFlinger, Vulkan and the Android buffer lifecycle are outside this host replay.

The renderer makes deterministic RGBA8 wallpaper textures and app textures with colored cards, icons and text-like lines. It composites the textured lower layers on every frame, draws from the previous completed lag, then draws a moving translucent panel and navigation bar. A held texture is sampled from its existing GLES texture. A simulated latch change can substitute visibly different texture data while reusing the producer's buffer and frame IDs.

The replay assumes its test inputs come from cooperating producers that the developer has authorized through the `debug.sf.kawase2_buffer_uids` Binder UID allowlist. An empty allowlist disables buffer reuse on Android. The replay represents an SF-authored immutable latch as an independent integer. Reuse checks the ordered lower sources, the wallpaper latch and the participating app latch, geometry, sampling, opacity and color metadata. Changed or absent latches, protected or front-buffer inputs, ineligible draws, gaps and reseeds block reuse. A prime seeds both lag slots and requires a subsequent warm write before a hit. On a hit the read slot stays fixed. On a miss the selected lag remains the previous result and the next lag is written to the other slot. The incremental arm accumulates bounded solid damage separately for each slot. A changed buffer invalidates incremental eligibility for that slot, including when the advertised damage is empty.

The host equality test covers four extents, including odd portrait and landscape phone-sized surfaces, fractional blur geometry, small-radius crossfade, texture transforms, nearest versus linear sampling, composited layer alpha, wallpaper swaps, and mixed buffer/solid edits. Every rendered frame compares the full presented RGBA8 output and the full selected and newest lag backings against stock. It checks both primed textures and verifies that unchanged physical slots survive hits and writes. Distinct physical slot numbers are expected after hits skip a rotation. The test poisons unused intermediate pixels. Negative controls exercise trusting repeated producer IDs, ignoring source metadata, accepting mutable front buffers or missing tokens, treating a prime as warm, admitting protected input and allowing a gap.

## Running

Place the files in `tools/graphics-perf/blur-buffer` alongside `blur-final`, `blur-incremental` and `blur-pixels`. Use Python 3.10 or later, NumPy, and a Mesa installation with EGL and surfaceless GLES 3. Select two available CPU IDs for `taskset`.

```sh
taskset -c 2,3 env LP_NUM_THREADS=2 python3 tools/graphics-perf/blur-buffer/kawase-buffer.py \
    --pixels pixels.csv --pairs 96 --raw paired-forward.csv
taskset -c 2,3 env LP_NUM_THREADS=2 python3 tools/graphics-perf/blur-buffer/kawase-buffer.py \
    --pairs 96 --reverse-allocation --raw paired-reverse.csv
python3 tools/graphics-perf/blur-buffer/summarize.py paired-forward.csv paired-reverse.csv
```

For a detached copy, add `--harness-root /path/to/tools/graphics-perf`. The `--pixels` and `--raw` flags run checks and timing independently or together. Repeat `--workload` to select workloads. A pixel CSV records path decisions and visible and ready slot numbers. The timing CSV records one row per mode and group. Reversing the allocation order flips the construction order of the swapchains and preserves the timed execution schedule.

Each group submits the same composed frame in all three modes. Eighteen untimed frames seed the pipelines and warm their shaders. Every six measured groups use each execution order once. Timed work includes background, blur and foreground draws and completion through `glFinish`. Process CPU counts the submitter and Mesa worker threads. Submit thread CPU ends before `glFinish`, and total submitter CPU includes it. Texture construction and readbacks run outside timing. The summary reports paired relative reductions, absolute differences, and 95% percentile intervals from resampling consecutive six-group blocks within each allocation run. The streaming control deliberately changes payload and latch on every frame with the same producer IDs and empty damage. Mixed navigation alternates among held wallpaper, a partially transparent app under a sparse blur region, and replacement app buffers.

Cascade write counts include RGBA8 draw fragments and the modeled stamp clears. Screen writes count the common composition draws. Writes and host milliseconds describe the software rendering model. Phone RenderEngine CPU, physical GPU work and battery energy require Android hardware measurement.
