#pragma once

#include "clip_geometry.h"
#include <stdio.h>

bool spline_matrix_install(uc_engine *uc, FILE *log, ClipImage image);
void spline_matrix_present(bool driving, bool detailed);

#if VITA_GOG_RACE_PLAY
enum { SPLINE_CURSOR_WORDS = 0x30 / 4, SPLINE_MATRIX_WORDS = 16, SPLINE_PATHS = 2 };
typedef struct {
    uint32_t stack, params[3], cursor[SPLINE_CURSOR_WORDS], matrix[SPLINE_MATRIX_WORDS];
    uint32_t eax, ecx, edx, flags;
    uint16_t status;
    unsigned path;
    unsigned variant;
    bool used_segment;
} SplineMatrixCall;

bool spline_matrix_recompiled(uc_engine *uc, SplineMatrixCall *call);
void spline_map_xy(const uint8_t *basis, const uint32_t (*nodes)[21], unsigned first, unsigned next,
    float fraction, float xy[2]);
#endif
