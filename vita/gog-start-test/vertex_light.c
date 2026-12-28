#include "vertex_light.h"

#include <arm_neon.h>
#include <math.h>
#include <string.h>

static const float byte_scale = 0x1.010102p-8f;  // 0x4ac730, 1/255

float vertex_tint(uint8_t value) { return (float)((double)value * byte_scale); }

static inline float channel(uint8_t value, float tint) { return (float)((double)value * tint * byte_scale); }

static inline void store(float32x4_t color, float *out, float *light)
{
    vst1q_f32(out, color);
    vst1q_f32(light, color);
}

void vertex_colors(const uint8_t *vertices, uint32_t count, const float tint[4], bool flat, bool alpha, float (*out)[4], float (*light)[4])
{
    const bool white = tint[0] == 1.0f && tint[1] == 1.0f && tint[2] == 1.0f && tint[3] == 1.0f;
    if (flat && !alpha) {
        const float32x4_t same = vld1q_f32(tint);
        for (uint32_t i = 0; i < count; ++i) store(same, out[i], light[i]);
        return;
    }
    const uint8_t *color = vertices + SWR_VERTEX_COLOR;
    if (!flat && white) {
        // Nearly every mesh. A byte times 1 times the scale has at most 32 bits, so the single product rounds like the double one.
        const float32x4_t scale = vdupq_n_f32(byte_scale);
        for (uint32_t i = 0; i < count; ++i, color += SWR_VERTEX_BYTES) {
            uint32_t rgba;
            memcpy(&rgba, color, sizeof(rgba));
            const uint16x8_t wide = vmovl_u8(vcreate_u8(rgba));
            store(vmulq_f32(vcvtq_f32_u32(vmovl_u16(vget_low_u16(wide))), scale), out[i], light[i]);
        }
    } else {
        for (uint32_t i = 0; i < count; ++i, color += SWR_VERTEX_BYTES) {
            float mixed[4];
            for (unsigned k = 0; k < 4; ++k) mixed[k] = flat && k < 3 ? tint[k] : channel(color[k], tint[k]);
            store(vld1q_f32(mixed), out[i], light[i]);
        }
    }
}

static inline double dot(const float *a, const float *b) { return (double)a[0] * b[0] + (double)a[1] * b[1] + (double)a[2] * b[2]; }

// rdVector_Normalize3Acc (0x492440): another order of the squares than the distance before it, and a length of its own.
static inline void normalize(float v[3])
{
    const float square = (float)((double)v[1] * v[1] + (double)v[2] * v[2] + (double)v[0] * v[0]);
    const float length = (float)sqrt((double)square);
    if (!(length < 0.0f || length > 0.0f)) return;  // 0, or not a number: the x87 comparison says equal for both
    const double inverse = 1.0 / (double)length;
    for (unsigned k = 0; k < 3; ++k) v[k] = (float)(inverse * v[k]);
}

void vertex_light(const VertexLight *in, float (*out)[4])
{
    enum { TYPE = 1, COLOR = 6, RANGE = 10 };
    uint32_t types[VERTEX_LIGHTS_MOST];
    float colors[VERTEX_LIGHTS_MOST][3], ranges[VERTEX_LIGHTS_MOST];
    for (uint32_t i = 0; i < in->light_count; ++i) {
        types[i] = in->lights[i][TYPE];
        memcpy(colors[i], in->lights[i] + COLOR, sizeof(colors[i]));
        memcpy(&ranges[i], in->lights[i] + RANGE, sizeof(ranges[i]));
    }
    for (uint32_t i = 0; i < in->count; ++i) {
        const float *const normal = in->normals[i], *const base = in->colors[i];
        float sum[4] = {in->ambient[0], in->ambient[1], in->ambient[2], 1.0f};
        for (uint32_t light = in->light_count; light-- > 0;) {
            const float *const vector = in->vectors[light], *const color = colors[light];
            if (types[light] == 0) {
                const double facing = dot(normal, vector);
                if (facing > 0.0) {
                    const float part = (float)facing;
                    for (unsigned k = 0; k < 3; ++k) sum[k] = (float)((double)color[k] * part + sum[k]);
                }
            } else if (types[light] == 1) {
                float way[3];
                for (unsigned k = 0; k < 3; ++k) way[k] = (float)((double)vector[k] - in->points[i][k]);
                const float square = (float)dot(way, way), distance = (float)sqrt((double)square);
                if (!(distance >= ranges[light])) {
                    normalize(way);
                    const double facing = dot(normal, way);
                    if (facing > 0.0) {
                        const double loss = (double)distance * in->falloff;
                        for (unsigned k = 0; k < 3; ++k) sum[k] = (float)(((double)color[k] - loss) * facing + sum[k]);
                    }
                }
            }
            // As the original: once per light, not once per vertex. The product of two floats is exact in double: one rounding.
            for (unsigned k = 0; k < 4; ++k) sum[k] = base[k] * sum[k];
        }
        memcpy(out[i], sum, sizeof(sum));
    }
}
