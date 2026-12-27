# SurfaceFlinger damage host harness

Run from a checkout of this frameworks/native lab branch with Bash, Python 3, and GCC 14 or newer. The harness compiles Region and Rect from the checkout with small platform shims. It extracts the damage calculation directly from baseline commit `593e3052380a5890d9c5fcefcda1e7275f6a2c01` and candidate commit `0cd0f223522e4f139bbb69d1c5cea339f51085f7`.

After a single-branch clone, fetch the candidate branch from the fork before running the harness:

```sh
git fetch origin perf/surfaceflinger-clean-damage
tools/graphics-perf/surfaceflinger/run.sh --test-only
CPU=2 tools/graphics-perf/surfaceflinger/run.sh > damage.csv
tools/graphics-perf/surfaceflinger/summarize.py damage.csv > damage-medians.csv
```

Set `BASELINE_OUTPUT` and/or `PATCHED_OUTPUT` to alternate Output.cpp paths, relative to your working directory or absolute. Omit `CPU` or choose an allowed logical CPU. Pinning requires Linux `taskset`. Set `SANITIZE=1` for AddressSanitizer and UndefinedBehaviorSanitizer correctness checks.

The harness checks output rectangles against the baseline, evaluates an independent pixel damage mask, and compares incremental and full redraws for a synthetic layer stack. The timings isolate damage calculations and compare the candidate with the baseline and an independently compiled copy of the baseline. They do not measure Android frame time or power.
