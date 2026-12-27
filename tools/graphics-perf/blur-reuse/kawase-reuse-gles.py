#!/usr/bin/env python3
"""Exercise unchanged warm-lag reuse over the existing GLES cascade reference."""

import argparse
import csv
import importlib.util
import itertools
from pathlib import Path
import statistics
import sys
import time

sys.dont_write_bytecode = True
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--stamp-harness", type=Path, required=True)
parser.add_argument("--pairs", type=int, default=48)
parser.add_argument("--raw", type=Path)
parser.add_argument("--no-sharing", action="store_true", help="Use intermediate clipping alone")
parser.add_argument("--reverse-allocation", action="store_true",
                    help="Allocate timed pipelines in reverse order")
args = parser.parse_args()
if args.pairs <= 0 or args.pairs % 6:
    parser.error("--pairs must be a positive multiple of six")

spec = importlib.util.spec_from_file_location("stamp_harness", args.stamp_harness)
stamp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stamp)
gl = stamp.model

DISPLAY = """#version 300 es
precision highp float;
uniform highp sampler2D backgroundImage;
uniform highp sampler2D lagImage;
uniform highp vec4 rect;
uniform highp vec2 lagSize;
uniform highp float strength;
out vec4 outColor;

void main() {
    vec2 xy = gl_FragCoord.xy;
    vec4 background = texelFetch(backgroundImage, ivec2(xy), 0);
    if (all(greaterThanEqual(xy, rect.xy)) && all(lessThan(xy, rect.zw))) {
        vec4 blurred = texture(lagImage, (xy - rect.xy) / (lagSize * 4.0));
        outColor = mix(background, blurred, strength);
    } else {
        outColor = background;
    }
}
"""


class BranchPipeline(stamp.StampPipeline):
    def __init__(self, width, height, programs, poison=False):
        super().__init__(width, height, programs, "split", poison=poison)

    def propagate(self):
        if args.no_sharing:
            gl.Pipeline.propagate(self)
        else:
            super().propagate()


class ReusePipeline(BranchPipeline):
    def __init__(self, width, height, programs, poison=False, fault=None):
        super().__init__(width, height, programs, poison=poison)
        self.frame_id = 0
        self.ready_key = None
        self.hits = 0
        self.fault = fault

    def begin_frame(self, frame, image, source, reseed=False, eligible=True):
        self.frame_id += 1
        self.key = (frame, source) if self.fault != "ignore-source" else frame
        self.record_proof = eligible
        self.reused = (eligible and not reseed and
                       self.ready_key == (self.frame_id - 1, self.key))
        if self.reused:
            self.hits += 1
            return ready(self)
        return self.begin(frame, image, reseed=reseed, allow_clip=eligible)

    def propagate(self):
        submitted_warm = self.pending is not None
        super().propagate()
        if self.record_proof and (self.reused or submitted_warm or self.fault == "prime-ready"):
            self.ready_key = self.frame_id, self.key


def ready(pipe):
    return 4 + (pipe.index + 1) % 2


def make_programs():
    gl.context()
    gl.bind_library("libGLESv2.so.2", "gl", dict(
        ActiveTexture=(None, gl.U), Uniform1i=(None, gl.I, gl.I)))
    gl.TEXTURE0 = 0x84C0
    programs = {name: gl.Program(gl.FRAGMENT.replace("BODY", body))
                for name, body in gl.BODIES.items()}
    copy = programs["stamp-copy"] = gl.Program(stamp.STAMP_COPY)
    copy.stamp_edge = gl.glGetUniformLocation(copy.handle, b"stampEdge")
    display = programs["display"] = gl.Program(DISPLAY)
    display.use()
    gl.glUniform1i(gl.glGetUniformLocation(display.handle, b"lagImage"), 1)
    gl.gl_check()
    return programs


def render_background(image, source):
    palette = ((0.05, 0.15, 0.70, 1.0), (0.72, 0.23, 0.04, 1.0),
               (0.12, 0.88, 0.20, 1.0), (0.45, 0.04, 0.35, 1.0))
    image.clear(palette[source % 4])
    split_x, split_y = image.width // 3, image.height // 4
    image.clear(palette[(source + 1) % 4], (split_x, 0, image.width - split_x, image.height))
    image.clear(palette[(source + 2) % 4], (0, split_y, image.width, image.height - split_y))


