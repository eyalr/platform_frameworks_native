#!/usr/bin/env python3
"""Compile the Android damage geometry helper with the host UBSan harness."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile


def get_function(source, signature):
    start = source.index(signature)
    end = source.index("\n}", start) + 2
    return source[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="path to the Android KawaseBlurDualFilterV2.cpp")
    args = parser.parse_args()
    source = args.source.read_text()
    helper = "\n\n".join(get_function(source, signature) for signature in (
        "SkIRect KawaseBlurDualFilterV2::getFinalLagDamage(",
        "KawaseBlurDualFilterV2::FilterParams KawaseBlurDualFilterV2::calculateFilterParams("))
    compiler = os.environ.get("CXX", "c++")
    digest = hashlib.sha256(helper.encode()).hexdigest()
    print(f"Native helper SHA-256 {digest}", flush=True)
    harness = Path(__file__).with_suffix(".cpp").resolve()
    with tempfile.TemporaryDirectory() as temp:
        build = Path(temp)
        (build / "native-helper.inc").write_text(helper)
        exe = build / "check-native-projection"
        subprocess.run([compiler, "-std=c++17", "-O2", "-fsanitize=undefined",
                        "-fno-sanitize-recover=all", "-Wall", "-Wextra", "-Werror",
                        f"-I{build}", str(harness), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
