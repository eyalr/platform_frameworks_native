#!/usr/bin/env python3
"""Capture Android Perfetto through adb and save the trace on the host."""
import argparse
import json
import re
from pathlib import Path
import subprocess
import time

GPU_SOURCE = r"gpu\.renderstages(?:\.[A-Za-z0-9_-]+)*"

PROPERTIES = (
    "ro.build.fingerprint", "ro.build.type", "ro.build.version.release",
    "ro.build.version.incremental", "ro.product.model", "ro.soc.model",
    "ro.boot.verifiedbootstate",
    "debug.renderengine.kawase2_final_lag_sharing",
    "debug.renderengine.kawase2_reuse_unchanged",
    "debug.renderengine.kawase2_incremental_blur",
    "debug.renderengine.kawase2_buffer_reuse",
    "debug.renderengine.kawase2_exact_buffer_reuse",
    "debug.sf.kawase2_buffer_uids",
)


def config(duration_ms: int, gpu_names: list[str]) -> str:
    gpu = "\n".join(
        f'data_sources {{ config {{ name: "{name}" }} }}' for name in gpu_names
    )
    return f"""
duration_ms: {duration_ms}
buffers {{ size_kb: 65536 fill_policy: RING_BUFFER }}
data_sources {{ config {{
  name: "linux.ftrace"
  ftrace_config {{
    ftrace_events: "sched/sched_switch"
    ftrace_events: "sched/sched_wakeup"
    ftrace_events: "sched/sched_waking"
    ftrace_events: "power/cpu_frequency"
    atrace_categories: "gfx"
  }}
}} }}
data_sources {{ config {{
  name: "linux.process_stats"
  process_stats_config {{ scan_all_processes_on_start: true }}
}} }}
data_sources {{ config {{ name: "android.surfaceflinger.frametimeline" }} }}
{gpu}
data_sources {{ config {{
  name: "android.power"
  android_power_config {{
    battery_poll_ms: 250
    collect_power_rails: true
  }}
}} }}
""".lstrip()


def main() -> None:
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--serial", required=True)
    cli.add_argument("--out", type=Path, required=True)
    cli.add_argument("--seconds", type=float, default=15)
    cli.add_argument("--warm-command", help="optional finite command passed to adb shell")
    cli.add_argument("--warm-seconds", type=float, default=0)
    cli.add_argument("--workload-command", help="optional finite command passed to adb shell")
    cli.add_argument("--lead-seconds", type=float, default=1)
    cli.add_argument("--gpu-source", action="append", default=[],
                     help="exact gpu.renderstages data source name; repeatable")
    cli.add_argument("--adb", default="adb")
    args = cli.parse_args()
    if not 2 <= args.seconds <= 600 or not 0 <= args.lead_seconds < args.seconds:
        cli.error("use a 2–600 s capture with 0 <= lead-seconds < seconds")
    if not 0 <= args.warm_seconds <= 600:
        cli.error("use 0–600 s for the optional manual warmup")
    if any(not re.fullmatch(GPU_SOURCE, name) for name in args.gpu_source):
        cli.error("GPU source must be gpu.renderstages or a valid suffixed variant")

    adb = [args.adb, "-s", args.serial]
    subprocess.run([*adb, "get-state"], check=True, timeout=10)
    args.out.mkdir(parents=True, exist_ok=False)

    def snapshot(name: str, argv: list[str]) -> str:
        try:
            result = subprocess.run([*adb, *argv], capture_output=True, text=True, timeout=10)
            output = f"exit={result.returncode}\n{result.stdout}{result.stderr}"
        except subprocess.TimeoutExpired:
            output = "unavailable: command timed out\n"
        (args.out / f"{name}.txt").write_text(output)
        return output

    meta = {
        "seconds": args.seconds,
        "lead_seconds": args.lead_seconds,
        "warm_seconds": args.warm_seconds,
        "warm_command_configured": args.warm_command is not None,
        "workload_command_configured": args.workload_command is not None,
    }
    meta_path = args.out / "capture.json"
    meta_path.write_text(json.dumps(meta, indent=2) + "\n")
    if args.warm_command:
        subprocess.run([*adb, "shell", args.warm_command], check=True, timeout=600)
    if args.warm_seconds:
        time.sleep(args.warm_seconds)
    snapshot("properties", ["shell", "; ".join(f"echo {key}=$(getprop {key})" for key in PROPERTIES)])
    snapshot("thermal-before", ["shell", "dumpsys thermalservice"])
    snapshot("battery-before", ["shell", "dumpsys battery"])

    trace_config = args.out / "trace-config.pbtxt"
    sources = snapshot("perfetto-sources", ["shell", "perfetto --query"])
    discovered = sorted(set(re.findall(rf"(?<![\w.-]){GPU_SOURCE}(?![\w.-])", sources)))
    requested = list(dict.fromkeys(args.gpu_source)) or discovered or ["gpu.renderstages"]
    meta["gpu_sources_discovered"] = discovered
    meta["gpu_sources_requested"] = requested
    meta["gpu_source_selection"] = "explicit" if args.gpu_source else "discovered" if discovered else "generic_fallback"
    meta_path.write_text(json.dumps(meta, indent=2) + "\n")
    trace_config.write_text(config(round(args.seconds * 1000), requested))
    trace = args.out / "capture.pftrace"
    error = args.out / "capture.stderr.txt"
    workload = None
    with trace_config.open("rb") as source, trace.open("wb") as sink, error.open("wb") as stderr:
        with subprocess.Popen(
            [*adb, "shell", "-T", "perfetto", "--txt", "-c", "-", "-o", "-"],
            stdin=source, stdout=sink, stderr=stderr,
        ) as proc:
            start = time.monotonic()
            try:
                if args.workload_command:
                    time.sleep(args.lead_seconds)
                    if proc.poll() is not None:
                        raise RuntimeError(f"Perfetto exited before the workload; inspect {error}")
                    meta["workload_start_offset_s"] = time.monotonic() - start
                    workload = subprocess.Popen([*adb, "shell", args.workload_command])
                meta["perfetto_exit"] = proc.wait(timeout=args.seconds + 30)
                if workload:
                    meta["workload_finished_by_capture_end"] = workload.poll() is not None
                    meta["workload_exit"] = workload.wait(timeout=10)
            finally:
                for child in (workload, proc):
                    if child and child.poll() is None:
                        child.terminate()
                        try:
                            child.wait(timeout=2)
                        except subprocess.TimeoutExpired:
                            child.kill()
                            child.wait()
                meta_path.write_text(json.dumps(meta, indent=2) + "\n")
    snapshot("thermal-after", ["shell", "dumpsys thermalservice"])
    snapshot("battery-after", ["shell", "dumpsys battery"])
    if meta["perfetto_exit"] or not trace.stat().st_size:
        raise SystemExit(f"No usable trace. Inspect {error} and perfetto-sources.txt.")
    if workload and meta["workload_exit"]:
        raise SystemExit("The workload exited unsuccessfully. A trace was saved for diagnosis.")
    print(trace)


if __name__ == "__main__":
    main()
