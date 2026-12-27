# Buffer-backed blur provenance checks

Run with a patched Android `frameworks/native` checkout.

```sh
python3 tools/graphics-perf/blur-provenance/run.py /path/to/frameworks/native
taskset -c 6 python3 tools/graphics-perf/blur-provenance/run.py /path/to/frameworks/native --bench
```

The runner extracts the BufferQueue acquire predicate SurfaceFlinger token update, Binder sender guard, and client composition cache comparison from that checkout. It compiles them against minimal host stand-ins with C++20 and conversion warnings enabled. Set `CXX` to choose a different compiler. The fixtures check queue ownership, raw submissions with repeated identity and changing or absent damage, preservation across idle and damage-only updates, distinct tokens across layers, disconnect, and loss of eligibility on release or source reconfiguration. They also verify that the client composition cache compares the token after dropping texture and fence pointers.

The benchmark uses the thread CPU clock on Linux and reports ns per synthetic update for the prior path and the new property off and on. Each paired round uses 10 million updates per mode, with all six mode orders balanced over 24 rounds and the scenario order rotated. The mixed case has 25% qualifying submissions, 25% unqualified submissions, and 50% idle checks. The baseline represents the shared work in the extracted harness. The results do not measure full SurfaceFlinger transactions, BufferQueue or BLAST execution, RenderEngine, or GPU behavior.

Native regressions in `BufferQueue_test.cpp`, `BLASTBufferQueue_test.cpp`, `LayerSnapshotTest.cpp`, and `OutputTest.cpp` additionally check shared mode with and without auto-refresh, imported and stale buffers, local evidence staying out of BufferItem parcels, the BufferData flag surviving the cached and parceled path, and composition snapshot invalidation. Run these in an Android build using the existing libgui and SurfaceFlinger native test targets.

## Ownership boundary

A live non-shared BufferQueue allocation remains acquired until the BLAST release path returns it. The BufferQueue records this evidence on local acquire, and BLAST attaches it to the exact payload through the existing BufferData flags. The SurfaceFlinger token identifies a single accepted submission and stays valid only while it is held. A transfer into another BufferQueue via attachBuffer uses the ineligible path. All raw submissions receive a new identity or clear it, including repeated frame numbers and buffer IDs. Surface damage, including an explicit empty region, never equates two submissions.

The property `debug.renderengine.kawase2_buffer_reuse` defaults off and is sampled once by SurfaceFlinger. Default-off SurfaceFlinger skips token eligibility and allocation. The producer-side work still records the acquire marker and copies the flag through the existing transaction payload. These operations add no allocation or parcel bytes. The process-wide relaxed atomic is touched only for eligible raw submissions with the property on. It prevents token collisions across all frontend managers and layers.

For this experiment, `debug.sf.kawase2_buffer_uids` must also select the Binder sender using a
comma-separated list of decimal Android UIDs with no whitespace, signs or wildcard. For example,
`1000,104567` selects those exact UIDs. The empty default or any malformed entry selects no UIDs.
SurfaceFlinger reads the allowlist once when the experiment is enabled. Restart SurfaceFlinger
after changing either property. A transaction forwarded by another process is checked against
the forwarding process's UID. Binder authenticates the immediate sender only. The experiment
still relies on that sender complying with BufferQueue ownership.
