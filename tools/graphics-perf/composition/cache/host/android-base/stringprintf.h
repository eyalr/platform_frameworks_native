#pragma once
#include <cstdio>
#include <string>

namespace android::base {

template <class... Args> std::string StringPrintf(const char* format, Args... args) {
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), format, args...);
    return buffer;
}

template <class... Args> void StringAppendF(std::string* output, const char* format, Args... args) {
    output->append(StringPrintf(format, args...));
}

} // namespace android::base
