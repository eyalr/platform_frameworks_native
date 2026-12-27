#!/usr/bin/env python3
"""Run interleaved cache benchmarks and summarize paired host timings."""

import argparse
import csv
import io
import os
import pathlib
import statistics
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--cpu", type=int, default=5)
parser.add_argument("--repetitions", type=int, default=15)
parser.add_argument("--output", type=pathlib.Path, required=True)
parser.add_argument("--controls-only", action="store_true")
args = parser.parse_args()

root = pathlib.Path(__file__).resolve().parent.parent
modes = ("upstream", "fork", "candidate")
scenes = ((3, "simple"), (12, "mixed"), (32, "mixed"))
iterations = {"hit": 120_000, "lookup-miss": 5_000_000}
if not args.controls_only:
    iterations.update({"update": 75_000, "rotate": 75_000})
fields = ("scenario", "layers", "scene", "iterations", "hits", "add_calls", "ns_op",
          "allocations_op", "allocated_bytes_op")


def run(mode, scenario, layer_count, scene, length, measurement):
    build = pathlib.Path(os.environ.get("BENCH_BUILD_ROOT", root / "build"))
    binary = "benchmark" if measurement == "time" else "count-allocations"
    benchmark = build / mode / binary
    command = ["taskset", "-c", str(args.cpu), str(benchmark), scenario, str(layer_count), scene,
               str(length)]
    values = subprocess.check_output(command, text=True)
    return next(csv.DictReader(io.StringIO(",".join(fields) + "\n" + values)))


def report(scenario, layers, scene, times, allocations):
    medians = [statistics.median(times[mode]) for mode in modes]
    paired = [statistics.median([c / b - 1 for b, c in zip(times[mode], times["candidate"])]) * 100
              for mode in modes[:2]]
    allocs = [float(allocations[mode]["allocations_op"]) for mode in modes]
    print(f"{layers:2} {scene:6} {scenario:11}  "
          f"{medians[0]:8.1f} {medians[1]:8.1f} {medians[2]:8.1f}   "
          f"{paired[0]:+6.1f}% {paired[1]:+6.1f}%   {allocs[0]:5.2f} {allocs[1]:5.2f} {allocs[2]:5.2f}",
          flush=True)


with args.output.open("w", newline="") as stream:
    writer = csv.DictWriter(stream, fieldnames=("mode", "measurement", "round", *fields))
    writer.writeheader()
    print("                                         ns/op                Paired change       allocs/op")
    print("Layers Scene  Path           Upstream     Fork Candidate   vs upstream vs fork    Up    Fork   Cand")
    for layers, scene in scenes:
        for scenario, length in iterations.items():
            times = {mode: [] for mode in modes}
            for round_i in range(args.repetitions):
                offset = round_i % len(modes)
                order = modes[offset:] + modes[:offset]
                if (round_i // len(modes)) % 2:
                    order = order[::-1]
                for mode in order:
                    row = run(mode, scenario, layers, scene, length, "time")
                    writer.writerow(dict(mode=mode, measurement="time", round=round_i, **row))
                    times[mode].append(float(row["ns_op"]))
                stream.flush()
            allocations = {}
            for mode in modes:
                row = run(mode, scenario, layers, scene, 12000, "alloc")
                writer.writerow(dict(mode=mode, measurement="alloc", round=0, **row))
                allocations[mode] = row
            stream.flush()
            report(scenario, layers, scene, times, allocations)
