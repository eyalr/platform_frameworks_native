#pragma once
#include <cerrno>
#include <cstddef>

namespace android {

using status_t = int;
inline constexpr status_t NO_ERROR = 0;
inline constexpr status_t NO_MEMORY = -ENOMEM;
inline constexpr status_t BAD_VALUE = -EINVAL;

template <class T> class LightFlattenable {};
template <class T> class LightFlattenablePod {
public:
    status_t flatten(void*, size_t) const { return BAD_VALUE; }
    status_t unflatten(const void*, size_t) { return BAD_VALUE; }
};

struct FlattenableUtils {
    template <class... Args> static void read(Args&&...) {}
    template <class... Args> static void write(Args&&...) {}
    template <class... Args> static void advance(Args&&...) {}
};

} // namespace android
