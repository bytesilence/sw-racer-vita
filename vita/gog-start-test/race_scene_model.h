#ifndef RACE_SCENE_MODEL_H
#define RACE_SCENE_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void *RaceSceneResolve(uint32_t address, size_t size);

enum { RACE_SCENE_SCALAR_BINDINGS = 1024 };
typedef struct {
    uint32_t guest, bytes;
    uint8_t *host;
} RaceSceneScalarBinding;

static inline unsigned race_scene_scalar_slot(uint32_t address)
{
    return ((address >> 6) ^ (address >> 15)) & (RACE_SCENE_SCALAR_BINDINGS - 1);
}

static inline void *race_scene_scalar_bound(const RaceSceneScalarBinding *binding, uint32_t address, size_t bytes)
{
    const uint32_t offset = address - binding->guest;
    return offset < binding->bytes && bytes <= binding->bytes - offset ? binding->host + offset : NULL;
}

extern RaceSceneScalarBinding race_scene_scalar_bindings[RACE_SCENE_SCALAR_BINDINGS];
void *race_scene_owned_scalar(uint32_t address, size_t bytes);

typedef struct {
    unsigned nodes, edges, builds, groups, meshes, converted, raw, faces;
    uint32_t rejected_address;
    unsigned input_bytes, compared_bytes, published_bytes, rejected_kind;
    unsigned lighting_bytes, lighting_refreshes;
    uint32_t rejected_detail;
} RaceSceneModelStats;

bool race_scene_model_preload(uint32_t root, unsigned generation, RaceSceneResolve *resolve);
bool race_scene_model_begin(uint32_t root, unsigned generation, RaceSceneResolve *resolve);
bool race_scene_model_capture_lighting(uint32_t address, size_t bytes, bool *captured);
void race_scene_model_reference_drawn(void);
bool race_scene_model_active(void);
void *race_scene_model_at(uint32_t address, size_t size, RaceSceneScalarBinding *binding);
void race_scene_model_finish(bool publish);
RaceSceneModelStats race_scene_model_stats(void);
void race_scene_model_close(void);

#endif
