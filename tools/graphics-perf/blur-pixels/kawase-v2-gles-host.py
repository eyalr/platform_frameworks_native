#!/usr/bin/env python3
"""Surfaceless GLES/RGBA8 port of Android's KawaseBlurDualFilterV2."""
import argparse
import csv
import ctypes as C
import math
import os
import random
import statistics
import time

os.environ.setdefault("EGL_PLATFORM", "surfaceless")
os.environ.setdefault("LIBGL_ALWAYS_SOFTWARE", "1")
os.environ.setdefault("LP_NUM_THREADS", "2")

import numpy as np

P, I, U, F, S = C.c_void_p, C.c_int, C.c_uint, C.c_float, C.c_char_p
PI, PU, PP, PS = map(C.POINTER, (I, U, P, S))


def bind_library(library, prefix, signatures):
    library = C.CDLL(library)
    for name, signature in signatures.items():
        symbol = prefix + name
        call = getattr(library, symbol)
        call.restype, *call.argtypes = signature
        globals()[symbol] = call


bind_library("libEGL.so.1", "egl", dict(
    GetDisplay=(P, P), Initialize=(U, P, PI, PI), BindAPI=(U, U),
    ChooseConfig=(U, P, PI, PP, I, PI), CreateContext=(P, P, P, P, PI),
    MakeCurrent=(U, P, P, P, P), GetError=(I,)))
bind_library("libGLESv2.so.2", "gl", dict(
    GetString=(S, U), GetError=(U,), CreateShader=(U, U), ShaderSource=(None,U,I,PS,PI),
    CompileShader=(None,U), GetShaderiv=(None,U,U,PI), GetShaderInfoLog=(None,U,I,PI,P),
    CreateProgram=(U,), AttachShader=(None,U,U), LinkProgram=(None,U), DeleteShader=(None,U),
    GetProgramiv=(None,U,U,PI), GetProgramInfoLog=(None,U,I,PI,P), UseProgram=(None,U),
    GetUniformLocation=(I,U,S), Uniform1f=(None,I,F), Uniform2f=(None,I,F,F),
    Uniform4f=(None,I,F,F,F,F), Uniform1ui=(None,I,U),
    GenTextures=(None,I,PU), DeleteTextures=(None,I,PU), BindTexture=(None,U,U),
    TexParameteri=(None,U,U,I), TexStorage2D=(None,U,I,U,I,I),
    GenFramebuffers=(None,I,PU), DeleteFramebuffers=(None,I,PU), BindFramebuffer=(None,U,U),
    FramebufferTexture2D=(None,U,U,U,U,I), CheckFramebufferStatus=(U,U),
    Viewport=(None,I,I,I,I), Scissor=(None,I,I,I,I), Enable=(None,U), Disable=(None,U),
    BlendFunc=(None,U,U), DrawArrays=(None,U,I,I), ClearColor=(None,F,F,F,F), Clear=(None,U),
    Finish=(None,), ReadPixels=(None,I,I,I,I,U,U,P)))

TEXTURE, FBO, SCISSOR, BLEND = 0x0DE1, 0x8D40, 0x0C11, 0x0BE2
SCALES = (4, 8, 16, 32, 4, 4)

