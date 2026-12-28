#ifndef VERTEX_LIGHT_H
#define VERTEX_LIGHT_H

#include <stdbool.h>
#include <stdint.h>

// 11.46: vertex colours and vertex light of the meshes a picture prepares (CPU2 in a race, the game thread in menus), in C. Same
// operations and roundings as the x87 code: sums in double, every store a float. Bench: tools/auswertung/eckpunkte-pruefstand.sh.
enum { VERTEX_LIGHT_MOST = 512, VERTEX_LIGHTS_MOST = 16, SWR_VERTEX_BYTES = 16, SWR_VERTEX_COLOR = 12 };

// rdModel3Mesh_ApplySwrModelColors (0x432b80). flat: the tint for every vertex; alpha: only the alpha comes from the vertex.
// vertices: the model's own, 16 bytes each with the colour at 12; not read if flat without alpha. out and light get the same.
void vertex_colors(const uint8_t *vertices, uint32_t count, const float tint[4], bool flat, bool alpha, float (*out)[4], float (*light)[4]);
float vertex_tint(uint8_t value);  // a byte of the material's tint

typedef struct {
    uint32_t count, light_count;
    float ambient[3], falloff;
    const uint32_t *lights[VERTEX_LIGHTS_MOST];  // rdLight: type at 1, colour at 6 to 8, range at 10
    const float (*vectors)[3];                   // per light: direction (type 0) or position (type 1), in the space of the mesh
    const float (*normals)[3], (*points)[3], (*colors)[4];
} VertexLight;

void vertex_light(const VertexLight *in, float (*out)[4]);  // rdLight_CalcVertexIntensities (0x490550)

#endif
