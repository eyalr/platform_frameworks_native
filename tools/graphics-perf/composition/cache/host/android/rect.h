#pragma once
#include <stdint.h>
struct ARect {
    using value_type = int32_t;
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};
