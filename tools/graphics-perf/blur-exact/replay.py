#!/usr/bin/env python3
"""Exact GLES replay of Android 17 Kawase lag and foreground composition."""

import argparse
import csv
from dataclasses import dataclass
import importlib.util
import itertools
import math
import os
from pathlib import Path
import random
import sys
import time

sys.dont_write_bytecode = True

LAB = Path(__file__).resolve().parents[1]
STOCK = "qpr2-stock"
CLEAN = "android17-composition"
CANDIDATE = "candidate"
STAMP_ONLY = "stamp-only"
BASELINES = (STOCK, CLEAN)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


class Baseline:
    def __init__(self, gl, draw, mode, poison=False, verify=False):
        self.draw, self.mode, self.gl = draw, mode, gl
        clipped = mode != STOCK
        self.pipe = gl.Pipeline(draw.width, draw.height, draw.programs,
                                clipped=clipped, profitable=clipped,
                                skip_dense_frame=clipped, poison=poison)
        self.proof = None
        self.extra_writes = 0
        self.exact_match = None

    def solid_key(self, frame, source, eligible):
        if (self.mode != STOCK and eligible and source.solid is not None and
                not source.protected and not source.front and not source.shared):
            return frame, source.solid
        return None

    def begin(self, number, frame, source, reset=False, eligible=True):
        self.pipe.texels = 0
        self.extra_writes = 0
        self.exact_match = None
        self.number = number
        self.key = self.solid_key(frame, source, eligible)
        self.hit = (not reset and self.key is not None and
                    self.proof == (number - 1, self.key))
        self.path = "solid-hit" if self.hit else "full"
        if self.hit:
            return self.ready()
        return self.pipe.begin(frame, self.draw.image, reseed=reset,
                               allow_clip=eligible and not source.protected)

    def propagate(self):
        self.pipe.propagate()

    def finish(self, main_ok=True, async_ok=True):
        warm_write = not self.hit and self.pipe.pending is not None
        if warm_write and not async_ok:
            # Model a rejected submission with the latest successful lag retained.
            self.pipe.pending = None
        elif not self.hit:
            self.propagate()
        self.proof = ((self.number, self.key) if self.key is not None and main_ok
                      and (self.hit or (warm_write and async_ok)) else None)

    def ready(self):
        return 4 + (self.pipe.index + 1) % 2

    def close(self):
        self.pipe.close()


@dataclass(frozen=True)
class Frame:
    geometry: tuple
    source: object
    reset: bool = False
    eligible: bool = True
    gap: int = 0
    main_ok: bool = True
    async_ok: bool = True
    rewrite: tuple | None = None


def geometries(width, height):
    full = 0, 0, width, height, 60
    crop = width / 9 + .25, height / 8 + .5, width * .55, height * .46, 12
    return full, crop, (*crop[:4], 3)


