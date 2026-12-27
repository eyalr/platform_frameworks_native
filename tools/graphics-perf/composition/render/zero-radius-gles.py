#!/usr/bin/env python3
"""RGBA8 GLES model of backdrop scheduling and the eliminated composition blit."""

import argparse
import csv
from dataclasses import dataclass
import importlib.util
from pathlib import Path
import statistics
import sys
import time

sys.dont_write_bytecode = True
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--gles-model", type=Path, required=True)
parser.add_argument("--raw", type=Path, required=True)
parser.add_argument("--pairs", type=int, default=48)
args = parser.parse_args()

spec = importlib.util.spec_from_file_location("gles_model", args.gles_model)
gl = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gl)

SHADER = """#version 300 es
precision highp float;
uniform highp sampler2D image;
uniform int mode;
out vec4 outColor;

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 last = textureSize(image, 0) - ivec2(1);
    if (mode == 0) {
        outColor = texelFetch(image, p, 0);
    } else if (mode == 1) {
        outColor = 0.5 * texelFetch(image, p, 0)
                 + 0.25 * texelFetch(image, max(p - ivec2(9, 0), ivec2(0)), 0)
                 + 0.25 * texelFetch(image, min(p + ivec2(9, 0), last), 0);
    } else {
        outColor = texelFetch(image, min(p + ivec2(17, 0), last), 0);
    }
}
"""
FBO_COPY, BACKGROUND_EFFECT, BEHIND_EFFECT = 0, 1, 2


@dataclass(frozen=True)
class Layer:
    radius: int = 0
    regions: tuple = ()
    behind: bool = False
    opaque: bool = False


def offscreen_transition(layers, candidate):
    for index, layer in enumerate(layers):
        if layer.opaque:
            continue
        wants_copy = layer.behind or 0 < layer.radius < 10
        wants_copy |= any((radius > 0 or not candidate) and radius < 10
                          for radius in layer.regions)
        if wants_copy:
            return index
    return None


def image_draw(program, source, dest, mode, clip=None):
    dest.bind()
    if clip:
        gl.glEnable(gl.SCISSOR)
        gl.glScissor(*clip)
    else:
        gl.glDisable(gl.SCISSOR)
    program.use()
    gl.glUniform1i(gl.glGetUniformLocation(program.handle, b"mode"), mode)
    gl.glBindTexture(gl.TEXTURE, source.texture)
    gl.glDrawArrays(0x0004, 0, 3)


def draw_scene(program, layers, surfaces, candidate, poison=False):
    output, offscreen, snapshot = surfaces
    width, height = output.width, output.height
    transition = offscreen_transition(layers, candidate)
    active = output if transition is None else offscreen
    if poison:
        output.clear((1.0, 0.0, 1.0, 1.0))
        offscreen.clear((0.0, 0.0, 1.0, 1.0))
    active.clear((0.0, 0.0, 0.0, 0.0))
    active.clear((0.72, 0.15, 0.42, 1.0), (7, 9, width - 17, height - 19))
    active.clear((0.12, 0.88, 0.20, 1.0), (width // 2, 9, width // 3, height - 19))
    for number, layer in enumerate(layers):
        first_snapshot = number == transition
        if first_snapshot:
            image_draw(program, active, output, FBO_COPY)
            source = offscreen
            active = output
        if layer.opaque:
            continue
        modes = [BACKGROUND_EFFECT] * sum(radius > 0 for radius in (layer.radius, *layer.regions))
        if layer.behind:
            modes.append(BEHIND_EFFECT)
        if modes and not first_snapshot:
            image_draw(program, active, snapshot, FBO_COPY)
            source = snapshot
        for effect, mode in enumerate(modes):
            clip = (width // 3 + 4 * number, 10 + 4 * effect, width // 2, height // 2)
            image_draw(program, source, active, mode, clip)
    active.clear((0.28, 0.20, 0.85, 1.0), (2, 2, width // 16, height // 16))
    return transition


def pixels(program):
    fixtures = (
        ("empty", (), None, None),
        ("only zero", (Layer(regions=(0, 0)),), 0, None),
        ("opaque zero", (Layer(regions=(0,), opaque=True),), None, None),
        ("same layer large and zero", (Layer(radius=40, regions=(0, 40)),), 0, None),
        ("small radius", (Layer(regions=(2, 0, 15)),), 0, 0),
        ("later small radius", (Layer(regions=(0,)), Layer(radius=2)), 0, 1),
        ("later Behind effect", (Layer(regions=(0,)), Layer(behind=True)), 0, 1),
        ("two Behind effects",
         (Layer(regions=(0,)), Layer(behind=True), Layer(behind=True, regions=(0,))), 0, 1),
        ("Behind between filtered layers",
         (Layer(radius=20), Layer(regions=(0,)), Layer(behind=True), Layer(radius=4)), 1, 2),
    )
    compared = 0
    for width, height in ((1344, 2992), (2992, 1344), (139, 259)):
        surfaces = [gl.Surface(width, height) for _ in range(3)]
        for name, layers, old_transition, new_transition in fixtures:
            output = surfaces[0]
            assert draw_scene(program, layers, surfaces, False, poison=True) == old_transition
            reference = output.read()
            assert draw_scene(program, layers, surfaces, True, poison=True) == new_transition
            candidate = output.read()
            diff = gl.np.count_nonzero(candidate != reference)
            assert diff == 0, (width, height, name, diff)
            compared += reference.nbytes
        for surface in surfaces:
            surface.close()
    print(f"PASS {len(fixtures) * 3} cases, {compared:,} exact RGBA8 byte pairs", flush=True)


def benchmark(program, writer):
    writer.writerow(("case", "pair", "order", "mode", "wall_us", "process_cpu_us",
                     "composition_blits", "composition_blit_pixels"))
    for label, width, height, layers in (
        ("portrait-zero", 1344, 2992, (Layer(regions=(0,)),)),
        ("landscape-zero", 2992, 1344, (Layer(regions=(0,)),)),
        ("portrait-no-blur", 1344, 2992, ()),
    ):
        surfaces = [gl.Surface(width, height) for _ in range(3)]
        gains = [[], []]
        for pair in range(-8, args.pairs):
            durations = {}
            for order, candidate in enumerate((False, True) if pair % 2 else (True, False)):
                gl.glFinish()
                start_cpu = time.process_time_ns()
                start_wall = time.perf_counter_ns()
                copied = draw_scene(program, layers, surfaces, candidate) is not None
                gl.glFinish()
                wall = (time.perf_counter_ns() - start_wall) / 1000
                cpu = (time.process_time_ns() - start_cpu) / 1000
                durations[candidate] = (wall, cpu)
                if pair >= 0:
                    writer.writerow((label, pair, order, "candidate" if candidate else "reference",
                                     f"{wall:.3f}", f"{cpu:.3f}", int(copied),
                                     int(copied) * width * height))
            if pair >= 0:
                for metric in range(2):
                    gains[metric].append(1 - durations[True][metric] / durations[False][metric])
        print(f"{label}: median paired wall reduction {statistics.median(gains[0]):.2%}, "
              f"process CPU reduction {statistics.median(gains[1]):.2%}", flush=True)
        for surface in surfaces:
            surface.close()


gl.context()
gl.bind_library("libGLESv2.so.2", "gl", {"Uniform1i": (None, gl.I, gl.I)})
program = gl.Program(SHADER)
pixels(program)
with args.raw.open("w", newline="", encoding="utf-8") as raw:
    benchmark(program, csv.writer(raw))
gl.gl_check()
