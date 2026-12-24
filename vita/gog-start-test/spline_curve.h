#pragma once

#include <stdint.h>
#include <string.h>

#include "spline_matrix_state.h"

static inline void spline_curve_weights(const float basis[4][4], double t, float weights[4])
{
    const double squared = t * t;
    const double terms[] = {(float)(squared * t), (float)squared, t};
    for (unsigned i = 0; i < 4; ++i) {
        weights[i] = (float)(((basis[2][i] * terms[2] + basis[3][i])
            + basis[1][i] * terms[1]) + basis[0][i] * terms[0]);
    }
}

static inline void spline_curve_vector(const float p[4][3], const float weights[4], float result[3])
{
    // These are the component orders of the original interpolator.
    result[0] = (float)((((double)p[3][0] * weights[3] + (double)p[1][0] * weights[1])
        + (double)p[2][0] * weights[2]) + (double)p[0][0] * weights[0]);
    for (unsigned i = 1; i < 3; ++i) {
        result[i] = (float)((((double)p[3][i] * weights[3] + (double)p[0][i] * weights[0])
            + (double)p[2][i] * weights[2]) + (double)p[1][i] * weights[1]);
    }
}

static inline void spline_curve_sample(const uint8_t *basis_data, const uint32_t (*points)[SPLINE_POINT_WORDS],
    const uint32_t ids[4], unsigned type, unsigned mask, float t, float out[12])
{
    float positions[4][3];
    memcpy(positions[0], points[ids[0]] + 4, sizeof(positions[0]));
    if (type == 0) {
        for (unsigned i = 1; i < 4; ++i) {
            memcpy(positions[i], points[ids[i]] + 4, sizeof(positions[i]));
        }
    } else {
        memcpy(positions[1], points[ids[0]] + 13, sizeof(positions[1]));
        memcpy(positions[2], points[ids[1]] + 10, sizeof(positions[2]));
        memcpy(positions[3], points[ids[1]] + 4, sizeof(positions[3]));
    }
    const float (*basis)[4][4] = (const void *)(basis_data + (type == 0 ? 0 : 3 * 64));
    float weights[4];
    if (mask & (1 | 8)) {
        spline_curve_weights(basis[0], t, weights);
    }
    if (mask & 1) {
        spline_curve_vector(positions, weights, out);
    }
    if (mask & 2) {
        float tangent_weights[4];
        spline_curve_weights(basis[1], t, tangent_weights);
        spline_curve_vector(positions, tangent_weights, out + 3);
    }
    if (mask & 4) {
        float normal_weights[4];
        spline_curve_weights(basis[2], t, normal_weights);
        spline_curve_vector(positions, normal_weights, out + 6);
    }
    if (mask & 8) {
        if (type == 1) {
            out[9] = out[10] = 0;
            out[11] = 1;
        } else {
            float axes[4][3];
            for (unsigned i = 0; i < 4; ++i) {
                memcpy(axes[i], points[ids[i]] + 7, sizeof(axes[i]));
            }
            out[9] = (float)((((double)axes[1][0] * weights[1] + (double)axes[2][0] * weights[2])
                + (double)axes[0][0] * weights[0]) + (double)axes[3][0] * weights[3]);
            out[10] = (float)((((double)axes[3][1] * weights[3] + (double)axes[0][1] * weights[0])
                + (double)axes[2][1] * weights[2]) + (double)axes[1][1] * weights[1]);
            out[11] = (float)((((double)axes[0][2] * weights[0] + (double)axes[2][2] * weights[2])
                + (double)axes[1][2] * weights[1]) + (double)axes[3][2] * weights[3]);
        }
    }
}

static inline float spline_curve_length(const float point[3])
{
    const double x = point[0], y = point[1], z = point[2];
    const float squared = (float)((y * y + z * z) + x * x);
    return (float)sqrt((double)squared);
}

static inline void spline_curve_cross(const float left[3], const float right[3], float out[3])
{
    out[0] = (float)((double)left[1] * right[2] - (double)left[2] * right[1]);
    out[1] = (float)((double)left[2] * right[0] - (double)left[0] * right[2]);
    out[2] = (float)((double)left[0] * right[1] - (double)left[1] * right[0]);
}

static inline void spline_curve_normalize(float axis[3], double length)
{
    for (unsigned i = 0; i < 3; ++i) {
        axis[i] = (float)((double)axis[i] / length);
    }
}

static inline void spline_curve_matrix(float sample[12], float threshold, float matrix[16], CPU *cpu)
{
    float right[3], up[3];
    spline_curve_cross(sample + 3, sample + 9, right);
    spline_curve_cross(right, sample + 3, up);
    const float right_length = spline_curve_length(right);
    const float up_length = spline_curve_length(up);
    const float forward_length = spline_curve_length(sample + 3);
    if (right_length >= threshold) spline_curve_normalize(right, right_length);
    if (up_length >= threshold) spline_curve_normalize(up, up_length);
    if (forward_length >= threshold) spline_curve_normalize(sample + 3, forward_length);
    fcompare(cpu, forward_length, threshold);
    memcpy(matrix, right, sizeof(right));
    memcpy(matrix + 4, sample + 3, sizeof(right));
    memcpy(matrix + 8, up, sizeof(up));
    memcpy(matrix + 12, sample, sizeof(up));
    matrix[3] = matrix[7] = matrix[11] = 0;
    matrix[15] = 1;
}

static inline bool spline_curve_in_segment(const SplineMatrixState *state, const uint32_t spline[4],
    uint32_t cursor[12], float matrix[16], CPU *cpu)
{
    enum { VELOCITY = 1, FRACTION = 2, LENGTH = 3, NODE_IDS = 4, END = 8, START = 9 };
    float velocity, t;
    memcpy(&velocity, cursor + VELOCITY, sizeof(velocity));
    memcpy(&t, cursor + FRACTION, sizeof(t));
    if (!isfinite(velocity) || !isfinite(t)) return false;
    uint32_t end = cursor[END], start = cursor[START];
    if ((velocity > 0 && !end) || (velocity < 0 && !start)) {
        const double movement = (double)velocity * state->delta;
        t = (float)((double)t + movement);
        if (movement < 0) end = 0;
        if (movement > 0) start = 0;
    }
    if ((t >= 1 && !end) || (t < 0 && !start)) return false;
    if (t < 0) t = 0;
    if (t > 1) t = 1;

    const uint32_t (*points)[SPLINE_POINT_WORDS] = (const void *)(uintptr_t)spline[3];
    const unsigned type = spline[0] & 0xffff;
    float sample[12];
    spline_curve_sample(state->basis, points, cursor + NODE_IDS, type, 0xb, t, sample);
    const float length = spline_curve_length(sample + 3);
    if (length < rdf64((uintptr_t)(state->constants + 0xcb8))) {
        const float safe_t = t < rdf32((uintptr_t)(state->constants + 0xcc0)) ? 0.001f : 0.999f;
        spline_curve_sample(state->basis, points, cursor + NODE_IDS, type, 2, safe_t, sample);
    }
    spline_curve_matrix(sample, rdf32((uintptr_t)(state->constants + 0x6a8)), matrix, cpu);
    memcpy(cursor + FRACTION, &t, sizeof(t));
    memcpy(cursor + LENGTH, &length, sizeof(length));
    cursor[START] = start;
    cursor[END] = end;
    return true;
}
