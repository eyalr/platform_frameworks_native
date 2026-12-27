#!/usr/bin/env python3
"""Supply headers for platform services the cache does not call on the host."""

import pathlib
import re
import sys

source_path, host_include = map(pathlib.Path, sys.argv[1:])

for name in [
    "SkRuntimeEffect.h",
    "aidl/android/hardware/graphics/composer3/DimmingStage.h",
    "aidl/android/hardware/graphics/composer3/RenderIntent.h",
    "android/gui/BorderSettings.h",
    "android/gui/BoxShadowSettings.h",
    "com_android_graphics_surfaceflinger_flags.h",
    "ftl/enum.h",
    "gui/CornerRadii.h",
    "gui/DisplayLuts.h",
    "gui/OoprQueue.h",
    "ui/DebugUtils.h",
    "ui/DisplayId.h",
    "ui/Fence.h",
    "ui/GraphicBuffer.h",
    "ui/GraphicTypes.h",
    "ui/Region.h",
    "ui/Transform.h",
    "utils/String8.h",
]:
    output = host_include / name
    output.parent.mkdir(parents=True, exist_ok=True)
    prereq = "#include <ui/Rect.h>\n" if name == "ui/GraphicBuffer.h" else ""
    output.write_text(f"#pragma once\n#include <PlatformTypes.h>\n{prereq}")

output = host_include / "android-base/macros.h"
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text("#pragma once\n#include <PlatformTypes.h>\n")

# LayerFE has many unrelated SurfaceFlinger dependencies. Preserve the exact nested
# settings declaration while skipping its virtual interface.
source = source_path.read_text()
settings = re.search(r"    struct LayerSettings : renderengine::LayerSettings \{\n.*?\n    };",
                     source, re.DOTALL).group(0)
output = host_include / "compositionengine/LayerFE.h"
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(
    "#pragma once\n"
    "#include <renderengine/LayerSettings.h>\n"
    "namespace android::compositionengine {\n"
    "struct LayerFE {\n"
    f"{settings}\n"
    "};\n"
    "}\n"
)
