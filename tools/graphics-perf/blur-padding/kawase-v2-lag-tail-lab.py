#!/usr/bin/env python3
"""Compare a saturated-tail lag copy with the half-area Kawase GLES model."""
import argparse
import csv
import importlib.util
import math
from pathlib import Path
import statistics
import sys
import time

sys.dont_write_bytecode = True
here = Path(__file__).resolve().parent
root = here.parents[1] if here.name == "deliverables" else here.parent
model_path = root / "blur-pixels" / "kawase-v2-gles-host.py"
if not model_path.is_file():
    model_path = model_path.parent / "deliverables" / model_path.name
spec = importlib.util.spec_from_file_location("kawase_gles_model", model_path)
model = importlib.util.module_from_spec(spec)
spec.loader.exec_module(model)

FETCH = """#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D src;
uniform vec2 tailLimit;
out vec4 outColor;
void main() {
    ivec2 pixel = min(ivec2(gl_FragCoord.xy), ivec2(tailLimit));
    outColor = texelFetch(src, pixel, 0);
}
"""


def saturated_window(logical, source, backing, radius):
    """Return origin-zero write extent and the first conservative constant coordinates."""
    full_limit = tuple(size - 1 for size in backing)
    if min(*logical, *source, *backing) <= 0 or any(
            useful > extent for useful, extent in zip(logical, backing)):
        return backing, full_limit

    f32 = model.np.float32
    # Match Pipeline.step and its GLES float uniform conversion.
    inverse = float(f32(1.0 / float(f32(logical[0]) / f32(source[0]))))
    step = float(f32(radius))
    if not math.isfinite(step) or step <= 0:
        return backing, full_limit

    def round_below(value):
        return model.np.nextafter(f32(value), f32(-math.inf))

    extent, limits = [], []
    # Negative extrema among the center and seven shader taps.
    for useful, read, size, negative_tap in zip(
            logical, source, backing, (0.900968868, 0.974927912)):
        if read == 1:
            # Inset bounds collapse to the texel center everywhere.
            first_constant = 0
        else:
            high = float(f32(f32(read) - f32(0.5001)))
            low_offset = float(round_below(-float(f32(negative_tap)) * step))
            first_constant = max(0, math.ceil(high / inverse - low_offset - 0.5))
            # Bound float multiply and add from below. If even the next pixel
            # cannot be certified, keep this axis unshortened.
            for _ in range(2):
                low_sum = float(round_below(first_constant + 0.5 + low_offset))
                if round_below(low_sum * inverse) >= high:
                    break
                first_constant += 1
            else:
                first_constant = size
        # Carry an additional pixel beyond both the useful extent and the seam.
        extent.append(min(size, max(useful + 1, first_constant + 2)))
        limits.append(min(size - 1, first_constant))
    return tuple(extent), tuple(limits)


