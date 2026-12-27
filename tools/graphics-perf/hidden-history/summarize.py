"""Check baseline/candidate history parity and report median host timings."""

import csv
from pathlib import Path
from statistics import median
import sys

with Path(sys.argv[1]).open() as stream:
    rows = list(csv.DictReader(stream))

pairs = {}
for row in rows:
    key = row["workload"], int(row["repeat"])
    pair = pairs.setdefault(key, {})
    assert row["variant"] not in pair, row
    pair[row["variant"]] = row

workloads = {row["workload"] for row in rows}
assert workloads == {"hidden-one", "hidden-many", "visible-steady", "visibility-change"}
assert len(pairs) == len(workloads) * len({repeat for _, repeat in pairs})
for key, pair in pairs.items():
    for field in ("record_calls", "property_calls", "history_signature"):
        assert pair["baseline"][field] == pair["updated"][field], (key, field, pair)

print("Workload            records/frame  property/frame  CPU ns/frame         wall ns/frame")
for workload in dict.fromkeys(row["workload"] for row in rows):
    baseline = [row for row in rows if row["workload"] == workload and row["variant"] == "baseline"]
    updated = [row for row in rows if row["workload"] == workload and row["variant"] == "updated"]

    def medians(field):
        return " -> ".join(f"{median(float(row[field]) for row in group):.1f}"
                           for group in (baseline, updated))

    print(f"{workload:20} {baseline[0]['record_calls']:13} {baseline[0]['property_calls']:15} "
          f"{medians('cpu_ns_per_frame'):21} {medians('wall_ns_per_frame')}")
