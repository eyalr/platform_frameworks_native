#!/usr/bin/env python3
"""Compile the exact dirty-region block from baseline and proposed Output.cpp."""

from pathlib import Path
import sys

START = "    // compute this layer's dirty region\n"
END = "    // accumulate to the screen dirty region\n"


def source_block(filename: str) -> str:
    contents = Path(filename).read_text()
    if contents.count(START) != 1 or contents.count(END) != 1:
        raise SystemExit(f"Could not uniquely locate the layer damage block in {filename}")
    block = contents.split(START, 1)[1].split(END, 1)[0]
    if "    Region dirty;" not in block:
        raise SystemExit(f"Expected function-local dirty Region in {filename}")
    return block.rstrip() + "\n"


def function(name: str, block: str) -> str:
    return f"""[[gnu::noinline, gnu::noipa]] Region {name}(const Layer& input) {{
    const auto& visibleRegion = input.visible;
    const auto& coveredRegion = input.covered;
    const auto& oldVisibleRegion = input.oldVisible;
    const auto& oldCoveredRegion = input.oldCovered;
    const struct {{
        struct {{
            bool value;
            bool get() const {{ return value; }}
        }} contentDirty;
    }} state{{{{input.contentDirty}}}};
    const auto* layerFEState = &state;
    const struct {{ const Region& aboveOpaqueLayers; }} coverage{{input.aboveOpaque}};
{block}
    return dirty;
}}
"""


base = source_block(sys.argv[1])
candidate = source_block(sys.argv[2])
if base == candidate:
    raise SystemExit("Expected baseline and patch to have different damage calculations")
expected_dirty_ops = [
    "dirty = visibleRegion;",
    "dirty.orSelf(oldVisibleRegion);",
    "dirty.subtractSelf(coverage.aboveOpaqueLayers);",
]
dirty_branch = candidate.split("if (layerFEState->contentDirty.get()) {", 1)[1].split("} else", 1)[0]
dirty_ops = [line.strip() for line in dirty_branch.splitlines()
             if line.strip() and not line.lstrip().startswith("//")]
if dirty_ops != expected_dirty_ops:
    raise SystemExit("The patched content-dirty path changed its Region operations")
Path(sys.argv[3]).write_text(
    function("baseline", base)
    + function("baselineControl", base)
    + function("candidate", candidate)
)
