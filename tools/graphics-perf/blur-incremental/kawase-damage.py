#!/usr/bin/env python3
"""Kawase2 differential replay with a trusted per-frame source damage rectangle."""
import argparse
import csv
import importlib.util
import itertools
import math
from pathlib import Path
import random
import statistics
import sys
import time

sys.dont_write_bytecode = True
path = Path(__file__).resolve().parent.parent / "blur-final" / "kawase-final-stamp.py"
spec = importlib.util.spec_from_file_location("stamp", path)
stamp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stamp)
gl = stamp.model
EMPTY = (0, 0, 0, 0)


def extent(size):
    return (0, 0, *size)


def area(rect):
    return (rect[2] - rect[0]) * (rect[3] - rect[1])


def clip(rect, bounds):
    l, t, r, b = (max(rect[0], bounds[0]), max(rect[1], bounds[1]),
                  min(rect[2], bounds[2]), min(rect[3], bounds[3]))
    return (l, t, r, b) if l < r and t < b else EMPTY


def join(a, b):
    if a is None or b is None:
        return None
    if a == EMPTY:
        return b
    if b == EMPTY:
        return a
    return min(a[0], b[0]), min(a[1], b[1]), max(a[2], b[2]), max(a[3], b[3])


def project(rect, bounds, dst, scale, origin, tap):
    """Bound affected destination fragments including clamped edge replication."""
    if rect is None:
        return dst
    rect = clip(rect, bounds)
    if rect == EMPTY:
        return EMPTY
    lower = [dst[i] if rect[i] <= bounds[i] + 1 else
             math.floor((rect[i] - origin[i] - 2) * scale - tap - 1)
             for i in range(2)]
    upper = [dst[i + 2] if rect[i + 2] >= bounds[i + 2] - 1 else
             math.ceil((rect[i + 2] - origin[i] + 2) * scale + tap + 1)
             for i in range(2)]
    return clip((*lower, *upper), dst)


def scissor_rect(rect):
    return rect[0], rect[1], rect[2] - rect[0], rect[3] - rect[1]


def draw_region(programs, dest, source, bounds, scale, origin, kind, radius, alpha, rect):
    dest.bind()
    gl.glEnable(gl.SCISSOR)
    gl.glScissor(*scissor_rect(rect))
    (gl.glEnable if alpha < 1 else gl.glDisable)(gl.BLEND)
    kind = "copy" if kind == "up" and radius == 0 else kind
    uniforms = programs[kind].use()
    gl.glBindTexture(gl.TEXTURE, source.texture)
    f32 = gl.np.float32
    inset = f32(0.5001)
    low = [f32(bounds[i]) + inset for i in range(2)]
    high = [f32(bounds[i + 2]) - inset for i in range(2)]
    for i in range(2):
        if low[i] > high[i]:
            low[i] = high[i] = (bounds[i] + bounds[i + 2]) / 2
    gl.glUniform2f(uniforms["inverseScale"], 1 / scale, 1 / scale)
    gl.glUniform2f(uniforms["origin"], *origin)
    gl.glUniform4f(uniforms["bounds"], *low, *high)
    gl.glUniform2f(uniforms["inverseSourceSize"], 1 / source.width, 1 / source.height)
    gl.glUniform1f(uniforms["radius"], radius)
    gl.glUniform1f(uniforms["alpha"], alpha)
    gl.glDrawArrays(0x0004, 0, 3)


