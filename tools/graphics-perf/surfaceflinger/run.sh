#!/usr/bin/env bash
set -euo pipefail

kit_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
checkout="$(git -C "$kit_dir" rev-parse --show-toplevel)"
build="$(mktemp -d)"
trap 'rm -rf -- "$build"' EXIT

source_path="services/surfaceflinger/CompositionEngine/src/Output.cpp"
baseline="${BASELINE_OUTPUT:-"$build/baseline-Output.cpp"}"
candidate="${PATCHED_OUTPUT:-"$build/patched-Output.cpp"}"
if [[ -z "${BASELINE_OUTPUT:-}" ]]; then
    git -C "$checkout" show "593e3052380a5890d9c5fcefcda1e7275f6a2c01:$source_path" > "$baseline"
fi
if [[ -z "${PATCHED_OUTPUT:-}" ]]; then
    if ! git -C "$checkout" show "0cd0f223522e4f139bbb69d1c5cea339f51085f7:$source_path" > "$candidate"; then
        echo 'Fetch perf/surfaceflinger-clean-damage from the fork, or set PATCHED_OUTPUT.' >&2
        exit 1
    fi
fi

python3 "$kit_dir/extract.py" "$baseline" "$candidate" "$build/damage.inc"
flags=(-O3)
if [[ "${SANITIZE:-0}" == "1" ]]; then
    flags=(-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
fi
"${CXX:-g++}" "${flags[@]}" -std=c++20 \
    -I"$build" -I"$kit_dir/host" -I"$checkout/libs/ui/include" \
    -I"$checkout/libs/ui/include_private" -I"$checkout/libs/math/include" \
    "$checkout/libs/ui/Region.cpp" "$checkout/libs/ui/Rect.cpp" \
    "$kit_dir/benchmark.cpp" -o "$build/region-damage"

command=("$build/region-damage")
if [[ -n "${CPU:-}" ]]; then command=(taskset -c "$CPU" "${command[@]}"); fi
"${command[@]}" "$@"
