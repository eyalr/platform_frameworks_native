#!/usr/bin/env python3

from pathlib import Path
import sys


def section(source, start, end, search_from=0):
    first = source.index(start, search_from)
    return source[first:source.index(end, first)]


def extract(path, variant):
    source = path.read_text()
    update = section(source, "void Output::updateCompositionState(", "\n\nvoid Output::planComposition")
    select = section(source, "compositionengine::OutputLayer* Output::findLayerRequestingBackgroundComposition() const", "\n\nvoid Output::updateColorProfile")
    compose = source.index("base::expected<base::unique_fd, status_t> Output::composeSurfaces(")
    cache_lookup = section(source, "    if (mClientCompositionRequestCache) {", "\n    // We boost GPU frequency", compose)
    cache_result = section(source, "    if (!fenceResult.has_value()) {", "    const auto fence = ", compose)
    return f"""
namespace {variant} {{
class Output : public TestOutput {{
public:
    using TestOutput::TestOutput;
    void updateCompositionState(const compositionengine::CompositionRefreshArgs&);
    [[gnu::noinline]] compositionengine::OutputLayer* findLayerRequestingBackgroundComposition() const;
    base::expected<base::unique_fd, int> composeCacheBlock(int drawError, base::unique_fd fd);
private:
    compositionengine::OutputLayer* mLayerRequestingBackgroundBlur = nullptr;
}};

{update}

{select}

base::expected<base::unique_fd, int> Output::composeCacheBlock(int drawError, base::unique_fd fd) {{
    auto tex = &target;
    auto& outputCompositionState = editState();
    int clientCompositionDisplay = 0;
    std::vector<int> clientCompositionLayers(1);

{cache_lookup}

    ++draws;
    auto fenceResult = drawError ? FenceResult(base::unexpected(drawError)) : FenceResult(123);

{cache_result}
    return fenceResult.value();
}}
}} // namespace {variant}
"""


root = Path(__file__).resolve().parents[1]
relative = Path("services/surfaceflinger/CompositionEngine/src/Output.cpp")
original = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "base" / relative
candidate = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "push" / relative
(root / "bench" / "extracted.inc").write_text(extract(original, "original") +
                                             extract(candidate, "candidate"))