class TailPipeline(model.Pipeline):
    def __init__(self, width, height, programs, poison=False, control=None):
        super().__init__(width, height, programs, clipped=True, guard=2,
                         poison=poison, profitable=True)
        self.control = control
        self.packed_passes = 0
        self.tail_shader_pixels = self.tail_copy_pixels = 0

    def write_lag_tail(self, write_slot, logical, radius):
        dest = self.nodes[write_slot]
        packed = self.nodes[0]
        backing = (dest.width, dest.height)
        if (packed.width, packed.height) != backing:
            return False

        extent, limit = saturated_window(logical[0], logical[1], backing, radius)
        full_area = dest.width * dest.height
        packed_area = math.prod(extent)
        if packed_area > full_area // 2 or full_area - packed_area < 256:
            return False

        # Use the original shader with its identical transform and viewport.
        old_guard, old_profitable = self.guard, self.profitable
        try:
            self.guard, self.profitable = 0, False  # The computed extent already has a guard.
            source_w, source_h = logical[1]
            inverse = 1.0 / float(model.np.float32(logical[0][0]) / model.np.float32(source_w))
            self.draw(0, self.nodes[1], (0, 0, source_w, source_h), inverse, (0.0, 0.0),
                      "up", radius, clip=extent)
        finally:
            self.guard, self.profitable = old_guard, old_profitable
        if self.poison:
            self.poison_outside(packed, extent, 6)

        if self.control == "logical-edge":
            limit = (logical[0][0] - 1, logical[0][1] - 1)
        elif self.control == "no-clamp":
            limit = (dest.width - 1, dest.height - 1)
        dest.bind()
        model.glDisable(model.SCISSOR)
        model.glDisable(model.BLEND)
        program = self.programs["tail-copy"]
        program.use()
        model.glBindTexture(model.TEXTURE, packed.texture)
        model.glUniform2f(program.tail_limit, *limit)
        model.glDrawArrays(0x0004, 0, 3)
        self.texels += full_area
        self.packed_passes += 1
        self.tail_shader_pixels = packed_area
        self.tail_copy_pixels = full_area
        return True

    def propagate(self):
        self.tail_shader_pixels = self.tail_copy_pixels = 0
        if self.pending is None:
            return
        logical, passes, depth, step, scissor = self.pending
        if not scissor or not passes or min(1.0, depth) < 1.0 or step == 0:
            super().propagate()
            return
        write_slot = 4 + self.index
        for level in range(passes):
            self.step(level + 1, level, logical, "half", clip=scissor)
        for level in reversed(range(1, passes)):
            self.step(level, level + 1, logical, "up", step, min(1.0, depth - level), clip=scissor)
        if not self.write_lag_tail(write_slot, logical, step):
            self.step(write_slot, 1, logical, "up", step)
        self.index = (self.index + 1) % 2
        self.pending = None


def reference(width, height, programs, poison=False):
    return model.Pipeline(width, height, programs, clipped=True, guard=2,
                          poison=poison, profitable=True)


def check(programs):
    total_frames = total_packed = total_bytes = 0
    for width, height, frames in model.cases():
        frames.insert(1, (0, 0, width, height, 60))
        ref = reference(width, height, programs, poison=True)
        trial = TailPipeline(width, height, programs, poison=True)
        image = model.Surface(width, height)
        for number, frame in enumerate(frames):
            model.scene(programs["scene"], image, number * 173 + 11, number % 3)
            options = dict(reseed=number in (12, 31), allow_clip=number != 29)
            slot = ref.begin(frame, image, **options)
            if slot != trial.begin(frame, image, **options):
                raise AssertionError("lag index mismatch")
            label = f"{width}x{height} frame {number} {frame}"
            total_bytes += model.compare(ref, trial, slot, label + " before propagation")
            ref.propagate()
            trial.propagate()
            for lag in (4, 5):
                total_bytes += model.compare(ref, trial, lag, label + " after propagation")
        model.gl_check()
        print(f"PASS {width}x{height}: {len(frames)} frames, {trial.packed_passes} packed", flush=True)
        total_frames += len(frames)
        total_packed += trial.packed_passes
        ref.close()
        trial.close()
        image.close()
    print(f"PASS total: {total_frames} frames, {total_packed} packed, "
          f"{total_frames * 3:,} full lag comparisons, {total_bytes:,} byte pairs", flush=True)


def negative_controls(programs):
    width, height = 401, 123
    frame = (0, 0, width, height, 60)
    image = model.Surface(width, height)
    for control in ("logical-edge", "no-clamp"):
        ref = reference(width, height, programs, poison=True)
        trial = TailPipeline(width, height, programs, poison=True, control=control)
        for number in range(2):
            model.scene(programs["scene"], image, number * 17 + 99, 2)
            ref.begin(frame, image)
            trial.begin(frame, image)
            ref.propagate()
            trial.propagate()
        if trial.packed_passes != 1:
            raise AssertionError("negative control did not use packed rendering")
        try:
            model.compare(ref, trial, 4, control)
        except AssertionError as error:
            print(f"PASS negative control: {error}", flush=True)
        else:
            raise AssertionError(f"negative control {control} did not differ")
        model.gl_check()
        ref.close()
        trial.close()
    image.close()