def render_display(program, output, image, lag, frame, foreground):
    output.bind()
    gl.glDisable(gl.SCISSOR)
    gl.glDisable(gl.BLEND)
    program.use()
    gl.glBindTexture(gl.TEXTURE, image.texture)
    gl.glActiveTexture(gl.TEXTURE0 + 1)
    gl.glBindTexture(gl.TEXTURE, lag.texture)
    left, top, width, height, radius = frame
    gl.glUniform4f(gl.glGetUniformLocation(program.handle, b"rect"), left, top,
                   left + width, top + height)
    gl.glUniform2f(gl.glGetUniformLocation(program.handle, b"lagSize"), lag.width, lag.height)
    gl.glUniform1f(gl.glGetUniformLocation(program.handle, b"strength"), min(1.0, radius / 10))
    gl.glDrawArrays(0x0004, 0, 3)
    gl.glActiveTexture(gl.TEXTURE0)
    output.clear((1.0, 1.0, 1.0, 1.0) if foreground else (0.0, 0.0, 0.0, 1.0),
                 (0, 0, max(1, output.width // 8), max(1, output.height // 8)))


def assert_equal(a, b, label):
    x, y = a.read(), b.read()
    unequal = gl.np.count_nonzero(x != y)
    if unequal:
        raise AssertionError(f"{label}: {unequal:,} differing RGBA8 channels")
    return x.nbytes


def replay(programs):
    cases = [(1344, 2992), (2992, 1344), (1081, 2401), (127, 329), (461, 83), (17, 33)]
    compared = hits = compared_bytes = 0
    for width, height in cases:
        main = (0, 0, width, height, 60)
        crop = (width / 8 + 0.25, height / 6 + 0.5, width / 2, height / 3, 12)
        small = (*crop[:4], 1)
        image = gl.Surface(width, height)
        outputs = [gl.Surface(width, height) for _ in range(3)]
        pipes = (gl.Pipeline(width, height, programs, poison=True),
                 BranchPipeline(width, height, programs, poison=True),
                 ReusePipeline(width, height, programs, poison=True))
        frames = (
            (main, 0, False, True, False), (main, 0, False, True, False),
            (main, 0, False, True, True), (main, 0, False, True, True),
            (main, 1, False, True, False), (main, 1, False, True, True),
            (crop, 1, False, True, False), (crop, 1, False, True, True),
            (crop, 1, False, False, False), (crop, 1, False, True, False),
            (crop, 1, False, True, True), (small, 2, True, True, False),
            (small, 2, False, True, False), (small, 2, False, True, True),
            (small, 3, False, True, False), (small, 3, False, True, True),
        )
        for number, (frame, source, reseed, eligible, expect_hit) in enumerate(frames):
            render_background(image, source)
            slots = [pipe.begin(frame, image, reseed=reseed, allow_clip=eligible)
                     for pipe in pipes[:2]]
            slots.append(pipes[2].begin_frame(frame, image, source, reseed, eligible))
            assert pipes[2].reused == expect_hit, (width, height, number)
            for pipe, output, slot in zip(pipes, outputs, slots):
                render_display(programs["display"], output, image, pipe.nodes[slot], frame,
                               number % 2)
            for variant in (1, 2):
                desc = f"{width}x{height} frame {number} variant {variant}"
                compared_bytes += assert_equal(outputs[0], outputs[variant], desc + " display")
                compared_bytes += assert_equal(pipes[0].nodes[slots[0]],
                                               pipes[variant].nodes[slots[variant]],
                                               desc + " selected lag")
            for pipe in pipes:
                pipe.propagate()
            for variant in (1, 2):
                desc = f"{width}x{height} frame {number} variant {variant}"
                compared_bytes += assert_equal(pipes[0].nodes[ready(pipes[0])],
                                               pipes[variant].nodes[ready(pipes[variant])],
                                               desc + " latest lag after propagation")
            compared += 1
        gl.gl_check()
        hits += pipes[2].hits
        for pipe in pipes:
            pipe.close()
        for output in outputs:
            output.close()
        image.close()
    print(f"PASS {compared} frames, {hits} hits, exact display and complete ready-lag bytes "
          f"against upstream and branch ({compared_bytes:,} byte pairs)", flush=True)


def negative(programs, fault):
    width, height = 123, 401
    image = gl.Surface(width, height)
    reference = BranchPipeline(width, height, programs, poison=True)
    wrong = ReusePipeline(width, height, programs, poison=True, fault=fault)
    frame = (3.25, 1.5, 40, 109, 5) if fault == "prime-ready" else (3.25, 7.5, 90, 179, 12)
    mismatch = False
    for source in (0, 0, 0, 1, 1):
        render_background(image, source)
        expected_slot = reference.begin(frame, image)
        actual_slot = wrong.begin_frame(frame, image, source)
        if wrong.reused:
            try:
                assert_equal(reference.nodes[expected_slot], wrong.nodes[actual_slot], fault)
            except AssertionError as error:
                print(f"PASS negative control caught {error}", flush=True)
                mismatch = True
                break
        reference.propagate()
        wrong.propagate()
    if not mismatch:
        raise AssertionError(f"negative control did not differ: {fault}")
    for pipe in (reference, wrong):
        pipe.close()
    image.close()


def bench(programs, pairs, sink):
    workloads = (
        ("portrait-stable-radius-60", 1344, 2992, (0, 0, 1344, 2992, 60), False),
        ("sparse-stable-radius-12", 1081, 2401, (40.25, 90.5, 601, 843, 12), False),
        ("portrait-changing-radius-60", 1344, 2992, (0, 0, 1344, 2992, 60), True),
    )
    fields = ("workload", "pair", "order", "mode", "wall_us", "process_cpu_us",
              "blur_pass_writes", "hit")
    writer = csv.writer(sink)
    writer.writerow(fields)
    for label, width, height, frame, changing in workloads:
        image = gl.Surface(width, height)
        output = gl.Surface(width, height)
        factories = {"upstream": gl.Pipeline, "branch": BranchPipeline,
                     "reuse": ReusePipeline}
        allocation_order = reversed(factories) if args.reverse_allocation else factories
        pipes = {mode: factories[mode](width, height, programs) for mode in allocation_order}
        orders = tuple(itertools.permutations(factories))
        timings = {mode: [] for mode in factories}
        for number in range(-18, pairs):
            source = number % 4 if changing else 0
            for order, mode in enumerate(orders[number % len(orders)]):
                pipe = pipes[mode]
                pipe.texels = 0
                gl.glFinish()
                start_wall = time.perf_counter_ns()
                start_cpu = time.process_time_ns()
                render_background(image, source)
                slot = (pipe.begin_frame(frame, image, source) if mode == "reuse"
                        else pipe.begin(frame, image))
                render_display(programs["display"], output, image, pipe.nodes[slot], frame,
                               number % 2)
                pipe.propagate()
                gl.glFinish()
                cpu = (time.process_time_ns() - start_cpu) / 1000
                wall = (time.perf_counter_ns() - start_wall) / 1000
                if number >= 0:
                    hit = mode == "reuse" and pipe.reused
                    assert mode != "reuse" or hit != changing
                    writer.writerow((label, number, order, mode, f"{wall:.3f}", f"{cpu:.3f}",
                                     pipe.texels, int(hit)))
                    timings[mode].append((wall, cpu))
        for index, metric in enumerate(("wall", "process CPU")):
            paired_gain = statistics.median(
                1.0 - reuse[index] / branch[index]
                for branch, reuse in zip(timings["branch"], timings["reuse"]))
            medians = " ".join(f"{mode} {statistics.median(row[index] for row in values):.1f}"
                               for mode, values in timings.items())
            print(f"{label}, {metric} (us): {medians}; paired reduction vs branch "
                  f"{paired_gain * 100:.2f}%", flush=True)
        for pipe in pipes.values():
            pipe.close()
        output.close()
        image.close()
        gl.gl_check()


print(f"Final lag sharing: {'off' if args.no_sharing else 'on'}, timed allocation: "
      f"{'reverse' if args.reverse_allocation else 'forward'}", flush=True)
programs = make_programs()
replay(programs)
negative(programs, "ignore-source")
negative(programs, "prime-ready")
if args.raw:
    with args.raw.open("w", newline="", encoding="utf-8") as raw:
        bench(programs, args.pairs, raw)
