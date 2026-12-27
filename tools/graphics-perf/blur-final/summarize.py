#!/usr/bin/env python3
"""Summarize paired timing reductions with six-order block bootstrap intervals."""

import argparse
from collections import defaultdict
import csv
from pathlib import Path
import sys

import numpy as np


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("raw", nargs="+", type=Path)
    args = parser.parse_args()
    blocks = defaultdict(list)
    for file in args.raw:
        data = defaultdict(lambda: defaultdict(dict))
        with file.open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                group = data[row["workload"]][int(row["pair"])]
                if row["mode"] in group:
                    parser.error(f"{file}: repeated variant in group {row['pair']}")
                group[row["mode"]] = row
        for workload, groups in data.items():
            ordered = [groups[index] for index in sorted(groups)]
            if len(ordered) < 6 or len(ordered) % 6 or list(sorted(groups)) != list(range(len(groups))):
                parser.error(f"{file}: missing or incomplete groups for {workload}")
            if any(set(group) != {"upstream", "half-area", "stamp"} for group in ordered):
                parser.error(f"{file}: missing variants for {workload}")
            for index in range(0, len(ordered), 6):
                block = ordered[index:index + 6]
                orders = {tuple(sorted(group, key=lambda mode: int(group[mode]["order"])))
                          for group in block}
                if len(orders) != 6:
                    parser.error(f"{file}: unbalanced execution orders for {workload}")
                blocks[workload].append(block)
    rng = np.random.default_rng(71)
    writer = csv.writer(sys.stdout)
    writer.writerow(("workload", "groups", "metric", "base", "median_reduction_pct",
                     "bootstrap_95_low_pct", "bootstrap_95_high_pct"))
    for workload, timings in blocks.items():
        indices = rng.integers(len(timings), size=(10000, len(timings)))
        for metric in ("wall_us", "process_cpu_us"):
            for base in ("upstream", "half-area"):
                reductions = np.array([
                    [100 * (1 - float(group["stamp"][metric]) / float(group[base][metric]))
                     for group in block] for block in timings
                ])
                resampled = reductions[indices].reshape(10000, reductions.size)
                estimate = np.median(reductions)
                low, high = np.percentile(np.median(resampled, axis=1), (2.5, 97.5))
                writer.writerow((workload, reductions.size, metric, base,
                                 f"{estimate:.2f}", f"{low:.2f}", f"{high:.2f}"))


if __name__ == "__main__":
    main()
