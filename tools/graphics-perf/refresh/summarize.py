"""Check differential fallback behavior and report median host timings."""

import csv
from pathlib import Path
from statistics import median
import sys

with Path(sys.argv[1]).open() as stream:
    rows = list(csv.DictReader(stream))

expectations = {
    "small-damage": (157, 0, 0, 157),
    "full-damage-resume": (58, 0, 1, 57),
    "topology-change": (157, 0, 100, 57),
}

groups = {}
for row in rows:
    key = row["workload"], int(row["rep"])
    pair = groups.setdefault(key, {})
    assert row["variant"] not in pair, row
    pair[row["variant"]] = row

workloads = dict.fromkeys(row["workload"] for row in rows)
repetitions = {rep for _, rep in groups}
assert len(workloads) == 18, workloads
assert len(groups) == len(workloads) * len(repetitions), len(groups)
fields = "over_60_fallback", "at_most_60_fallback"
for (workload, rep), pair in groups.items():
    baseline = pair["baseline"]
    updated = pair["updated"]
    for name in ("delegated_scoring", "score_signature"):
        assert baseline[name] == updated[name], (workload, rep, name, pair)
    fallback = tuple(int(row[field]) for row in (baseline, updated) for field in fields)
    if workload in expectations:
        assert fallback == expectations[workload], (workload, rep, fallback)
    else:
        assert fallback[:2] == fallback[2:], (workload, rep, fallback)

print("Workload               120 Hz frames  <=60 Hz frames  delegated  CPU ns/update    wall ns/update")
for workload in workloads:
    baseline = [row for row in rows if row["workload"] == workload and row["variant"] == "baseline"]
    updated = [row for row in rows if row["workload"] == workload and row["variant"] == "updated"]

    def medians(field):
        return " -> ".join(f"{median(float(row[field]) for row in group):.1f}"
                           for group in (baseline, updated))

    def counts(field):
        return " -> ".join(group[0][field] for group in (baseline, updated))

    print(f"{workload:22} {counts(fields[0]):14} {counts(fields[1]):14} "
          f"{baseline[0]['delegated_scoring']:9} {medians('cpu_ns_per_update'):16} "
          f"{medians('wall_ns_per_update')}")
