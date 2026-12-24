#ifndef VITA_GOG_COLLISION_LIVE_H
#define VITA_GOG_COLLISION_LIVE_H

#include "clip_geometry.h"

#include <stdio.h>

bool collision_live_install(uc_engine *uc, FILE *log, ClipImage image);
void collision_live_race_start(void);
void collision_live_present(bool driving);

#if VITA_GOG_RACE_PLAY
#include "collision_geometry.h"

enum { COLLISION_TICK_ENTRY = 0x004439f0 };
typedef enum { COLLISION_ORIGINAL, COLLISION_SHADOW, COLLISION_APPLY } CollisionTickMode;

typedef struct {
    unsigned attempts, native, original, shadow, hits, meshes, faces, skipped;
} CollisionTickCounters;

CollisionTickCounters collision_tick_counters(void);

typedef struct {
    uint32_t stack, resume, mesh;
    CollisionHit hit;
    uint16_t status;
    unsigned primitive, faces;
    bool indexed, hit_changed, pending;
} CollisionTickCall;

CollisionTickMode collision_tick_prepare(uc_engine *uc, CollisionTickCall *call, uint32_t stack, uint16_t status, bool use_native, bool use_bounds);
void collision_tick_verify(const CollisionTickCall *call, uint16_t status, bool returns_zero);
void collision_tick_apply(const CollisionTickCall *call);
void collision_tick_trace_block(uint32_t pc, uint32_t stack, uint16_t status);
void collision_tick_trace_frame(unsigned frame);
void collision_tick_bounds_summary(FILE *log);
#endif

#endif
