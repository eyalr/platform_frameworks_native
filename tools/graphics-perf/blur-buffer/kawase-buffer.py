#!/usr/bin/env python3
"""Replay held and changing SDR buffer layers over the Kawase GLES reference."""

import argparse
import csv
from dataclasses import dataclass, replace
import importlib.util
import itertools
import os
from pathlib import Path
import random
import sys
import time

sys.dont_write_bytecode = True


def load_model(root):
    spec = importlib.util.spec_from_file_location(
        "damage_model", root / "blur-incremental" / "kawase-damage.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


ASSET = """#version 300 es
precision highp float;
uniform vec2 size;
uniform float palette;
uniform float app;
out vec4 outColor;
void main() {
    vec2 uv = gl_FragCoord.xy / size;
    vec3 base = mix(vec3(.05, .16, .32), vec3(.44, .71, .58), uv.y);
    float swirls = sin(8.0 * uv.x + 6.0 * uv.y) * sin(12.0 * uv.y - 4.0 * uv.x);
    vec3 wallpaper = mix(base, base.bgr, palette) + .15 * swirls * vec3(.9, .8, .5);
    vec3 page = mix(vec3(.08, .12, .19), vec3(.25, .35, .47), palette);
    float row = fract(uv.y * 12.0);
    float col = fract(uv.x * 2.0);
    if (col > .08 && col < .92 && row > .09 && row < .91) {
        page = mix(vec3(.77, .84, .90), vec3(.91, .52, .29), palette);
        if (col < .32) {
            page = mix(vec3(.12, .48, .55), vec3(.25, .15, .5), palette);
            if (length(vec2((col - .2) * 2.0, row - .5)) < .17) page += .25;
        } else if (abs(row - .33) < .018 || abs(row - .53) < .016 ||
                   (abs(row - .72) < .012 && col < .66)) {
            page *= .37;
        }
    }
    float grain = (fract(dot(gl_FragCoord.xy, vec2(.7549, .5698))) - .5) / 80.0;
    outColor = vec4(mix(wallpaper, page, app) + grain, 1.0);
}
"""

BACKGROUND = """#version 300 es
precision highp float;
uniform highp sampler2D wall;
uniform highp sampler2D appImage;
uniform vec2 size;
uniform vec4 transform;
uniform vec4 appSettings;
out vec4 outColor;
void main() {
    vec2 uv = gl_FragCoord.xy / size;
    vec3 bg = texture(wall, uv).rgb;
    vec2 p = uv - vec2(.5);
    if (appSettings.z > .5) p = vec2(p.y, -p.x);
    vec2 sampleAt = p * transform.xy + transform.zw + vec2(.5);
    if (appSettings.x > 0.0 && all(greaterThanEqual(sampleAt, vec2(0.0))) &&
        all(lessThan(sampleAt, vec2(1.0)))) {
        vec3 app = texture(appImage, sampleAt).rgb;
        bg = mix(bg, app * appSettings.y, appSettings.x);
    }
    outColor = vec4(bg, 1.0);
}
"""

DISPLAY = """#version 300 es
precision highp float;
uniform highp sampler2D current;
uniform highp sampler2D lag;
uniform vec4 blurRect;
uniform vec2 lagSize;
uniform float strength;
out vec4 outColor;
void main() {
    vec2 xy = gl_FragCoord.xy;
    vec4 bg = texelFetch(current, ivec2(xy), 0);
    if (all(greaterThanEqual(xy, blurRect.xy)) && all(lessThan(xy, blurRect.zw))) {
        vec4 blurred = texture(lag, (xy - blurRect.xy) / (lagSize * 4.0));
        bg = mix(bg, blurred, strength);
    }
    outColor = bg;
}
"""

OVERLAY = """#version 300 es
precision highp float;
uniform vec4 paint;
out vec4 outColor;
void main() {
    outColor = vec4(paint.rgb * paint.a, paint.a);
}
"""

MODELS = ("qpr2-stock", "d68ddee", "buffer-reuse")


@dataclass(frozen=True)
class Input:
    latch: int | None
    wallpaper_latch: int | None = 1
    wallpaper_payload: int = 0
    buffer_id: int = 4
    frame_id: int = 7
    payload: int = 0
    wallpaper_only: bool = False
    transform: tuple = (1.0, 1.0, 0.0, 0.0)
    alpha: float = 1.0
    gain: float = 1.0
    rotate: bool = False
    nearest: bool = False
    dataspace: str = "srgb"
    protected: bool = False
    front: bool = False
    damage: str = "omitted"
    solid: float | None = None
    overlay: float | None = None

    def base_key(self, variant, fault):
        if variant == "qpr2-stock":
            return None
        if self.solid is not None:
            return ("solid",)
        if variant != "buffer-reuse":
            return None
        if self.protected and fault != "trust-protected":
            return None
        if self.front and fault != "trust-front":
            return None
        if self.wallpaper_latch is None or (not self.wallpaper_only and self.latch is None
                                            and fault != "trust-missing"):
            return None
        if self.wallpaper_only:
            return "buffer", self.wallpaper_latch
        latch = None if fault == "producer-ids" else self.latch
        metadata = None if fault == "ignore-metadata" else (
            self.transform, self.alpha, self.gain, self.rotate, self.nearest, self.dataspace)
        return "buffer", self.wallpaper_latch, self.buffer_id, self.frame_id, latch, metadata


class Draw:
    def __init__(self, gl, damage, width, height):
        self.gl, self.width, self.height = gl, width, height
        self.programs = damage.make_programs()
        self.image = gl.Surface(width, height)
        self.output = gl.Surface(width, height)
        self.asset = gl.Program(ASSET)
        self.background = gl.Program(BACKGROUND)
        self.display = gl.Program(DISPLAY)
        self.overlay = gl.Program(OVERLAY)
        for program, first, second in ((self.background, "wall", "appImage"),
                                       (self.display, "current", "lag")):
            program.use()
            gl.glUniform1i(self.uniform(program, first), 0)
            gl.glUniform1i(self.uniform(program, second), 1)
        self.walls = tuple(self.make_texture(width, height, index, 0) for index in range(2))
        self.apps = tuple(self.make_texture(width, height, index / 3, 1)
                          for index in range(4))
        gl.glFinish()

    def uniform(self, program, name):
        return self.gl.glGetUniformLocation(program.handle, name.encode())

    def make_texture(self, width, height, palette, app):
        gl = self.gl
        output = gl.Surface(width, height)
        output.bind()
        gl.glDisable(gl.SCISSOR)
        gl.glDisable(gl.BLEND)
        self.asset.use()
        gl.glUniform2f(self.uniform(self.asset, "size"), width, height)
        gl.glUniform1f(self.uniform(self.asset, "palette"), palette)
        gl.glUniform1f(self.uniform(self.asset, "app"), app)
        gl.glDrawArrays(4, 0, 3)
        return output

    def paint(self, target, color, rect):
        gl = self.gl
        target.bind()
        gl.glEnable(gl.SCISSOR)
        gl.glScissor(*rect)
        gl.glEnable(gl.BLEND)
        self.overlay.use()
        gl.glUniform4f(self.uniform(self.overlay, "paint"), *color)
        gl.glDrawArrays(4, 0, 3)
        gl.glDisable(gl.BLEND)

    def solid_rect(self):
        return self.width // 4, self.height // 3, 23, 31

    def compose(self, source):
        gl = self.gl
        if source.solid is not None:
            self.image.clear((.07, .27, .49, 1.0))
            self.paint(self.image, (source.solid, .25, .5, .85), self.solid_rect())
            return
        self.image.bind()
        gl.glDisable(gl.SCISSOR)
        gl.glDisable(gl.BLEND)
        self.background.use()
        gl.glBindTexture(gl.TEXTURE, self.walls[source.wallpaper_payload].texture)
        gl.glActiveTexture(gl.TEXTURE0 + 1)
        gl.glBindTexture(gl.TEXTURE, self.apps[source.payload].texture)
        filtering = 0x2600 if source.nearest else 0x2601
        gl.glTexParameteri(gl.TEXTURE, 0x2800, filtering)
        gl.glTexParameteri(gl.TEXTURE, 0x2801, filtering)
        gl.glUniform2f(self.uniform(self.background, "size"), self.width, self.height)
        gl.glUniform4f(self.uniform(self.background, "transform"), *source.transform)
        gl.glUniform4f(self.uniform(self.background, "appSettings"),
                       0.0 if source.wallpaper_only else source.alpha,
                       source.gain, float(source.rotate), 0.0)
        gl.glDrawArrays(4, 0, 3)
        gl.glActiveTexture(gl.TEXTURE0)

        if source.overlay is not None:
            self.paint(self.image, (source.overlay, .25, .5, .85), self.solid_rect())

    def present(self, lag, frame, number):
        gl = self.gl
        self.output.bind()
        gl.glDisable(gl.SCISSOR)
        gl.glDisable(gl.BLEND)
        self.display.use()
        gl.glBindTexture(gl.TEXTURE, self.image.texture)
        gl.glActiveTexture(gl.TEXTURE0 + 1)
        gl.glBindTexture(gl.TEXTURE, lag.texture)
        x, y, width, height, radius = frame
        gl.glUniform4f(self.uniform(self.display, "blurRect"), x, y, x + width, y + height)
        gl.glUniform2f(self.uniform(self.display, "lagSize"), lag.width, lag.height)
        gl.glUniform1f(self.uniform(self.display, "strength"), min(1.0, radius / 10))
        gl.glDrawArrays(4, 0, 3)
        gl.glActiveTexture(gl.TEXTURE0)
        self.paint(self.output, (.92, .94, .98, .58),
                   (self.width // 9, (number % 11) * self.height // 16,
                    self.width * 7 // 9, self.height // 6))
        self.paint(self.output, (.12, .16, .20, .86),
                   (self.width // 4 + number % 4, self.height // 19,
                    self.width // 2, max(1, self.height // 65)))

    def close(self):
        for surface in (self.image, self.output, *self.walls, *self.apps):
            surface.close()
        for program in (*self.programs.values(), self.asset, self.background,
                        self.display, self.overlay):
            self.gl.glDeleteProgram(program.handle)


class Replay:
    def __init__(self, gl, damage, draw, variant, poison=False, fault=None):
        self.variant, self.draw, self.fault = variant, draw, fault
        if variant == "qpr2-stock":
            self.pipe = gl.Pipeline(draw.width, draw.height, draw.programs, poison=poison)
        else:
            self.pipe = damage.DamagePipeline(draw.width, draw.height, draw.programs, "native")
            self.pipe.poison = poison
        self.proof = self.previous = None
        self.hit = False
        self.damage = damage

    def begin(self, number, frame, source, reset=False, eligible=True):
        self.pipe.texels = 0
        self.pipe.stamp_writes = 0
        base = source.base_key(self.variant, self.fault) if eligible else None
        color = source.overlay if source.solid is None else source.solid
        key = (frame, base, color) if base is not None else None
        contiguous = self.proof is not None and (self.proof[0] == number - 1
                                                 or self.fault == "ignore-gap")
        self.hit = bool(key is not None and not reset and contiguous and self.proof[1] == key)
        self.path = "hit" if self.hit else "full"
        if self.hit:
            self.pending_proof = (number, key)
            return self.ready()
        if self.variant == "qpr2-stock":
            slot = self.pipe.begin(frame, self.draw.image, reseed=reset)
        else:
            dirty = None
            # A known color-only solid edit can use the existing incremental route.
            # The complete buffer key must remain unchanged, including latch identity.
            if (base is not None and color is not None and self.previous is not None and
                    frame == self.previous[0] and base == self.previous[1] and not reset):
                if self.previous[2] == color:
                    dirty = self.damage.EMPTY
                else:
                    x, y, w, h = self.draw.solid_rect()
                    dirty = x - 2, y - 2, x + w + 2, y + h + 2
            self.previous = key if color is not None else None
            slot = self.pipe.begin(frame, self.draw.image, dirty, reseed=reset)
            if self.pipe.outcome == "damage":
                self.path = "incremental"
        self.pending_proof = ((number, key) if key is not None and
                              (self.pipe.pending is not None or self.fault == "prime-ready")
                              else None)
        return slot

    def propagate(self):
        if not self.hit:
            self.pipe.propagate()
            if self.path == "full" and self.pipe.stamp_writes:
                self.path = "sharing"
        self.proof = self.pending_proof

    def ready(self):
        return 4 + ((self.pipe.index + 1) % 2)


def geometry(width, height):
    return ((0, 0, width, height, 60),
            (width / 9 + .25, height / 8 + .5, width * .55, height * .46, 12),
            (width / 9 + .25, height / 8 + .5, width * .55, height * .46, 3))


def cases(width, height):
    full, crop, crossfade = geometry(width, height)
    original = Input(100)
    held = replace(original, latch=101, payload=1, damage="empty")
    omitted = replace(held, latch=102, payload=2, damage="omitted")
    moved = replace(omitted, latch=103, transform=(1.03, .98, .0625, -.125))
    sampled = replace(moved, nearest=True)
    translucent = replace(sampled, alpha=.72)
    converted = replace(translucent, gain=.83, dataspace="display-p3-model")
    rotated = replace(converted, rotate=True)
    protected = replace(rotated, protected=True)
    front = replace(rotated, front=True, payload=3)
    missing = replace(rotated, latch=None)
    no_wall_token = replace(rotated, wallpaper_latch=None)
    wallpaper = replace(original, wallpaper_only=True)
    solid = replace(original, solid=.1)
    changed_solid = replace(solid, solid=.8)
    mixed = tuple(replace(original, overlay=color) for color in (.1, .25, .8))
    return (
        # label, geometry, source, reset, eligible, skipped frame count, expected candidate hit
        ("prime", full, original, True, True, 0, False),
        ("warm-after-prime", full, original, False, True, 0, False),
        ("held-a", full, original, False, True, 0, True),
        ("held-b", full, original, False, True, 0, True),
        ("new-latch-same-producer-ids-empty", full, held, False, True, 0, False),
        ("new-buffer-held", full, held, False, True, 0, True),
        ("new-latch-same-producer-ids-omitted", full, omitted, False, True, 0, False),
        ("same-pixels-new-latch", full, replace(omitted, latch=103), False, True, 0, False),
        ("transform", full, moved, False, True, 0, False),
        ("sampling", full, sampled, False, True, 0, False),
        ("alpha", full, translucent, False, True, 0, False),
        ("color-metadata", full, converted, False, True, 0, False),
        ("rotate", full, rotated, False, True, 0, False),
        ("crop", crop, rotated, False, True, 0, False),
        ("crop-held", crop, rotated, False, True, 0, True),
        ("crossfade", crossfade, rotated, False, True, 0, False),
        ("crossfade-held", crossfade, rotated, False, True, 0, True),
        ("protected", crossfade, protected, False, True, 0, False),
        ("protected-held", crossfade, protected, False, True, 0, False),
        ("after-protection", crossfade, rotated, False, True, 0, False),
        ("front-buffer", crossfade, front, False, True, 0, False),
        ("front-mutation", crossfade, replace(front, payload=0), False, True, 0, False),
        ("missing-latch", crossfade, missing, False, True, 0, False),
        ("missing-latch-mutation", crossfade, replace(missing, payload=3), False, True, 0, False),
        ("missing-wallpaper-latch", crossfade, no_wall_token, False, True, 0, False),
        ("return", crossfade, rotated, False, True, 0, False),
        ("gap", crossfade, rotated, False, True, 1, False),
        ("after-gap", crossfade, rotated, False, True, 0, True),
        ("unsupported", crossfade, rotated, False, False, 0, False),
        ("after-unsupported", crossfade, rotated, False, True, 0, False),
        ("reset", crossfade, rotated, True, True, 0, False),
        ("after-reset", crossfade, rotated, False, True, 0, False),
        ("texture-held", crossfade, rotated, False, True, 0, True),
        ("nav-home", full, wallpaper, False, True, 0, False),
        ("wallpaper-held", full, wallpaper, False, True, 0, True),
        ("new-wallpaper-latch", full, replace(wallpaper, wallpaper_latch=2, wallpaper_payload=1), False, True, 0, False),
        ("nav-return", full, original, False, True, 0, False),
        ("solid", full, solid, False, True, 0, False),
        ("solid-held", full, solid, False, True, 0, True),
        ("solid-edit-older-slot", full, changed_solid, False, True, 0, False),
        ("solid-held-again", full, changed_solid, False, True, 0, True),
        ("solid-edit-preceding-slot", full, solid, False, True, 0, False),
        ("mixed-start", full, mixed[0], False, True, 0, False),
        ("mixed-edit", full, mixed[1], False, True, 0, False),
        ("mixed-hold", full, mixed[1], False, True, 0, True),
        ("mixed-small-solid-edit", full, mixed[2], False, True, 0, False),
        ("mixed-new-latch-plus-solid-edit", full, replace(mixed[0], latch=555, payload=3),
         False, True, 0, False),
        ("mixed-hold-new-latch", full, replace(mixed[0], latch=555, payload=3),
         False, True, 0, True),
    )


def compare(gl, expected, actual, label):
    if not gl.np.array_equal(expected, actual):
        raise AssertionError(f"{label}: {gl.np.count_nonzero(expected != actual):,} changed bytes")
    return expected.nbytes


def check(gl, damage, csv_path):
    fields = ("extent", "scenario", "display_frame", "mode", "path", "visible_slot",
              "ready_slot", "cascade_draw_writes", "byte_pairs")
    with csv_path.open("w", newline="", encoding="utf-8") as log:
        writer = csv.DictWriter(log, fieldnames=fields)
        writer.writeheader()
        compared_bytes = hits = frames = 0
        for width, height in ((1081, 2401), (2401, 1081), (431, 937), (137, 319)):
            draw = Draw(gl, damage, width, height)
            runs = [Replay(gl, damage, draw, mode, poison=True) for mode in MODELS]
            number = 0
            for label, frame, source, reset, eligible, gap, expect_hit in cases(width, height):
                number += 1 + gap
                draw.compose(source)
                expected = None
                for run in runs:
                    slot = run.begin(number, frame, source, reset, eligible)
                    expected_hit = (expect_hit if run.variant == "buffer-reuse" else
                                    expect_hit and source.solid is not None
                                    and run.variant == "d68ddee")
                    assert run.hit == expected_hit, (label, run.variant, run.hit, expected_hit)
                    draw.present(run.pipe.nodes[slot], frame, number)
                    output = draw.output.read()
                    selected = run.pipe.nodes[slot].read()
                    previous = run.pipe.nodes[9 - slot].read() if run.hit else None
                    run.propagate()
                    ready = run.ready()
                    newest = run.pipe.nodes[ready].read()
                    spare = run.pipe.nodes[9 - ready].read()
                    prefix = f"{width}x{height} {label} {run.variant}"
                    count = 0
                    if expected is None:
                        expected = output, selected, newest, spare
                    else:
                        for category, reference, current in zip(
                                ("presented", "selected lag", "newest lag"), expected,
                                (output, selected, newest)):
                            count += compare(gl, reference, current, prefix + " " + category)
                        if run.hit:
                            assert slot == ready
                            count += compare(gl, previous, spare, prefix + " untouched physical slot")
                        elif ready != slot:
                            count += compare(gl, selected, spare, prefix + " former read slot")
                        elif reset:
                            count += compare(gl, expected[3], spare, prefix + " second prime slot")
                    if width == 1081 and label == "mixed-small-solid-edit":
                        assert (run.path == "incremental") == (run.variant == "buffer-reuse"), (
                            label, run.variant, run.path)
                    if label == "mixed-new-latch-plus-solid-edit":
                        assert run.path != "incremental"
                    hits += int(run.hit and run.variant == "buffer-reuse")
                    compared_bytes += count
                    writer.writerow(dict(extent=f"{width}x{height}", scenario=label,
                                         display_frame=number, mode=run.variant, path=run.path,
                                         visible_slot=slot, ready_slot=ready, byte_pairs=count,
                                         cascade_draw_writes=run.pipe.texels))
                frames += 1
            for run in runs:
                run.pipe.close()
            draw.close()
            gl.gl_check()
        print(f"PASS {frames} frames, {hits} candidate hits, {compared_bytes:,} byte pairs",
              flush=True)


def negative(gl, damage, fault, target, check_pixels=True):
    width, height = 143, 331
    draw = Draw(gl, damage, width, height)
    stock = Replay(gl, damage, draw, "qpr2-stock", poison=True)
    wrong = Replay(gl, damage, draw, "buffer-reuse", poison=True, fault=fault)
    sequence = cases(width, height)
    if fault == "prime-ready":
        small = geometry(width, height)[2]
        sequence = [(label, small, source, reset, eligible, gap, expected)
                    for label, _, source, reset, eligible, gap, expected in sequence]
    number = 0
    for label, frame, source, reset, eligible, gap, _ in sequence:
        number += 1 + gap
        draw.compose(source)
        for run in (stock, wrong):
            run.begin(number, frame, source, reset, eligible)
            run.propagate()
        if label == target:
            assert wrong.hit, (fault, label)
            reference, candidate = (run.pipe.nodes[run.ready()].read() for run in (stock, wrong))
            unequal = gl.np.count_nonzero(reference != candidate)
            if check_pixels:
                assert unequal > 0, fault
            observation = (f"{unequal:,} changed newest-lag bytes" if check_pixels
                           else "forbidden reuse detected by eligibility check")
            print(f"PASS negative {fault} at {label}, {observation}", flush=True)
            break
    else:
        raise AssertionError(f"Missing negative control target {target}")
    for run in (stock, wrong):
        run.pipe.close()
    draw.close()
    gl.gl_check()


WORKLOADS = {
    "held-app-full": (1081, 2401),
    "held-wallpaper-crop": (1081, 2401),
    "mixed-app-navigation": (1081, 2401),
    "streaming-app-full": (1081, 2401),
}


def trial_input(workload, number, width, height):
    full, crop, _ = geometry(width, height)
    if workload == "held-app-full":
        return full, Input(1), True
    if workload == "held-wallpaper-crop":
        return crop, Input(1, wallpaper_only=True), True
    if workload == "streaming-app-full":
        return full, Input(number + 1000, payload=number % 4, damage="empty"), False
    cycle, phase = divmod(number, 8)
    if phase in (0, 1):
        return full, Input(1, wallpaper_only=True), phase == 1
    if phase < 5:
        return crop, Input(1000 + cycle * 2, payload=cycle % 4, alpha=.74), phase != 2
    return full, Input(1001 + cycle * 2, payload=(cycle + 1) % 4), phase != 5


def bench(gl, damage, args):
    rng = random.Random(137)
    allocation = tuple(reversed(MODELS)) if args.reverse_allocation else MODELS
    columns = ("workload", "pair", "order", "mode", "path", "wall_us", "process_cpu_us",
               "submit_thread_cpu_us", "total_thread_cpu_us", "cascade_draw_writes",
               "stamp_clear_texels", "screen_draw_writes", "allocation_order")
    with args.raw.open("w", newline="", encoding="utf-8") as log:
        writer = csv.writer(log)
        writer.writerow(columns)
        for label in args.workload or WORKLOADS:
            width, height = WORKLOADS[label]
            draw = Draw(gl, damage, width, height)
            runs = {mode: Replay(gl, damage, draw, mode) for mode in allocation}
            permutations = list(itertools.permutations(MODELS))
            for number in range(-18, args.pairs):
                if number % 6 == 0:
                    rng.shuffle(permutations)
                frame, source, hit = trial_input(label, number, width, height)
                for order, mode in enumerate(permutations[number % 6]):
                    run = runs[mode]
                    gl.glFinish()
                    wall0 = time.perf_counter_ns()
                    process0 = time.process_time_ns()
                    thread0 = time.thread_time_ns()
                    draw.compose(source)
                    visible = run.begin(number, frame, source)
                    draw.present(run.pipe.nodes[visible], frame, number)
                    run.propagate()
                    submit_thread = time.thread_time_ns() - thread0
                    gl.glFinish()
                    total_thread = time.thread_time_ns() - thread0
                    process = time.process_time_ns() - process0
                    wall = time.perf_counter_ns() - wall0
                    if number >= 0:
                        assert run.hit == (mode == "buffer-reuse" and hit), (label, number, mode)
                        clear = run.pipe.nodes[4].width ** 2 if run.path == "sharing" else 0
                        screen = (2 * width * height + (width * 7 // 9) * (height // 6)
                                  + (width // 2) * max(1, height // 65))
                        writer.writerow((label, number, order, mode, run.path, wall / 1000,
                                         process / 1000, submit_thread / 1000, total_thread / 1000,
                                         run.pipe.texels, clear, screen,
                                         "reverse" if args.reverse_allocation else "forward"))
                if number >= 0 and number % 6 == 5:
                    log.flush()
            for run in runs.values():
                run.pipe.close()
            draw.close()
            gl.gl_check()
            print(f"PASS timing {label} with {args.pairs} balanced groups", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--harness-root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--pixels", type=Path)
    parser.add_argument("--raw", type=Path)
    parser.add_argument("--workload", action="append", choices=WORKLOADS)
    parser.add_argument("--pairs", type=int, default=48)
    parser.add_argument("--reverse-allocation", action="store_true")
    args = parser.parse_args()
    if not (args.pixels or args.raw):
        parser.error("specify --pixels or --raw")
    if not args.pairs or args.pairs % 6 or args.pairs < 0:
        parser.error("--pairs must be a positive multiple of six")
    os.environ.setdefault("LP_NUM_THREADS", "2")
    damage = load_model(args.harness_root)
    gl = damage.gl
    gl.context()
    gl.bind_library("libGLESv2.so.2", "gl", dict(
        ActiveTexture=(None, gl.U), Uniform1i=(None, gl.I, gl.I), DeleteProgram=(None, gl.U)))
    gl.TEXTURE0 = 0x84C0
    if args.pixels:
        check(gl, damage, args.pixels)
        for fault, target in (("producer-ids", "new-latch-same-producer-ids-empty"),
                              ("ignore-metadata", "transform"),
                              ("trust-front", "front-mutation"),
                              ("trust-missing", "missing-latch-mutation"),
                              ("prime-ready", "warm-after-prime")):
            negative(gl, damage, fault, target)
        negative(gl, damage, "trust-protected", "protected-held", check_pixels=False)
        negative(gl, damage, "ignore-gap", "gap", check_pixels=False)
    if args.raw:
        bench(gl, damage, args)


if __name__ == "__main__":
    main()
