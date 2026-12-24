#include "world_root_clip.h"

#include "projection_math.h"

#include <math.h>
#include <string.h>

enum { MATRIX_RING = 0x00e37c00, MATRIX_RING_COUNT = 0xc00, MATRIX_RING_STRIDE = 64 };
_Static_assert(sizeof(WorldRootClipFrustum) == MATRIX_RING_STRIDE, "GOG matrix record size");

static const float identity_stack[4][3] = {
    {1.0f, 0.0f, 0.0f},
    {0.0f, 1.0f, 0.0f},
    {0.0f, 0.0f, 1.0f},
    {0.0f, 0.0f, 0.0f},
};

bool world_root_clip_predict(const float camera[4][4], const float origin[3],
    bool shift_origin, WorldRootClipFrustum *frustum)
{
    float translation[3] = {0.0f, 0.0f, 0.0f};
    for (unsigned row = 0; row < 3 && shift_origin; ++row) {
        if (!projection_regular_value(origin[row])) return false;
        // The guest rounds the difference to float before multiplying.
        translation[row] = (float)(0.0 - (double)origin[row]);
    }

    WorldRootClipFrustum result;
    for (unsigned column = 0; column < 4; ++column) {
        for (unsigned row = 0; row < 4; ++row) {
            if (!projection_regular_value(camera[row][column])) return false;
        }
        for (unsigned row = 0; row < 3; ++row) {
            // Identity multiplication preserves nonzero coefficients. For
            // zero, the guest adds three signed products in round-to-nearest.
            float coefficient = camera[row][column];
            if (coefficient == 0.0f) {
                const bool negative = signbit(camera[0][column]) && signbit(camera[1][column]) && signbit(camera[2][column]);
                coefficient = negative ? -0.0f : 0.0f;
            }
            result.rows[row][column] = coefficient;
        }
        // Each float product is exact in double precision. Keep the order of
        // the two x87 FADDP instructions and the final FADD (0x44bec5..bf7a).
        volatile double shifted = (double)translation[0] * camera[0][column]
            + (double)translation[1] * camera[1][column];
        shifted = shifted + (double)translation[2] * camera[2][column];
        result.rows[3][column] = (float)(shifted + camera[3][column]);
        if (!projection_regular_value(result.rows[3][column])) return false;
    }
    *frustum = result;
    return true;
}

bool world_root_clip_ring(const float stack[4][3], uint32_t previous_index, WorldRootClipRing *ring)
{
    if (previous_index >= MATRIX_RING_COUNT || memcmp(stack, identity_stack, sizeof(identity_stack))) return false;

    const uint32_t model_index = (previous_index + 1) % MATRIX_RING_COUNT;
    const uint32_t frustum_index = (model_index + 1) % MATRIX_RING_COUNT;
    WorldRootClipRing result = {
        .model_address = MATRIX_RING + model_index * MATRIX_RING_STRIDE,
        .frustum_address = MATRIX_RING + frustum_index * MATRIX_RING_STRIDE,
        .ring_index = frustum_index,
    };
    // At depth zero the original subtracts then restores the same origin
    // from an exact zero. 0x44bad0 extends the restored 4x3 matrix to 4x4.
    for (unsigned row = 0; row < 4; ++row) memcpy(result.model[row], stack[row], sizeof(stack[row]));
    result.model[3][3] = 1.0f;
    *ring = result;
    return true;
}
