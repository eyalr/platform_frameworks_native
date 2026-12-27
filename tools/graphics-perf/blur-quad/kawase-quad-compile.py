#!/usr/bin/env python3
"""Compile both research shaders and count SPIR-V texture and quad opcodes."""
import ctypes as ct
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


def count(code):
    words = struct.unpack(f"<{len(code) // 4}I", code)
    if words[0] != 0x07230203:
        raise RuntimeError("invalid SPIR-V magic")
    opcodes = []
    cursor = 5
    while cursor < len(words):
        length, opcode = words[cursor] >> 16, words[cursor] & 0xFFFF
        if not length or cursor + length > len(words):
            raise RuntimeError("invalid SPIR-V instruction length")
        opcodes.append(opcode)
        cursor += length
    return opcodes.count(88), opcodes.count(366)


compiler, options = initialize(), options_init()
options_target(options, 0, (1 << 22) | (3 << 12))  # Vulkan 1.3
options_optimization(options, 2)  # Inline child(), as a driver normally would.
try:
    shaders = (
        ("kawase-half-quad.frag", (5, 0), (4, 1)),
        ("kawase-lag-quad.frag", (8, 0), (12, 8)),
    )
    for filename, baseline_count, quad_count in shaders:
        source = pathlib.Path(__file__).with_name(filename).read_bytes()
        baseline = source.replace(b"#version 450\n", b"#version 450\n#define BASELINE\n")
        for variant, text, expected in (
            ("baseline", baseline, baseline_count), ("quad", source, quad_count),
        ):
            result = compile_shader(
                compiler, text, len(text), 1, filename.encode(), b"main", options)
            try:
                if status(result):
                    raise RuntimeError(error(result).decode())
                actual = count(ct.string_at(byte_pointer(result), size(result)))
                print(f"{filename} {variant}: OpImageSampleExplicitLod={actual[0]}, "
                      f"OpGroupNonUniformQuadSwap={actual[1]}")
                if actual != expected:
                    raise AssertionError(f"{variant}: expected {expected}, found {actual}")
            finally:
                result_release(result)
finally:
    options_release(options)
    release(compiler)
