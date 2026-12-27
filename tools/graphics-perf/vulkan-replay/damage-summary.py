#!/usr/bin/env python3
"""Summarize the Vulkan damage replay's balanced, paired three-way comparisons."""

import argparse
import csv
import itertools
import random
import statistics
import sys
from collections import Counter, defaultdict

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("csv")
parser.add_argument("--ci", action="store_true",
                    help="append percentile 95%% intervals across balanced blocks of six pairs")
args = parser.parse_args()

metrics = ("host_submit_to_fence_us", "process_cpu_record_to_fence_us", "device_timestamp_us")
groups = defaultdict(lambda: defaultdict(list))
with open(args.csv, newline="", encoding="utf-8") as raw:
    for row in csv.DictReader(raw):
        groups[row["case"]][int(row["pair"])].append(row)

writer = csv.writer(sys.stdout, lineterminator="\n")
fields = ("case", "metric", "pairs", "candidate", "baseline_median_us", "stamp_median_us",
          "candidate_median_us", "paired_reduction_vs_baseline_pct", "paired_reduction_vs_stamp_pct")
if args.ci:
    fields += ("baseline_ci95_low_pct", "baseline_ci95_high_pct",
               "stamp_ci95_low_pct", "stamp_ci95_high_pct")
writer.writerow(fields)


def balanced_blocks(orders):
    expected = set(orders)
    period = len(expected)
    for start in range(0, len(orders), period):
        if set(orders[start:start + period]) != expected:
            raise ValueError("each consecutive block must include all six orders")


def bootstrap(gains, seed=34901, samples=4000):
    blocks = [gains[start:start + 6] for start in range(0, len(gains), 6)]
    if len(blocks) < 2:
        return ("", "")
    rng = random.Random(seed)
    estimates = []
    for _ in range(samples):
        sample = [value for _ in blocks for value in rng.choice(blocks)]
        estimates.append(100 * statistics.median(sample))
    estimates.sort()
    return tuple(f"{estimates[int(samples * percentile)]:.2f}"
                 for percentile in (0.025, 0.975))

for case, pairs in groups.items():
    ordered = [sorted(group, key=lambda row: int(row["order"])) for _, group in sorted(pairs.items())]
    assert all([int(row["order"]) for row in group] == [0, 1, 2] for group in ordered)
    orders = [tuple(row["variant"] for row in group) for group in ordered]
    order_counts = Counter(orders)
    variants = set(next(iter(order_counts)))
    candidate = (variants - {"baseline", "stamp"}).pop()
    assert set(order_counts) == set(itertools.permutations(variants))
    assert len(set(order_counts.values())) == 1
    if args.ci:
        balanced_blocks(orders)
    pairs = [{row["variant"]: row for row in group} for group in ordered]
    for metric in metrics:
        def series(variant):
            return [float(group[variant][metric]) if group[variant][metric] else None
                    for group in pairs]

        def median(values):
            return "" if None in values else f"{statistics.median(values):.3f}"

        baseline, stamp, trial = [series(variant) for variant in ("baseline", "stamp", candidate)]

        gains = [None if None in reference or None in trial else
                 [1 - t / r for t, r in zip(trial, reference)]
                 for reference in (baseline, stamp)]
        reductions = ["" if gain is None else f"{100 * statistics.median(gain):.2f}"
                      for gain in gains]
        intervals = [bound for gain in gains
                     for bound in (("", "") if gain is None else bootstrap(gain))] if args.ci else []
        writer.writerow((case, metric, len(pairs), candidate, median(baseline), median(stamp),
                         median(trial), *reductions, *intervals))