VERTEX = """#version 300 es
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
"""
FRAGMENT = """#version 300 es
precision highp float;
uniform highp sampler2D src;
uniform vec2 inverseScale, origin, inverseSourceSize;
uniform vec4 bounds;
uniform float radius, alpha;
out vec4 outColor;

vec4 child(vec2 xy) {
    vec2 coord = clamp(xy * inverseScale + origin, bounds.xy, bounds.zw);
    return texture(src, coord * inverseSourceSize);
}
void main() {
    vec2 xy = gl_FragCoord.xy;
    BODY
}
"""
BODIES = {
    "quarter": """
    vec3 c = child(xy + vec2( 0.25,  0.25)).rgb;
    c += child(xy + vec2( 0.25, -0.25)).rgb;
    c += child(xy + vec2(-0.25, -0.25)).rgb;
    c += child(xy + vec2(-0.25,  0.25)).rgb;
    outColor = vec4(c * 0.25, 1.0);
    """,
    "half": """
    vec3 c = child(xy).rgb * 4.0;
    c += child(xy + vec2( 0.5,  0.5)).rgb;
    c += child(xy + vec2( 0.5, -0.5)).rgb;
    c += child(xy + vec2(-0.5, -0.5)).rgb;
    c += child(xy + vec2(-0.5,  0.5)).rgb;
    outColor = vec4(c * 0.125, 1.0);
    """,
    "up": """
    vec3 c = child(xy).rgb;
    c += child(xy + vec2( 1.0, 0.0) * radius).rgb;
    c += child(xy + vec2( 0.623489802,  0.781831482) * radius).rgb;
    c += child(xy + vec2(-0.222520934,  0.974927912) * radius).rgb;
    c += child(xy + vec2(-0.900968868,  0.433883739) * radius).rgb;
    c += child(xy + vec2( 0.900968868, -0.433883739) * radius).rgb;
    c += child(xy + vec2(-0.222520934, -0.974927912) * radius).rgb;
    c += child(xy + vec2(-0.623489802, -0.781831482) * radius).rgb;
    outColor = vec4(c * (alpha * 0.125), alpha);
    """,
    "copy": "outColor = child(xy) * alpha;",
}
SCENE = """#version 300 es
precision highp float;
precision highp int;
uniform uint seed, pattern;
out vec4 outColor;
uint hash(uint x) {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    return x ^ (x >> 16u);
}
void main() {
    uvec2 p = uvec2(gl_FragCoord.xy);
    uint h = hash(p.x + hash(p.y + seed));
    vec3 rgb = vec3(h & 255u, (h >> 8u) & 255u, (h >> 16u) & 255u) / 255.0;
    if (pattern == 1u) {
        float check = float(((p.x + seed) ^ (p.y + seed)) & 1u);
        float stripe = float(((p.x / 7u) + (p.y / 13u) + seed) & 1u);
        rgb = vec3(check, stripe, 1.0 - stripe);
    } else if (pattern == 2u) {
        vec2 xy = gl_FragCoord.xy;
        rgb = vec3(fract(xy.x / 317.0), fract(xy.y / 251.0),
                   fract((xy.x + xy.y + float(seed)) / 79.0));
        if ((h & 127u) == 0u) rgb = 1.0 - rgb;
    }
    outColor = vec4(rgb, 1.0);
}
"""


def context():
    display = eglGetDisplay(None)
    config, count, major, minor = P(), I(), I(), I()
    attributes = (I * 13)(0x3033, 1, 0x3040, 0x40, 0x3024, 8, 0x3023,
                          8, 0x3022, 8, 0x3021, 8, 0x3038)
    version = (I * 3)(0x3098, 3, 0x3038)
    if not (eglInitialize(display, C.byref(major), C.byref(minor))
            and eglBindAPI(0x30A0)
            and eglChooseConfig(display, attributes, C.byref(config), 1, C.byref(count))
            and count.value):
        raise RuntimeError(f"EGL setup failed: {eglGetError():#x}")
    handle = eglCreateContext(display, config, None, version)
    if not handle or not eglMakeCurrent(display, None, None, handle):
        raise RuntimeError(f"EGL context failed: {eglGetError():#x}")
    glDisable(0x0BD0)  # Dither
    glBlendFunc(1, 0x0303)  # Premultiplied source-over
    print(f"EGL {major.value}.{minor.value}, {glGetString(0x1F02).decode()}, "
          f"{glGetString(0x1F01).decode()}, CPUs {sorted(os.sched_getaffinity(0))}, "
          f"LP_NUM_THREADS={os.environ['LP_NUM_THREADS']}", flush=True)


class Program:
    def __init__(self, fragment):
        self.handle = glCreateProgram()
        for kind, source in ((0x8B31, VERTEX), (0x8B30, fragment)):
            shader = glCreateShader(kind)
            pointer = S(source.encode())
            glShaderSource(shader, 1, C.byref(pointer), None)
            glCompileShader(shader)
            self.check(shader, glGetShaderiv, glGetShaderInfoLog, 0x8B81)
            glAttachShader(self.handle, shader)
            glDeleteShader(shader)
        glLinkProgram(self.handle)
        self.check(self.handle, glGetProgramiv, glGetProgramInfoLog, 0x8B82)
        names = ("inverseScale", "origin", "bounds", "inverseSourceSize", "radius",
                 "alpha", "seed", "pattern")
        self.location = {name: glGetUniformLocation(self.handle, name.encode()) for name in names}

    @staticmethod
    def check(handle, status, get_log, parameter):
        success = I()
        status(handle, parameter, C.byref(success))
        if not success.value:
            log = C.create_string_buffer(4096)
            get_log(handle, len(log), None, log)
            raise RuntimeError(log.value.decode())

    def use(self):
        glUseProgram(self.handle)
        return self.location


