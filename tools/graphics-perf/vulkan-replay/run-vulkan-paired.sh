#!/bin/sh
set -eu

if [ "$#" -ne 4 ]; then
    printf '%s\n' "Usage: $0 REPLAY_BINARY SPIRV_DIRECTORY OUTPUT_DIRECTORY CPU_LIST" >&2
    exit 2
fi

replay=$1
shaders=$2
output=$3
cpu_list=$4
here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
mkdir -p "$output"

for repetition in 1 2; do
    for variant in force-core stamp; do
        prefix="$output/$variant-$repetition"
        printf 'Running %s repetition %s on CPUs %s\n' "$variant" "$repetition" "$cpu_list"
        if ! taskset -c "$cpu_list" "$replay" --shaders "$shaders" --require-shared \
                --measure-shared "--$variant" --samples 40 --csv "$prefix.csv" \
                > "$prefix.txt" 2>&1; then
            cat "$prefix.txt" >&2
            exit 1
        fi
        tail -n 1 "$prefix.txt"
    done
done

for variant in force-core stamp; do
    python3 "$here/kawase-vulkan-stats.py" "$output/$variant-1.csv" "$output/$variant-2.csv" \
        > "$output/$variant-stats.md"
done
