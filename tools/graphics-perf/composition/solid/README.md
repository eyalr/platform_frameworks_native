# Clean Kawase solid-key host check

Run with GCC, Python 3 and a clean, solid-only `frameworks/native` checkout. The runner
extracts the production key structure and builder from `SkiaRenderEngine.cpp`, compiles
them with the checkout's `BlurSourceHistory.h` and half-float header, and runs the
regression checks under UBSan. Host stand-ins supply the Android and Skia types.

```sh
python3 run.py /path/to/frameworks/native
python3 run.py /path/to/frameworks/native --cpu 5 --raw solid-key-overhead.csv
```

For a partial checkout, use `--math-include` to point to the matching
`frameworks/native/libs/math/include` directory. Set `CXX` to choose the GCC binary.

The timed run uses a separate optimized binary and Linux's thread CPU clock. It warms
each sample and alternates the reuse and disabled controls across paired rounds. The
two solid workloads have three lower layers, with either a held backdrop or one color
changing each frame. The two buffer workloads put a buffer first or after two lower
solids. Both use the fallback in the reuse and disabled samples. A small shared
non-rendering function represents the fallback dispatch. Each sample validates its
hit, key replacement and fallback counts. The reported overhead is the median of
within-pair differences in time per frame.

This isolates host key construction, comparison, and history updates, including
allocation on a submitted miss. It omits RenderEngine drawing, GPU submission, and
device cost. The small buffer-first delta is especially sensitive to microbenchmark
conditions. The CSV preserves the paired samples and fixture outcomes.
