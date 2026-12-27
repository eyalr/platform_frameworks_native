#!/usr/bin/env bash
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "$here")"
mode="${1:-}"
gtest="${GTEST_SOURCE:-}"
fork="${FORK_SOURCE:?Set FORK_SOURCE to the fork baseline checkout}"
upstream="${UPSTREAM_SOURCE:?Set UPSTREAM_SOURCE to the upstream baseline checkout}"
candidate="${CANDIDATE_SOURCE:?Set CANDIDATE_SOURCE to the optimized checkout}"
ce=services/surfaceflinger/CompositionEngine
cache=ClientCompositionRequestCache
out="${BENCH_BUILD_ROOT:-$root/build}/$mode"
mkdir -p "$out"

case "$mode" in
    upstream) source="$upstream"; fork="$upstream";;
    fork) source="$fork";;
    candidate) source="$candidate";;
    *) echo 'usage: build.sh {upstream|fork|candidate}' >&2; exit 1;;
esac

python3 "$here/host-overlay.py" "$fork/$ce/include/compositionengine/LayerFE.h" "$out/include"
flags=(-std=c++20 -O3 -Wall -Wextra -Wno-unused-function -Wno-unknown-pragmas
    -I "$out/include"
    -I "$here/host"
    -I "$source/$ce/include"
    -I "$fork/$ce/include"
    -I "$fork/libs/renderengine/include"
    -I "$upstream/libs/renderengine/include"
    -I "$upstream/libs/math/include"
    -I "$upstream/libs/ui/include")
common=("$source/$ce/src/$cache.cpp" "$upstream/libs/ui/Rect.cpp")
"${CXX:-g++}" "${flags[@]}" -c "${common[0]}" -o "$out/cache.o"
"${CXX:-g++}" "${flags[@]}" -c "${common[1]}" -o "$out/rect.o"
objs=("$out/cache.o" "$out/rect.o")
"${CXX:-g++}" "${flags[@]}" "$here/benchmark.cpp" "${objs[@]}" -o "$out/benchmark"
"${CXX:-g++}" "${flags[@]}" -DTRACK_ALLOCATIONS -Wno-mismatched-new-delete \
    "$here/benchmark.cpp" "${objs[@]}" -o "$out/count-allocations"

if [[ -n "$gtest" ]]; then
    "${CXX:-g++}" "${flags[@]}" -pthread -I "$gtest/googletest/include" -I "$gtest/googletest" \
        "$gtest/googletest/src/gtest-all.cc" "$gtest/googletest/src/gtest_main.cc" \
        "$candidate/$ce/tests/${cache}Test.cpp" "${objs[@]}" -o "$out/unit-tests"
    "$out/unit-tests"
fi
