"""Conservative final-pass reuse using exact GPU comparisons and ordinary lag rotation."""

import math
import os

from replay import Baseline

STAMP_ONLY = "stamp-only"
EDGE = os.getenv("PROOF_EDGE", "1") == "1"
TILE = int(os.getenv("PROOF_TILE", "4"))
if TILE not in (4, 8):
    raise ValueError("PROOF_TILE must be 4 or 8")

PREFIX = """#version 300 es
precision highp float;
uniform highp sampler2D src;
out vec4 outColor;
"""

COPY = PREFIX + """
void main() {
    outColor = texelFetch(src, ivec2(gl_FragCoord.xy), 0);
}
"""

TAIL = PREFIX + """
uniform ivec2 edge;
void main() {
    outColor = texelFetch(src, min(ivec2(gl_FragCoord.xy), edge), 0);
}
"""

COMPARE = PREFIX + """
uniform highp sampler2D oldInput;
uniform ivec2 edge;
void main() {
    ivec2 base = TILE * ivec2(gl_FragCoord.xy);
    bool changed = false;
    for (int y = 0; y < TILE; ++y) {
        for (int x = 0; x < TILE; ++x) {
            ivec2 coord = min(base + ivec2(x, y), edge);
            changed = any(notEqual(texelFetch(src, coord, 0),
                                   texelFetch(oldInput, coord, 0))) || changed;
        }
    }
    outColor = vec4(float(changed), 0., 0., 1.);
}
""".replace("TILE", str(TILE))

REDUCE = PREFIX + """
uniform ivec2 edge;
void main() {
    ivec2 base = TILE * ivec2(gl_FragCoord.xy);
    float changed = 0.;
    for (int y = 0; y < TILE; ++y) {
        for (int x = 0; x < TILE; ++x) {
            ivec2 coord = min(base + ivec2(x, y), edge);
            changed = max(changed, texelFetch(src, coord, 0).r);
        }
    }
    outColor = vec4(changed, 0., 0., 1.);
}
""".replace("TILE", str(TILE))


def selector(gl):
    return gl.FRAGMENT.replace("out vec4 outColor;", """
uniform highp sampler2D priorLag;
uniform highp sampler2D mismatch;
out vec4 outColor;
""").replace("    BODY", """
    if (texelFetch(mismatch, ivec2(0), 0).r == 0.) {
        outColor = texelFetch(priorLag, ivec2(gl_FragCoord.xy), 0);
        return;
    }
""" + gl.BODIES["up"])


