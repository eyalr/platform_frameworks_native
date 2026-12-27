#!/usr/bin/env python3
"""Compare upstream, half-area clipping and final-pass stamp reuse on GLES."""

import argparse
import csv
import importlib.util
import itertools
import math
from pathlib import Path
import statistics
import sys
import time

sys.dont_write_bytecode = True
here = Path(__file__).resolve().parent
model_path = here.parent / "blur-pixels" / "kawase-v2-gles-host.py"
if not model_path.is_file():
    raise RuntimeError(f"cannot find GLES model {model_path}")
spec = importlib.util.spec_from_file_location("kawase_gles_host", model_path)
model = importlib.util.module_from_spec(spec)
spec.loader.exec_module(model)

SHARED_UP = model.FRAGMENT.replace("out vec4 outColor;", """
uniform highp sampler2D stamp;
uniform highp vec2 stampEdge;
out vec4 outColor;
""").replace("    BODY", """
    vec2 from = min(xy, stampEdge);
    if (any(greaterThanEqual(xy, stampEdge))) {
        outColor = texelFetch(stamp, ivec2(from), 0);
        return;
    }
""" + model.BODIES["up"])


STAMP_COPY = """#version 300 es
precision highp float;
uniform highp sampler2D stamp;
uniform highp vec2 stampEdge;
out vec4 outColor;

void main() {
    outColor = texelFetch(stamp, ivec2(min(gl_FragCoord.xy, stampEdge)), 0);
}
"""


def stamp_edge(logical, backing, radius):
    """Return the dominant certified saturated axis, seam, and pixels reused."""
    f32 = model.np.float32
    scale = f32(logical[0][0]) / f32(logical[1][0])
    radius = float(f32(radius))
    if not math.isfinite(radius) or radius <= 0:
        return 0, 0, 0
    # A full radius bounds every negative tap. Keep a source texel of rounding margin.
    seams = []
    for useful, read, size in zip(logical[0], logical[1], backing):
        first = math.ceil((read + 0.5) * float(scale) + radius - 0.5)
        seams.append(min(size, max(useful, first)))
    width, height = backing
    saved_x = (width - seams[0]) * height
    saved_y = (height - seams[1]) * width
    return (0, seams[0], saved_x) if saved_x >= saved_y else (1, seams[1], saved_y)


