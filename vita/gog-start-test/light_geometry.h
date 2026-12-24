#ifndef VITA_GOG_LIGHT_GEOMETRY_H
#define VITA_GOG_LIGHT_GEOMETRY_H

#include "clip_geometry.h"

enum { LIGHT_ENTRY = 0x00490550, LIGHT_RETURN = 0x0049074d, CAMERA_REF = 0x00df7f2c,
    CAMERA_AMBIENT = 0x5c, MAX_LIGHTS = 16, MAX_POINTS = 512 };

typedef struct {
    uint32_t reference, lights, vectors, light_count, normals, xyz, base_color, out, count, falloff;
} LightCall;

typedef struct {
    uint32_t count, light_count, falloff, owner;
    uint32_t camera_address, light_addresses[MAX_LIGHTS];
    float camera[(CAMERA_AMBIENT + 12) / sizeof(float)];
    uint32_t light[MAX_LIGHTS][11];
    float vectors[MAX_LIGHTS][3];
    float normals[MAX_POINTS][3], xyz[MAX_POINTS][3], base_color[MAX_POINTS][4];
    float original[MAX_POINTS][4], native[MAX_POINTS][4];
} LightMesh;

bool light_read_mesh(uc_engine *uc, const ClipImage *image, const LightCall *call, LightMesh *mesh);
uint16_t light_render_mesh(LightMesh *mesh, uint16_t initial_x87);

#endif
