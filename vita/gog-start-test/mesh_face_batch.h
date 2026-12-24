#ifndef VITA_GOG_MESH_FACE_BATCH_H
#define VITA_GOG_MESH_FACE_BATCH_H

#include "clip_geometry.h"
#include <stdio.h>

bool mesh_face_batch_install(uc_engine *uc, FILE *log, ClipImage image);
void mesh_face_batch_race_start(void);
#if VITA_GOG_MESH_GROUP_WORKER
enum { MESH_GROUP_ENTRY = 0x0048f180, MESH_GROUP_RETURN = 0x0048f144 };
bool mesh_group_dispatch_enabled(void);
void mesh_group_begin(uc_engine *uc, uint32_t stack);
void mesh_group_end(void);
void mesh_group_reset_topology(void);
#if VITA_GOG_RACE_PLAY
bool mesh_group_race_requested(void);
void mesh_group_race_replay(bool active);
void mesh_group_race_begin(uc_engine *uc);
bool mesh_group_whole_scene(void);
void mesh_group_race_queue(uc_engine *uc, uint32_t mesh, uint32_t model, bool player);
void mesh_group_race_prepare(uc_engine *uc);
void mesh_group_race_use(uint32_t mesh, uint32_t model);
void mesh_group_race_end(void);
#endif
bool mesh_group_transform_calibrating(void);
bool mesh_group_prepared_transform(const float camera[12], const float model[12], const float (*source)[3],
    unsigned count, float composed[12], float (*transformed)[3], float expected[12], float (*expected_points)[3], bool verify, uint64_t reference_us);
typedef enum { MESH_TRACE_TICK, MESH_TRACE_HUD, MESH_TRACE_LIST, MESH_TRACE_PRESENT, MESH_TRACE_COUNT } MeshTracePhase;
void mesh_group_trace(MeshTracePhase phase, bool enter);
#endif
void mesh_face_batch_hangar(bool enabled);
bool mesh_face_batch_preview_check_complete(void);
#if VITA_GOG_MESH_FACE_WORKER || VITA_GOG_MESH_GROUP_WORKER
void mesh_face_batch_shutdown(void);
#endif
void mesh_face_batch_present(bool driving);
void mesh_face_batch_scene_begin(void);
#if VITA_GOG_RACE_SCENE
#include "mesh_transform.h"
bool mesh_face_batch_recompiled(uc_engine *uc, uint32_t edi, uint32_t edx, uint32_t ebp, uint16_t *status,
    bool direct, bool mapped_reads, bool projection, bool measure, const MeshTransformView *view);
#endif

#endif
