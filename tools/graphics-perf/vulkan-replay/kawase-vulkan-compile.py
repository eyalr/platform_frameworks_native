#!/usr/bin/env python3
"""Compile the Kawase Vulkan replay shaders offline for Vulkan 1.1."""
import ctypes as ct
import argparse
import pathlib
import struct

P, S, U, Z, B = ct.c_void_p, ct.c_char_p, ct.c_uint, ct.c_size_t, ct.c_bool
library = ct.CDLL("libshaderc.so.1")


def bind(suffix, result, *arguments):
    call = getattr(library, "shaderc_" + suffix)
    call.restype = result
    call.argtypes = arguments
    return call


initialize = bind("compiler_initialize", P)
release = bind("compiler_release", None, P)
options_init = bind("compile_options_initialize", P)
options_release = bind("compile_options_release", None, P)
options_target = bind("compile_options_set_target_env", None, P, U, U)
options_optimization = bind("compile_options_set_optimization_level", None, P, U)
compile_shader = bind("compile_into_spv", P, P, S, Z, U, S, S, P)
status = bind("result_get_compilation_status", U, P)
error = bind("result_get_error_message", S, P)
size = bind("result_get_length", Z, P)
byte_pointer = bind("result_get_bytes", P, P)
result_release = bind("result_release", None, P)


VERTEX = b"""#version 450
void main() {
    const vec2 corners[3] = vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
    gl_Position = vec4(corners[gl_VertexIndex], 0, 1);
}
"""


def substitute(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"expected one occurrence of {old!r}")
    return source.replace(old, new)


TAIL_MAIN = b"""void main() {
    vec2 xy = gl_FragCoord.xy;
#if TAIL_AXIS == 0
    bool first = (gl_SubgroupInvocationID & 1u) == 0u;
#else
    bool first = (gl_SubgroupInvocationID & 2u) == 0u;
#endif
    vec3 tap0 = child(xy, first ? 0 : 4);
    vec3 tap1 = child(xy, first ? 1 : 5);
    vec3 tap2 = child(xy, first ? 2 : 6);
    vec3 tap3 = child(xy, first ? 3 : 7);
#if TAIL_AXIS == 0
    vec3 peer0 = subgroupQuadSwapHorizontal(tap0);
    vec3 peer1 = subgroupQuadSwapHorizontal(tap1);
    vec3 peer2 = subgroupQuadSwapHorizontal(tap2);
    vec3 peer3 = subgroupQuadSwapHorizontal(tap3);
#else
    vec3 peer0 = subgroupQuadSwapVertical(tap0);
    vec3 peer1 = subgroupQuadSwapVertical(tap1);
    vec3 peer2 = subgroupQuadSwapVertical(tap2);
    vec3 peer3 = subgroupQuadSwapVertical(tap3);
#endif
    precise vec3 c = first ? tap0 : peer0;
    c += first ? tap1 : peer1;
    c += first ? tap2 : peer2;
    c += first ? tap3 : peer3;
    c += first ? peer0 : tap0;
    c += first ? peer1 : tap1;
    c += first ? peer2 : tap2;
    c += first ? peer3 : tap3;
    outColor = vec4(c * 0.125, 1.0);
}
"""


def tail(source, axis, tagged):
    # Fix the clamped coordinate for every lane, including helper invocations
    # outside the scissor. Compile each ternary as a vector selection.
    source = source.split(b"void main() {", maxsplit=1)[0] + TAIL_MAIN
    source = substitute(source, b"#version 450",
                        b"#version 450\n#define TAIL_AXIS " + str(axis).encode())
    source = substitute(source, b"vec3 child(vec2 xy, int tap)",
                        b"vec3 child(vec2 xy, vec2 offset)")
    source = substitute(source, b"offsets[tap] * radius", b"offset * radius")
    source = substitute(source, b"return textureLod", b"""
#if TAIL_AXIS == 0
    coord.x = sourceBounds.z;
#else
    coord.y = sourceBounds.w;
#endif
    return textureLod""")
    for i in range(4):
        source = substitute(source, f"first ? {i} : {i + 4}".encode(),
                            f"first ? offsets[{i}] : offsets[{i + 4}]".encode())
    if tagged:
        source = substitute(source, b"vec4(c * 0.125, 1.0)", b"vec4(c * 0.125, 0.5)")
    return source


