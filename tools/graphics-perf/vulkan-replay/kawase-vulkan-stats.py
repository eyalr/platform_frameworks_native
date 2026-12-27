#!/usr/bin/env python3
"""Summarize paired Vulkan records with within-repetition bootstrap intervals."""

import argparse
import csv
import math
import random
import statistics
from collections import defaultdict
from pathlib import Path

METRICS = {
    "Process CPU": "process_cpu_record_to_fence_us",
    "Device timestamp": "device_timestamp_us",
}


def paired_reductions(path):
    rows = defaultdict(dict)
    with path.open(newline="") as data:
        for row in csv.DictReader(data):
            group = rows[row["case"], int(row["pair"])]
            if row["variant"] in group:
                raise ValueError(f"{path}: duplicate {row['case']} pair {row['pair']}")
            group[row["variant"]] = row
    if not rows:
        raise ValueError(f"{path}: no timing rows")
    reductions = defaultdict(list)
    for (case, pair), variants in rows.items():
        if "baseline" not in variants or len(variants) != 2:
            raise ValueError(f"{path}: incomplete or ambiguous {case} pair {pair}")
        baseline = variants.pop("baseline")
        variant, candidate = variants.popitem()
        if {baseline["order"], candidate["order"]} != {"0", "1"}:
            raise ValueError(f"{path}: invalid order in {case} pair {pair}")
        for label, field in METRICS.items():
            if not baseline[field] and not candidate[field]:
                continue
            first, second = float(baseline[field]), float(candidate[field])
            if not math.isfinite(first) or not math.isfinite(second) or first <= 0 or second < 0:
                raise ValueError(f"{path}: invalid {field} in {case} pair {pair}")
            reductions[case, variant, label].append(100 * (first - second) / first)
    return reductions


def interval(strata, draws, rng):
    estimate = statistics.median(value for stratum in strata for value in stratum)
    bootstrapped = sorted(
        statistics.median(
            value for stratum in strata for value in rng.choices(stratum, k=len(stratum)))
        for _ in range(draws)
    )
    lower = bootstrapped[round(0.025 * (draws - 1))]
    upper = bootstrapped[round(0.975 * (draws - 1))]
    return estimate, lower, upper


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", nargs="+", type=Path)
    parser.add_argument("--draws", default=10_000, type=int)
    args = parser.parse_args()
    if args.draws < 100:
        parser.error("--draws must be at least 100")
    rng = random.Random(152523)
    runs = [(path.stem, paired_reductions(path)) for path in args.csv]
    pooled = defaultdict(list)
    for _, reductions in runs:
        for key, samples in reductions.items():
            pooled[key].append(samples)

    print("Positive values are reductions from the matched baseline. "
          "Intervals resample whole pairs within each repetition.\n")
    print("| Repetition | Case | Variant | Metric | Pairs | Median reduction | 95% interval |")
    print("| --- | --- | --- | --- | ---: | ---: | ---: |")
    summary = [(name, {key: [values] for key, values in groups.items()}) for name, groups in runs]
    summary.append(("Pooled", {key: values for key, values in pooled.items() if len(values) > 1}))
    for name, groups in summary:
        for (case, variant, metric), strata in sorted(groups.items()):
            median, lower, upper = interval(strata, args.draws, rng)
            print(f"| {name} | {case} | {variant} | {metric} | {sum(map(len, strata))} | "
                  f"{median:+.1f}% | {lower:+.1f}% to {upper:+.1f}% |")


if __name__ == "__main__":
    main()
