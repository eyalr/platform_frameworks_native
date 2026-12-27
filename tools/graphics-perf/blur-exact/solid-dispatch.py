#!/usr/bin/env python3
"""Measure the replay's Python-only dispatch overhead on an existing solid hit."""

import argparse
from pathlib import Path
import statistics
import sys
import time
from types import SimpleNamespace

sys.dont_write_bytecode = True

from replay import Baseline, CLEAN, CANDIDATE, load


def sample(replay_type, mode, iterations):
    run = replay_type.__new__(replay_type)
    run.mode = mode
    run.pipe = SimpleNamespace(index=0, texels=0)
    run.proof = (-1, ((0, 0, 1081, 2401, 60), .2))
    run.input_proof = None
    source = SimpleNamespace(solid=.2, protected=False, front=False, shared=False)
    frame = 0, 0, 1081, 2401, 60
    start = time.thread_time_ns()
    for number in range(iterations):
        run.begin(number, frame, source)
        run.finish()
    elapsed = time.thread_time_ns() - start
    assert run.hit and run.path == "solid-hit" and run.pipe.texels == 0
    return elapsed / iterations


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iterations", type=int, default=250000)
    parser.add_argument("--pairs", type=int, default=22)
    parser.add_argument("--candidate", type=Path, default=Path(__file__).with_name("exact.py"))
    args = parser.parse_args()
    candidate = load("candidate_dispatch", args.candidate)
    samples = []
    for pair in range(args.pairs):
        modes = ((Baseline, CLEAN), (candidate.Exact, CANDIDATE))
        if pair % 2:
            modes = reversed(modes)
        observations = {mode: sample(replay, mode, args.iterations) for replay, mode in modes}
        samples.append((observations[CLEAN], observations[CANDIDATE]))
    clean = statistics.median(row[0] for row in samples)
    exact = statistics.median(row[1] for row in samples)
    paired = statistics.median(right - left for left, right in samples)
    print(f"{len(samples)} paired samples × {args.iterations:,} iterations each")
    print(f"Python thread CPU {clean:.1f} ns → {exact:.1f} ns per solid hit, "
          f"{paired:+.1f} ns paired cost")


if __name__ == "__main__":
    main()
