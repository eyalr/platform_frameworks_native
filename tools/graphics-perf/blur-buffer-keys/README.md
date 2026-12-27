# Buffer-backed Graphite blur source keys

The host check extracts the production key builder and solid-color damage
comparison from the previous and candidate RenderEngine revisions. It
compiles the real FTL containers and the existing blur-source history with
small Android and axis-aligned Skia stand-ins. It covers exact reuse across
foreground updates, slot-based solid damage over stable buffers, full damage
on buffer state changes, feature gating, and exclusions for unsupported
inputs. It also checks that the prior and candidate compute the same solid
damage for the same inputs.

From a Linux host with Python 3.10+ and a C++20 compiler:

```sh
./run.sh /path/to/native-before /path/to/native-after
taskset -c 4 ./run.sh /path/to/native-before /path/to/native-after benchmark > results.csv
```

Both paths point to frameworks/native source trees. For partial source
checkouts, `FTL_ROOT` and `MATH_ROOT` can point to directories containing
`ftl/` and `math/`, respectively. Set `CXX` to choose a compiler. The
benchmark alternates the previous and candidate code per pair, with
500,000 frames in each sample and 20 sample pairs per case. It records wall
time and thread CPU time. Hit counts exclude the first frame in each sample.

The measured host run used GCC 14.2 on an AMD EPYC 9V74 with CPU affinity
4, and the previous combined fork at `d68ddee9a967d78f814782004d08db6e124f4354`.

| Input | Previous CPU ns/frame | Candidate CPU ns/frame | Median paired CPU delta (95% bootstrap interval) | Candidate hits per sample |
| --- | ---: | ---: | ---: | ---: |
| Solid background | 245.45 | 234.06 | +7.43 (-24.07 to +18.84) | 499,999 |
| Buffer with feature off | 28.13 | 6.49 | -21.89 (-23.99 to -21.14) | 0 |
| Buffer without a trusted token | 33.28 | 6.19 | -26.96 (-30.62 to -23.01) | 0 |
| Static trusted buffer | 32.13 | 210.43 | +181.07 (+157.79 to +217.65) | 499,999 |
| Relatching trusted buffer | 30.89 | 291.33 | +259.00 (+215.78 to +288.96) | 0 |

The host numbers represent key construction, history and damage checks. GPU
composition, device fence handling, and device performance require the
Android test and device traces. The added Android test is
`BufferSourceReuseMatchesPreviousBlurAcrossDamage` in the parameterized
`SkiaRenderEngineBlurTest` suite. It compares complete composition and final
lag pixels with the previous optimization set, and verifies the lag-slot
decision for exact hits, a partial solid edit, and full updates. Trace
`KawaseBlur_ReuseBufferLag` identifies exact buffer hits on a device while
`KawaseBlur_ReuseUnchangedLag` continues to count all exact hits.
