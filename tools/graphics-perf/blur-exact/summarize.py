#!/usr/bin/env python3
"""Calculate paired timing changes and proof costs from complete replay runs."""

import argparse
from collections import defaultdict
import csv
import itertools
from pathlib import Path
import random
import statistics

STOCK, CLEAN, STAMP, CANDIDATE = "qpr2-stock", "android17-composition", "stamp-only", "candidate"
METRICS = ("process_cpu_us", "wall_us", "submit_thread_cpu_us")


def collect(path):
    workloads = defaultdict(lambda: defaultdict(dict))
    with path.open(newline="", encoding="utf-8") as file:
        for row in csv.DictReader(file):
            pair = workloads[row["workload"]][int(row["pair"])]
            if row["mode"] in pair:
                raise ValueError(f"Duplicate observation in {path}: {row}")
            pair[row["mode"]] = row
    if not workloads:
        raise ValueError(f"No paired observations in {path}")
    for name, pairs in workloads.items():
        permutations = set(itertools.permutations(pairs[0]))
        cycle = len(permutations)
        if sorted(pairs) != list(range(len(pairs))) or len(pairs) % cycle:
            raise ValueError(f"Missing or incomplete timing groups for {name} in {path}")
        for offset in range(0, len(pairs), cycle):
            orders = {tuple(sorted(pairs[i], key=lambda mode: int(pairs[i][mode]["order"])))
                      for i in range(offset, offset + cycle)}
            if orders != permutations:
                raise ValueError(f"Unbalanced orders for {name} at {offset} in {path}")
    return workloads


def saves(pair, mode, reference, metric):
    return 100 * (1 - float(pair[mode][metric]) / float(pair[reference][metric]))


def interval(samples, mode, reference, metric, cycle, count, rng):
    blocks_by_run = []
    values = []
    for run in samples:
        differences = [saves(pair, mode, reference, metric) for pair in run]
        values.extend(differences)
        blocks_by_run.append([differences[i:i + cycle] for i in range(0, len(run), cycle)])
    bootstraps = [statistics.median(
        value for blocks in blocks_by_run
        for block in rng.choices(blocks, k=len(blocks)) for value in block)
        for _ in range(count)]
    bootstraps.sort()
    return statistics.median(values), bootstraps[int(.025 * count)], bootstraps[int(.975 * count)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", nargs="+", type=Path)
    parser.add_argument("--resamples", type=int, default=10000)
    args = parser.parse_args()
    if args.resamples < 100:
        parser.error("--resamples must be at least 100")
    runs = [collect(path) for path in args.csv]
    if any(set(run) != set(runs[0]) for run in runs):
        parser.error("CSV files must have matching workloads")
    rng = random.Random(2182)
    for workload in runs[0]:
        samples = [[run[workload][i] for i in sorted(run[workload])] for run in runs]
        pairs = [pair for run in samples for pair in run]
        modes = tuple(mode for mode in (STOCK, CLEAN, STAMP, CANDIDATE) if mode in pairs[0])
        if any(set(pair) != set(modes) for pair in pairs):
            parser.error("CSV files must have matching modes")
        cycle = len(list(itertools.permutations(modes)))
        print(f"### {workload} ({len(pairs)} groups)")
        print()
        print("| Mode | Process CPU ms | Wall ms | Submitter CPU ms | Proof attempts | Mean proof writes | Mean cascade writes |")
        print("|---|---:|---:|---:|---:|---:|---:|")
        for mode in modes:
            medians = [statistics.median(float(pair[mode][metric]) for pair in pairs) / 1000
                       for metric in METRICS]
            attempts = sum(pair[mode]["path"].startswith("gpu-proof") for pair in pairs)
            extra = statistics.mean(int(pair[mode]["extra_writes"]) for pair in pairs)
            writes = statistics.mean(int(pair[mode]["cascade_draw_writes"]) for pair in pairs)
            times = " | ".join(f"{m:.3f}" for m in medians)
            print(f"| {mode} | {times} | {attempts} | {extra:,.0f} | {writes:,.0f} |")
        print()
        print("| Compared modes | Paired process CPU savings | Paired wall savings | Paired submitter CPU savings |")
        print("|---|---:|---:|---:|")
        for mode in modes[2:]:
            for reference in modes[:modes.index(mode)]:
                if mode == STAMP and reference == STOCK:
                    continue
                columns = []
                for metric in METRICS:
                    value, low, high = interval(samples, mode, reference, metric, cycle,
                                                args.resamples, rng)
                    columns.append(f"{value:+.2f}% [{low:+.2f}, {high:+.2f}]"
                                   if len(pairs) > cycle else f"{value:+.2f}%")
                print(f"| {mode} vs {reference} | {' | '.join(columns)} |")
        print()


if __name__ == "__main__":
    main()
