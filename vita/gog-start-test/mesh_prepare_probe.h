#ifndef VITA_GOG_MESH_PREPARE_PROBE_H
#define VITA_GOG_MESH_PREPARE_PROBE_H

#include "clip_geometry.h"

#include <stdio.h>

void mesh_prepare_probe_begin(uc_engine *uc, const ClipImage *image, uint32_t stack_base,
    uint32_t mesh_address, const float camera[12], const float (*points)[3], unsigned count, const ClipFrustum *frustum, float focal,
    const float center[2], float opacity);
void mesh_prepare_probe_face(const ClipGeometry *input, const uint32_t *indices, bool near_depth,
    const float (*xyz)[3], const float (*uv)[2], const float (*light)[4], unsigned count);
void mesh_prepare_probe_end(bool used);
void mesh_prepare_probe_present(bool driving);
void mesh_prepare_probe_run(FILE *report);

#endif
