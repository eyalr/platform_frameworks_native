# Android graphics capture and analysis

Use Python 3, adb, and a locally installed Perfetto `trace_processor`. Connect matched devices already running the upstream and candidate userdebug builds. Keep the workload, thermal and battery conditions, display setup, and interaction sequence consistent. Alternate capture order and repeat. Run the examples from this directory, using a new output directory for each capture.

```sh
./capture.py --serial UPSTREAM --out upstream-run1 --seconds 20 --warm-seconds 10
./capture.py --serial CANDIDATE --out candidate-run1 --seconds 20 --warm-seconds 10
./analyze.py upstream-run1/capture.pftrace --out upstream-run1/analysis --app com.example.workload
./analyze.py candidate-run1/capture.pftrace --out candidate-run1/analysis --app com.example.workload
```

Repeat the same interaction during the observation window. To automate a preinstalled workload, pass finite commands to `--warm-command` and `--workload-command`. The latter starts after `--lead-seconds` and should finish before capture ends. Trace and metadata files are written to the workstation. The kit uses ordinary adb shell privileges.

The kit discovers exact GPU render-stage producer names after warmup, including vendor suffixes. You can override discovery with a repeatable `--gpu-source gpu.renderstages.mali` argument or another exact advertised name. The CLI defaults to `trace_processor query -f`; use `--legacy-cli` for standalone shells that use `-q`. See the [Perfetto GPU](https://perfetto.dev/docs/data-sources/gpu) and [Trace Processor CLI](https://perfetto.dev/docs/reference/trace-processor-cli) references.

- Inspect `trace-stats.csv`, capture stderr, and unavailable rows before comparing runs. Use the same analysis interval via `--trim-start-ms` and `--trim-end-ms`.
- CPU time sums completed scheduled intervals across cores. Wakeup traces provide scheduling context but do not measure runtime. GPU stages can overlap or include other processes.
- Per-token metrics divide by complete SurfaceFlinger display tokens. They may include activity from other displays or workloads. A static screen can yield no tokens.
- First inspect `power-tracks.csv`. For each track independently confirmed cumulative in microjoules, rerun analysis with `--rail-uj 'EXACT_TRACK_NAME'`. Energy deltas cover each track's first-to-last sample interval. The per-token value uses that same interval and remains blank without eligible display tokens. Track-level results include all consumers of the rail.

Run `python3 test_smoke.py` for fake adb and SQL fixture tests. Use a real device and Trace Processor to confirm platform support.
