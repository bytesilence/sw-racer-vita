#include "face_pack.h"

#if VITA_GOG_RACE_PLAY
#include <arm_neon.h>
#endif

#include <math.h>
#include <string.h>

enum { FACE_ALPHA = 2, FACE_FOG = 0x200 };

static uint32_t channel(double color)
{
    // The original stores channel * 255 as float before rounding to an integer.
    const float scaled = (float)(color * 255.0);
    float bits;
    __asm__ volatile("vcvtr.s32.f32 %0, %1" : "=t"(bits) : "t"(scaled));
    uint32_t packed;
    memcpy(&packed, &bits, sizeof(packed));
    return packed;
}

#if VITA_GOG_RACE_PLAY
static bool neon_colors;
static unsigned neon_vertices;

void face_pack_set_neon(bool enabled)
{
    neon_colors = enabled;
}

// 11.29 (Punkt 44): marker face-pack-color-limit refuses colours above 64 as until 11.28 (see pack_face_vertices).
static bool color_limit;

void face_pack_set_color_limit(bool enabled)
{
    color_limit = enabled;
}

bool face_pack_neon_enabled(void)
{
    return neon_colors;
}

unsigned face_pack_neon_vertices(void)
{
    return neon_vertices;
}

static uint32_t pack_rgb_neon(float r, float g, float b)
{
    const float32x4_t rgb = {r, g, b, 0.0f};
    const float32x4_t scaled = vmulq_n_f32(vminq_f32(rgb, vdupq_n_f32(1.0f)), 255.0f);
    // The biased interval has unit spacing. The addition rounds every
    // scaled channel to nearest even before we subtract the encoded bias.
    const float32x4_t bias = vdupq_n_f32(0x1.8p23f);
    const uint32x4_t bits = vsubq_u32(vreinterpretq_u32_f32(vaddq_f32(scaled, bias)), vreinterpretq_u32_f32(bias));
    ++neon_vertices;
    return (vgetq_lane_u32(bits, 0) << 16) | (vgetq_lane_u32(bits, 1) << 8) | vgetq_lane_u32(bits, 2);
}
#endif

static double clamp_high(double value)
{
    return value > 1.0 ? 1.0 : value;
}

uint32_t pack_opaque_face_color(const float rgba[4], const float bias[4], int32_t lighting)
{
    if (lighting < 1 || lighting > 3) return UINT32_C(0xffffffff);
    uint32_t color = 255;
    for (unsigned i = 0; i < 3; ++i) {
        const double value = lighting == 3 ? (float)(rgba[i] + bias[i]) : rgba[i];
        color = (color << 8) | channel(clamp_high(value));
    }
    return color;
}

uint32_t pack_translucent_face_color(const float rgba[4], const float bias[4], int32_t lighting, double alpha)
{
    return (pack_opaque_face_color(rgba, bias, lighting) & UINT32_C(0x00ffffff))
        | (channel(clamp_high(alpha)) << 24);
}

static double reciprocal(float depth)
{
    if (depth == 0.0f) {
        return 0.0;
    }
    uint32_t bits;
    memcpy(&bits, &depth, sizeof(bits));
    bits = UINT32_C(0x7f000000) - bits;
    float estimate;
    memcpy(&estimate, &bits, sizeof(estimate));
    return (2.0 - (double)depth * estimate) * estimate;
}

static uint32_t fog_color(const FacePack *face, float depth)
{
    uint32_t fog = 0;
    if (depth <= face->fog_start) {
        fog = 255;
    } else if (depth < face->fog_end) {
        fog = channel(1.0 - ((double)depth - face->fog_start) * face->fog_scale);
    }
    return (fog << 24) | UINT32_C(0x00ffffff);
}

