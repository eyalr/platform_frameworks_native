#!/usr/bin/env python3
"""Compile the patched scheduling predicates and property assignments under UBSan."""

import argparse
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source", type=Path, help="SkiaRenderEngine.cpp in the solid/outset snapshot")
args = parser.parse_args()
source = args.source.read_text(encoding="utf-8")
predicate_begin = source.index("static bool hasBehindPostProcess(")
predicate_end = source.index("static inline SkColor getSkColor", predicate_begin)
reuse_begin = source.index("            constexpr char kReuseUnchangedProperty[]")
reuse_end = source.index("            mBlurFilter = ", reuse_begin)

prefix = """
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

struct BlurRegion {
    uint32_t blurRadius;
};
struct LayerSettings {
    enum class SampleTarget { Self, Behind };
    struct {
        struct { bool buffer; bool isOpaque; } buffer;
    } source;
    SampleTarget postProcessTarget = SampleTarget::Self;
    int backgroundBlurRadius = 0;
    std::vector<BlurRegion> blurRegions;
    float alpha = 1.f;
    bool renderCommandBufferFrameId = false;
    bool skipContentDraw = false;
    bool postProcessEffect = false;
};

namespace base {
std::map<std::string, bool> properties;
bool GetBoolProperty(const char* property, bool defaultValue) {
    auto state = properties.find(property);
    return state != properties.end() ? state->second : defaultValue;
}
}

struct ReuseFlags {
    bool mEnableUnchangedBlurReuse;
    bool mEnableIncrementalBlur;
    bool mEnableBufferBlurReuse;
    bool mEnableBufferUnchangedBlurReuse;

    ReuseFlags() {
"""

main = """
static void testRegions() {
    unsigned checks = 0;
    constexpr uint32_t radii[] = {0, 1, 9, 10, 11, 100};
    for (int backdrop : {-1, 0, 1, 9, 10, 11}) {
        for (uint32_t first : radii) {
            for (uint32_t second : radii) {
                for (unsigned state = 0; state < 512; ++state) {
                    LayerSettings layer{};
                    layer.backgroundBlurRadius = backdrop;
                    if (state & 1) layer.blurRegions.push_back({first});
                    if (state & 2) layer.blurRegions.push_back({second});
                    if (state & 4) layer.postProcessTarget = LayerSettings::SampleTarget::Behind;
                    layer.postProcessEffect = state & 8;
                    layer.skipContentDraw = state & 16;
                    layer.alpha = state & 32 ? 0.5f : 1.f;
                    const bool modifiesAlpha = state & 64;
                    layer.renderCommandBufferFrameId = state & 128;
                    // Cycle through no buffer, transparent buffer and opaque buffer.
                    layer.source.buffer.buffer = state & 256;
                    layer.source.buffer.isOpaque = !(state & 16);

                    bool crossFade = false;
                    bool drawsBehind = false;
                    for (auto region : layer.blurRegions) {
                        if (region.blurRadius == 0) continue;
                        drawsBehind = true;
                        crossFade |= region.blurRadius < 10;
                    }
                    if (backdrop > 0) {
                        drawsBehind = true;
                        crossFade |= backdrop < 10;
                    }
                    drawsBehind |= layer.postProcessEffect &&
                                   layer.postProcessTarget == LayerSettings::SampleTarget::Behind;
                    bool covered = !layer.skipContentDraw && !layer.renderCommandBufferFrameId &&
                                   layer.alpha == 1.f && !modifiesAlpha &&
                                   (!layer.source.buffer.buffer || layer.source.buffer.isOpaque);

                    assert(requiresBlurCrossFade(layer, 10.f) == crossFade);
                    assert(!requiresBlurCrossFade(layer, 0.f));
                    assert(layerSamplesBehind(layer, modifiesAlpha) == (drawsBehind && !covered));
                    checks += 3;
                }
            }
        }
    }
    std::printf("PASS %u extracted blur predicate checks\\n", checks);
}

static void testProperties() {
    constexpr char reuse[] = "debug.renderengine.kawase2_reuse_unchanged";
    constexpr char incremental[] = "debug.renderengine.kawase2_incremental_blur";
    constexpr char buffers[] = "debug.renderengine.kawase2_buffer_reuse";
    for (int reuseValue : {-1, 0, 1}) {
        for (int incrementalValue : {-1, 0, 1}) {
            for (int bufferValue : {-1, 0, 1}) {
                base::properties.clear();
                if (reuseValue >= 0) base::properties[reuse] = reuseValue == 1;
                if (incrementalValue >= 0) {
                    base::properties[incremental] = incrementalValue == 1;
                }
                if (bufferValue >= 0) base::properties[buffers] = bufferValue == 1;

                const ReuseFlags flags{};
                assert(flags.mEnableUnchangedBlurReuse == (reuseValue != 0));
                assert(flags.mEnableIncrementalBlur == (incrementalValue == 1));
                assert(flags.mEnableBufferUnchangedBlurReuse ==
                       (bufferValue == 1 && reuseValue == 1));
                const bool explicitExperimentalSource = reuseValue == 1 || incrementalValue == 1;
                assert(flags.mEnableBufferBlurReuse ==
                       (bufferValue == 1 && explicitExperimentalSource));
            }
        }
    }
    std::puts("PASS all 27 unset/false/true extracted property combinations");
}

int main() {
    testRegions();
    testProperties();
}
"""

with tempfile.TemporaryDirectory() as run_dir:
    runner = Path(run_dir)
    cpp = runner / "check-production-decisions.cpp"
    cpp.write_text(prefix + source[reuse_begin:reuse_end] + "    }\n};\n\n" +
                   source[predicate_begin:predicate_end] + main, encoding="utf-8")
    exe = runner / "check-production-decisions"
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2",
                    "-fsanitize=undefined", "-fno-sanitize-recover=all", str(cpp),
                    "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