class StampPipeline(model.Pipeline):
    def __init__(self, width, height, programs, variant, poison=False, premature=False):
        super().__init__(width, height, programs, clipped=True, guard=2,
                         poison=poison, profitable=True, skip_dense_frame=True)
        self.variant = variant
        self.premature = premature
        self.shared_passes = 0
        self.stamp_writes = self.reused_pixels = 0

    @staticmethod
    def configure(program, source, source_size, logical, radius):
        uniforms = program.use()
        model.glBindTexture(model.TEXTURE, source.texture)
        f32 = model.np.float32
        inverse = 1.0 / float(f32(logical[0]) / f32(source_size[0]))
        inset = f32(0.5001)
        low = [inset if size > 1 else 0.5 for size in source_size]
        high = [f32(size) - inset if size > 1 else 0.5 for size in source_size]
        model.glUniform2f(uniforms["inverseScale"], inverse, inverse)
        model.glUniform2f(uniforms["origin"], 0.0, 0.0)
        model.glUniform4f(uniforms["bounds"], *low, *high)
        model.glUniform2f(uniforms["inverseSourceSize"], 1 / source.width, 1 / source.height)
        model.glUniform1f(uniforms["radius"], radius)
        model.glUniform1f(uniforms["alpha"], 1.0)

    def write_final(self, dest_index, logical, radius):
        dest, scratch, source = self.nodes[dest_index], self.nodes[0], self.nodes[1]
        width, height = dest.width, dest.height
        if (scratch.width, scratch.height) != (width, height):
            return False
        if any(read > useful or useful > size
               for read, useful, size in zip(logical[1], logical[0], (width, height))):
            return False
        axis, seam, shared = stamp_edge(logical, (width, height), radius)
        stamp_length = height if axis == 0 else width
        if shared - stamp_length < 256 or shared * 2 < width * height:
            return False
        if self.premature:
            seam = min((width, height)[axis] - 1, logical[0][axis] - 1)

        if self.poison:
            scratch.clear(self.poison_color(8))
        scratch.bind()
        self.configure(self.programs["up"], source, logical[1], logical[0], radius)
        model.glEnable(model.SCISSOR)
        model.glDisable(model.BLEND)
        region = (seam, 0, 1, height) if axis == 0 else (0, seam, width, 1)
        model.glScissor(*region)
        model.glDrawArrays(0x0004, 0, 3)

        edge = (seam + 0.5, height + 0.5) if axis == 0 else (width + 0.5, seam + 0.5)
        if self.variant == "split":
            dest.clear((0, 0, 0, 0))
            model.glEnable(model.SCISSOR)
            interior = (0, 0, seam, height) if axis == 0 else (0, 0, width, seam)
            tail = (seam, 0, width - seam, height) if axis == 0 else (0, seam, width, height - seam)
            copy = self.programs["stamp-copy"]
            copy.use()
            model.glBindTexture(model.TEXTURE, scratch.texture)
            model.glUniform2f(copy.stamp_edge, *edge)
            model.glScissor(*tail)
            model.glDrawArrays(0x0004, 0, 3)
            self.configure(self.programs["up"], source, logical[1], logical[0], radius)
            model.glScissor(*interior)
            model.glDrawArrays(0x0004, 0, 3)
        else:
            dest.bind()
            model.glDisable(model.SCISSOR)
            program = self.programs["shared-up"]
            self.configure(program, source, logical[1], logical[0], radius)
            model.glUniform2f(program.stamp_edge, *edge)
            model.glActiveTexture(model.TEXTURE0 + 1)
            model.glBindTexture(model.TEXTURE, scratch.texture)
            model.glDrawArrays(0x0004, 0, 3)
            model.glActiveTexture(model.TEXTURE0)
        self.stamp_writes = region[2] * region[3]
        self.texels += width * height + self.stamp_writes
        self.reused_pixels = shared
        self.shared_passes += 1
        return True

    def propagate(self):
        self.stamp_writes = self.reused_pixels = 0
        if self.pending is None:
            return
        logical, passes, depth, step, scissor = self.pending
        if not scissor or not passes or depth < 1.0 or step <= 0.0:
            super().propagate()
            return
        write_slot = 4 + self.index
        dest = self.nodes[write_slot]
        # A tail beginning at or after the logical edge cannot cover half
        # the backing when both logical dimensions exceed half the backing.
        if logical[0][0] > dest.width // 2 and logical[0][1] > dest.height // 2:
            super().propagate()
            return
        for level in range(passes):
            self.step(level + 1, level, logical, "half", clip=scissor)
        for level in reversed(range(1, passes)):
            self.step(level, level + 1, logical, "up", step, min(1.0, depth - level), clip=scissor)
        if not self.write_final(write_slot, logical, step):
            self.step(write_slot, 1, logical, "up", step)
        self.index = (self.index + 1) % 2
        self.pending = None


def create_pipelines(width, height, programs, variant, poison=False):
    return {
        "upstream": model.Pipeline(width, height, programs, poison=poison),
        "half-area": model.Pipeline(width, height, programs, clipped=True, guard=2,
                                    profitable=True, poison=poison),
        "stamp": StampPipeline(width, height, programs, variant, poison=poison),
    }


