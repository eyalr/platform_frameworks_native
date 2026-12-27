#!/usr/bin/env python3
"""Run matched dense GLES A/B and A/A controls on the same two pipelines."""
import argparse
import csv
import importlib.util
import itertools
from pathlib import Path
import random
import statistics
import sys
import time

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location(
    "damage_replay", Path(__file__).with_name("kawase-damage.py"))
replay = importlib.util.module_from_spec(spec)
spec.loader.exec_module(replay)
gl = replay.gl
stamp = replay.stamp

METRICS = ("dispatch_thread_cpu_us", "dispatch_process_cpu_us", "total_process_cpu_us",
           "dispatch_wall_us", "total_wall_us")
LABEL, WIDTH, HEIGHT, FRAME, SCENARIO = next(
    row for row in replay.WORKLOADS if row[0] == "dense-solid-fallback")


def submit(pipe, image, damage, treatment):
    if treatment:
        pipe.begin(FRAME, image, damage)
        pipe.propagate()
    else:
        stamp.StampPipeline.begin(pipe, FRAME, image)
        stamp.StampPipeline.propagate(pipe)


def preflight(pipes, scene):
    # Capture the issued program, viewport, scissor and draw stream without
    # modifying the actual timed path. FBO and texture names differ by design.
    names = ("glUseProgram", "glViewport", "glScissor", "glDrawArrays")
    originals = {name: getattr(gl, name) for name in names}
    traces = [[], []]
    active = None

    def monitor(name, fn):
        def call(*args):
            if active is not None:
                traces[active].append((name, args))
            return fn(*args)
        return call

    for name, fn in originals.items():
        setattr(gl, name, monitor(name, fn))
    bytes_compared = writes = draws = 0
    try:
        for frame in range(6):
            damage = scene.frame(frame)
            traces = [[], []]
            for active, pipe in enumerate(pipes):
                pipe.texels = 0
                submit(pipe, scene.image, damage, treatment=bool(active ^ (frame // 3)))
            active = None
            if pipes[0].texels != pipes[1].texels:
                raise AssertionError(f"unequal backing writes at preflight frame {frame}")
            if traces[0] != traces[1]:
                raise AssertionError(f"unequal draw command stream at preflight frame {frame}")
            for slot in (4, 5):
                bytes_compared += gl.compare(pipes[0], pipes[1], slot, f"dense crossover frame {frame}")
            writes += pipes[0].texels
            draws += sum(name == "glDrawArrays" for name, _ in traces[0])
        gl.gl_check()
    finally:
        for name, fn in originals.items():
            setattr(gl, name, fn)
    print(f"PASS {bytes_compared:,} RGBA8 byte pairs, {draws} identical draws and "
          f"{writes:,} pass writes per pipeline across six preflight frames", flush=True)


def trial(pipe, scene, damage, treatment):
    pipe.texels = 0
    wall_start = time.perf_counter_ns()
    cpu_start = time.process_time_ns()
    thread_start = time.thread_time_ns()
    submit(pipe, scene.image, damage, treatment)
    dispatch_thread = time.thread_time_ns() - thread_start
    dispatch_cpu = time.process_time_ns() - cpu_start
    dispatch_wall = time.perf_counter_ns() - wall_start
    gl.glFinish()
    total_cpu = time.process_time_ns() - cpu_start
    total_wall = time.perf_counter_ns() - wall_start
    if treatment and pipe.outcome != "full":
        raise AssertionError(f"dense control took unexpected path: {pipe.outcome}")
    return [ns / 1000 for ns in (dispatch_thread, dispatch_cpu, total_cpu,
                                dispatch_wall, total_wall)]


def schedule(count, rng):
    # Each four-block group tests both orders on both physical assignments.
    combinations = list(itertools.product(("ABBA", "BAAB"), (0, 1)))
    for _ in range(count // len(combinations)):
        rng.shuffle(combinations)
        yield from combinations


def confidence(values, resamples, rng):
    groups = [values[start:start + 4] for start in range(0, len(values), 4)]
    estimates = []
    for _ in range(resamples):
        sample = [item for _ in groups for item in rng.choice(groups)]
        estimates.append(statistics.median(sample))
    estimates.sort()
    return estimates[int(resamples * .025)], estimates[int(resamples * .975)]


def run_comparison(label, pipes, scene, args, writer):
    gains = [[] for _ in METRICS]
    series = {"A": [[] for _ in METRICS], "B": [[] for _ in METRICS]}
    label_seed = args.seed if label == "AB" else args.seed ^ 0x925D
    for block, (order, a_object) in enumerate(schedule(
            args.warmup_blocks + args.blocks, random.Random(label_seed))):
        damage = scene.frame(block)
        gl.glFinish()
        samples = {"A": [], "B": []}
        write_counts = []
        rows = []
        for position, arm in enumerate(order):
            resource = a_object if arm == "A" else 1 - a_object
            pipe = pipes[resource]
            values = trial(pipe, scene, damage, label == "AB" and arm == "B")
            samples[arm].append(values)
            write_counts.append(pipe.texels)
            rows.append((label, block - args.warmup_blocks, order, position, arm, resource,
                         pipe.texels, *(f"{value:.3f}" for value in values)))
        if len(set(write_counts)) != 1:
            raise AssertionError(f"{label} block {block} wrote unequal texel counts: {write_counts}")
        if block < args.warmup_blocks:
            continue
        writer.writerows(rows)
        for index, _ in enumerate(METRICS):
            a, b = ([row[index] for row in samples[arm]] for arm in ("A", "B"))
            gains[index].append(100 * (1 - statistics.mean(b) / statistics.mean(a)))
            series["A"][index].extend(a)
            series["B"][index].extend(b)
    gl.gl_check()
    for index, metric in enumerate(METRICS):
        distribution = gains[index]
        low, high = confidence(distribution, args.bootstrap, random.Random(label_seed + 101))
        a, b = (statistics.median(series[arm][index]) for arm in ("A", "B"))
        gain = statistics.median(distribution)
        print(f"{label},{metric},{args.blocks},{a:.3f},{b:.3f},{gain:.2f},{low:.2f},{high:.2f}",
              flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--blocks", type=int, default=96)
    parser.add_argument("--warmup-blocks", type=int, default=12)
    parser.add_argument("--seed", type=int, default=89213)
    parser.add_argument("--bootstrap", type=int, default=4000)
    parser.add_argument("--comparison", choices=("ab", "aa", "both"), default="both")
    parser.add_argument("--raw", type=Path, default=Path("dense-crossover-raw.csv"))
    parser.add_argument("--smoke", action="store_true", help="perform only untimed correctness")
    args = parser.parse_args()
    if args.blocks < 8 or args.blocks % 4 or args.warmup_blocks < 0 or args.warmup_blocks % 4:
        parser.error("--blocks must be a multiple of four >= 8, warm-up a multiple of four >= 0")
    if args.bootstrap < 40:
        parser.error("--bootstrap must be at least 40")

    gl.context()
    programs = replay.make_programs()
    scene = replay.Scene(WIDTH, HEIGHT, programs, SCENARIO)
    pipes = [replay.DamagePipeline(WIDTH, HEIGHT, programs, "incremental") for _ in range(2)]
    try:
        preflight(pipes, scene)
        if args.smoke:
            return
        print(f"Workload {LABEL}; seed {args.seed}; warm-up {args.warmup_blocks} blocks", flush=True)
        print("comparison,metric,blocks,a_median_us,b_median_us,"
              "paired_reduction_pct,ci95_low_pct,ci95_high_pct", flush=True)
        with args.raw.open("w", newline="", encoding="utf-8") as stream:
            writer = csv.writer(stream)
            writer.writerow(("comparison", "block", "order", "position", "arm", "resource",
                             "pass_writes", *METRICS))
            for label in ("AB", "AA"):
                if args.comparison in (label.lower(), "both"):
                    run_comparison(label, pipes, scene, args, writer)
                    stream.flush()
    finally:
        scene.close()
        for pipe in pipes:
            pipe.close()


if __name__ == "__main__":
    main()
