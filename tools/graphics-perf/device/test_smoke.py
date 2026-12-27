#!/usr/bin/env python3
"""Exercise capture orchestration and SQL against fake adb and Trace Processor."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent

ADB = """import sys, time
args = sys.argv[3:]
if args == ['get-state']:
    print('device')
elif args == ['shell', 'perfetto --query']:
    print('  gpu.renderstages.mali (producer=vendor.gpu)')
elif args[:3] == ['shell', '-T', 'perfetto']:
    config = sys.stdin.read()
    for required in ['linux.ftrace', 'android.surfaceflinger.frametimeline',
                     'android.power', 'collect_power_rails', 'atrace_categories: "gfx"']:
        assert required in config
    assert args[3:] == ['--txt', '-c', '-', '-o', '-']
    expected_gpu = 'gpu.renderstages.adreno' if sys.argv[2] == 'override' else 'gpu.renderstages.mali'
    assert 'name: "' + expected_gpu + '"' in config
    assert 'name: "gpu.renderstages"' not in config
    time.sleep(0.2)
    sys.stdout.buffer.write(b'fake protobuf capture')
elif args[0] == 'shell' and 'getprop' in args[1]:
    for name in ['final_lag_sharing', 'reuse_unchanged', 'incremental_blur', 'buffer_reuse']:
        key = 'debug.renderengine.kawase2_' + name
        assert 'getprop ' + key in args[1]
        print(key + '=true')
    key = 'debug.renderengine.kawase2_exact_buffer_reuse'
    assert 'getprop ' + key in args[1]
    print(key + '=' + ('' if sys.argv[2] == 'override' else 'true'))
    assert 'getprop debug.sf.kawase2_buffer_uids' in args[1]
    print('debug.sf.kawase2_buffer_uids=10123,10456')
else:
    assert args[0] == 'shell'
    print('fake device output')
"""

TP = """import csv, pathlib, sqlite3, sys
db = sqlite3.connect(':memory:')
db.executescript('''
CREATE TABLE trace_bounds(start_ts,end_ts);
INSERT INTO trace_bounds VALUES (0,10000000000);
CREATE TABLE process(upid,name);
INSERT INTO process VALUES (1,'/system/bin/surfaceflinger'),(2,'app.demo');
CREATE TABLE thread(utid,upid);
INSERT INTO thread VALUES (10,1),(11,2);
CREATE TABLE thread_track(id,utid);
INSERT INTO thread_track VALUES (50,10),(51,11);
CREATE TABLE process_track(id,upid);
INSERT INTO process_track VALUES (60,1),(61,2);
CREATE TABLE slice(id,track_id,ts,dur,name,parent_id);
INSERT INTO slice VALUES
    (1,50,2000000000,2000000,'BackgroundBlur',NULL),
    (2,50,2000100000,1000000,'KawaseBlur_ReuseUnchangedLag',1),
    (3,50,2000200000,100000,'KawaseBlur_ReuseBufferLag',2),
    (4,50,4000000000,1000000,'KawaseBlur_ReuseUnchangedLag',NULL),
    (5,50,5000000000,1000000,'KawaseBlur_ShareFinalLagEdge',NULL),
    (6,51,5000000000,1000000,'KawaseBlur_ReuseBufferLag',NULL),
    (7,50,9900000000,1000000,'KawaseBlur_ReuseBufferLag',NULL),
    (8,50,7000000000,-1,'KawaseBlur_ReuseBufferLag',NULL),
    (9,50,999900000,1000000,'KawaseBlur_ReuseBufferLag',NULL),
    (10,50,8999900000,1000000,'KawaseBlur_ReuseBufferLag',NULL),
    (11,50,8400000000,1000000,'KawaseBlur_ReuseBufferLag',NULL),
    (12,60,500000000,750000000,'ExpensiveRendering',NULL),
    (13,60,3000000000,125000000,'ExpensiveRendering',NULL),
    (14,60,8750000000,500000000,'ExpensiveRendering',NULL),
    (15,61,2000000000,100000000,'ExpensiveRendering',NULL),
    (16,50,2000000000,100000000,'ExpensiveRendering',NULL),
    (17,60,9500000000,-1,'ExpensiveRendering',NULL),
    (18,60,100000000,300000000,'ExpensiveRendering',NULL),
    (19,60,1000000000,0,'ExpensiveRendering',NULL),
    (20,50,2100000000,25000000,'ClientCompositionCacheHit',NULL),
    (21,50,8900000000,500000000,'ClientCompositionCacheHit',NULL),
    (22,50,3200000000,0,'ClientCompositionCacheMiss',NULL),
    (23,50,4400000000,-1,'ClientCompositionCacheMiss',NULL),
    (24,51,3200000000,2000000,'ClientCompositionCacheHit',NULL),
    (25,60,3800000000,1000000,'ClientCompositionCacheMiss',NULL),
    (26,50,990000000,20000000,'ClientCompositionCacheHit',NULL),
    (27,50,9000000000,1000000,'ClientCompositionCacheMiss',NULL),
    (30,50,2000110000,100000,'KawaseBlur_CompareFinalInput',2),
    (31,50,5000100000,100000,'KawaseBlur_CompareFinalInput',NULL),
    (32,51,5000100000,100000,'KawaseBlur_CompareFinalInput',NULL),
    (33,50,8999900000,1000000,'KawaseBlur_CompareFinalInput',NULL),
    (34,50,7000000000,-1,'KawaseBlur_CompareFinalInput',NULL);
CREATE TABLE actual_frame_timeline_slice(display_frame_token,ts,dur,upid,surface_frame_token);
INSERT INTO actual_frame_timeline_slice VALUES (1,2000000000,1000000000,1,0),
    (2,4000000000,1000000000,1,0),(2,4000000000,900000000,1,0),
    (3,9100000000,300000000,1,0),(4,4000000000,1000000000,1,12);
CREATE TABLE sched(utid,ts,dur);
INSERT INTO sched VALUES (10,500000000,1000000000),(11,4000000000,1000000000);
CREATE TABLE gpu_slice(name,ts,dur);
INSERT INTO gpu_slice VALUES ('render',2000000000,100000000);
CREATE TABLE counter_track(id,name);
INSERT INTO counter_track VALUES (1,'power.rail.demo'),(2,'power.rail.reset');
CREATE TABLE counter(id,track_id,ts,value);
INSERT INTO counter VALUES (1,1,2000000000,100),(2,1,6000000000,400),
    (3,2,2000000000,500),(4,2,6000000000,100);
CREATE TABLE stats(name,idx,severity,source,value);
''')
if sys.argv[1] == '-q':
    assert len(sys.argv) == 4
    query_path, trace_path = sys.argv[2:]
