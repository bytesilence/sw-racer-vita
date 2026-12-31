#ifndef VITA_GOG_NEON_COMPARE_H
#define VITA_GOG_NEON_COMPARE_H

#include <arm_neon.h>

// GCC takes the comparisons of float vectors in arm_neon.h apart unless -funsafe-math-optimizations is set, because NEON on ARMv7
// flushes denormals: four times lane to ARM, back to VFP, vcmpe and vmrs. classify_clear in world_cull.c became 1150 instructions with
// 122 vcmpe that way (11.65). So the instructions themselves. tools/auswertung/neon-zerlegt.py finds what is still taken apart.
static inline uint32x4_t neon_above(float32x4_t left, float32x4_t right)
{
#ifdef __arm__
    uint32x4_t result;
    __asm__("vcgt.f32 %q0, %q1, %q2" : "=w"(result) : "w"(left), "w"(right));
    return result;
#else
    return vcgtq_f32(left, right);
#endif
}

static inline uint32x4_t neon_below(float32x4_t left, float32x4_t right)
{
    return neon_above(right, left);
}

#endif
