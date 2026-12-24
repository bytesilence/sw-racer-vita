#ifndef VITA_GOG_WORLD_ROOT_CLIP_H
#define VITA_GOG_WORLD_ROOT_CLIP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float rows[4][4];
} WorldRootClipFrustum;

typedef struct {
    float model[4][4];
    uint32_t model_address;
    uint32_t frustum_address;
    uint32_t ring_index;
} WorldRootClipRing;

// Compute 0x44bc20's frustum for the identity installed by 0x44bb40.
// Both the original x87 path and the caller must use round-to-nearest.
// This can be used to prepare a scene plan without changing guest state.
bool world_root_clip_predict(const float camera[4][4], const float origin[3],
    bool shift_origin, WorldRootClipFrustum *frustum);

// Validate the real depth-zero matrix and prepare the two 0x44bbe0 ring entries.
// The caller publishes this result and the predicted frustum together only
// after its complete branch is eligible and its renderer resources are ready.
bool world_root_clip_ring(const float stack[4][3], uint32_t previous_index, WorldRootClipRing *ring);

#endif
