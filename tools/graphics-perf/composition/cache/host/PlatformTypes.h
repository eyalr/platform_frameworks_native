#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#define DISALLOW_COPY_AND_ASSIGN(Type) Type(const Type&) = delete; Type& operator=(const Type&) = delete;

namespace aidl::android::hardware::graphics::composer3 {
enum class DimmingStage { NONE };
enum class RenderIntent { TONE_MAP_COLORIMETRIC };
inline std::string toString(DimmingStage) { return {}; }
inline std::string toString(RenderIntent) { return {}; }
}

using android_dataspace = int32_t;
inline std::string dataspaceDetails(android_dataspace) { return {}; }

namespace android {
class String8 {
public:
    void append(const char*) {}
    template <typename... T> void appendFormat(const char*, T...) {}
};

class HostRefCount {
public:
    void incStrong() { ++mRefs; }
    bool decStrong() { return --mRefs == 0; }
    int getStrongCount() const { return mRefs; }

private:
    std::atomic<int> mRefs{0};
};

template <typename T>
class sp {
public:
    sp() = default;
    sp(std::nullptr_t) {}
    sp(const sp& other) : sp(other.mObject) {}
    sp(sp&& other) noexcept : mObject(std::exchange(other.mObject, nullptr)) {}
    ~sp() { clear(); }

    template <typename... Args>
    static sp make(Args&&... args) {
        return sp(new T(std::forward<Args>(args)...));
    }

    sp& operator=(sp other) noexcept {
        std::swap(mObject, other.mObject);
        return *this;
    }

    void clear() {
        if (mObject && mObject->decStrong()) {
            delete mObject;
        }
        mObject = nullptr;
    }

    T* get() const { return mObject; }
    T* operator->() const { return mObject; }
    explicit operator bool() const { return mObject != nullptr; }
    bool operator==(const sp& other) const { return mObject == other.mObject; }

private:
    explicit sp(T* object) : mObject(object) {
        if (mObject) {
            mObject->incStrong();
        }
    }
    T* mObject = nullptr;
};

class Fence : public HostRefCount {};
class GraphicBuffer : public HostRefCount {
public:
    GraphicBuffer(uint32_t, uint32_t, int, uint64_t) {}
};
using PixelFormat = int32_t;
inline constexpr auto PIXEL_FORMAT_RGBA_8888 = 1;
inline constexpr auto GRALLOC_USAGE_SW_READ_OFTEN = 3;
inline constexpr auto GRALLOC_USAGE_SW_WRITE_OFTEN = 48;

inline std::string decodePixelFormat(PixelFormat) { return {}; }
inline std::string decodeGrallocUsage(uint64_t) { return {}; }

namespace gui {
struct CornerRadii {
    std::array<float, 8> radii{};
    bool operator==(const CornerRadii&) const = default;
};
inline std::ostream& operator<<(std::ostream& os, const CornerRadii&) { return os; }
struct BorderSettings {
    float strokeWidth = 0;
    int color = 0;
    bool operator==(const BorderSettings&) const = default;
    std::string toString() const { return {}; }
};
struct BoxShadowSettings {
    struct Params {
        float blurRadius = 0;
        float spreadRadius = 0;
        int color = 0;
        float offsetX = 0;
        float offsetY = 0;
        bool operator==(const Params&) const = default;
    };
    std::vector<Params> boxShadows;
    bool operator==(const BoxShadowSettings&) const = default;
    std::string toString() const { return {}; }
};
struct DisplayLuts {};
inline void PrintTo(const std::shared_ptr<DisplayLuts>&, std::ostream*, uint8_t) {}
}
class RenderCommandBufferConsumer;
namespace ui {
enum class Dataspace { UNKNOWN };
inline void PrintTo(Dataspace, std::ostream*) {}
struct Transform {
    enum : uint32_t {
        ROT_0 = 0, FLIP_H = 1, FLIP_V = 2, ROT_90 = 4, ROT_180 = 3, ROT_270 = 7, ROT_INVALID = 128,
    };
};
}
}

struct SkRuntimeEffect : public android::HostRefCount {
    struct Child { std::string name; int type; };
    std::vector<Child> children() const { return {}; }
    std::string source() const { return {}; }
};
template <typename T>
using sk_sp = android::sp<T>;

namespace ftl {
template <typename T>
const char* enum_string(T) { return ""; }
}
