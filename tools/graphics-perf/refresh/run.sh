#!/usr/bin/env bash
set -euo pipefail

if (( $# != 2 )); then
  echo "Usage: $0 BASELINE_SOURCE UPDATED_SOURCE" >&2
  exit 2
fi

samples=${SAMPLES:-7}
batch_repeats=${BATCH_REPEATS:-2000}
if ! [[ $samples =~ ^[1-9][0-9]*$ && $batch_repeats =~ ^[1-9][0-9]*$ ]]; then
  echo "SAMPLES and BATCH_REPEATS must be positive integers" >&2
  exit 2
fi

lab=$(cd "$(dirname "$0")" && pwd)
source_base=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

for variant in baseline updated; do
  root=$1
  shift
  python3 "$lab/extract.py" "$root" > "$work/production.inc"
  flags=()
  if [[ $variant == updated ]]; then
    flags+=(-DUPDATED)
  fi
  "${CXX:-c++}" -std=c++20 -O3 -DNDEBUG -Wall -Wextra -Wno-sign-compare \
    "${flags[@]}" -I"$work" -I"$source_base/include" "$lab/bench.cpp" -o "$work/$variant"
done

workloads=(small-damage full-damage timed-video explicit-video category touch idle power-on
           same-stack-motion other-stack unknown-damage full-damage-resume floor-only hidden multi-display virtual-follower topology-change off)
echo "variant,workload,rep,over_60_fallback,at_most_60_fallback,delegated_scoring,score_signature,wall_ns_per_update,cpu_ns_per_update"
for ((rep = 1; rep <= samples; ++rep)); do
  variants=(baseline updated)
  if (( rep % 2 == 0 )); then variants=(updated baseline); fi
  for workload in "${workloads[@]}"; do
    for variant in "${variants[@]}"; do
      "$work/$variant" "$variant" "$workload" "$rep" "$batch_repeats"
    done
  done
done