bool pack_face_screen_quad(const FacePack *face, const PackedVertex *previous, PackedVertex *out, uint16_t *compare)
{
    if (face->count != 4 || face->lighting != 1 || (face->flags & FACE_FOG)
        || !(face->near_plane >= 0x1p-16f && face->near_plane <= 1048576.0f)) return false;
    const float *rgba = face->rgba[0];
    for (unsigned i = 0; i < 4; ++i) {
        if (!(rgba[i] >= 0.0f && rgba[i] <= 1.0f) || face->xyz[i][2] != face->near_plane
            || memcmp(face->rgba[i], rgba, sizeof(*face->rgba))
            || !isfinite(face->uv[i][0]) || !isfinite(face->uv[i][1])) return false;
    }

    const float w = reciprocal(face->near_plane);
    const uint32_t alpha = face->flags & FACE_ALPHA ? channel(rgba[3]) : 255;
    const uint32_t color = (alpha << 24) | (channel(rgba[0]) << 16) | (channel(rgba[1]) << 8) | channel(rgba[2]);
    for (unsigned i = 0; i < 4; ++i) {
        out[i] = (PackedVertex){face->xyz[i][0], face->xyz[i][1], 0.0f, w, color, previous[i].specular,
            (float)((double)face->uv[i][0] + face->uv_bias[0]), (float)((double)face->uv[i][1] + face->uv_bias[1])};
    }
    *compare = rgba[3] < 1.0f ? 0x0100 : 0x4000;
    return true;
}

void pack_face_indices(unsigned first, unsigned count, uint16_t *triangles)
{
    unsigned current = 0, left = 1, right = count - 1;
    for (unsigned i = 0; i < count - 2; ++i) {
        *triangles++ = first + current;
        *triangles++ = first + left;
        *triangles++ = first + right;
        current = (i & 1) ? right-- : left++;
    }
}

#if VITA_GOG_RACE_PLAY
static bool scalar_only, regular_failed;
static unsigned regular_faces, exact_faces, regular_checked;

void face_pack_set_scalar(bool enabled)
{
    scalar_only = enabled;
}

void face_pack_vertices_report(FILE *log)
{
    fprintf(log, "face_pack_vertices=%s regular=%u exact=%u checked=%u\n", scalar_only ? "scalar" : regular_failed ? "failed" : "regular",
        regular_faces, exact_faces, regular_checked);
}

