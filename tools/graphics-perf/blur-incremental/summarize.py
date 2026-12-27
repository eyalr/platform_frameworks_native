#!/usr/bin/env python3
"""Report paired reductions and block-bootstrap intervals from blur replay CSVs."""
import argparse
from collections import defaultdict
import csv
import random
from statistics import median


def read_groups(paths):
    groups = defaultdict(lambda: defaultdict(dict))
    for file_index, path in enumerate(paths):
        with open(path, newline="", encoding="utf-8") as stream:
            for row in csv.DictReader(stream):
                frame = row.get("frame") or row["pair"]
                cpu = row.get("cpu_us") or row["process_cpu_us"]
                writes = row.get("pass_writes") or row["blur_pass_writes"]
                key = file_index, int(frame)
                groups[row["workload"]][key][row["mode"]] = (
                    float(row["wall_us"]), float(cpu), int(writes))
    return groups


def bootstrap(groups, randomizer, samples):
    estimates = []
    for _ in range(samples):
        paired = [item for blocks in groups
                  for _ in blocks for item in randomizer.choice(blocks)]
        estimates.append(100 * median(paired))
    estimates.sort()
    return estimates[int(samples * .025)], estimates[int(samples * .975)]


def compare(workload, frames, mode, baseline, n_bootstrap, randomizer):
    mode_counts = defaultdict(int)
    for (file_id, _), frame in frames.items():
        mode_counts[file_id] = max(mode_counts[file_id], len(frame))
    for index, metric in enumerate(("wall", "cpu", "writes")):
        in_files = defaultdict(list)
        for (file_id, _), frame in sorted(frames.items()):
            if mode in frame and baseline in frame and frame[baseline][index] > 0:
                reduction = 1 - frame[mode][index] / frame[baseline][index]
                in_files[file_id].append(reduction)
        blocks = []
        for file_id, values in in_files.items():
            count = mode_counts[file_id]
            period = 8 if count == 4 else 6
            blocks.append([values[i:i + period] for i in range(0, len(values), period)])
        all_values = [v for values in in_files.values() for v in values]
        if all_values:
            low, high = bootstrap(blocks, randomizer, n_bootstrap)
            reduction = 100 * median(all_values)
            print(f"{workload},{mode},{baseline},{metric},{len(all_values)},"
                  f"{reduction:.2f},{low:.2f},{high:.2f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", nargs="+")
    parser.add_argument("--bootstrap", type=int, default=2000)
    args = parser.parse_args()
    if args.bootstrap < 40:
        parser.error("--bootstrap must be at least 40")
    randomizer = random.Random(271828)
    print("workload,mode,baseline,metric,pairs,reduction_pct,ci95_low_pct,ci95_high_pct")
    for workload, frames in read_groups(args.csv).items():
        modes = {name for frame in frames.values() for name in frame}
        for mode in sorted(modes & {"incremental", "stacked", "reuse"}):
            for baseline in sorted(modes & {"upstream", "sharing", "branch"}):
                compare(workload, frames, mode, baseline, args.bootstrap, randomizer)


if __name__ == "__main__":
    main()
