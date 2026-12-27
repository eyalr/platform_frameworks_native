"""Extract LayerHistory activity, activation and map lookup from one revision."""

import pathlib
import sys

source = (pathlib.Path(sys.argv[1]) / "services/surfaceflinger/Scheduler/LayerHistory.cpp").read_text()


def function(name):
    start = source.index(name)
    return source[start:source.index("\n}", start) + 2]


for name in ("void LayerHistory::record", "void LayerHistory::setLayerProperties",
             "void LayerHistory::clear", "auto LayerHistory::findLayer"):
    print(function(name))

partition = function("void LayerHistory::partitionLayers")
prefix, active = partition.split("    // Iterate over active map", 1)
active_prefix = active.split("        if (info->isLayerActive(threshold)) {", 1)[0]
# The active arm computes content votes, which are outside this benchmark. Keep the
# unchanged loop movement for active members and extract the actual inactive arm.
inactive_arm = active.rsplit("        } else {", 1)[1]
print(prefix + "    // Iterate over active map" + active_prefix
      + "        if (info->isLayerActive(threshold)) {\n            ++it;\n        } else {"
      + inactive_arm)