static inline uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// 11.69: the same vertices for a face as the race draws them: depths between 2^-16 and 2^20, colours from 0 up, everything finite. The
// scalar way below asks 15 questions per vertex, each one a vcmpe and a wait for its flags; here most of them are one question to the
// largest value of the face, and the four channels go through together. False: an unusual face, the scalar way decides.
static bool pack_regular_face(const FacePack *face, const PackedVertex *previous, PackedVertex *out, uint16_t *x87_compare)
{
    enum { NEAREST = 0x37800000, FARTHEST = 0x49800000, INFINITE = 0x7f800000, ONE = 0x3f800000, NORMAL = 0x00800000 };
    const bool fog = (face->flags & FACE_FOG) != 0;
    const bool colored = face->lighting >= 1 && face->lighting <= 3, biased = face->lighting == 3;
    const unsigned count = face->count;
    const uint32_t near = float_bits(face->near_plane), fog_start = float_bits(face->fog_start), fog_end = float_bits(face->fog_end);
    if (count == 0 || count > FACE_PACK_VERTEX_LIMIT || color_limit || near - NORMAL >= INFINITE - NORMAL) return false;
    if (fog && (fog_start >= INFINITE || fog_end >= INFINITE || !(fabsf(face->fog_scale) <= 16.0f))) return false;
    if (((float_bits(face->uv_bias[0]) & INFINITE) == INFINITE) || (float_bits(face->uv_bias[1]) & INFINITE) == INFINITE) return false;
    float32x4_t bias = vdupq_n_f32(0);
    if (biased) {
        // The alpha channel only takes a bias other than 1.0, and the sum stays in double precision; the race has 0 here.
        const uint32_t alpha = float_bits(face->color_bias[3]);
        if (alpha != 0 && alpha != ONE) return false;
        bias = vsetq_lane_f32(0.0f, vld1q_f32(face->color_bias), 3);
    }
    const float32x4_t one = vdupq_n_f32(1.0f);
    const float32x4_t plain = vsetq_lane_f32(face->rgba[0][3], one, 3);
    const float32x4_t whole = vdupq_n_f32(0x1.8p23f);  // rounds to the nearest whole number, which then is the low byte
    const float32x2_t uv_bias = vld1_f32(face->uv_bias);
    static const uint8_t argb_order[8] = {4, 2, 0, 6, 4, 2, 0, 6};  // low bytes of blue, green, red, alpha
    const uint8x8_t order = vld1_u8(argb_order);
    const uint32x2_t opaque = vdup_n_u32(face->flags & FACE_ALPHA ? 0 : UINT32_C(0xff000000));
    uint32x4_t largest = vdupq_n_u32(0);
    uint32x2_t largest_uv = vdup_n_u32(0);
    uint32_t depth_wrong = 0, known_depth = 0;
    float known_z = 0, known_w = 0;
    for (unsigned i = 0; i < count; ++i) {
        const float *const xyz = face->xyz[i];
        const uint32_t depth = float_bits(xyz[2]);
        depth_wrong |= depth - NEAREST > FARTHEST - NEAREST;
        if (depth != known_depth) {
            const double w = reciprocal(xyz[2]);
            known_z = depth == near ? 0.0f : (float)(1.0 - w * face->near_plane);
            known_w = (float)w;
            known_depth = depth;
        }
        float32x4_t color = plain;
        if (colored) color = vld1q_f32(face->rgba[i]);
        if (biased) color = vaddq_f32(color, bias);
        largest = vmaxq_u32(largest, vreinterpretq_u32_f32(color));
        const float32x4_t scaled = vaddq_f32(vmulq_n_f32(vminq_f32(color, one), 255.0f), whole);
        const uint8x8_t channels = vtbl1_u8(vreinterpret_u8_u16(vmovn_u32(vreinterpretq_u32_f32(scaled))), order);
        const float32x2_t uv = vld1_f32(face->uv[i]);
        largest_uv = vmax_u32(largest_uv, vshl_n_u32(vreinterpret_u32_f32(uv), 1));
        uint32_t specular = previous[i].specular;
        if (fog) {
            const uint32_t amount = depth <= fog_start ? 255 : depth < fog_end
                ? channel(1.0 - ((double)xyz[2] - face->fog_start) * face->fog_scale) : 0;
            specular = amount << 24 | UINT32_C(0x00ffffff);
        }
        vst1_f32(&out[i].x, vld1_f32(xyz));
        out[i].z = known_z;
        out[i].rhw = known_w;
        vst1_lane_u32(&out[i].diffuse, vorr_u32(vreinterpret_u32_u8(channels), opaque), 0);
        out[i].specular = specular;
        vst1_f32(&out[i].u, vadd_f32(uv, uv_bias));
    }
    // As unsigned numbers, negative values are above infinity, and no number is above both.
    const uint32x2_t colors = vmax_u32(vget_low_u32(largest), vget_high_u32(largest));
    const uint64_t limits = vget_lane_u64(vreinterpret_u64_u32(vpmax_u32(colors, largest_uv)), 0);
    if (depth_wrong || (uint32_t)limits > INFINITE || (uint32_t)(limits >> 32) >= UINT32_C(0xff000000)) return false;
    const uint32_t alpha = float_bits(face->rgba[colored ? count - 1 : 0][3]) & 0x7fffffff;
    *x87_compare = alpha < ONE ? 0x0100 : alpha == ONE ? 0x4000 : 0;
    return true;
}
#endif

