#!/usr/bin/env python3
import csv
import sys
from collections import defaultdict
from statistics import median, quantiles

paired = defaultdict(lambda: defaultdict(list))
with open(sys.argv[1], newline="") as stream:
    for row in csv.DictReader(stream):
        pair = row["scenario"], row["block"], row["pair"]
        paired[pair][row["variant"]].append(float(row["ns_per_call"]))

sessions = defaultdict(list)
for (scenario, block, pair), variants in paired.items():
    if set(variants) != {"baseline", block} or any(len(values) != 2 for values in variants.values()):
        raise SystemExit(f"Incomplete ABBA block {scenario}, {block}, {pair}")
    baseline = median(variants["baseline"])
    opponent = median(variants[block])
    sessions[scenario, block].append((baseline, opponent, 100 * (opponent / baseline - 1)))

print("scenario,variant,pairs,baseline_median_ns,variant_median_ns,median_delta_pct,q1_delta_pct,q3_delta_pct")
for (scenario, variant), samples in sessions.items():
    baseline, opponent, deltas = zip(*samples)
    q1, _, q3 = quantiles(deltas, method="inclusive")
    print(f"{scenario},{variant},{len(samples)},{median(baseline):.2f},{median(opponent):.2f},"
          f"{median(deltas):+.2f},{q1:+.2f},{q3:+.2f}")
