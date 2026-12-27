# Client composition request cache benchmark

The benchmark measures the SurfaceFlinger request cache on the host. It compiles the checked-out
`ClientCompositionRequestCache.cpp` and uses its public `add` and `exists` methods. Inputs use the
checked-out RenderEngine settings, rectangles and math types. The harness exposes the checkout's
`LayerFE::LayerSettings` and supplies host stand-ins for Android platform dependencies including
GraphicBuffer, Fence, Skia and AIDL types.

Prepare three `frameworks/native` checkouts:

- Upstream Android 17 QPR2 at `593e3052380a5890d9c5fcefcda1e7275f6a2c01`.
- Fork baseline at `2acac760981cf23653e95e2e9eba984a19112b12`.
- The optimized checkout based on the fork baseline.

With a C++20 compiler, Python 3 and Linux `taskset`, run from this directory:

```bash
export UPSTREAM_SOURCE=/path/to/upstream/frameworks/native
export FORK_SOURCE=/path/to/fork/frameworks/native
export CANDIDATE_SOURCE=/path/to/candidate/frameworks/native
export BENCH_BUILD_ROOT=/path/to/build-directory
./build.sh upstream
./build.sh fork
./build.sh candidate
python3 run.py --cpu 5 --output cache-paired.csv
```

Set `GTEST_SOURCE` to a GoogleTest checkout before building to compile and run the candidate's
three native tests against each cache implementation. The host runs used GoogleTest at
`9a8dffcca7a5e743dbb482c3487b126a43576d99` and GCC 14.2.0. On Android, the tests belong
to `libcompositionengine_test` and can be selected using `ClientCompositionRequestCacheTest.*`.

The scenarios use three client target slots and 3, 12 or 32 layers. The simple scene uses
buffer-backed layers with short names. Mixed scenes include buffer-backed layers, solid-color
blur layers and allocated layer names. The resident-target replacement case changes the first
layer's frame number and cycles through the cache's three target IDs. The rotation case cycles
through four target IDs, causing FIFO eviction. The two controls exercise lookup hits and
same-target lookup misses without updating the cache. Each executable verifies its observed
number of hits and writes against the scenario.

The runner alternates the builds across paired rounds and reports median time per request and
the median relative candidate change within each round. A separate binary counts C++ allocations
and requested bytes. The timed binary uses the host allocator without instrumentation.
Android allocator behavior, device frame timing and battery effects require device measurement.
