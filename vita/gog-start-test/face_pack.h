#ifndef VITA_GOG_FACE_PACK_H
#define VITA_GOG_FACE_PACK_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

uint32_t pack_opaque_face_color(const float rgba[4], const float bias[4], int32_t lighting);
uint32_t pack_translucent_face_color(const float rgba[4], const float bias[4], int32_t lighting, double alpha);
#if VITA_GOG_RACE_PLAY
void face_pack_set_neon(bool enabled);
void face_pack_set_color_limit(bool enabled);
void face_pack_set_scalar(bool enabled);
void face_pack_vertices_report(FILE *log);
unsigned face_pack_neon_vertices(void);
bool face_pack_neon_enabled(void);
#endif

enum { FACE_PACK_VERTEX_LIMIT = 24 };
void pack_face_indices(unsigned first, unsigned count, uint16_t *triangles);

typedef struct {
    float x, y, z, rhw;
    uint32_t diffuse, specular;
    float u, v;
} PackedVertex;

typedef struct {
    const float (*xyz)[3];
    const float (*uv)[2];
    const float (*rgba)[4];
    unsigned count;
    uint32_t flags;
    int32_t lighting;
    float near_plane, fog_start, fog_end, fog_scale;
    float color_bias[4], uv_bias[2];
} FacePack;

bool pack_face_screen_quad(const FacePack *face, const PackedVertex *previous, PackedVertex *out, uint16_t *compare);
bool pack_face_vertices(const FacePack *face, const PackedVertex *previous, PackedVertex *out,
    uint16_t *x87_compare);

#endif