def check(programs, variant):
    frames_checked = shared = nbytes = 0
    for width, height, frames in model.cases():
        frames.insert(1, (0, 0, width, height, 60))
        pipes = create_pipelines(width, height, programs, variant, poison=True)
        image = model.Surface(width, height)
        for number, frame in enumerate(frames):
            model.scene(programs["scene"], image, number * 173 + 11, number % 3)
            flags = dict(reseed=number in (12, 31), allow_clip=number != 29)
            slots = [pipe.begin(frame, image, **flags) for pipe in pipes.values()]
            label = f"{width}x{height} frame {number} {frame}"
            if len(set(slots)) != 1:
                raise AssertionError(label + ": lag index mismatch")
            for mode in ("half-area", "stamp"):
                nbytes += model.compare(pipes["upstream"], pipes[mode], slots[0],
                                        label + f" {mode} visible before propagation")
            for pipe in pipes.values():
                pipe.propagate()
            for mode, slot in itertools.product(("half-area", "stamp"), (4, 5)):
                nbytes += model.compare(pipes["upstream"], pipes[mode], slot,
                                        label + f" {mode} after propagation")
        model.gl_check()
        shared += pipes["stamp"].shared_passes
        frames_checked += len(frames)
        print(f"PASS {width}x{height}: {len(frames)} frames, "
              f"{pipes['stamp'].shared_passes} final share passes", flush=True)
        for pipe in pipes.values():
            pipe.close()
        image.close()
    if not shared:
        raise AssertionError("pixel test did not execute sharing")
    print(f"PASS total: {frames_checked} frames, {shared} share passes, "
          f"{frames_checked * 6:,} full lag comparisons, {nbytes:,} RGBA8 byte pairs", flush=True)


def negative_control(programs, variant):
    width, height = 123, 401
    image = model.Surface(width, height)
    full = model.Pipeline(width, height, programs)
    broken = StampPipeline(width, height, programs, variant, poison=True, premature=True)
    for number in range(2):
        model.scene(programs["scene"], image, number * 17 + 99, 2)
        for pipe in (full, broken):
            pipe.begin((0, 0, width, height, 60), image)
            pipe.propagate()
    if not broken.shared_passes:
        raise AssertionError("negative control did not execute sharing")
    try:
        model.compare(full, broken, 4, "premature logical-edge sharing")
    except AssertionError as error:
        print(f"PASS negative control: {error}", flush=True)
    else:
        raise AssertionError("negative control did not differ")
    for pipe in (full, broken):
        pipe.close()
    image.close()


WORKLOADS = (
    ("portrait-60", 1344, 2992, (0, 0, 1344, 2992, 60)),
    ("landscape-60", 2992, 1344, (0, 0, 2992, 1344, 60)),
    ("offset-partial-60", 1344, 2992, (80.25, 91.5, 1120, 840, 60)),
    ("odd-portrait-60", 1081, 2401, (0, 0, 1081, 2401, 60)),
    ("large-radius-800", 1344, 2992, (0, 0, 1344, 2992, 800)),
    ("fractional-fallback-12", 1344, 2992, (420.25, 107.5, 449, 352, 12)),
    ("copy-fallback-0", 1344, 2992, (80.25, 91.5, 1120, 840, 0)),
    ("near-dense-fallback-60", 2992, 2992, (0, 0, 1795, 2992, 60)),
    ("dense-fallback-60", 2992, 2992, (0, 0, 2992, 2992, 60)),
    ("small-fallback-60", 256, 256, (0, 0, 256, 256, 60)),
)


