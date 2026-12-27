#!/usr/bin/env bash
set -euo pipefail

if (( $# < 2 || $# > 3 )); then
    echo "Usage: $0 PREVIOUS_NATIVE_ROOT CANDIDATE_NATIVE_ROOT [benchmark]" >&2
    exit 1
fi
host_dir="$(cd -- "$(dirname -- "$0")" && pwd)"
build="$(mktemp -d)"
trap 'rm -rf -- "$build"' EXIT
previous_re="$1/libs/renderengine"
candidate_re="$2/libs/renderengine"
python3 "$host_dir/extract.py" "$previous_re/skia/SkiaRenderEngine.cpp" \
    "$candidate_re/skia/SkiaRenderEngine.cpp" > "$build/renderengine_keys.inc"
"${CXX:-c++}" -std=c++20 -O3 -Wall -Wextra -Werror \
    -I "$build" -isystem "${FTL_ROOT:-$1/include}" -isystem "${MATH_ROOT:-$1/libs/math/include}" \
    -I "$candidate_re/skia/filters" -I "$previous_re/skia/filters" \
    "$host_dir/check.cpp" -o "$build/check"
"$build/check" "${@:3}"