class Surface:
    def __init__(self, width, height):
        self.width, self.height = width, height
        self.texture, self.fbo = U(), U()
        glGenTextures(1, C.byref(self.texture))
        glBindTexture(TEXTURE, self.texture)
        glTexStorage2D(TEXTURE, 1, 0x8058, width, height)  # RGBA8
        for parameter, value in ((0x2800, 0x2601), (0x2801, 0x2601),
                                 (0x2802, 0x812F), (0x2803, 0x812F)):
            glTexParameteri(TEXTURE, parameter, value)
        glGenFramebuffers(1, C.byref(self.fbo))
        self.bind()
        glFramebufferTexture2D(FBO, 0x8CE0, TEXTURE, self.texture, 0)
        status = glCheckFramebufferStatus(FBO)
        if status != 0x8CD5:
            raise RuntimeError(f"incomplete framebuffer: {status:#x}")

    def bind(self):
        glBindFramebuffer(FBO, self.fbo)
        glViewport(0, 0, self.width, self.height)

    def clear(self, color, region=None):
        self.bind()
        if region:
            glEnable(SCISSOR)
            glScissor(*region)
        else:
            glDisable(SCISSOR)
        glClearColor(*color)
        glClear(0x4000)

    def read(self):
        self.bind()
        pixels = np.empty((self.height, self.width, 4), dtype=np.uint8)
        glReadPixels(0, 0, self.width, self.height, 0x1908, 0x1401, pixels.ctypes.data)
        return pixels

    def close(self):
        glDeleteFramebuffers(1, C.byref(self.fbo))
        glDeleteTextures(1, C.byref(self.texture))


def filter_params(blur_radius):
    f = np.float32
    radius = f(blur_radius) * f(0.57735)
    depth = min(f(3), radius * f(0.25) / f(2.5))
    passes = math.ceil(depth)
    variance, step_variance = f(0), f(0)
    for i in range(passes):
        alpha = min(f(1), depth - f(i))
        variance += f((f(2.0**(i - 1)) * alpha * math.sqrt(2.0)) ** 2)
        step_variance += f((f(2.0**i) * alpha) ** 2)
    step = math.sqrt(max(f(0), f((radius * f(0.25)) ** 2) - variance)
                     / (step_variance if step_variance else f(1)))
    return passes, float(depth), step