def check_opcodes(code, filename):
    words = struct.unpack(f"<{len(code) // 4}I", code)
    if words[0] != 0x07230203:
        raise ValueError(f"invalid SPIR-V header in {filename}")
    cursor = 5
    opcodes = []
    while cursor < len(words):
        word_count, opcode = words[cursor] >> 16, words[cursor] & 0xFFFF
        if not word_count or cursor + word_count > len(words):
            raise ValueError(f"invalid SPIR-V instruction in {filename}")
        opcodes.append(opcode)
        cursor += word_count
    if filename.endswith(".vert.spv"):
        expected = (0, 0)
    elif filename == "stamp-copy.frag.spv":
        if opcodes.count(95) != 1:
            raise ValueError("expected one texel fetch for the stamp copy")
        expected = (0, 0)
    elif filename in {"copy-input.frag.spv", "reduce-input.frag.spv", "reduce-mask.frag.spv"}:
        expected = (0, 0)
    elif filename.startswith(("baseline", "exact-final")):
        expected = (8, 0)
    elif "-tail-" in filename:
        expected = (4, 4)
    else:
        expected = (12, 8)
    observed = opcodes.count(88), opcodes.count(366)
    if observed != expected:
        raise ValueError(f"{filename}: expected {expected} explicit samples and swaps, got {observed}")
    return observed


def compile_all(source, destination):
    baseline = substitute(source, b"#version 450", b"#version 450\n#define BASELINE")
    exact = substitute(baseline, b"layout(binding = 0) uniform sampler2D sourceImage;",
                       b"layout(binding = 0) uniform sampler2D sourceImage;\n"
                       b"layout(binding = 1) uniform sampler2D previousLag;\n"
                       b"layout(binding = 2) uniform sampler2D comparison;")
    exact = substitute(exact, b"    vec2 xy = gl_FragCoord.xy;",
                       b"    ivec2 pixel = ivec2(gl_FragCoord.xy);\n"
                       b"    if (texelFetch(comparison, ivec2(0), 0).r == 1.0) {\n"
                       b"        outColor = texelFetch(previousLag, pixel, 0);\n"
                       b"        return;\n"
                       b"    }\n"
                       b"    vec2 xy = gl_FragCoord.xy;")
    core = substitute(
        source, b"#extension GL_EXT_shader_quad_control : require\nlayout(full_quads) in;\n", b"")
    def tagged(text):
        return substitute(
            text, b"vec4(c * 0.125, 1.0)", b"vec4(c * 0.125, saturated ? 0.5 : 1.0)")

    compiler, options = initialize(), options_init()
    if not compiler or not options:
        raise RuntimeError("shaderc initialization failed")
    options_target(options, 0, (1 << 22) | (1 << 12))
    options_optimization(options, 2)
    try:
        shaders = (
            ("fullscreen.vert.spv", VERTEX, 0),
            ("baseline.frag.spv", baseline, 1),
            ("stamp-copy.frag.spv", pathlib.Path(__file__).with_name("stamp-copy.frag").read_bytes(), 1),
            ("core-quads.frag.spv", core, 1),
            ("core-quads-tagged.frag.spv", tagged(core), 1),
            ("full-quads.frag.spv", source, 1),
            ("full-quads-tagged.frag.spv", tagged(source), 1),
        )
        tails = tuple(
            (f"{name}-tail-{direction}{'-tagged' if tag else ''}.frag.spv",
             tail(text, axis, tag), 1)
            for name, text in (("core-quads", core), ("full-quads", source))
            for axis, direction in enumerate(("x", "y"))
            for tag in (False, True)
        )
        exact_shaders = (("exact-final.frag.spv", exact, 1),) + tuple(
            (name + ".spv", pathlib.Path(__file__).with_name(name).read_bytes(), 1)
            for name in ("copy-input.frag", "reduce-input.frag", "reduce-mask.frag"))
        for filename, glsl, kind in shaders + tails + exact_shaders:
            result = compile_shader(compiler, glsl, len(glsl), kind, filename.encode(), b"main", options)
            if not result:
                raise RuntimeError(f"shaderc returned no result for {filename}")
            try:
                if status(result):
                    raise RuntimeError(error(result).decode())
                code = ct.string_at(byte_pointer(result), size(result))
            finally:
                result_release(result)
            samples, swaps = check_opcodes(code, filename)
            (destination / filename).write_bytes(code)
            print(f"{filename}: {len(code)} bytes; explicit_samples={samples}; quad_swaps={swaps}")
    finally:
        options_release(options)
        release(compiler)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    compile_all(args.source.read_bytes(), args.output)