def bench(programs, variant, pairs, raw_path, selected):
    fields = ("workload", "pair", "order", "mode", "wall_us", "process_cpu_us", "pass_writes",
              "stamp_writes", "reused_pixels")
    print(",".join(("workload", "metric", "upstream_median_us", "half_area_median_us",
                    "stamp_median_us", "stamp_vs_upstream_pct", "stamp_vs_half_area_pct",
                    "upstream_writes", "half_area_writes", "stamp_total_writes",
                    "stamp_writes", "reused_pixels")), flush=True)
    with raw_path.open("w", newline="", encoding="utf-8") as raw:
        writer = csv.writer(raw)
        writer.writerow(fields)
        for label, width, height, frame in WORKLOADS:
            if selected and label not in selected:
                continue
            image = model.Surface(width, height)
            model.scene(programs["scene"], image, 43, 2)
            pipes = create_pipelines(width, height, programs, variant)
            orders = tuple(itertools.permutations(pipes))
            for n in range(12):
                for mode in orders[n % len(orders)]:
                    pipes[mode].begin(frame, image)
                    pipes[mode].propagate()
                    model.glFinish()
            timings = {mode: [[], []] for mode in pipes}
            for n in range(pairs):
                for position, mode in enumerate(orders[n % len(orders)]):
                    pipe = pipes[mode]
                    pipe.texels = 0
                    wall_start = time.perf_counter_ns()
                    cpu_start = time.process_time_ns()
                    pipe.begin(frame, image)
                    pipe.propagate()
                    model.glFinish()
                    cpu_us = (time.process_time_ns() - cpu_start) / 1000
                    wall_us = (time.perf_counter_ns() - wall_start) / 1000
                    timings[mode][0].append(wall_us)
                    timings[mode][1].append(cpu_us)
                    writer.writerow((label, n, position, mode, f"{wall_us:.3f}", f"{cpu_us:.3f}",
                                     pipe.texels, getattr(pipe, "stamp_writes", 0),
                                     getattr(pipe, "reused_pixels", 0)))
            model.gl_check()
            raw.flush()
            for index, metric in enumerate(("wall", "process_cpu")):
                a, b, c = (timings[mode][index] for mode in pipes)
                pct1 = statistics.median(1 - trial / base for base, trial in zip(a, c)) * 100
                pct2 = statistics.median(1 - trial / base for base, trial in zip(b, c)) * 100
                print(f"{label},{metric},{statistics.median(a):.1f},{statistics.median(b):.1f},"
                      f"{statistics.median(c):.1f},{pct1:.2f},{pct2:.2f}," +
                      ",".join(str(pipe.texels) for pipe in pipes.values()) +
                      f",{pipes['stamp'].stamp_writes},{pipes['stamp'].reused_pixels}", flush=True)
            for pipe in pipes.values():
                pipe.close()
            image.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("pixels", "bench", "both"), default="both")
    parser.add_argument("--variant", choices=("split", "fused"), default="split")
    parser.add_argument("--pairs", type=int, default=48)
    parser.add_argument("--workload", action="append", choices=[item[0] for item in WORKLOADS])
    parser.add_argument("--raw", type=Path, default=Path("kawase-final-stamp-raw.csv"))
    args = parser.parse_args()
    if args.pairs < 6 or args.pairs % 6:
        parser.error("--pairs must be a positive multiple of six")
    model.context()
    model.bind_library("libGLESv2.so.2", "gl", dict(
        ActiveTexture=(None, model.U), Uniform1i=(None, model.I, model.I)))
    model.TEXTURE0 = 0x84C0
    programs = {kind: model.Program(model.FRAGMENT.replace("BODY", body))
                for kind, body in model.BODIES.items()}
    programs["scene"] = model.Program(model.SCENE)
    shared = programs["shared-up"] = model.Program(SHARED_UP)
    shared.use()
    model.glUniform1i(model.glGetUniformLocation(shared.handle, b"stamp"), 1)
    shared.stamp_edge = model.glGetUniformLocation(shared.handle, b"stampEdge")
    copy = programs["stamp-copy"] = model.Program(STAMP_COPY)
    copy.stamp_edge = model.glGetUniformLocation(copy.handle, b"stampEdge")
    model.gl_check()
    print(f"Stamp variant: {args.variant}", flush=True)
    extensions = [name for name in model.glGetString(0x1F03).decode().split()
                  if "subgroup" in name.lower() or "quad" in name.lower()]
    print("GL subgroup extensions: " + (", ".join(extensions) or "none"), flush=True)
    if args.mode in ("pixels", "both"):
        check(programs, args.variant)
        negative_control(programs, args.variant)
    if args.mode in ("bench", "both"):
        bench(programs, args.variant, args.pairs, args.raw, args.workload)


if __name__ == "__main__":
    main()
