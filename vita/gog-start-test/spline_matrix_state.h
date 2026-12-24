#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

#include "clip_geometry.h"

enum { SPLINE_POINT_WORDS = 84 / 4 };

typedef struct {
    const uint8_t *constants, *basis;
    uc_engine *uc;
    const ClipImage *image;
    uint32_t points, count, point_ids[4];
    uint32_t (*nodes)[SPLINE_POINT_WORDS];
    const void *mapped_points;
    unsigned node_count, transitions;
    double delta;
    bool allow_transitions, rejected, mapped_reads, curve_math, direct_orientation;
} SplineMatrixState;

bool spline_matrix_points(SplineMatrixState *state, uint32_t *cursor);
uint16_t spline_matrix_point_word(SplineMatrixState *state, uint32_t address, unsigned length);
