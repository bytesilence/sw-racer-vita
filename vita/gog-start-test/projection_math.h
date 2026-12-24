#ifndef VITA_GOG_PROJECTION_MATH_H
#define VITA_GOG_PROJECTION_MATH_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static inline bool projection_regular_value(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    const unsigned exponent = (bits >> 23) & 255;
    return (bits & UINT32_C(0x7fffffff)) == 0 || (exponent >= 103 && exponent <= 151);
}

static inline bool project_square_point(const float point[3], float focal, const float center[2],
    bool mirrored, double width, float result[3])
{
    const float x = point[0], y = point[1], z = point[2];
    if (y == 0.0f || !projection_regular_value(x) || !projection_regular_value(y) || !projection_regular_value(z)) {
        return false;
    }
    const double factor = (double)focal / y;
    const double screen_x = factor * x + center[0];
    result[0] = (float)(mirrored ? width - screen_x : screen_x);
    result[1] = (float)(center[1] - factor * z);
    result[2] = y;
    return true;
}

#endif
