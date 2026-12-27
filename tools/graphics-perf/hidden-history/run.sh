#!/usr/bin/env bash
set -euo pipefail

if (($# != 2)); then
  echo "Usage: $0 BASELINE_SOURCE UPDATED_SOURCE" >&2
  exit 2
fi
samples=${SAMPLES:-7}
batches=${BATCHES:-120}
if ! [[ $samples =~ ^[1-9][0-9]*$ && $batches =~ ^[1-9][0-9]*$ ]]; then
  echo "SAMPLES and BATCHES must be positive integers" >&2
  exit 2
fi

lab=$(cd "$(dirname "$0")" && pwd)
source_base=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/android-base"
cat > "$work/android-base/expected.h" <<'HEADER'
#pragma once
#include <expected>
namespace android::base {
using std::expected;
using std::unexpected;
}
HEADER

for variant in baseline updated; do
  root=$1
  shift
  python3 "$lab/extract.py" "$root" > "$work/production.inc"
  flags=()
  if [[ $variant == updated ]]; then flags+=(-DUPDATED); fi
  "${CXX:-c++}" -std=c++23 -O3 -DNDEBUG -Wall -Wextra "${flags[@]}" \
    -I"$work" -I"$source_base/include" "$lab/bench.cpp" -o "$work/$variant"
done

workloads=(hidden-one hidden-many visible-steady visibility-change)
echo "variant,workload,repeat,record_calls,property_calls,wall_ns_per_frame,cpu_ns_per_frame,history_signature"
for (( rep = 1; rep <= samples; ++rep )); do
  variants=(baseline updated)
  if (( rep % 2 == 0 )); then variants=(updated baseline); fi
  for workload in "${workloads[@]}"; do
    for variant in "${variants[@]}"; do
      "$work/$variant" "$variant" "$workload" "$rep" "$batches"
    done
  done
done