class DamagePipeline(stamp.StampPipeline):
    def __init__(self, width, height, programs, mode):
        super().__init__(width, height, programs, "split")
        self.mode = mode
        self.valid = [False, False]
        self.slot_edits = [None, None]
        self.last_key = self.plan = None
        self.outcome = "full"

    def fitted(self, frame, image):
        left, top, width, height, radius = frame
        bounds = (math.ceil(left), math.ceil(top), math.floor(left + width),
                  math.floor(top + height))
        logical = [tuple(max(1, (bounds[i + 2] - bounds[i]) // divisor)
                         for i in range(2)) for divisor in gl.SCALES]
        fit = clip(bounds, extent((image.width, image.height))) == bounds and all(
            size[0] <= node.width and size[1] <= node.height
            for size, node in zip(logical, self.nodes))
        return (left, top), bounds, logical, fit

    def final_region(self, damage, origin, bounds, logical, params):
        passes, depth, step = params
        f32 = gl.np.float32
        down = [project(damage, bounds, extent(logical[0]), 0.25, origin, 0.25)]

        def between(rect, src, dst, tap, out):
            scale = float(f32(logical[dst][0]) / f32(logical[src][0]))
            return project(rect, extent(logical[src]), out, scale, (0, 0), float(f32(tap)))

        for level in range(1, passes + 1):
            down.append(between(down[-1], level - 1, level, 0.5, extent(logical[level])))
        backing = extent((self.nodes[4].width, self.nodes[4].height))
        if passes == 0:
            return between(down[0], 0, 0, 0, backing)
        dirty = down[-1]
        for level in reversed(range(passes)):
            dst = extent(logical[level]) if level else backing
            dirty = between(dirty, level + 1, level, step, dst)
            if 0 < depth - level < 1:
                seed = down[level] if level else between(down[0], 0, 0, 0, backing)
                dirty = join(dirty, seed)
        return dirty

    def begin(self, frame, image, damage=None, reseed=False, allow_clip=True):
        key = (frame, image.width, image.height) if allow_clip else None
        if reseed or key is None or key != self.last_key:
            self.valid = [False, False]
        full_image = (0, 0, image.width, image.height)
        if damage is None:
            self.slot_edits = [None, None]
        elif damage == full_image:
            self.slot_edits = [full_image, full_image]
        else:
            self.slot_edits = [join(edits, damage) for edits in self.slot_edits]
        self.last_key = key
        self.plan = None
        self.outcome = "full"
        if (self.mode in ("reuse", "stacked") and key is not None and not reseed and
                self.valid[(self.index + 1) % 2] and
                self.slot_edits[(self.index + 1) % 2] == EMPTY):
            self.outcome = "reuse-hit"
            return 4 + ((self.index + 1) % 2)
        if key is not None and self.warm and not reseed and self.valid[self.index]:
            edits = damage if self.mode == "stale-control" else self.slot_edits[self.index]
            if self.mode != "reuse" and edits not in (None, EMPTY, full_image):
                origin, bounds, logical, fitted = self.fitted(frame, image)
                dirty = clip(edits, bounds)
                if fitted and dirty != EMPTY and dirty != bounds:
                    params = gl.filter_params(frame[-1])
                    rect = self.final_region(dirty, origin, bounds, logical, params)
                    backing_area = self.nodes[4].width * self.nodes[4].height
                    if rect != EMPTY and (area(rect) <= backing_area // 4 and
                                          backing_area - area(rect) >= 4096):
                        self.plan = rect
                        self.outcome = "damage"
        return super().begin(frame, image, reseed=reseed, allow_clip=allow_clip)

    def propagate(self):
        if self.outcome == "reuse-hit":
            return
        if self.plan is None:
            wrote_async = self.pending is not None
            write_index = self.index
            super().propagate()
            self.valid[write_index] = wrote_async
            if wrote_async:
                self.slot_edits[write_index] = EMPTY
        else:
            logical, passes, depth, step, scissor = self.pending
            write_slot = 4 + self.index
            for level in range(passes):
                self.step(level + 1, level, logical, "half", clip=scissor)
            for level in reversed(range(1, passes)):
                self.step(level, level + 1, logical, "up", step, min(1.0, depth - level),
                          clip=scissor)
            if not passes or depth < 1:
                self.draw_final_rect(write_slot, 0, logical, "copy", 0, 1)
            if passes:
                self.draw_final_rect(write_slot, 1, logical, "up", step, min(1.0, depth))
            self.slot_edits[self.index] = EMPTY
            self.index = (self.index + 1) % 2
            self.pending = None

    def draw_final_rect(self, dest, source, logical, kind, radius, alpha):
        f32 = gl.np.float32
        scale = float(f32(logical[0][0]) / f32(logical[source][0]))
        draw_region(self.programs, self.nodes[dest], self.nodes[source], extent(logical[source]),
                    scale, (0, 0), kind, radius, alpha, self.plan)
        self.texels += area(self.plan)


def make_programs():
    programs = {name: gl.Program(gl.FRAGMENT.replace("BODY", body))
                for name, body in gl.BODIES.items()}
    programs["scene"] = gl.Program(gl.SCENE)
    copy = programs["stamp-copy"] = gl.Program(stamp.STAMP_COPY)
    copy.stamp_edge = gl.glGetUniformLocation(copy.handle, b"stampEdge")
    return programs


def pipelines(width, height, programs, extra, reverse_allocation=False):
    modes = ("upstream", "sharing", *extra)
    pipes = {}
    for mode in reversed(modes) if reverse_allocation else modes:
        if mode == "upstream":
            pipes[mode] = gl.Pipeline(width, height, programs)
        elif mode == "sharing":
            pipes[mode] = stamp.StampPipeline(width, height, programs, "split")
        else:
            pipes[mode] = DamagePipeline(width, height, programs, mode)
    return {mode: pipes[mode] for mode in modes}


class Scene:
    def __init__(self, width, height, programs, scenario="sparse"):
        self.width, self.height = width, height
        self.image = gl.Surface(width, height)
        self.foreground = gl.Surface(width, height) if scenario == "stationary" else None
        self.programs, self.scenario = programs, scenario
        if scenario in ("solid", "dense-solid", "stationary"):
            self.image.clear((0.08, 0.24, 0.57, 1))
            self.image.clear((0.66, 0.14, 0.33, 1), (0, 0, width, height // 2))
        else:
            gl.scene(programs["scene"], self.image, 43, 2)

    def frame(self, number, explicit=()):
        if self.scenario == "dense" or explicit is None:
            gl.scene(self.programs["scene"], self.image, number + 177, number % 3)
            return None
        if self.foreground:
            y = (number * 37) % max(1, self.height - 48)
            self.foreground.clear((0.2, 0.7, 0.9, 0.6), (0, y, self.width // 3, 48))
            return EMPTY
        if self.scenario == "dense-solid":
            explicit = (0, 0, self.width, self.height)
        elif self.scenario == "solid":
            explicit = (126, 192, 198, 243)
        if explicit == ():
            width, height = min(self.width, 72), min(self.height, 51)
            x = (54 + number * 8) % max(1, self.width - width + 1)
            y = (114 + number * 5) % max(1, self.height - height + 1)
            explicit = (x, y, x + width, y + height)
        if explicit != EMPTY:
            color = ((number % 3) / 2, 1 - (number % 7) / 6, 1, 1)
            self.image.clear(color, scissor_rect(explicit))
        return explicit

    def close(self):
        self.image.close()
        if self.foreground:
            self.foreground.close()


def begin(pipe, frame, image, damage, **options):
    if isinstance(pipe, DamagePipeline):
        return pipe.begin(frame, image, damage, **options)
    return pipe.begin(frame, image, **options)


def compare_slots(reference, ref_slot, candidate, candidate_slot, label):
    expected = reference.nodes[ref_slot].read()
    actual = candidate.nodes[candidate_slot].read()
    if not gl.np.array_equal(expected, actual):
        changed = gl.np.count_nonzero(expected != actual)
        raise AssertionError(f"{label}: {changed} channels differ, slots {ref_slot}, {candidate_slot}")
    return expected.nbytes


def check_stacked_sequence(programs):
    width, height = 521, 1103
    scene = Scene(width, height, programs)
    scene.image.clear((0.22, 0.31, 0.64, 1))
    pipes = pipelines(width, height, programs, ("stacked",))
    reference = pipes["upstream"]
    candidate = pipes["stacked"]
    frame = (0, 0, width, height, 12)
    edits = (EMPTY, (220, 405, 261, 438), (350, 498, 376, 521),
             EMPTY, EMPTY, (235, 562, 254, 580), EMPTY)
    nbytes = 0
    for number, change in enumerate(edits):
        damage = scene.frame(number, change)
        ref_slot = reference.begin(frame, scene.image)
        got_slot = candidate.begin(frame, scene.image, damage)
        nbytes += compare_slots(reference, ref_slot, candidate, got_slot, f"stacked visible {number}")
        old_index = candidate.index
        reference.propagate()
        candidate.propagate()
        if number in (3, 4):
            assert candidate.outcome == "reuse-hit" and candidate.index == old_index
        if number == 5:
            assert candidate.outcome == "damage" and candidate.index != old_index
        nbytes += compare_slots(reference, 4 + ((reference.index + 1) % 2),
                                candidate, 4 + ((candidate.index + 1) % 2),
                                f"stacked produced {number}")
    gl.gl_check()
    scene.close()
    for pipe in pipes.values():
        pipe.close()
    print(f"PASS stacked sequence with two non-rotating hits and an older-slot partial write, "
          f"14 full-slot comparisons, {nbytes:,} RGBA8 byte pairs", flush=True)


def check(programs):
    count = nbytes = differences = 0
    coverage = {"reuse": 0, "damage": 0, "full": 0}
    rng = random.Random(71365)
    for width, height in ((521, 1103), (1103, 521), (661, 665), (137, 231), (9, 23)):
        scene = Scene(width, height, programs)
        pipes = pipelines(width, height, programs,
                          ("incremental", "reuse", "stacked", "stale-control"))
        for number in range(190):
            full = (0, 0, width, height)
            inset = (4.25, 8.5, max(1, width // 2), max(1, height // 2))
            geometry = inset if number // 9 % 3 == 1 else full
            radius = (60, 19, 12, 0, 800, 35, 1)[number // 9 % 7]
            frame = (*geometry, radius)
            change = EMPTY if number % 7 in (0, 1, 2) else ()
            if number % 31 == 0:
                change = None
            elif number % 5 == 0:
                x, y = rng.choice((0, width - 1)), rng.choice((0, height - 1))
                change = (max(0, x - 3), max(0, y - 3), min(width, x + 4), min(height, y + 4))
            elif number % 29 == 0:
                change = (0, 0, width, height)
            damage = scene.frame(number, change)
            options = dict(reseed=number in (38, 99), allow_clip=number % 41 != 0)
            slots = [begin(pipe, frame, scene.image, damage, **options)
                     for pipe in pipes.values()]
            if len(set(slots[:3] + slots[5:])) != 1:
                raise AssertionError(f"lag index mismatch {width}x{height} frame {number}: {slots}")
            label = f"{width}x{height} frame {number} ({frame}, {damage})"
            for mode in ("sharing", "incremental"):
                nbytes += gl.compare(pipes["upstream"], pipes[mode], slots[0], f"{label} {mode}")
            for mode, slot in ("reuse", slots[3]), ("stacked", slots[4]):
                nbytes += compare_slots(pipes["upstream"], slots[0], pipes[mode], slot,
                                        f"{label} {mode} visible")
            for pipe in pipes.values():
                pipe.propagate()
            for mode, slot in itertools.product(("sharing", "incremental"), (4, 5)):
                nbytes += gl.compare(pipes["upstream"], pipes[mode], slot, f"{label} {mode}")
            for mode in ("reuse", "stacked"):
                nbytes += compare_slots(pipes["upstream"], 4 + ((pipes["upstream"].index + 1) % 2),
                                        pipes[mode], 4 + ((pipes[mode].index + 1) % 2),
                                        f"{label} {mode} produced")
            if not differences:
                for slot in (4, 5):
                    try:
                        gl.compare(pipes["upstream"], pipes["stale-control"], slot, label)
                    except AssertionError as error:
                        differences += 1
                        print(f"PASS stale-slot negative control: {error}", flush=True)
                        break
            coverage[pipes["incremental"].outcome] += 1
            if pipes["reuse"].outcome == "reuse-hit":
                coverage["reuse"] += 1
            count += 1
        gl.gl_check()
        scene.close()
        for pipe in pipes.values():
            pipe.close()
    if not differences or not all(coverage.values()):
        raise AssertionError(f"incomplete coverage: {coverage}, stale differences={differences}")
    print(f"PASS {count} frames, {count * 10} full-slot comparisons, {nbytes:,} RGBA8 byte pairs, "
          f"decisions {coverage}", flush=True)


WORKLOADS = (
    ("stationary-foreground", 1344, 2992, (0, 0, 1344, 2992, 60), "stationary"),
    ("solid-portrait", 1344, 2992, (0, 0, 1344, 2992, 60), "solid"),
    ("solid-landscape", 2992, 1344, (0, 0, 2992, 1344, 60), "solid"),
    ("fractional-offset", 1081, 2401, (31.25, 52.5, 719, 1117, 12), "solid"),
    ("full-motion-fallback", 1344, 2992, (0, 0, 1344, 2992, 60), "dense"),
    ("dense-solid-fallback", 1344, 2992, (0, 0, 1344, 2992, 60), "dense-solid"),
    ("moving-textured-wide-radius", 1344, 2992, (0, 0, 1344, 2992, 800), "sparse"),
)


def bench(programs, pairs, raw, workloads, reverse_allocation):
    fields = ("workload", "frame", "order", "mode", "wall_us", "cpu_us", "pass_writes", "decision")
    with raw.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(fields)
        for label, width, height, frame, scenario in WORKLOADS:
            if workloads and label not in workloads:
                continue
            scene = Scene(width, height, programs, scenario)
            extra = ("stacked", "reuse") if scene.foreground else ("incremental",)
            pipes = pipelines(width, height, programs, extra, reverse_allocation)
            forward = tuple(pipes)
            reverse = tuple(reversed(forward))
            orders = [row[i:] + row[:i] for row in (forward, reverse)
                      for i in range(len(row))]
            samples = {mode: [[], [], []] for mode in pipes}
            for number in range(12 + pairs):
                damage = scene.frame(number)
                gl.glFinish()
                for order, mode in enumerate(orders[number % len(orders)]):
                    pipe = pipes[mode]
                    pipe.texels = 0
                    start_wall = time.perf_counter_ns()
                    start_cpu = time.process_time_ns()
                    begin(pipe, frame, scene.image, damage)
                    pipe.propagate()
                    gl.glFinish()
                    cpu = (time.process_time_ns() - start_cpu) / 1000
                    wall = (time.perf_counter_ns() - start_wall) / 1000
                    if number >= 12:
                        for series, sample in zip(samples[mode], (wall, cpu, pipe.texels)):
                            series.append(sample)
                        writer.writerow((label, number - 12, order, mode, f"{wall:.3f}", f"{cpu:.3f}",
                                         pipe.texels, getattr(pipe, "outcome", "full")))
            gl.gl_check()
            stream.flush()
            for mode in pipes:
                values = samples[mode]
                medians = [round(statistics.median(series), 2) for series in values]
                ratios = [[round(100 * statistics.median(1 - trial / base
                          for trial, base in zip(values[i], samples[baseline][i])), 2)
                          for i in range(3)] for baseline in ("upstream", "sharing")]
                print(label, mode, f"medians(wall us, CPU us, writes)={medians}",
                      f"paired reduction vs upstream {ratios[0]}%, vs sharing {ratios[1]}%",
                      flush=True)
                pipes[mode].close()
            scene.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("pixels", "bench", "both"), default="both")
    parser.add_argument("--pairs", type=int, default=24)
    parser.add_argument("--raw", type=Path, default=Path("kawase-damage-raw.csv"))
    parser.add_argument("--workload", action="append", choices=[row[0] for row in WORKLOADS])
    parser.add_argument("--reverse-allocation", action="store_true",
                        help="reverse benchmark GL allocation order, preserving timing order")
    args = parser.parse_args()
    if args.pairs < 1:
        parser.error("--pairs must be positive")
    gl.context()
    programs = make_programs()
    if args.mode in ("pixels", "both"):
        check_stacked_sequence(programs)
        check(programs)
    if args.mode in ("bench", "both"):
        print(f"Reversed benchmark GL allocation: {args.reverse_allocation}", flush=True)
        bench(programs, args.pairs, args.raw, args.workload, args.reverse_allocation)


if __name__ == "__main__":
    main()
