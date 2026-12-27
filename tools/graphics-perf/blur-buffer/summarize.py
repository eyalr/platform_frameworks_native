#!/usr/bin/env python3
"""Summarize balanced Kawase buffer replay pairs as Markdown."""

import argparse
from collections import Counter, defaultdict
import csv
import itertools
import random
import statistics


MODES = ("qpr2-stock", "d68ddee", "buffer-reuse")
METRICS = ("wall_us", "process_cpu_us", "submit_thread_cpu_us", "total_thread_cpu_us")
LABELS = ("Wall", "Process CPU", "Submit thread CPU", "Total submitter CPU")


def collect(path):
    workloads = defaultdict(lambda: defaultdict(dict))
    with open(path, newline="", encoding="utf-8") as stream:
        for row in csv.DictReader(stream):
            pair = workloads[row["workload"]][int(row["pair"])]
            if row["mode"] in pair:
                raise ValueError(f"Duplicate paired observation in {path}: {row}")
            pair[row["mode"]] = row
    if not workloads:
        raise ValueError(f"No paired observations in {path}")
    for workload, pairs in workloads.items():
        if sorted(pairs) != list(range(len(pairs))) or len(pairs) % 6:
            raise ValueError(f"Unbalanced work groups for {workload} in {path}")
        for offset in range(0, len(pairs), 6):
            orders = set()
            for index in range(offset, offset + 6):
                pair = pairs[index]
                if set(pair) != set(MODES) or {int(row["order"]) for row in pair.values()} != {0, 1, 2}:
                    raise ValueError(f"Invalid pair in {workload} in {path}: {pair}")
                orders.add(tuple(sorted(pair, key=lambda mode: int(pair[mode]["order"]))))
            if orders != set(itertools.permutations(MODES)):
                raise ValueError(f"Unequal ordering frequencies for {workload} in {path}: {orders}")
    return workloads


def percentile_interval(values):
    samples = sorted(values)
    return samples[int(.025 * len(samples))], samples[int(.975 * len(samples))]


def summarize(pairs_by_run, metric, resamples, rng):
    absolute = [[float(pair[mode][metric]) for run in pairs_by_run for pair in run]
                for mode in MODES]
    median_ms = [statistics.median(values) / 1000 for values in absolute]
    comparisons = []
    for baseline in MODES[:2]:
        blocks_by_run = []
        for run in pairs_by_run:
            changes = []
            for pair in run:
                reference = float(pair[baseline][metric])
                candidate = float(pair[MODES[-1]][metric])
                changes.append((100 * (1 - candidate / reference), candidate - reference))
            blocks_by_run.append([changes[i:i + 6] for i in range(0, len(changes), 6)])
        changes = list(itertools.chain.from_iterable(
            itertools.chain.from_iterable(blocks_by_run)))
        relative, delta = map(statistics.median, zip(*changes))
        relative_samples, delta_samples = [], []
        for _ in range(resamples):
            sample = list(itertools.chain.from_iterable(
                block for blocks in blocks_by_run for block in rng.choices(blocks, k=len(blocks))))
            ratio_sample, diff_sample = map(statistics.median, zip(*sample))
            relative_samples.append(ratio_sample)
            delta_samples.append(diff_sample)
        comparisons.append(((relative, *percentile_interval(relative_samples)),
                            (delta, *percentile_interval(delta_samples))))
    return median_ms, comparisons


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", nargs="+")
    parser.add_argument("--resamples", type=int, default=10000)
    args = parser.parse_args()
    if args.resamples < 100:
        parser.error("--resamples must be at least 100")
    runs = [collect(path) for path in args.csv]
    workloads = list(runs[0])
    if any(set(run) != set(workloads) for run in runs):
        raise ValueError("Each input CSV must cover the same workloads")
    rng = random.Random(2182)
    pooled = {}
    print("# GLES buffer replay timings")
    print()
    print("Absolute timings are per-frame medians. Relative reductions use paired medians.")
    print("Positive reductions indicate lower time. Brackets give 95% percentile intervals")
    print("from resampling consecutive six-group blocks within each input run.")
    print()
    print("| Workload | Metric | Stock (ms) | d68ddee (ms) | Buffer reuse (ms) | vs stock | vs d68ddee |")
    print("|---|---|---:|---:|---:|---:|---:|")
    for workload in workloads:
        pairs_by_run = [[run[workload][i] for i in sorted(run[workload])] for run in runs]
        for label, metric in zip(LABELS, METRICS):
            medians, comparisons = summarize(pairs_by_run, metric, args.resamples, rng)
            times = " | ".join(f"{ms:.3f}" for ms in medians)
            relative = " | ".join(f"{value:+.2f}% [{lo:+.2f}, {hi:+.2f}]"
                                  for (value, lo, hi), _ in comparisons)
            pooled[workload, label] = [delta for _, delta in comparisons]
            print(f"| {workload} | {label} | {times} | {relative} |")

    print()
    print("Absolute paired differences are candidate time minus baseline time.")
    print()
    print("| Workload | Metric | vs stock (µs) | vs d68ddee (µs) |")
    print("|---|---|---:|---:|")
    for (workload, label), deltas in pooled.items():
        times = " | ".join(f"{value:+.1f} [{lo:+.1f}, {hi:+.1f}]" for value, lo, hi in deltas)
        print(f"| {workload} | {label} | {times} |")

    print()
    print("Writes count modeled cascade RGBA8 draw fragments plus stamp clears. The common")
    print("composition column counts full-screen background and output plus overlay fragments.")
    print()
    print("| Workload | Paired groups | Candidate hits | Mean cascade writes, stock | "
          "d68ddee | Buffer reuse | Common composition writes |")
    print("|---|---:|---:|---:|---:|---:|---:|")
    for workload in workloads:
        pairs = [pair for run in runs for pair in run[workload].values()]
        writes = []
        for mode in MODES:
            writes.append(statistics.mean(int(pair[mode]["cascade_draw_writes"]) +
                                          int(pair[mode]["stamp_clear_texels"]) for pair in pairs))
        common = {int(row["screen_draw_writes"]) for pair in pairs for row in pair.values()}
        if len(common) != 1:
            raise ValueError(f"Composition writes vary for {workload}")
        hits = sum(pair[MODES[-1]]["path"] == "hit" for pair in pairs)
        print(f"| {workload} | {len(pairs)} | {hits} | {writes[0]:,.0f} | "
              f"{writes[1]:,.0f} | {writes[2]:,.0f} | {common.pop():,} |")

    if len(runs) > 1 and "streaming-app-full" in workloads:
        print()
        print("| Streaming allocation run | Metric | d68ddee (ms) | Buffer reuse (ms) | "
              "Paired difference (µs) |")
        print("|---|---|---:|---:|---:|")
        for run_number, run in enumerate(runs, 1):
            mapping = run["streaming-app-full"]
            pairs = [mapping[i] for i in sorted(mapping)]
            orders = Counter(row.get("allocation_order", "unspecified")
                             for pair in pairs for row in pair.values())
            if len(orders) != 1:
                raise ValueError(f"Allocation order varies within input {run_number}")
            order = next(iter(orders))
            for label, metric in zip(LABELS, METRICS):
                baseline = [float(pair[MODES[1]][metric]) for pair in pairs]
                candidate = [float(pair[MODES[2]][metric]) for pair in pairs]
                delta = statistics.median(b - a for a, b in zip(baseline, candidate))
                print(f"| {order} ({run_number}) | {label} | {statistics.median(baseline) / 1000:.3f} | "
                      f"{statistics.median(candidate) / 1000:.3f} | {delta:+.1f} |")


if __name__ == "__main__":
    main()
