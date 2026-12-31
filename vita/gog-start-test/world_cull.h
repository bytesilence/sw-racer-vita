#ifndef VITA_GOG_WORLD_CULL_H
#define VITA_GOG_WORLD_CULL_H

#include "clip_geometry.h"

#include <stdio.h>

bool world_cull_install(uc_engine *uc, FILE *log, ClipImage mapped_image);
void world_cull_race_start(void);
void world_cull_report(void);
void world_cull_present(bool driving);
void world_cull_view_begin(unsigned load, const char *name, float nominal, float factor, float near, uint32_t camera_hash);
void world_cull_view_end(void);
bool world_cull_view_active(void);
float world_cull_view_limit(void);
void world_cull_trace_next_scene(void);
// Diagnostic (flicker watch): log every scene's view line and, with depth, every
// depth decision and drawn mesh; frame is the race frame of the following scenes.
void world_cull_watch(bool every_scene, bool depth, unsigned frame);
void world_cull_trace_node(uint32_t node, uint32_t type, uint32_t flags, uint32_t bounds, bool entry, unsigned depth);
void world_cull_trace_event(const char *kind, uint32_t a, uint32_t b, uint32_t c);
// 09.48 diagnostic (marker scene-diff): float values of a traced scene (group bounds, camera matrix).
void world_cull_trace_floats(const char *kind, uint32_t id, const float *values, unsigned count);
bool world_cull_tracing(void);
typedef struct {
    float coefficients[3][4], translation[4];
} WorldCullFrustum;

bool world_cull_snapshot(uc_engine *uc, WorldCullFrustum *frustum);
unsigned world_cull_group_visibility(const WorldCullFrustum *frustum, const float box[2][3], bool group);
bool world_cull_box_beyond(const WorldCullFrustum *frustum, const float box[2][3], float limit);
bool world_cull_group_beyond_far(const WorldCullFrustum *frustum, const float box[2][3]);
bool world_cull_group_crosses_far(const WorldCullFrustum *frustum, const float box[2][3]);
bool world_cull_mesh_reject(uc_engine *uc, uint32_t raw_mesh, uint32_t converted);
bool world_cull_mesh_crossing(uint32_t mesh);
bool world_cull_verification_pending(void);
bool world_cull_mesh_visibility(uc_engine *uc, uint32_t raw_mesh, bool *visible);
bool world_cull_mesh_clip_begin(uc_engine *uc, uint32_t mesh);
void world_cull_mesh_clip_end(uc_engine *uc);
#if VITA_GOG_RACE_SCENE
bool world_cull_recompiled(uc_engine *uc, const uint32_t args[3], uint32_t *eax, uint16_t *status);
// 11.61: the same for callers that have box and matrix at hand (scene_walk.c). The matrix is checked once, world_cull_frustum_valid.
bool world_cull_walk(uint32_t address, const float box[2][3], const WorldCullFrustum *frustum, bool group, unsigned *visibility);
bool world_cull_frustum_valid(const WorldCullFrustum *frustum);
typedef struct {
    uint32_t eax;
    uint16_t status;
    unsigned site;
} WorldCullPreview;
typedef enum { CULL_PREVIEW_REFERENCE, CULL_PREVIEW_VERIFY, CULL_PREVIEW_NATIVE } WorldCullPreviewMode;
WorldCullPreviewMode world_cull_preview(uc_engine *uc, const uint32_t args[3], uint32_t eax,
    uint16_t status, WorldCullPreview *trial);
void world_cull_preview_verify(const WorldCullPreview *trial, uint32_t eax, uint16_t status, bool complete);
void world_cull_preview_report(FILE *log);
#endif

#endif
