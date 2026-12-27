#pragma once
#include <cstdio>
#include <cstdlib>
#define ALOGE(...) std::fprintf(stderr, __VA_ARGS__)
#define ALOGE_IF(cond, ...) do { if (cond) ALOGE(__VA_ARGS__); } while (0)
#define ALOGD(...) ((void)0)
#define LOG_ALWAYS_FATAL_IF(cond, ...) do { if (cond) { ALOGE(__VA_ARGS__); std::abort(); } } while (0)
inline void android_errorWriteWithInfoLog(int, const char*, int, const void*, unsigned) {}
