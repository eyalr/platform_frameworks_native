#pragma once

// Host stand-ins for Android and Skia interfaces used by the extracted functions.
// Rectangle and matrix operations are restricted to these axis-aligned fixtures.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>
#include <math/half.h>

namespace aidl::android::hardware::graphics::composer3 {
enum class DimmingStage { NONE, GAMMA_OETF };
}
using aidl::android::hardware::graphics::composer3::DimmingStage;
using android::half;

constexpr int HAL_DATASPACE_TRANSFER_MASK = 15;
constexpr int HAL_DATASPACE_TRANSFER_SRGB = 1;
constexpr int HAL_DATASPACE_TRANSFER_LINEAR = 2;
constexpr int HAL_DATASPACE_TRANSFER_HLG = 3;
constexpr int HAL_DATASPACE_TRANSFER_ST2084 = 4;

namespace ui {
enum Dataspace { UNKNOWN, SRGB, DISPLAY_P3 = 17, HDR = 3, RANGE_MASK = 96, RANGE_EXTENDED = 32 };
}
struct Rect {
    int l = 0, t = 0, r = 128, b = 256;
    bool operator==(const Rect&) const = default;
    bool isEmpty() const { return l >= r || t >= b; }
};
struct SkRect {
    float l = 0.f, t = 0.f, r = 128.f, b = 256.f;
    static SkRect Make(Rect rect) {
        return {float(rect.l), float(rect.t), float(rect.r), float(rect.b)};
    }
    bool isEmpty() const { return l >= r || t >= b; }
    bool isFinite() const {
        return std::isfinite(l) && std::isfinite(t) && std::isfinite(r) && std::isfinite(b);
    }
    float left() const { return l; }
    float top() const { return t; }
    float right() const { return r; }
    float bottom() const { return b; }
};
inline const SkRect& getSkRect(const SkRect& rect) { return rect; }
struct SkImageInfo {
    Rect rect;
    bool operator==(const SkImageInfo&) const = default;
};
struct SkSurfaceProps {
    int flags = 0;
    bool operator==(const SkSurfaceProps&) const = default;
};
struct SkMatrix {
    std::array<float, 9> values{1, 0, 0, 0, 1, 0, 0, 0, 1};
    float operator[](size_t index) const { return values[index]; }
    bool isFinite() const {
        return std::all_of(values.begin(), values.end(), [](float x) { return std::isfinite(x); });
    }
};
struct mat4 {
    std::array<std::array<float, 4>, 4> values{
            {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    bool operator==(const mat4&) const = default;
    const auto& operator[](size_t index) const { return values[index]; }
    SkMatrix asM33() const {
        return {{values[0][0], values[1][0], values[3][0], values[0][1], values[1][1], values[3][1],
                 values[0][3], values[1][3], values[3][3]}};
    }
};
inline const mat4& getSkM44(const mat4& matrix) { return matrix; }
inline bool equalsWithinMargin(float a, float b) { return std::abs(a - b) < 0.0001f; }

struct Texture {};
struct Buffer { std::shared_ptr<Texture> buffer; };

struct LayerSettings {
    enum class SampleTarget { Behind, Self };
    struct Corners { bool empty = true; bool isEmpty() const { return empty; } };
    struct {
        Buffer buffer;
        struct { half r = .2f, g = .4f, b = .8f; } solidColor;
    } source;
    struct {
        mat4 positionTransform;
        SkRect boundaries;
        Corners roundedCornersRadii, clientDrawnCornersRadii;
    } geometry;
    mat4 colorTransform;
    struct { float length = 0; } shadow;
    struct { float strokeWidth = 0; } borderSettings;
    struct { std::vector<int> boxShadows; } boxShadowSettings;
    std::vector<int> blurRegions;
    half alpha = 1.f;
    float whitePointNits = -1.f;
    int backgroundBlurRadius = 0, blurThrottlingTargetFps = 0;
    bool renderCommandBufferFrameId = false, renderCommandBufferConsumer = false, ooprCache = false;
    bool luts = false, postProcessEffect = false, disableBlending = false, skipContentDraw = false;
    ui::Dataspace sourceDataspace = ui::Dataspace::SRGB;
    SampleTarget postProcessTarget = SampleTarget::Self;
};
struct DisplaySettings {
    Rect physicalDisplay, clip;
    mat4 colorTransform;
    bool deviceHandlesColorTransform = false;
    unsigned orientation = 0;
    float targetLuminanceNits = 200;
    ui::Dataspace outputDataspace = ui::Dataspace::SRGB;
    DimmingStage dimmingStage = DimmingStage::GAMMA_OETF;
};