def rewrite_texture(draw, rewrite):
    if rewrite is None:
        return
    kind, color = rewrite
    texture = (draw.apps if kind == "app" else draw.walls)[0]
    draw.paint(texture, color, (draw.width // 6, draw.height // 5,
                               draw.width // 3, draw.height // 4))


def compare(gl, expected, observed, label):
    if not gl.np.array_equal(expected, observed):
        raise AssertionError(f"{label}: {gl.np.count_nonzero(expected != observed):,} differing bytes")
    return expected.nbytes


def make_runs(gl, draw, modes, args, candidate, checking):
    order = reversed(modes) if args.reverse_allocation else modes
    return {mode: (candidate.Exact(gl, draw, mode, poison=checking, verify=checking)
                   if mode in (CANDIDATE, STAMP_ONLY) else Baseline(gl, draw, mode, poison=checking))
            for mode in order}


def edge_expected(gl, stamp, frame, width, height):
    left, top, w, h, radius = frame
    quarter, eighth = ((max(1, (math.floor(left + w) - math.ceil(left)) // scale),
                        max(1, (math.floor(top + h) - math.ceil(top)) // scale))
                       for scale in (4, 8))
    backing = max(width, height) // 4
    _, depth, step = gl.filter_params(radius)
    if depth < 1:
        return False
    axis, _, saved = stamp.stamp_edge((quarter, eighth), (backing, backing), step)
    return axis in (0, 1) and saved * 2 >= backing * backing and saved - backing >= 256


def check(gl, damage, draw_type, Source, args, candidate):
    from scenarios import frames, SOLID_HITS, GOLDEN_PROOF

    modes = BASELINES + ((CANDIDATE,) if candidate else ())
    if args.edge_ablation:
        modes += (STAMP_ONLY,)
    extents = args.extent or [(1081, 2401), (2401, 1081), (431, 937), (137, 319)]
    total_bytes = count_frames = 0
    observed = dict.fromkeys(modes, 0)
    with args.pixels.open("w", newline="", encoding="utf-8") as log:
        writer = csv.writer(log)
        writer.writerow(("extent", "scenario", "display_frame", "mode", "path", "exact_match",
                         "selected", "ready", "cascade_writes", "extra_writes", "byte_pairs"))
        for width, height in extents:
            draw = draw_type(gl, damage, width, height)
            runs = make_runs(gl, draw, modes, args, candidate, checking=True)
            number = 0
            for label, frame in frames(Source, width, height).items():
                number += 1 + frame.gap
                rewrite_texture(draw, frame.rewrite)
                draw.compose(frame.source)
                reference = None
                for mode in modes:
                    run = runs[mode]
                    slot = run.begin(number, frame.geometry, frame.source,
                                     reset=frame.reset, eligible=frame.eligible)
                    assert run.hit == (mode != STOCK and label in SOLID_HITS), (mode, label, run.hit)
                    draw.present(run.pipe.nodes[slot], frame.geometry, number)
                    display = draw.output.read()
                    selected = run.pipe.nodes[slot].read()
                    old_spare = run.pipe.nodes[9 - slot].read()
                    run.finish(frame.main_ok, frame.async_ok)
                    ready = run.ready()
                    newest = run.pipe.nodes[ready].read()
                    spare = run.pipe.nodes[9 - ready].read()
                    prefix = f"{width}x{height} {label} {mode}"
                    if mode == CANDIDATE:
                        expected = GOLDEN_PROOF.get(label)
                        # Smaller backing shapes can fail the production geometry gate.
                        if expected is not None and candidate.EDGE and not edge_expected(
                                gl, damage.stamp, frame.geometry, width, height):
                            expected = None
                        assert run.exact_match is expected, (prefix, run.exact_match, expected)
                    compared = 0
                    if run.hit:
                        assert ready == slot, prefix
                        compared += compare(gl, old_spare, spare, prefix + " untouched slot")
                    elif ready != slot:
                        compared += compare(gl, selected, spare, prefix + " former selected slot")
                    elif frame.reset:
                        compared += compare(gl, newest, spare, prefix + " second prime slot")
                    arrays = display, selected, newest
                    if reference is None:
                        reference = arrays
                    else:
                        for kind, want, got in zip(("display", "selected lag", "ready lag"),
                                                   reference, arrays):
                            compared += compare(gl, want, got, prefix + " " + kind)
                    observed[mode] += int(run.hit or run.exact_match is True)
                    total_bytes += compared
                    writer.writerow((f"{width}x{height}", label, number, mode, run.path,
                                     run.exact_match, slot, ready, run.pipe.texels,
                                     run.extra_writes, compared))
                count_frames += 1
            for run in runs.values():
                run.close()
            draw.close()
            gl.gl_check()
    print(f"PASS {count_frames} frames, {total_bytes:,} exact byte pairs, hits {observed}", flush=True)


def negative_control(gl, damage, draw_type, Source, candidate):
    """Force a false proof and require the full reference ready lag to differ."""
    from scenarios import frames

    width, height = 431, 937
    draw = draw_type(gl, damage, width, height)
    stock = Baseline(gl, draw, STOCK, poison=True)
    wrong = candidate.Exact(gl, draw, CANDIDATE, poison=True, verify=True)
    gl.glDeleteProgram(wrong.setup["compare"].handle)
    wrong.setup["compare"] = gl.Program(candidate.PREFIX + """
    void main() { outColor = vec4(0., 0., 0., 1.); }
    """)
    wrong.setup["compare"].edge = -1
    for number, (label, frame) in enumerate(frames(Source, width, height).items()):
        rewrite_texture(draw, frame.rewrite)
        draw.compose(frame.source)
        for run in (stock, wrong):
            run.begin(number, frame.geometry, frame.source, reset=frame.reset)
            run.finish()
        if label == "hidden-app-write-same-texture":
            actual = wrong.pipe.nodes[wrong.ready()].read()
            expected = stock.pipe.nodes[stock.ready()].read()
            mismatches = gl.np.count_nonzero(actual != expected)
            assert wrong.exact_match is True and mismatches > 0, (label, mismatches)
            print(f"PASS forced false proof detected by {mismatches:,} differing lag bytes",
                  flush=True)
            break
    else:
        raise AssertionError("Missing false proof fixture")
    stock.close()
    wrong.close()
    draw.close()
    gl.gl_check()


def bench(gl, damage, draw_type, Source, args, candidate):
    from scenarios import WORKLOADS, trial_input

    modes = BASELINES + (CANDIDATE,)
    if args.edge_ablation:
        modes += (STAMP_ONLY,)
    cycle = 24 if args.edge_ablation else 6
    width, height = args.extent[0] if args.extent else (1081, 2401)
    with args.raw.open("w", newline="", encoding="utf-8") as log:
        writer = csv.writer(log)
        writer.writerow(("workload", "pair", "order", "mode", "path", "wall_us", "process_cpu_us",
                         "submit_thread_cpu_us", "total_thread_cpu_us", "cascade_draw_writes",
                         "extra_writes", "allocation_order"))
        for workload in args.workload or WORKLOADS:
            rng = random.Random(137)
            draw = draw_type(gl, damage, width, height)
            runs = make_runs(gl, draw, modes, args, candidate, checking=False)
            orders = list(itertools.permutations(modes))
            for number in range(-max(cycle, 18), args.pairs):
                if number % cycle == 0:
                    rng.shuffle(orders)
                frame, source, stable, rewrite = trial_input(Source, workload, number, width, height)
                rewrite_texture(draw, rewrite)
                for order, mode in enumerate(orders[number % cycle]):
                    run = runs[mode]
                    gl.glFinish()
                    wall0 = time.perf_counter_ns()
                    process0 = time.process_time_ns()
                    thread0 = time.thread_time_ns()
                    draw.compose(source)
                    slot = run.begin(number, frame, source)
                    draw.present(run.pipe.nodes[slot], frame, number)
                    run.finish()
                    submit_thread = time.thread_time_ns() - thread0
                    gl.glFinish()
                    total_thread = time.thread_time_ns() - thread0
                    process = time.process_time_ns() - process0
                    wall = time.perf_counter_ns() - wall0
                    if number >= 0:
                        expected_solid = stable and source.solid is not None and mode != STOCK
                        assert run.hit == expected_solid, (workload, number, mode, run.hit)
                        writer.writerow((workload, number, order, mode, run.path, wall / 1000,
                                         process / 1000, submit_thread / 1000, total_thread / 1000,
                                         run.pipe.texels, run.extra_writes,
                                         "reverse" if args.reverse_allocation else "forward"))
                if number >= 0 and number % cycle == cycle - 1:
                    log.flush()
            for run in runs.values():
                run.close()
            draw.close()
            gl.gl_check()
            print(f"PASS timing {workload}, {args.pairs} balanced groups", flush=True)


def extent_arg(value):
    dimensions = tuple(map(int, value.lower().split("x")))
    if len(dimensions) != 2 or min(dimensions) < 40:
        raise argparse.ArgumentTypeError("expected WIDTHxHEIGHT, each dimension at least 40")
    return dimensions


def main():
    from scenarios import WORKLOADS

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--harness-root", type=Path, default=LAB)
    parser.add_argument("--candidate", type=Path)
    parser.add_argument("--negative-control", action="store_true")
    parser.add_argument("--edge-ablation", action="store_true")
    parser.add_argument("--pixels", type=Path)
    parser.add_argument("--raw", type=Path)
    parser.add_argument("--pairs", type=int, default=96)
    parser.add_argument("--workload", choices=WORKLOADS, action="append")
    parser.add_argument("--extent", type=extent_arg, action="append")
    parser.add_argument("--reverse-allocation", action="store_true")
    args = parser.parse_args()
    if not (args.pixels or args.raw or args.negative_control):
        parser.error("specify --pixels, --raw or --negative-control")
    if (args.edge_ablation or args.negative_control) and args.candidate is None:
        parser.error("--edge-ablation and --negative-control require --candidate")
    if args.raw and (args.candidate is None or len(args.extent or ()) > 1):
        parser.error("--raw needs a candidate and allows one extent")
    cycle = 24 if args.edge_ablation else 6
    if args.pairs <= 0 or args.pairs % cycle:
        parser.error(f"--pairs must be a positive multiple of {cycle}")

    os.environ.setdefault("LP_NUM_THREADS", "2")
    old = load("buffer_draw", args.harness_root / "blur-buffer/kawase-buffer.py")
    damage = old.load_model(args.harness_root)
    gl = damage.gl
    gl.context()
    gl.bind_library("libGLESv2.so.2", "gl", dict(
        ActiveTexture=(None, gl.U), Uniform1i=(None, gl.I, gl.I), DeleteProgram=(None, gl.U),
        Uniform2i=(None, gl.I, gl.I, gl.I)))
    gl.TEXTURE0 = 0x84C0

    @dataclass(frozen=True)
    class Source(old.Input):
        shared: bool = False
        app_fence: int = 1
        wallpaper_buffer_id: int = 9
        wallpaper_fence: int = 1

    candidate = load("candidate", args.candidate) if args.candidate else None
    if args.pixels:
        check(gl, damage, old.Draw, Source, args, candidate)
    if args.negative_control:
        negative_control(gl, damage, old.Draw, Source, candidate)
    if args.raw:
        bench(gl, damage, old.Draw, Source, args, candidate)


if __name__ == "__main__":
    sys.modules["replay"] = sys.modules[__name__]
    main()
