"""Extract the QPR2 layer vote and selector branches with source-derived behavior."""

import pathlib
import sys

root = pathlib.Path(sys.argv[1]) / "services/surfaceflinger" / "Scheduler"


def region(source, start, end):
    return source[source.index(start):source.index(end, source.index(start))]


def function(source, name):
    # Each selected function is top-level and its closing brace is in column 1.
    start = source.index(name)
    return source[start:source.index("\n}", start) + 2]


layer = (root / "LayerInfo.cpp").read_text()
for name in (
    "void LayerInfo::setLastPresentTime",
    "void LayerInfo::setProperties",
    "bool LayerInfo::isFrameTimeValid",
    "LayerInfo::Frequent LayerInfo::isFrequent",
    "bool LayerInfo::isLayerActive",
    "bool LayerInfo::isAnimating",
    "bool LayerInfo::hasEnoughDataForHeuristic",
    "std::optional<nsecs_t> LayerInfo::calculateAverageFrameTime",
    "std::optional<Fps> LayerInfo::calculateRefreshRateIfPossible",
    "LayerInfo::RefreshRateVotes LayerInfo::getRefreshRateVote",
):
    print(function(layer, name))

selector = (root / "RefreshRateSelector.cpp").read_text()
print(region(selector, "using LayerRequirementPtr", "auto RefreshRateSelector::getRankedFrameRatesLocked"))
prefix = region(
    selector,
    "auto RefreshRateSelector::getRankedFrameRatesLocked",
    "    // Find the best refresh rate based on score",
)
# The remaining scorer is an unrelated dependency. A sentinel carries the real filtered
# votes reaching that scorer, which the harness checks against the baseline.
print(prefix)
print("    return scoreSentinel(layers, isAppTouchBoost);\n}")

scheduler = (root / "Scheduler.cpp").read_text()
if "canUseSmallDamageFallbackLocked" in scheduler:
    for name in (
        "bool isSmallDamageHint",
        "bool Scheduler::canUseSmallDamageFallbackLocked",
        "const LayerHistory::Summary& Scheduler::contentRequirementsForModeSelectionLocked",
    ):
        print(function(scheduler, name))