class Exact(Baseline):
    def __init__(self, gl, draw, mode, poison=False, verify=False):
        super().__init__(gl, draw, mode, poison)
        self.verify = verify
        self.input_proof = None
        self.setup = getattr(draw, "exact_programs", None)
        if self.setup is None:
            self.setup = {name: gl.Program(source) for name, source in (
                ("copy", COPY), ("compare", COMPARE), ("reduce", REDUCE),
                ("select", selector(gl)), ("tail", TAIL))}
            draw.exact_programs = self.setup
            for name, uniforms in (
                ("compare", ("oldInput",)), ("select", ("priorLag", "mismatch")),
            ):
                program = self.setup[name]
                program.use()
                for unit, param in enumerate(uniforms, start=1):
                    gl.glUniform1i(gl.glGetUniformLocation(program.handle, param.encode()), unit)
            for name in ("compare", "reduce", "tail"):
                program = self.setup[name]
                program.edge = gl.glGetUniformLocation(program.handle, b"edge")

    def begin(self, number, frame, source, reset=False, eligible=True):
        self.identity = None
        self.shape_eligible = False
        if eligible and source.solid is None and not source.protected and not source.front:
            # These reporting fields only predict likely reuse. The GPU checks
            # the actual input even when an in-place write changes pixels.
            wallpaper = source.wallpaper_buffer_id, source.wallpaper_fence
            app = None if source.wallpaper_only else (source.buffer_id, source.app_fence)
            self.identity = wallpaper, app
        if reset:
            self.input_proof = None
        return super().begin(number, frame, source, reset, eligible)

    def finish(self, main_ok=True, async_ok=True):
        self.new_key = None
        super().finish(main_ok, async_ok)
        self.input_proof = ((self.number, self.new_key) if main_ok and async_ok and
                            self.new_key is not None else None)

    def bind_inputs(self, *surfaces):
        gl = self.gl
        for unit, surface in enumerate(surfaces):
            gl.glActiveTexture(gl.TEXTURE0 + unit)
            gl.glBindTexture(gl.TEXTURE, surface.texture)
        gl.glActiveTexture(gl.TEXTURE0)

    def draw_rect(self, program, destination, size, *sources, limit=None):
        gl = self.gl
        destination.bind()
        gl.glEnable(gl.SCISSOR)
        gl.glScissor(0, 0, *size)
        gl.glDisable(gl.BLEND)
        program.use()
        if limit:
            gl.glUniform2i(program.edge, limit[0] - 1, limit[1] - 1)
        self.bind_inputs(*sources)
        gl.glDrawArrays(4, 0, 3)
        self.extra_writes += size[0] * size[1]

    def compare_input(self, extent, old):
        nodes = self.pipe.nodes
        mask_index = 2
        size = tuple((n + TILE - 1) // TILE for n in extent)
        self.draw_rect(self.setup["compare"], nodes[mask_index], size, nodes[1], old,
                       limit=extent)
        while size != (1, 1):
            next_size = tuple((n + TILE - 1) // TILE for n in size)
            next_index = 5 - mask_index
            self.draw_rect(self.setup["reduce"], nodes[next_index], next_size, nodes[mask_index],
                           limit=size)
            mask_index, size = next_index, next_size
        return nodes[mask_index]

    def stamp_region(self, logical, step, dest):
        """Same saturated-axis condition as the lab's final lag stamp model."""
        scale = float(self.gl.np.float32(logical[0][0]) / self.gl.np.float32(logical[1][0]))
        step = float(self.gl.np.float32(step))
        sizes = dest.width, dest.height
        seams = tuple(min(size, max(useful, math.ceil((read + .5) * scale + step - .5)))
                      for useful, read, size in zip(logical[0], logical[1], sizes))
        saved = ((sizes[0] - seams[0]) * sizes[1], sizes[0] * (sizes[1] - seams[1]))
        axis = 0 if saved[0] >= saved[1] else 1
        if (saved[axis] - sizes[1 - axis] < 256 or
                saved[axis] * 2 < sizes[0] * sizes[1]):
            return None
        return axis, seams[axis], sizes

    def draw_final(self, write_slot, logical, step, mask, stamp):
        gl, pipe = self.gl, self.pipe
        dest = pipe.nodes[write_slot]
        if mask is not None:
            self.bind_inputs(pipe.nodes[1], pipe.nodes[self.ready()], mask)
        standard = pipe.programs["up"]
        if mask is not None:
            pipe.programs["up"] = self.setup["select"]
        if stamp is None:
            pipe.step(write_slot, 1, logical, "up", step)
            pipe.programs["up"] = standard
            return
        axis, seam, size = stamp
        # Use the same shader and coordinates for the interior and the strip
        # so either path can seed the tail without sampling the active target.
        draw = gl.glDrawArrays
        scissor = (seam, 0, 1, size[1]) if axis == 0 else (0, seam, size[0], 1)
        interior = (0, 0, seam, size[1]) if axis == 0 else (0, 0, size[0], seam)
        tail = ((seam, 0, size[0] - seam, size[1]) if axis == 0
                else (0, seam, size[0], size[1] - seam))
        scratch = pipe.nodes[0]
        # Set checked coordinates independently of the output framebuffer.
        def configure(program):
            uniforms = program.use()
            src = pipe.nodes[1]
            gl.glBindTexture(gl.TEXTURE, src.texture)
            f32 = gl.np.float32
            inverse = 1. / float(f32(logical[0][0]) / f32(logical[1][0]))
            inset = f32(.5001)
            low = [inset if dim > 1 else .5 for dim in logical[1]]
            high = [f32(dim) - inset if dim > 1 else .5 for dim in logical[1]]
            gl.glUniform2f(uniforms["inverseScale"], inverse, inverse)
            gl.glUniform2f(uniforms["origin"], 0., 0.)
            gl.glUniform4f(uniforms["bounds"], *low, *high)
            gl.glUniform2f(uniforms["inverseSourceSize"], 1. / src.width, 1. / src.height)
            gl.glUniform1f(uniforms["radius"], step)
            gl.glUniform1f(uniforms["alpha"], 1.)
        configure(standard)
        gl.glEnable(gl.SCISSOR)
        gl.glDisable(gl.BLEND)
        scratch.bind()
        gl.glScissor(*scissor)
        draw(4, 0, 3)
        dest.bind()
        if mask is not None:
            configure(pipe.programs["up"])
        gl.glScissor(*interior)
        draw(4, 0, 3)
        self.setup["tail"].use()
        edge = (seam, size[1] - 1) if axis == 0 else (size[0] - 1, seam)
        gl.glUniform2i(self.setup["tail"].edge, *edge)
        gl.glBindTexture(gl.TEXTURE, scratch.texture)
        gl.glScissor(*tail)
        draw(4, 0, 3)
        pipe.texels += size[0] * size[1] + size[1 - axis]
        pipe.programs["up"] = standard

    def propagate(self):
        gl, pipe = self.gl, self.pipe
        if pipe.pending is None or self.identity is None:
            return super().propagate()
        logical, passes, depth, step, scissor = pipe.pending
        if passes == 0 or depth < 1 or step <= 0:
            return super().propagate()

        src = pipe.nodes[1]
        width, height = logical[1]
        if not (1 <= width <= src.width and 1 <= height <= src.height):
            return super().propagate()
        extent = min(width + pipe.guard, src.width), min(height + pipe.guard, src.height)
        key = (self.identity, logical[:2], extent, step)
        write_slot = 4 + pipe.index
        old = pipe.nodes[write_slot]
        stamp = self.stamp_region(logical, step, old) if (EDGE or self.mode == STAMP_ONLY) else None
        self.shape_eligible = stamp is not None or not EDGE
        if self.shape_eligible:
            self.new_key = key
        proof = (self.mode != STAMP_ONLY and self.new_key is not None and
                 self.input_proof == (self.number - 1, key))
        if not proof and stamp is None:
            return super().propagate()
        if proof:
            self.draw_rect(self.setup["copy"], old, extent, src)
        for level in range(passes):
            pipe.step(level + 1, level, logical, "half", clip=scissor)
        for level in reversed(range(1, passes)):
            pipe.step(level, level + 1, logical, "up", step,
                      min(1., depth - level), clip=scissor)

        mask = self.compare_input(extent, old) if proof else None
        if self.verify and mask is not None:
            mask.bind()
            pixel = (gl.C.c_ubyte * 4)()
            gl.glReadPixels(0, 0, 1, 1, 0x1908, 0x1401, pixel)
            self.exact_match = pixel[0] == 0
        self.path = ("gpu-proof-stamp" if stamp else "gpu-proof") if proof else "stamp-only"
        self.draw_final(write_slot, logical, step, mask, stamp)
        pipe.index = (pipe.index + 1) % 2
        pipe.pending = None

    def close(self):
        super().close()
        if hasattr(self.draw, 'exact_programs'):
            for program in self.setup.values():
                self.gl.glDeleteProgram(program.handle)
            del self.draw.exact_programs