def benchmark(programs, pairs, raw_output):
    workloads = (
        ("full-portrait-r60", 1344, 2992, (0, 0, 1344, 2992, 60)),
        ("full-landscape-r60", 2992, 1344, (0, 0, 2992, 1344, 60)),
        ("offset-partial-r60", 1344, 2992, (80.25, 91.5, 1120, 840, 60)),
        ("odd-portrait-r60", 1081, 2401, (0, 0, 1081, 2401, 60)),
        ("fractional-final-fallback", 1344, 2992, (420.25, 107.5, 449, 352, 12)),
        ("square-fallback", 1023, 1023, (0, 0, 1023, 1023, 60)),
    )
    print("workload,reference_median_us,candidate_median_us,paired_median_reduction_pct,"
          "reference_pass_writes,candidate_pass_writes,packed_shader_pixels,nearest_copy_pixels",
          flush=True)
    with open(raw_output, "w", newline="", encoding="utf-8") as raw:
        writer = csv.writer(raw)
        writer.writerow(("workload", "pair", "order", "mode", "microseconds",
                         "pass_writes", "packed_shader_pixels", "nearest_copy_pixels"))
        for label, width, height, frame in workloads:
            image = model.Surface(width, height)
            model.scene(programs["scene"], image, 43, 2)
            pipelines = {"reference": reference(width, height, programs),
                         "candidate": TailPipeline(width, height, programs)}
            for _ in range(9):
                for pipe in pipelines.values():
                    pipe.begin(frame, image)
                    pipe.propagate()
                    model.glFinish()
            timings = {mode: [] for mode in pipelines}
            for number in range(pairs):
                order = list(pipelines)
                if number % 2:
                    order.reverse()
                for position, mode in enumerate(order):
                    pipe = pipelines[mode]
                    pipe.texels = 0
                    start = time.perf_counter_ns()
                    pipe.begin(frame, image)
                    pipe.propagate()
                    model.glFinish()
                    elapsed = (time.perf_counter_ns() - start) / 1000
                    timings[mode].append(elapsed)
                    writer.writerow((label, number, position, mode, f"{elapsed:.3f}", pipe.texels,
                                     getattr(pipe, "tail_shader_pixels", 0),
                                     getattr(pipe, "tail_copy_pixels", 0)))
            model.gl_check()
            ref, trial = pipelines.values()
            paired = statistics.median(1.0 - b / a for a, b in
                                       zip(timings["reference"], timings["candidate"]))
            print(f"{label},{statistics.median(timings['reference']):.1f},"
                  f"{statistics.median(timings['candidate']):.1f},{paired * 100:.2f},"
                  f"{ref.texels},{trial.texels},{trial.tail_shader_pixels},{trial.tail_copy_pixels}",
                  flush=True)
            raw.flush()
            for pipe in pipelines.values():
                pipe.close()
            image.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("both", "correctness", "timing"), default="both")
    parser.add_argument("--pairs", type=int, default=30)
    parser.add_argument("--raw", type=Path, default=Path("kawase-v2-lag-tail-raw.csv"))
    args = parser.parse_args()
    if args.pairs < 1:
        parser.error("--pairs must be positive")
    model.context()
    programs = {kind: model.Program(model.FRAGMENT.replace("BODY", body))
                for kind, body in model.BODIES.items()}
    programs["scene"] = model.Program(model.SCENE)
    programs["tail-copy"] = model.Program(FETCH)
    programs["tail-copy"].tail_limit = model.glGetUniformLocation(
            programs["tail-copy"].handle, b"tailLimit")
    model.gl_check()
    if args.mode in ("both", "correctness"):
        check(programs)
        negative_controls(programs)
    if args.mode in ("both", "timing"):
        benchmark(programs, args.pairs, args.raw)


if __name__ == "__main__":
    main()
