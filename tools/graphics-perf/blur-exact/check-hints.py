#!/usr/bin/env python3
"""Compile the production blur cost hint against minimal host-side LayerSettings."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

PREAMBLE = r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>
constexpr uint64_t GRALLOC_USAGE_PROTECTED = uint64_t{1} << 14;
constexpr uint64_t AHARDWAREBUFFER_USAGE_FRONT_BUFFER = uint64_t{1} << 32;
struct Fence {};
struct Texture {
    uint64_t id;
    uint64_t usage;
    uint64_t getId() const { return id; }
    uint64_t getUsage() const { return usage; }
};
struct LayerSettings {
    struct {
        struct {
            std::shared_ptr<Texture> buffer;
            std::shared_ptr<Fence> fence;
        } buffer;
    } source;
    bool skipContentDraw = false;
};
"""

TEST = r"""
int main() {
    auto buffer = std::make_shared<Texture>(Texture{1, 0});
    auto other = std::make_shared<Texture>(Texture{2, 0});
    auto fence = std::make_shared<Fence>();
    std::vector<LayerSettings> layers(3);
    layers[0].source.buffer = {buffer, fence};
    layers[2].source.buffer = {other, nullptr};
    const auto hint = [&] { return makeBlurBufferHint(layers, layers[1]); };
    const auto expected = hint();
    assert(expected && expected->count == 1 && expected->sources[0].bufferId == 1);
    assert(expected == hint());
    layers[2].source.buffer = {};
    assert(expected == hint());
    layers[0].source.buffer.fence = std::make_shared<Fence>();
    assert(expected != hint());
    layers[0].source.buffer = {other, fence};
    assert(expected != hint());
    layers[0].source.buffer = {buffer, fence};
    for (auto usage : {GRALLOC_USAGE_PROTECTED, AHARDWAREBUFFER_USAGE_FRONT_BUFFER}) {
        buffer->usage = usage;
        assert(!hint());
    }
    buffer->usage = 0;
    layers[0].skipContentDraw = true;
    assert(!hint());
    layers[0].skipContentDraw = false;
    std::vector<LayerSettings> multiple(6, layers[0]);
    assert(makeBlurBufferHint(multiple, multiple[4])->count == 4);
    assert(!makeBlurBufferHint(multiple, multiple[5]));
    assert(!makeBlurBufferHint(multiple, multiple[0]));
    multiple[1].source.buffer = {other, fence};
    const auto ordered = makeBlurBufferHint(multiple, multiple[2]);
    std::swap(multiple[0], multiple[1]);
    assert(ordered != makeBlurBufferHint(multiple, multiple[2]));
}
"""

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("skia_dir", type=Path, help="Path to libs/renderengine/skia")
    args = parser.parse_args()
    state = (args.skia_dir / "filters/LayerSwapChain.h").read_text()
    implementation = (args.skia_dir / "SkiaRenderEngine.cpp").read_text()
    key = re.search(r"struct BlurBufferHint \{.*?\n    \};", state, re.S)[0]
    function = re.search(r"static std::optional<LayerSwapChain::BlurBufferHint> "
                         r"makeBlurBufferHint\(.*?\n}", implementation, re.S)[0]
    with tempfile.TemporaryDirectory() as temp:
        source = Path(temp) / "check.cpp"
        binary = Path(temp) / "check"
        source.write_text(PREAMBLE + "struct LayerSwapChain {\n" + key + "\n};\n" + function + TEST)
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=undefined", "-fno-sanitize-recover=undefined",
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print("PASS blur cost hint with varying IDs, fences, usage, source count and ordering")