class Pipeline:
    def __init__(self, width, height, programs, clipped=False, guard=2, poison=False,
                 profitable=False, skip_dense_frame=False):
        side = max(width, height)
        self.nodes = [Surface(max(1, side // scale), max(1, side // scale)) for scale in SCALES]
        self.programs = programs
        self.clipped, self.guard, self.poison = clipped, guard, poison
        self.profitable = profitable
        self.skip_dense_frame = skip_dense_frame
        self.warm, self.index, self.texels = False, 0, 0
        for i, surface in enumerate(self.nodes):
            surface.clear(self.poison_color(i))

    def poison_color(self, level):
        if self.clipped:
            return (1.0, 0.0, (level % 9) / 8, 1.0)
        return (0.0, 1.0, ((level + 4) % 9) / 8, 1.0)

    def poison_outside(self, dest, extent, level):
        width, height = extent
        if width < dest.width:
            dest.clear(self.poison_color(level), (width, 0, dest.width - width, dest.height))
        if height < dest.height:
            dest.clear(self.poison_color(level), (0, height, width, dest.height - height))

    def draw(self, dest_index, source, bounds, inverse_scale, origin, kind, radius=0.0,
             alpha=1.0, clip=None):
        dest = self.nodes[dest_index]
        extent = (dest.width, dest.height)
        full_area = dest.width * dest.height
        if clip:
            width, height = clip
            if 0 < width <= dest.width and 0 < height <= dest.height:
                extent = (min(dest.width, max(1, width + self.guard)),
                          min(dest.height, max(1, height + self.guard)))
                saved = full_area - extent[0] * extent[1]
                if self.profitable and (saved < 256 or extent[0] * extent[1] > full_area // 2):
                    extent = (dest.width, dest.height)
                if self.poison and kind in ("quarter", "half"):
                    self.poison_outside(dest, extent, dest_index)
        dest.bind()
        self.texels += extent[0] * extent[1]
        if extent != (dest.width, dest.height):
            glEnable(SCISSOR)
            glScissor(0, 0, *extent)
        else:
            glDisable(SCISSOR)
        if alpha < 1.0:
            glEnable(BLEND)
        else:
            glDisable(BLEND)
        if kind == "up" and radius == 0:
            kind = "copy"
        uniforms = self.programs[kind].use()
        glBindTexture(TEXTURE, source.texture)
        left, top, right, bottom = bounds
        inset = np.float32(0.5001)
        lo_x, hi_x = np.float32(left) + inset, np.float32(right) - inset
        lo_y, hi_y = np.float32(top) + inset, np.float32(bottom) - inset
        if lo_x > hi_x:
            lo_x = hi_x = (left + right) / 2
        if lo_y > hi_y:
            lo_y = hi_y = (top + bottom) / 2
        glUniform2f(uniforms["inverseScale"], inverse_scale, inverse_scale)
        glUniform2f(uniforms["origin"], *origin)
        glUniform4f(uniforms["bounds"], lo_x, lo_y, hi_x, hi_y)
        glUniform2f(uniforms["inverseSourceSize"], 1 / source.width, 1 / source.height)
        glUniform1f(uniforms["radius"], radius)
        glUniform1f(uniforms["alpha"], alpha)
        glDrawArrays(0x0004, 0, 3)

    def step(self, dest, source, logical, kind, radius=0.0, alpha=1.0, clip=False):
        source_w, source_h = logical[source]
        dest_size = logical[dest]
        # The isotropic transform is constructed from the ratio of logical widths.
        inverse_scale = 1.0 / float(np.float32(dest_size[0]) / np.float32(source_w))
        self.draw(dest, self.nodes[source], (0, 0, source_w, source_h), inverse_scale,
                  (0.0, 0.0), kind, radius, alpha, dest_size if clip else None)

    def begin(self, frame, image, reseed=False, allow_clip=True):
        if reseed:
            self.warm = False
        left, top, width, height, radius = frame
        bounds = (math.ceil(left), math.ceil(top), math.floor(left + width),
                  math.floor(top + height))
        width, height = bounds[2] - bounds[0], bounds[3] - bounds[1]
        logical = [(max(1, width // scale), max(1, height // scale)) for scale in SCALES]
        scissor = self.clipped and self.warm and allow_clip
        if scissor and self.skip_dense_frame:
            backing = self.nodes[0]
            useful_w, useful_h = logical[0]
            if (useful_w <= backing.width and useful_h <= backing.height and
                    useful_w * useful_h > backing.width * backing.height // 2):
                scissor = False
        self.draw(0, image, bounds, 4.0, (left, top), "quarter",
                  clip=logical[0] if scissor else None)
        passes, depth, step = filter_params(radius)
        ready = 4 + ((self.index + 1) % 2)
        self.pending = (logical, passes, depth, step, scissor)
        if not self.warm:
            for level in range(passes):
                self.step(level + 1, level, logical, "half")
            for level in reversed(range(passes)):
                self.step(level, level + 1, logical, "up", step, min(1.0, depth - level))
            for index in (4, 5):
                self.step(index, 0, logical, "copy")
            self.warm = True
            self.pending = None
        return ready

    def propagate(self):
        if self.pending is None:
            return
        logical, passes, depth, step, scissor = self.pending
        write_slot = 4 + self.index
        for level in range(passes):
            self.step(level + 1, level, logical, "half", clip=scissor)
        if passes == 0:
            self.step(write_slot, 0, logical, "copy")
        for level in reversed(range(passes)):
            alpha = min(1.0, depth - level)
            if level == 0 and alpha < 1.0:
                self.step(write_slot, 0, logical, "copy")
            dest = write_slot if level == 0 else level
            self.step(dest, level + 1, logical, "up", step, alpha, clip=scissor and level > 0)
        self.index = (self.index + 1) % 2
        self.pending = None

    def close(self):
        for node in self.nodes:
            node.close()


def scene(program, surface, seed, pattern):
    surface.bind()
    glDisable(SCISSOR)
    glDisable(BLEND)
    uniforms = program.use()
    glUniform1ui(uniforms["seed"], seed)
    glUniform1ui(uniforms["pattern"], pattern)
    glDrawArrays(0x0004, 0, 3)


def compare(full, optimized, slot, label):
    expected, actual = full.nodes[slot].read(), optimized.nodes[slot].read()
    different = expected != actual
    if different.any():
        row, col, channel = np.argwhere(different)[0]
        channels = np.count_nonzero(different)
        maximum = np.max(np.abs(expected.astype(np.int16) - actual.astype(np.int16)))
        raise AssertionError(f"{label}, lag {slot}: {channels} RGBA channels differ, "
                             f"first x={col} y={row} channel={channel}, "
                             f"full={expected[row, col, channel]}, "
                             f"scissor={actual[row, col, channel]}, max delta={maximum}")
    return expected.nbytes


def gl_check():
    error = glGetError()
    if error:
        raise RuntimeError(f"GLES error: {error:#x}")


def cases():
    sizes = [(1344, 2992), (2992, 1344), (1081, 2401), (2401, 1081), (1023, 1023),
             (127, 329), (461, 83), (33, 17), (17, 33), (8, 16), (3, 7), (1, 1)]
    rng = random.Random(49)
    radii = (0, 1, 5, 17, 18, 19, 34, 35, 36, 51, 52, 60, 120, 800)
    for width, height in sizes:
        frames = []
        for number, radius in enumerate((60, 0, 1, 17, 18, 35, 52, 60) + radii * 2):
            mode = number % 6
            if mode == 0:
                bounds = (0, 0, width, height)
            elif mode == 1:
                bounds = (width // 4, height // 4, max(1, width // 3), max(1, height // 3))
            elif mode == 2:
                bounds = (width - 1, height - 1, 1, 1)
            elif mode == 3 and min(width, height) >= 5:
                bounds = (width // 5 + 0.25, height // 5 + 0.5, width * 0.65, height * 0.55)
            elif mode == 4:
                bounds = (0, 0, width, max(1, height // 2))
            else:
                left, top = rng.randrange(width), rng.randrange(height)
                bounds = (left, top, rng.randint(1, width - left), rng.randint(1, height - top))
            frames.append((*bounds, radius))
        yield width, height, frames


def check_pixels(programs, guard, profitable):
    frame_count, byte_count, output_count = 0, 0, 0
    for width, height, frames in cases():
        image = Surface(width, height)
        full = Pipeline(width, height, programs)
        optimized = Pipeline(width, height, programs, True, guard, True, profitable)
        case_bytes = 0
        for number, frame in enumerate(frames):
            scene(programs["scene"], image, number * 173 + 11, number % 3)
            options = dict(reseed=(number in (12, 31)), allow_clip=(number != 29))
            full_slot = full.begin(frame, image, **options)
            optimized_slot = optimized.begin(frame, image, **options)
            label = f"{width}x{height} frame {number}, {frame}"
            if full_slot != optimized_slot:
                raise AssertionError(f"{label}: visible lag index mismatch")
            case_bytes += compare(full, optimized, full_slot, label + " before propagation")
            full.propagate()
            optimized.propagate()
            for slot in (4, 5):
                case_bytes += compare(full, optimized, slot, label + " after propagation")
        gl_check()
        frame_count += len(frames)
        output_count += len(frames) * 3
        byte_count += case_bytes
        print(f"PASS {width}x{height}: {len(frames)} frames, {case_bytes:,} compared RGBA bytes",
              flush=True)
        image.close()
        full.close()
        optimized.close()
    print(f"PASS total: {frame_count} frames, {output_count} whole lag comparisons, "
          f"{byte_count:,} byte pairs, zero differences", flush=True)


def check_underwrite(programs):
    image = Surface(181, 331)
    full = Pipeline(181, 331, programs)
    broken = Pipeline(181, 331, programs, True, -2, True)
    frames = ((0, 0, 181, 331, 60), (13, 9, 119, 207, 19))
    for number, frame in enumerate(frames):
        scene(programs["scene"], image, number + 113, number)
        for pipeline in (full, broken):
            pipeline.begin(frame, image)
            pipeline.propagate()
    try:
        compare(full, broken, 4, "deliberate two-texel underwrite")
    except AssertionError as error:
        print(f"PASS negative control detected corruption: {error}", flush=True)
    else:
        raise AssertionError("negative control did not show lag-buffer corruption")
    gl_check()
    image.close()
    full.close()
    broken.close()


def bench(programs, guard, profitable, sample_count, raw_output):
    workloads = (
        ("1344x2992-full-portrait", 1344, 2992, (0, 0, 1344, 2992, 60)),
        ("2992x1344-full-landscape", 2992, 1344, (0, 0, 2992, 1344, 60)),
        ("1344x2992-partial-offset", 1344, 2992, (80.25, 91.5, 1120, 840, 60)),
        ("1344x2992-partial-fractional-fade", 1344, 2992, (420.25, 107.5, 449, 352, 12)),
        ("2992x2992-60pct-area", 2992, 2992, (0, 0, 1795, 2992, 60)),
        ("2992x2992-dense-square", 2992, 2992, (0, 0, 2992, 2992, 60)),
        ("small-dense-square", 256, 256, (0, 0, 256, 256, 60)),
    )
    with open(raw_output, "w", newline="", encoding="utf-8") as raw:
        writer = csv.writer(raw)
        writer.writerow(("workload", "pair", "order", "mode", "microseconds", "pass_texels"))
        for label, width, height, frame in workloads:
            image = Surface(width, height)
            scene(programs["scene"], image, 43, 2)
            pipelines = {"full": Pipeline(width, height, programs),
                         "scissor": Pipeline(width, height, programs, True, guard,
                                             profitable=profitable)}
            for _ in range(9):
                for pipeline in pipelines.values():
                    pipeline.begin(frame, image)
                    pipeline.propagate()
                    glFinish()
            samples = {mode: [] for mode in pipelines}
            texels = {mode: set() for mode in pipelines}
            for number in range(sample_count):
                order = ("full", "scissor") if number % 2 == 0 else ("scissor", "full")
                for position, mode in enumerate(order):
                    pipeline = pipelines[mode]
                    pipeline.texels = 0
                    start = time.perf_counter_ns()
                    pipeline.begin(frame, image)
                    pipeline.propagate()
                    glFinish()
                    elapsed = (time.perf_counter_ns() - start) / 1_000
                    samples[mode].append(elapsed)
                    texels[mode].add(pipeline.texels)
                    writer.writerow((label, number, position, mode, f"{elapsed:.3f}", pipeline.texels))
            gl_check()
            (full_texels,), (scissor_texels,) = texels["full"], texels["scissor"]
            full, clipped = (statistics.median(samples[mode]) for mode in ("full", "scissor"))
            paired = statistics.median(1.0 - b / a
                                       for a, b in zip(samples["full"], samples["scissor"]))
            print(f"{label},{full:.1f},{clipped:.1f},{paired * 100:.2f},"
                  f"{full_texels},{scissor_texels},{(1.0 - scissor_texels / full_texels) * 100:.2f}",
                  flush=True)
            raw.flush()
            for pipeline in pipelines.values():
                pipeline.close()
            image.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("correctness", "timing", "both"), default="both")
    parser.add_argument("--guard", type=int, default=2, choices=(0, 1, 2))
    parser.add_argument("--profitable", action="store_true",
                        help="skip scissor unless it saves at least 256 pixels and 50%%")
    parser.add_argument("--samples", type=int, default=32)
    parser.add_argument("--raw", default="kawase-v2-gles-timing-raw.csv")
    args = parser.parse_args()
    if args.samples <= 0:
        parser.error("--samples must be positive")
    context()
    print(f"Guard texels: {args.guard}, apply profitability threshold: {args.profitable}", flush=True)
    programs = {kind: Program(FRAGMENT.replace("BODY", body)) for kind, body in BODIES.items()}
    programs["scene"] = Program(SCENE)
    gl_check()
    if args.mode in ("correctness", "both"):
        check_pixels(programs, args.guard, args.profitable)
        check_underwrite(programs)
    if args.mode in ("timing", "both"):
        print("workload,full_median_us,scissor_median_us,paired_median_reduction_pct,"
              "full_pass_texels,scissor_pass_texels,pass_texel_reduction_pct", flush=True)
        bench(programs, args.guard, args.profitable, args.samples, args.raw)


if __name__ == "__main__":
    main()
