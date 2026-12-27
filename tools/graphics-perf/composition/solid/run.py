#!/usr/bin/env python3
"""Exercise the clean solid-blur key and history from an Android checkout."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("android_source", type=Path, help="patched frameworks/native checkout")
parser.add_argument("--math-include", type=Path, help="math include tree for a partial checkout")
parser.add_argument("--cpu", type=int, default=5)
parser.add_argument("--pairs", type=int, default=15)
parser.add_argument("--frames", type=int, default=250_000)
parser.add_argument("--raw", type=Path, help="also collect paired thread CPU timing as CSV")
args = parser.parse_args()

here = Path(__file__).resolve().parent
skia = args.android_source.resolve() / "libs/renderengine/skia"
math = (args.math_include or args.android_source / "libs/math/include").resolve()
source = (skia / "SkiaRenderEngine.cpp").read_text()
start = source.index("struct UnchangedBlurSource {")
config_end = source.index("\n};", start) + len("\n};")
function_start = source.index("static bool needsToneMapping(")
function_end = source.index("\nGrContextOptions::PersistentCache&", function_start)
functions = source[function_start:function_end]
if "makeUnchangedBlurSource(" not in functions or "bufferReuseOutputId" in functions:
    parser.error("the source must contain the clean solid-only key builder")

with tempfile.TemporaryDirectory(prefix="solid-blur-key-") as directory:
    directory = Path(directory)
    generated = directory / "extracted.h"
    generated.write_text(source[start:config_end] + "\n" + functions)
    compiler = os.environ.get("CXX", "g++")
    common = [
        compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unknown-pragmas",
        "-Wno-invalid-constexpr", "-I", str(directory), "-I", str(skia / "filters"),
        "-I", str(math), str(here / "check.cpp"), "-o",
    ]
    checked = directory / "checked"
    subprocess.run([
        *common, str(checked), "-O2", "-fsanitize=undefined", "-fno-sanitize-recover=all"
    ], check=True)
    subprocess.run([str(checked)], check=True)
    if args.raw:
        timed = directory / "timed"
        subprocess.run([*common, str(timed), "-O3"], check=True)
        subprocess.run([
            "taskset", "-c", str(args.cpu), str(timed), str(args.pairs), str(args.frames),
            str(args.raw),
        ], check=True)
