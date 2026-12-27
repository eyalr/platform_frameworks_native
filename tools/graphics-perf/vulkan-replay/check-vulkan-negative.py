#!/usr/bin/env python3
"""Run two intentional shader faults through the Vulkan pixel replay."""

import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
REPORTS = ("clean-quad.txt", "clean-stamp.txt", "wrong-quad.txt", "wrong-stamp.txt")


def compile_mutation(module, shader, name, directory):
    compiler, options = module.initialize(), module.options_init()
    if not compiler or not options:
        raise RuntimeError("shaderc initialization failed")
    module.options_target(options, 0, (1 << 22) | (1 << 12))
    module.options_optimization(options, 2)
    try:
        result = module.compile_shader(compiler, shader, len(shader), 1, name.encode(),
                                       b"main", options)
        if not result:
            raise RuntimeError(f"shaderc returned no result for {name}")
        try:
            if module.status(result):
                raise RuntimeError(module.error(result).decode())
            code = module.ct.string_at(module.byte_pointer(result), module.size(result))
        finally:
            module.result_release(result)
        module.check_opcodes(code, name)
        (directory / name).write_bytes(code)
    finally:
        module.options_release(options)
        module.release(compiler)


def replay(binary, directory, mode, report, expected_exit, expected_cases=None):
    cmd = (str(binary), *mode, "--shaders", str(directory), "--samples", "0")
    run = subprocess.run(cmd, capture_output=True, text=True)
    lines = run.stdout.splitlines()
    failures = [line for line in lines if line.endswith("result=FAIL")]
    summary = re.fullmatch(r"cases=(\d+) failed=(\d+)", lines[-1]) if lines else None
    excerpt = lines[:1] + failures[:3] + lines[-1:]
    if run.stderr:
        excerpt.append(run.stderr.strip())
    excerpt.append(f"exit={run.returncode}")
    report.write_text("\n".join(excerpt) + "\n", encoding="utf-8")
    if run.returncode != expected_exit or not summary or not lines[0].startswith("device="):
        raise RuntimeError(f"unexpected replay outcome in {report.name}")
    cases, failed = map(int, summary.groups())
    if (not cases or (expected_cases is not None and cases != expected_cases) or
            failed != len(failures) or bool(failed) != bool(expected_exit)):
        raise RuntimeError(f"unexpected case or mismatch count in {report.name}")
    if any(not re.search(r"changed_bytes=[1-9]\d*\b", line) or
           "bad_coverage_pixels=0 " not in line or "invalid_tag_pixels=0 " not in line
           for line in failures):
        raise RuntimeError(f"failure was not isolated to output pixels in {report.name}")
    print(f"{report.name}: {summary[0]} exit={run.returncode}")
    return cases


def check(binary, scratch):
    for name in ("kawase-vulkan-compile.py", "stamp-copy.frag"):
        shutil.copy2(HERE / name, scratch / name)
    source_path = HERE.parent / "blur-quad" / "kawase-lag-quad.frag"
    shutil.copy2(source_path, scratch / source_path.name)

    compiler_path = scratch / "kawase-vulkan-compile.py"
    spec = importlib.util.spec_from_file_location("negative_compiler", compiler_path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    source = (scratch / source_path.name).read_bytes()
    clean = scratch / "clean"
    clean.mkdir()
    module.compile_all(source, clean)
    quad_mode = ("--force-core", "--require-shared")
    stamp_mode = ("--stamp",)
    cases = replay(binary, clean, quad_mode, scratch / REPORTS[0], 0)
    replay(binary, clean, stamp_mode, scratch / REPORTS[1], 0, cases)

    wrong_quad = scratch / "wrong-quad"
    shutil.copytree(clean, wrong_quad)
    core = module.substitute(source,
                             b"#extension GL_EXT_shader_quad_control : require\nlayout(full_quads) in;\n",
                             b"")
    quad = module.substitute(module.tail(core, 0, False), b"first ? offsets[3] : offsets[7]",
                             b"first ? offsets[3] : vec2(-0.623489802, -0.4)")
    compile_mutation(module, quad, "core-quads-tail-x.frag.spv", wrong_quad)
    replay(binary, wrong_quad, quad_mode, scratch / REPORTS[2], 1, cases)

    wrong_stamp = scratch / "wrong-stamp"
    shutil.copytree(clean, wrong_stamp)
    stamp = module.substitute(
        (scratch / "stamp-copy.frag").read_bytes(),
        b"outColor = texelFetch(stamp, min(ivec2(gl_FragCoord.xy), stampEdge), 0);",
        b"""ivec2 coord = min(ivec2(gl_FragCoord.xy), stampEdge);
    ivec2 size = textureSize(stamp, 0);
    if (stampEdge.x < size.x - 1 && coord.y == 10 && coord.y + 1 < size.y) {
        coord.y += 1;
    }
    outColor = texelFetch(stamp, coord, 0);""")
    compile_mutation(module, stamp, "stamp-copy.frag.spv", wrong_stamp)
    replay(binary, wrong_stamp, stamp_mode, scratch / REPORTS[3], 1, cases)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True, type=Path, help="built Vulkan replay executable")
    parser.add_argument("--output", required=True, type=Path, help="directory for four text logs")
    parser.add_argument("--overwrite", action="store_true", help="replace logs from a previous run")
    args = parser.parse_args()
    binary = args.binary.resolve()
    if not binary.is_file() or not os.access(binary, os.X_OK):
        parser.error(f"replay executable is missing or cannot be executed: {binary}")
    args.output.mkdir(parents=True, exist_ok=True)
    output = args.output.resolve()
    for name in REPORTS:
        path = output / name
        if path.is_dir() or (os.path.lexists(path) and not args.overwrite):
            parser.error(f"would overwrite {path}; use a new directory or --overwrite for logs")

    with tempfile.TemporaryDirectory(prefix="shader-check-", dir=output) as temporary:
        scratch = Path(temporary)
        try:
            check(binary, scratch)
        finally:
            # Preserve diagnostics from any attempted replay, including an unexpected exit.
            for name in REPORTS:
                report = scratch / name
                if report.is_file():
                    target = output / name
                    if args.overwrite:
                        report.replace(target)
                    else:
                        os.link(report, target)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError) as error:
        sys.exit(f"error: {error}")
