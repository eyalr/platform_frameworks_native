"""Extract the production key builder and damage comparison for a host check."""
from pathlib import Path
import sys

for version, path in zip(("previous", "candidate"), sys.argv[1:], strict=True):
    source = Path(path).read_text()
    begin = source.index("struct UnchangedBlurSource {")
    key = source[begin:source.index("\nnamespace {", begin)]
    functions = source[source.index("static bool needsToneMapping("):
                       source.index("GrContextOptions::PersistentCache&")]
    print(f"namespace {version} {{\n{key}\n{functions}\n}}")
