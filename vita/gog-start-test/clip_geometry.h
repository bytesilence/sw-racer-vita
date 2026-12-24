#ifndef VITA_GOG_CLIP_GEOMETRY_H
#define VITA_GOG_CLIP_GEOMETRY_H

#include <stdbool.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

enum { CLIP_INPUT_LIMIT = 16, CLIP_OUTPUT_LIMIT = 2 * CLIP_INPUT_LIMIT };

typedef struct {
    uint32_t count, xyz_indices, uv_indices, xyz, uv, light;
} ClipStreams;

typedef struct {
    float plane[2];
    float xyz[CLIP_INPUT_LIMIT][3], uv[CLIP_INPUT_LIMIT][2], light[CLIP_INPUT_LIMIT][4];
    uint32_t count;
} ClipGeometry;

typedef struct {
    uint32_t far_enabled;
    float near_y, far_y, unused[5], min_z, reserved, max_x, max_z, min_x;
} ClipFrustum;

typedef struct {
    float xyz[CLIP_OUTPUT_LIMIT][3], uv[CLIP_OUTPUT_LIMIT][2], light[CLIP_OUTPUT_LIMIT][4];
    uint32_t count, status;
} ClipResult;

typedef struct {
    uint8_t *bytes;
    uint32_t base, size;
} ClipImage;

typedef struct {
    uint64_t start, end;
} ClipRange;

void *clip_image_pointer(const ClipImage *image, uint32_t address, size_t size);
bool clip_read_guest(uc_engine *uc, const ClipImage *image, uint32_t address, void *out, size_t size);
bool clip_read_positions(uc_engine *uc, const ClipImage *image, const ClipStreams *input,
    ClipGeometry *geometry, uint32_t indices[CLIP_INPUT_LIMIT], ClipRange *source);
bool clip_read_attributes(uc_engine *uc, const ClipImage *image, const ClipStreams *input,
    ClipGeometry *geometry, const uint32_t indices[CLIP_INPUT_LIMIT], ClipRange sources[2]);
bool clip_read_geometry(uc_engine *uc, const ClipImage *image, const ClipStreams *input,
    ClipGeometry *geometry, ClipRange source[3]);
bool clip_frustum_keeps_face(const ClipGeometry *geometry, const ClipFrustum *frustum, uint16_t *status);
uint16_t clip_lift(const ClipGeometry *input, ClipResult *output);

#endif
