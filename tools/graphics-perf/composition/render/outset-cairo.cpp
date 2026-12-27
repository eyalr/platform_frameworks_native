// CPU proxy for the outset canvas setup, with full-pixel paired checks.
// This calls Cairo's software canvas. It does not execute Android or Skia.

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <span>
#include <vector>

extern "C" {
struct CairoCanvas;
struct CairoSurface;
CairoSurface* cairo_image_surface_create(int format, int width, int height);
unsigned char* cairo_image_surface_get_data(CairoSurface* surface);
int cairo_image_surface_get_stride(CairoSurface* surface);
void cairo_surface_flush(CairoSurface* surface);
void cairo_surface_destroy(CairoSurface* surface);
CairoCanvas* cairo_create(CairoSurface* surface);
int cairo_status(CairoCanvas* canvas);
void cairo_destroy(CairoCanvas* canvas);
void cairo_save(CairoCanvas* canvas);
void cairo_restore(CairoCanvas* canvas);
void cairo_rectangle(CairoCanvas* canvas, double x, double y, double width, double height);
void cairo_clip(CairoCanvas* canvas);
void cairo_set_source_rgba(CairoCanvas* canvas, double r, double g, double b, double a);
void cairo_fill(CairoCanvas* canvas);
void cairo_paint(CairoCanvas* canvas);
}

struct Rect {
    double x, y, width, height;
};
struct Layer {
    Rect bounds, crop;
    float shadowLength, strokeWidth;
    bool boxShadow;
};

constexpr int kWidth = 96;
constexpr int kHeight = 128;
constexpr int kLayers = 64;
constexpr int kPairs = 48;
constexpr int kDrawsPerSample = 900;

class Surface {
public:
    Surface() : image(cairo_image_surface_create(0, kWidth, kHeight)), canvas(cairo_create(image)) {
        assert(cairo_status(canvas) == 0);
    }

    ~Surface() {
        cairo_destroy(canvas);
        cairo_surface_destroy(image);
    }

    const unsigned char* data() {
        cairo_surface_flush(image);
        return cairo_image_surface_get_data(image);
    }

    size_t bytes() const {
        return static_cast<size_t>(cairo_image_surface_get_stride(image)) * kHeight;
    }

    CairoSurface* image;
    CairoCanvas* canvas;
};

static void drawLayers(Surface& surface, std::span<const Layer> layers, bool candidate) {
    CairoCanvas* canvas = surface.canvas;
    cairo_set_source_rgba(canvas, 0.1, 0.2, 0.3, 1.0);
    cairo_paint(canvas);
    for (const auto& layer : layers) {
        const bool hasShadow = layer.shadowLength > 0;
        const bool hasBorder = layer.strokeWidth > 0;
        const bool hasOutset = hasShadow || hasBorder || layer.boxShadow;
        if (!candidate || hasOutset) {
            cairo_save(canvas);
            if (layer.crop.width > 0 && layer.crop.height > 0) {
                cairo_rectangle(canvas, layer.crop.x, layer.crop.y, layer.crop.width,
                                layer.crop.height);
                cairo_clip(canvas);
            }
            if (hasOutset) {
                const auto& bounds = layer.bounds;
                const double outset = std::max(1.f, layer.shadowLength + layer.strokeWidth);
                cairo_set_source_rgba(canvas, 0, 0, 0, 0.35);
                cairo_rectangle(canvas, bounds.x - outset, bounds.y - outset,
                                bounds.width + 2 * outset, bounds.height + 2 * outset);
                cairo_fill(canvas);
            }
            cairo_restore(canvas);
        }
        const auto& bounds = layer.bounds;
        cairo_set_source_rgba(canvas, 0.2, 0.8, 0.3, 0.8);
        cairo_rectangle(canvas, bounds.x, bounds.y, bounds.width, bounds.height);
        cairo_fill(canvas);
    }
}

static uint64_t now(clockid_t clockId) {
    timespec value{};
    assert(clock_gettime(clockId, &value) == 0);
    return uint64_t{1'000'000'000} * value.tv_sec + value.tv_nsec;
}

int main() {
    std::fprintf(stderr, "Cairo canvas proxy: %d layers, %d repetitions per sample\n", kLayers,
                 kDrawsPerSample);
    std::puts("case,pair,order,mode,wall_ns_per_layer,cpu_ns_per_layer,crop_save_restore_per_draw");
    for (const int interval : {0, 8, 1}) {
        const char* name = interval == 0 ? "no-outset" : interval == 8 ? "mixed" : "all-outset";
        std::array<Layer, kLayers> layers;
        int effectCount = 0;
        for (size_t i = 0; i < layers.size(); ++i) {
            const bool effect = interval > 0 && i % interval == 0;
            effectCount += effect;
            layers[i] = {.bounds = {static_cast<double>((11 * i) % kWidth),
                                    static_cast<double>((13 * i) % kHeight), 9, 15},
                         .crop = i % 2 == 0 ? Rect{5, 7, 60, 90} : Rect{},
                         .shadowLength = effect && i % 3 == 0 ? 2.f : 0.f,
                         .strokeWidth = effect && i % 3 == 1 ? 1.f : 0.f,
                         .boxShadow = effect && i % 3 == 2};
        }

        Surface reference, candidate;
        drawLayers(reference, layers, false);
        drawLayers(candidate, layers, true);
        assert(std::memcmp(reference.data(), candidate.data(), reference.bytes()) == 0);
        std::fprintf(stderr, "PASS %s, %zu equal pixel bytes\n", name, reference.bytes());

        std::vector<double> cpuGain;
        std::vector<double> wallGain;
        for (int pair = -4; pair < kPairs; ++pair) {
            std::array<double, 2> wall;
            std::array<double, 2> cpu;
            for (int order = 0; order < 2; ++order) {
                const bool useCandidate = (pair + order) % 2 != 0;
                auto& surface = useCandidate ? candidate : reference;
                const auto startWall = now(CLOCK_MONOTONIC);
                const auto startCpu = now(CLOCK_PROCESS_CPUTIME_ID);
                for (int draw = 0; draw < kDrawsPerSample; ++draw) {
                    drawLayers(surface, layers, useCandidate);
                }
                constexpr double kLayerDraws = kLayers * kDrawsPerSample;
                cpu[useCandidate] = (now(CLOCK_PROCESS_CPUTIME_ID) - startCpu) / kLayerDraws;
                wall[useCandidate] = (now(CLOCK_MONOTONIC) - startWall) / kLayerDraws;
                if (pair >= 0) {
                    std::printf("%s,%d,%d,%s,%.2f,%.2f,%d\n", name, pair, order,
                                useCandidate ? "candidate" : "reference", wall[useCandidate],
                                cpu[useCandidate], useCandidate ? effectCount : kLayers);
                }
            }
            if (pair >= 0) {
                cpuGain.push_back(1 - cpu[1] / cpu[0]);
                wallGain.push_back(1 - wall[1] / wall[0]);
            }
        }

        std::ranges::sort(cpuGain);
        std::ranges::sort(wallGain);
        const auto median = [](const auto& values) {
            const size_t mid = values.size() / 2;
            return (values[mid - 1] + values[mid]) / 2;
        };
        std::fprintf(stderr, "%s: %.2f%% median paired CPU reduction, %.2f%% wall reduction\n",
                     name, 100 * median(cpuGain), 100 * median(wallGain));
    }
}