static bool pack_exact_face(const FacePack *face, const PackedVertex *previous, PackedVertex *out, uint16_t *x87_compare)
{
    const bool fog = (face->flags & FACE_FOG) != 0;
    const bool transparent = (face->flags & FACE_ALPHA) != 0;
    const bool vertex_colors = face->lighting >= 1 && face->lighting <= 3;
    const bool color_bias = face->lighting == 3;
    if (face->count == 0 || face->count > FACE_PACK_VERTEX_LIMIT
        || !isfinite(face->near_plane)
        || (fog && (!isfinite(face->fog_start) || !isfinite(face->fog_end)
            || !isfinite(face->fog_scale) || fabsf(face->fog_scale) > 16.0f))) {
        return false;
    }

    double alpha = 1.0;
    // The corners of a sprite or letter share colour and depth. The same bits give the same result (09.81).
    const float *known_color = NULL;
    uint32_t known_diffuse = 0, known_depth = 0;
    float known_z = 0, known_w = 0;
    bool depth_known = false;
    for (unsigned i = 0; i < face->count; ++i) {
        const float *xyz = face->xyz[i];
        const float *uv = face->uv[i];
        const float *rgba = face->rgba[i];
        if (!(xyz[2] >= 0.0f && xyz[2] <= 1048576.0f) || (xyz[2] != 0.0f && xyz[2] < 0x1p-16f)) {
            return false;
        }
        uint32_t depth_bits;
        memcpy(&depth_bits, &xyz[2], sizeof(depth_bits));
        if (depth_known && depth_bits == known_depth && known_color && !memcmp(rgba, known_color, sizeof(*face->rgba))
            && isfinite(uv[0]) && isfinite(uv[1])) {
            out[i] = (PackedVertex){xyz[0], xyz[1], known_z, known_w, known_diffuse, fog ? fog_color(face, xyz[2]) : previous[i].specular,
                (float)((double)uv[0] + face->uv_bias[0]), (float)((double)uv[1] + face->uv_bias[1])};
            continue;
        }
        const double r = vertex_colors ? (color_bias ? (float)(rgba[0] + face->color_bias[0]) : rgba[0]) : 1.0;
        const double g = vertex_colors ? (color_bias ? (float)(rgba[1] + face->color_bias[1]) : rgba[1]) : 1.0;
        const double b = vertex_colors ? (color_bias ? (float)(rgba[2] + face->color_bias[2]) : rgba[2]) : 1.0;
        alpha = vertex_colors ? rgba[3] : face->rgba[0][3];
        if (color_bias && face->color_bias[3] != 1.0f) {
            alpha += face->color_bias[3];
        }
        // 11.29 (Punkt 44): the original clamps r, g, b and alpha above 1.0 to 1.0 before * 255 (0x48e1ea-0x48e23e), so any larger value
        // (also +inf) packs to 255 as clamp_high does. Only negative values below -64 and NaN still go to the original. The vehicle
        // selection has a lighting mode 1 face with colour 255 in every picture: until 11.28 its whole face list of ≈ 1000 faces ran
        // emulated (hangar_pack_batches x86=1, bridge at 0x48e027, 8 ms per picture).
#if VITA_GOG_RACE_PLAY
        const double high = color_limit ? 64.0 : INFINITY;
#else
        const double high = INFINITY;
#endif
        if (!(r >= -64.0 && r <= high && g >= -64.0 && g <= high && b >= -64.0 && b <= high && alpha >= -64.0 && alpha <= high)
            || !isfinite(uv[0]) || !isfinite(uv[1])) {
            return false;
        }

        const double w = reciprocal(xyz[2]);
        const uint32_t a = transparent ? channel(clamp_high(alpha)) : 255;
        const uint32_t rgb =
#if VITA_GOG_RACE_PLAY
            neon_colors && vertex_colors ? pack_rgb_neon((float)r, (float)g, (float)b) :
#endif
            (channel(clamp_high(r)) << 16) | (channel(clamp_high(g)) << 8) | channel(clamp_high(b));
        const uint32_t diffuse = (a << 24) | rgb;
        out[i] = (PackedVertex){xyz[0], xyz[1], xyz[2] == face->near_plane ? 0.0f : (float)(1.0 - w * face->near_plane),
            (float)w, diffuse, fog ? fog_color(face, xyz[2]) : previous[i].specular,
            (float)((double)uv[0] + face->uv_bias[0]), (float)((double)uv[1] + face->uv_bias[1])};
        known_color = rgba;
        known_diffuse = diffuse;
        known_depth = depth_bits;
        depth_known = true;
        known_z = out[i].z;
        known_w = out[i].rhw;
    }
    *x87_compare = alpha < 1.0 ? 0x0100 : alpha == 1.0 ? 0x4000 : 0;
    return true;
}

// The first REGULAR_CHECKS regular faces go both ways. Marker face-pack-scalar: every face the scalar way, as until 11.68.
bool pack_face_vertices(const FacePack *face, const PackedVertex *previous, PackedVertex *out, uint16_t *x87_compare)
{
#if VITA_GOG_RACE_PLAY
    enum { REGULAR_CHECKS = 4096 };
    if (!scalar_only && !regular_failed) {
        if (__builtin_expect(regular_checked >= REGULAR_CHECKS, true)) {
            if (pack_regular_face(face, previous, out, x87_compare)) {
                ++regular_faces;
                return true;
            }
        } else {
            PackedVertex regular[FACE_PACK_VERTEX_LIMIT];
            uint16_t compare;
            if (pack_regular_face(face, previous, regular, &compare)) {
                ++regular_checked;
                const bool packed = pack_exact_face(face, previous, out, x87_compare);
                regular_failed = !packed || compare != *x87_compare || memcmp(regular, out, face->count * sizeof(*out));
                return packed;
            }
        }
        ++exact_faces;
    }
#endif
    return pack_exact_face(face, previous, out, x87_compare);
}
