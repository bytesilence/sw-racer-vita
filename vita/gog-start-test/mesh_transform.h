#ifndef VITA_GOG_MESH_TRANSFORM_H
#define VITA_GOG_MESH_TRANSFORM_H

#include "clip_geometry.h"

#include <stdio.h>

bool mesh_transform_install(uc_engine *uc, FILE *log, ClipImage image);
void mesh_transform_race_start(void);
void mesh_transform_hangar(bool active);
bool mesh_transform_preview_check_complete(void);
void mesh_transform_present(bool driving);
void mesh_transform_points(float matrix[12], const float (*points)[3], float (*result)[3], unsigned count);
#if VITA_GOG_RACE_PLAY
void mesh_transform_matrix_private(float result[12], const float camera[12], const float model[12]);
void mesh_transform_native_kernel(float matrix[12], const float camera[12], const float model[12],
    const float (*points)[3], float (*result)[3], unsigned count);
#endif
void mesh_transform_matrix(float result[12], const float camera[12], const float model[12]);
#if VITA_GOG_RACE_SCENE
typedef struct {
    uint32_t call, stack, frame, source, points, resume;
    uint32_t result, source_end, output_end;
    uint16_t status;
    bool native_affine, native_wide_affine;
} MeshTransformCall;

typedef struct {
    const float (*camera_points)[3];
    uint32_t source, count;
} MeshTransformView;

bool mesh_transform_recompiled(uc_engine *uc, MeshTransformCall *call, MeshTransformView *view);
#endif
#if VITA_GOG_WORLD_PROFILE
void mesh_transform_replay(void);
#endif

#endif
