#!/usr/bin/env python3

from pathlib import Path
import sys


def section(source, start, end, search_from=0):
    first = source.index(start, search_from)
    return source[first:source.index(end, first)]


def extract(root, variant):
    source = (root / "src" / "Output.cpp").read_text()
    header = (root / "include" / "compositionengine" / "impl" / "Output.h").read_text()
    dequeue = section(source, "bool Output::dequeueRenderBuffer(", "\n\nbase::expected<base::unique_fd, status_t> Output::composeSurfaces(")
    compose = source.index("base::expected<base::unique_fd, status_t> Output::composeSurfaces(")
    skip_draw = section(source, "    if (!hasClientComposition)", '    ALOGV("hasClientComposition");', compose)
    cache_hit = section(source, "    if (mClientCompositionRequestCache) {", "\n    // We boost GPU frequency", compose)
    expensive = section(source, "    const bool expensiveBlurs", "    std::vector<renderengine::LayerSettings> clientRenderEngineLayers;", compose)
    completion_start = "    static const auto kExpensiveRenderingHold"
    if completion_start not in source:
        completion_start = "    if (!fenceResult.has_value()) {"
    completion = section(source, completion_start, "    const auto fence = ", compose)
    hint_signature = "void Output::updateExpensiveRenderingHintAfterDraw("
    hint_fields = ""
    hint_method = ""
    if hint_signature in source:
        hint_method = section(source, hint_signature, "\n\nvoid Output::setExpensiveRenderingExpected(")
        hint_fields = section(header, "    void updateExpensiveRenderingHintAfterDraw(",
                              "    void setHintSessionGpuStart(")
        hint_fields += section(header, "    std::optional<nsecs_t> mExpensiveRenderingHintHoldStart;",
                               "    bool mPredictCompositionStrategy")
    return f"""
namespace {variant} {{
class Output : public TestOutput {{
public:
    using TestOutput::TestOutput;
    bool dequeueRenderBuffer(base::unique_fd*, std::shared_ptr<renderengine::ExternalTexture>*);
    [[gnu::noinline]] base::expected<base::unique_fd, int> draw(Work, [[maybe_unused]] nsecs_t);
{hint_fields}
}};

{dequeue}

{hint_method}

base::expected<base::unique_fd, int> Output::draw(Work work, [[maybe_unused]] nsecs_t renderEngineStart) {{
    mState.usesClientComposition = work != Work::Device;
    surface.available = work != Work::NoBuffer;
    base::unique_fd fd = -1;
    std::shared_ptr<renderengine::ExternalTexture> tex;
    if (!dequeueRenderBuffer(&fd, &tex)) return base::unexpected(BAD_VALUE);
    const bool hasClientComposition = mState.usesClientComposition;

{skip_draw}

    ClientDisplay clientCompositionDisplay{{}};
    ClientLayer content{{.sourceDataspace = work == Work::Gamut ? 1 : 0}};
    const std::array clientCompositionLayers{{content}};
    auto& outputCompositionState = mState;
    mLayerRequestingBackgroundBlur = work == Work::Blur ? this : nullptr;

{cache_hit}
{expensive}

    auto fenceResult = work == Work::Failed ? FenceResult(base::unexpected(BAD_VALUE))
                                           : FenceResult(123);

{completion}
    return fenceResult.value();
}}
}} // namespace {variant}
"""


root = Path(__file__).resolve().parents[1]
relative = Path("services/surfaceflinger/CompositionEngine")
original = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "power-base" / relative
candidate = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "power" / relative
(root / "bench" / "power-extracted.inc").write_text(extract(original, "original") +
                                                   extract(candidate, "candidate"))