else:
    assert sys.argv[1:5] == ['query', '--format', 'csv', '-f']
    query_path, trace_path = sys.argv[5:]
if pathlib.Path(trace_path).name == 'unsupported.pftrace':
    db.executescript('DELETE FROM actual_frame_timeline_slice; DELETE FROM gpu_slice; DELETE FROM counter; DELETE FROM slice;')
elif pathlib.Path(trace_path).name == 'incomplete.pftrace':
    db.executescript('''
        DELETE FROM slice WHERE name = 'ExpensiveRendering';
        INSERT INTO slice VALUES
            (28,60,500000000,-1,'ExpensiveRendering',NULL),
            (29,61,4000000000,-1,'ExpensiveRendering',NULL);
    ''')
sql = pathlib.Path(query_path).read_text()
statements = sql.strip().rstrip(';').split(';')
for stmt in statements[:-1]:
    db.execute(stmt)
rows = db.execute(statements[-1])
out = csv.writer(sys.stdout)
out.writerow([column[0] for column in rows.description])
out.writerows(rows)
"""


def fake(path: Path, code: str) -> Path:
    path.write_text(f"#!{sys.executable}\n" + code)
    path.chmod(0o755)
    return path


def read_rows(path: Path, name: str) -> list[dict[str, str]]:
    with (path / f"{name}.csv").open(newline="") as stream:
        return list(csv.DictReader(stream))


def run() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        capture = root / "capture"
        support = root / "supported"
        unsupported = root / "unsupported"
        adb = fake(root / "fake-adb", ADB)
        tp = fake(root / "fake-trace-processor", TP)
        subprocess.run(
            [sys.executable, str(ROOT / "capture.py"), "--adb", str(adb), "--serial", "fake",
             "--seconds", "2", "--lead-seconds", "0", "--warm-command", "echo warm",
             "--workload-command", "echo workload", "--out", str(capture)],
            check=True,
        )
        assert (capture / "capture.pftrace").read_bytes() == b"fake protobuf capture"
        meta = json.loads((capture / "capture.json").read_text())
        assert meta["perfetto_exit"] == 0 and meta["workload_exit"] == 0
        assert meta["gpu_sources_requested"] == ["gpu.renderstages.mali"]
        assert meta["gpu_source_selection"] == "discovered"
        properties = (capture / "properties.txt").read_text().splitlines()
        assert len([prop for prop in properties if prop.startswith("debug.renderengine.kawase2_")
                    and prop.endswith("=true")]) == 5
        assert "debug.renderengine.kawase2_exact_buffer_reuse=true" in properties
        assert "debug.sf.kawase2_buffer_uids=10123,10456" in properties
        override = root / "override"
        subprocess.run(
            [sys.executable, str(ROOT / "capture.py"), "--adb", str(adb), "--serial", "override",
             "--seconds", "2", "--gpu-source", "gpu.renderstages.adreno", "--out", str(override)],
            check=True,
        )
        assert json.loads((override / "capture.json").read_text())["gpu_source_selection"] == "explicit"
        assert "debug.renderengine.kawase2_exact_buffer_reuse=" in (
            override / "properties.txt").read_text().splitlines()
        base = [sys.executable, str(ROOT / "analyze.py"), "--trace-processor", str(tp)]
        subprocess.run(
            [*base, str(capture / "capture.pftrace"), "--out", str(support), "--app", "app.demo",
             "--rail-uj", "power.rail.demo", "--rail-uj", "power.rail.reset",
             "--rail-uj", "power.rail.missing"], check=True,
        )
        assert read_rows(support, "frames")[0]["sf_display_tokens"] == "2"
        cpu = {row["process"]: row for row in read_rows(support, "cpu")}
        assert float(cpu["/system/bin/surfaceflinger"]["scheduled_cpu_ms"]) == 500
        assert float(cpu["app.demo"]["cpu_ms_per_display_token"]) == 500
        assert float(read_rows(support, "gpu")[0]["summed_stage_ms"]) == 100
        energy = {row["rail"]: row for row in read_rows(support, "energy")}
        assert float(energy["power.rail.demo"]["energy_uj_per_display_token"]) == 150
        assert energy["power.rail.reset"]["status"] == "counter_reset"
        assert energy["power.rail.missing"]["status"] == "unavailable"
        slices = {row["marker"]: int(row["slice_count"])
                  for row in read_rows(support, "blur-slices")}
        assert slices == {"BackgroundBlur": 1, "KawaseBlur_ShareFinalLagEdge": 1,
                          "KawaseBlur_ReuseUnchangedLag": 2, "KawaseBlur_ReuseBufferLag": 2,
                          "derived_solid_only_reuse": 1, "KawaseBlur_CompareFinalInput": 2}
        attempts = [row for row in read_rows(support, "blur-slices") if row["metric"] == "attempts"]
        assert attempts == [{"marker": "KawaseBlur_CompareFinalInput", "slice_count": "2",
                             "status": "observed", "metric": "attempts"}]
        hint = read_rows(support, "expensive-rendering")[0]
        assert hint == {"observed_slices": "4", "complete_slices": "4",
                        "complete_overlap_ms": "625.0", "incomplete_slices": "0",
                        "incomplete_elapsed_to_window_end_ms": "", "status": "observed"}
        cache = {row["marker"]: row for row in read_rows(support, "client-composition-cache")}
        assert cache == {
            "ClientCompositionCacheHit": {"marker": "ClientCompositionCacheHit",
                                          "slice_count": "2", "status": "observed"},
            "ClientCompositionCacheMiss": {"marker": "ClientCompositionCacheMiss",
                                           "slice_count": "2", "status": "observed"},
        }
        incomplete_trace = root / "incomplete.pftrace"
        incomplete_trace.write_bytes(b"fake unmatched begin marker")
        incomplete = root / "incomplete"
        subprocess.run([*base, str(incomplete_trace), "--out", str(incomplete)], check=True)
        assert read_rows(incomplete, "expensive-rendering")[0] == {
            "observed_slices": "1", "complete_slices": "0", "complete_overlap_ms": "",
            "incomplete_slices": "1", "incomplete_elapsed_to_window_end_ms": "8000.0",
            "status": "observed",
        }
        unsupported_trace = root / "unsupported.pftrace"
        unsupported_trace.write_bytes(b"fake support absent")
        subprocess.run([*base, str(unsupported_trace), "--out", str(unsupported), "--legacy-cli"], check=True)
        assert read_rows(unsupported, "frames")[0]["status"] == "unavailable"
        assert read_rows(unsupported, "gpu")[0]["stage"] == "unavailable"
        assert read_rows(unsupported, "power-tracks")[0]["track_name"] == "unavailable"
        assert read_rows(unsupported, "energy")[0]["status"] == "no_rails_selected"
        absent = read_rows(unsupported, "blur-slices")
        assert len(absent) == 6 and all(row["slice_count"] == "0" and
                                        row["status"] == "no_matching_slices" for row in absent)
        assert [row["marker"] for row in absent if row["metric"] == "attempts"] == [
            "KawaseBlur_CompareFinalInput"]
        assert read_rows(unsupported, "expensive-rendering")[0] == {
            "observed_slices": "0", "complete_slices": "0", "complete_overlap_ms": "",
            "incomplete_slices": "0", "incomplete_elapsed_to_window_end_ms": "",
            "status": "no_matching_slices",
        }
        assert all(row["slice_count"] == "0" and row["status"] == "no_matching_slices"
                   for row in read_rows(unsupported, "client-composition-cache"))
        print("Capture and analysis smoke tests passed.")


if __name__ == "__main__":
    run()
