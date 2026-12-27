# LayerHistory activation bookkeeping validation

Recording a buffer for an inactive layer moves its record into the active map. On history summarization, an invisible layer is ineligible for a refresh-rate vote and moves back into the inactive map. This can repeat whenever a hidden surface keeps producing buffers. Each map is an FTL SmallMap whose lookup scans contiguous entries.

The change reuses the existing source iterator after inserting into the separate destination map. It removes one linear search in the migration paths of `record` and `setLayerProperties`. A layer already in the active map incurs no new lookup. The original map insertion and unstable erase operations still run in the same order. The activity test, stored frame history, tracing, and enqueue-time idle timer behavior still use the existing code.

## Reproduce

Use an idle Linux host with a C++23 compiler supporting `std::expected`. The baseline tree must include the AOSP `include/ftl` headers.

```sh
taskset -c 6 tools/graphics-perf/hidden-history/run.sh /path/to/baseline /path/to/updated > hidden-history.csv
python3 tools/graphics-perf/hidden-history/summarize.py hidden-history.csv
```

The default is seven paired samples of 120 batches of 200 synthetic frames per workload, with alternating revision order. Set `SAMPLES=1 BATCHES=1` for a smoke run. Use `CXX` to select the compiler.

The benchmark compiles the actual revision functions for lookup, recording, property updates, clear, and the migration arms of partitioning. It uses the real QPR2 FTL SmallMap and SmallVector headers. Other layer and scoring behavior is modeled locally. Scenarios include one continually producing hidden layer, 96 hidden layers, steady visible layers, and mixed visibility changes. The differential check compares active and inactive map order, visibility, update timestamps, validity timestamps, and retained sample counts. Timed passes exclude signature generation. CPU and wall numbers measure the synthetic bookkeeping loop, with no GPU or display device involved.
