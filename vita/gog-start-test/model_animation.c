#include "model_animation.h"

#include <math.h>
#include <string.h>

// Everything as the original computes it: sums and products in double precision (the game's x87 setting), rounded to single where it
// stores a value, additions in its order. One product, quotient or sum of two single values has the same result in single precision.

enum {
    TYPE = 0xf, LOOP = 0x10, LOOP_FADES = 0x40, TO_LOOP = 0x2000000, TO_STOP = 0x4000000, RESET = 0x1000000, ENABLED = 0x10000000,
    FADING = 0x20000000, MOVED_ON = 0x40000000,
};
#define DISABLED UINT32_C(0x80000000)
enum { FLIPBOOK = 2, TURN = 8, MOVE = 9, SCALE = 10, SCROLL_U = 11, SCROLL_V = 12 };

typedef struct {
    uint32_t before[0xdc / 4];
    float loop_fade, fade, faded;  // seconds of a transition at the loop, of this one, and its share so far
    uint32_t from_key;
    int32_t from_time;
    float start, end, length, whole;
    uint32_t flags;
    int32_t keys;
    uint32_t between[2];
    float speed, time;
    int32_t key;
    uint32_t times, values, target;
} Animation;
_Static_assert(sizeof(Animation) == MODEL_ANIMATION_BYTES && offsetof(Animation, flags) == 0x100 && offsetof(Animation, time) == 0x114,
    "swrModel_Animation");

typedef struct {
    uint32_t flags3;  // at +0xc of the node; the low two bits: its placement has changed
    uint32_t between[3];
    float place[4][3];
} Node;
_Static_assert(sizeof(Node) == MODEL_ANIMATION_PLACE && offsetof(Node, place) == 0x10, "swrModel_NodeTransformed from +0xc");

typedef struct {
    uint32_t material;
    int16_t offset[2];
    uint32_t texture;
} Material;

typedef struct {
    Animation *animation;
    const float *times;
    const void *values;
    void *target;  // Node or Material
} Job;

ModelAnimationCounts model_animation_counts;
static Job jobs[MODEL_ANIMATIONS];
static unsigned job_count;
static double step;
static float speed;

// The nearest single values of sin(x) and cos(x) for x = degrees * pi / 180, as from the library's double functions: a shorter
// calculation, and the library where the result lies so close to the middle of two single values that its error could decide.
static inline bool rounds(double value, float *out)
{
    const double margin = value * 0x1p-42;
    *out = (float)(value + margin);
    return *out == (float)(value - margin);
}

static void sine(float degrees, float *sin_out, float *cos_out)
{
    const double x = (double)degrees * 0x1.921fb54442d18p+1 * 0x1.6c16c16c16c17p-8;
    const double turns = x * 0x1.45f306dc9c883p-1;  // quarter turns
    if (fabs(turns) < 0x1p+20) {
        const int quarter = (int)(turns < 0.0 ? turns - 0.5 : turns + 0.5);
        const double r = quarter ? (x - quarter * 0x1.921fb544p+0) - quarter * 0x1.0b4611a626331p-34 : x;
        if (!quarter ? r != 0.0 : fabs(r) > 0x1p-20) {
            const double z = r * r;
            const double s = r + r * z * (-0x1.5555555555549p-3 + z * (0x1.111111110f8a6p-7 + z * (-0x1.a01a019c161d5p-13
                + z * (0x1.71de357b1fe7dp-19 + z * (-0x1.ae5e68a2b9cebp-26 + z * 0x1.5d93a5acfd57cp-33)))));
            const double c = 1.0 - (0.5 * z - z * z * (0x1.555555555554cp-5 + z * (-0x1.6c16c16c15177p-10 + z * (0x1.a01a019cb159p-16
                + z * (-0x1.27e4f809c52adp-22 + z * (0x1.1ee9ebdb4b1c4p-29 + z * -0x1.8fae9be8838d4p-37))))));
            const double sin_x = quarter & 1 ? c : s, cos_x = quarter & 1 ? s : c;
            if (rounds(quarter & 2 ? -sin_x : sin_x, sin_out) && rounds((quarter + 1) & 2 ? -cos_x : cos_x, cos_out)) return;
        }
    }
    ++model_animation_counts.slow;
    *sin_out = (float)sin(x);
    *cos_out = (float)cos(x);
}

// stdMath_ArcSin3 (0x42f3e0) in degrees, with the original's series.
static double arc_sine(float value)
{
    if (value > 0x1.ffffdep-1f) return 90.0;
    if (!(value >= -0x1.ffffdep-1f)) return -90.0;
    const bool steep = !(value < 0x1.6a09e6p-1f && value > -0x1.6a09e6p-1f);
    float x = value;
    if (steep) {
        x = sqrtf((float)(1.0 - (double)value * value));
        if (!(value >= 0.0f)) x = -x;
    }
    double angle = x;
    if (!(x < 0x1.0624dep-10f && x > -0x1.0624dep-10f)) {
        const float square = x * x;
        const double third = (double)x * x * x, fifth = third * square, seventh = fifth * square;
        const float seventh_stored = (float)seventh;
        double sum = seventh * square * -0x1.84ad7ap-5 + third * -0x1.555556p-3;
        sum += fifth * -0x1.333334p-4;
        sum += (double)seventh_stored * -0x1.6db6dcp-5;
        angle = x - sum;
    }
    angle = angle * 180.0 * 0x1.45f306dc9c883p-2;
    if (!steep) return angle;
    return (value >= 0.0f ? 90.0 : -90.0) - angle;
}

static inline double arc_cosine(float value) { return 90.0 - arc_sine(value); }

static inline float length3(const float v[3])
{
    return sqrtf((float)(((double)v[1] * v[1] + (double)v[2] * v[2]) + (double)v[0] * v[0]));
}

static inline void normalize(float v[3])  // rdVector_Normalize3Acc (0x42f9b0)
{
    const float length = length3(v);
    if (!(length >= 0x1.a36e2ep-14f)) return;
    for (unsigned i = 0; i < 3; ++i) v[i] /= length;
}

static void turn_to_quaternion(float out[4], const float turn[4])  // 0x481620
{
    float axis[3] = {turn[0], turn[1], turn[2]}, s, c;
    sine(turn[3] * 0.5f, &s, &c);
    normalize(axis);
    for (unsigned i = 0; i < 3; ++i) out[i] = axis[i] * s;
    out[3] = c;
}

static void quaternion_to_turn(float out[4], const float q[4])  // 0x481520
{
    const double square = ((double)q[1] * q[1] + (double)q[2] * q[2]) + (double)q[0] * q[0];
    if (square >= 0x1.4f8b58p-17) {
        const float half = (float)arc_cosine(q[3]);
        float s, c;
        sine(half, &s, &c);
        if (!(s > -0x1.4f8b58p-17f) || s >= 0x1.4f8b58p-17f) {
            for (unsigned i = 0; i < 3; ++i) out[i] = q[i] / s;
            out[3] = half + half;
            normalize(out);
            return;
        }
    }
    out[0] = out[1] = out[3] = 0.0f;
    out[2] = 1.0f;
}

static void between_quaternions(float out[4], const float first[4], const float b[4], float share)  // 0x4813a0
{
    float a[4] = {first[0], first[1], first[2], first[3]};
    double dot = (((double)b[2] * a[2] + (double)b[1] * a[1]) + (double)b[3] * a[3]) + (double)b[0] * a[0];
    if (!(dot >= 0.0)) {
        for (unsigned i = 0; i < 4; ++i) a[i] = -a[i];
        dot = -dot;
    }
    const float cosine = (float)dot;
    const double angle = arc_cosine(cosine > 1.0f ? 1.0f : cosine);
    float a_share;
    double b_share;
    if (angle > 0x1.4f8b588e368f1p-17) {
        const float stored = (float)angle;
        float whole, part, unused;
        sine(stored, &whole, &unused);
        sine((float)((1.0 - share) * stored), &part, &unused);
        a_share = part / whole;
        sine(stored * share, &part, &unused);
        b_share = (double)part / whole;
    } else {
        a_share = 1.0f - share;
        b_share = share;
    }
    for (unsigned i = 0; i < 4; ++i) out[i] = (float)((double)a[i] * a_share + b_share * b[i]);
}

// The value between two keys: 1 the later one, 0 the earlier one, 2 in between with *share (0x425980).
static inline unsigned between_keys(const float *times, float time, int32_t key, float *share)
{
    if (time > times[key + 1]) return 1;
    if (!(time > times[key])) return 0;
    *share = (float)(((double)time - times[key]) / ((double)times[key + 1] - times[key]));
    return 2;
}

static void value_vector(float out[3], const Job *job, float time, int32_t key)  // 0x425a60
{
    const float (*const values)[3] = job->values;
    float share;
    const unsigned where = between_keys(job->times, time, key, &share);
    if (where < 2) {
        memcpy(out, values[key + (int32_t)where], sizeof(values[0]));
        return;
    }
    const float rest = 1.0f - share;
    for (unsigned i = 0; i < 3; ++i) out[i] = (float)((double)values[key][i] * rest + values[key + 1][i] * share);
}

static void value_turn(float out[4], const Job *job, float time, int32_t key)  // 0x425ba0
{
    const float (*const values)[4] = job->values;
    float share;
    const unsigned where = between_keys(job->times, time, key, &share);
    if (where < 2) {
        memcpy(out, values[key + (int32_t)where], sizeof(values[0]));
        return;
    }
    float a[4], b[4], q[4];
    turn_to_quaternion(a, values[key]);
    turn_to_quaternion(b, values[key + 1]);
    between_quaternions(q, a, b, share);
    quaternion_to_turn(out, q);
}

// _ftol (0x49ed20): the low word of the whole number.
static inline int32_t whole(double value)
{
    if (fabs(value) < 0x1p+31) return (int32_t)value;
    return fabs(value) < 0x1p+63 ? (int32_t)(int64_t)value : 0;
}

static int32_t find_key(const Animation *a, const float *times)  // 0x426220
{
    int32_t key = a->keys - 2;
    if (a->time > times[key + 1]) return key;
    if (!(a->time >= times[0])) return 0;
    while (!(a->time >= times[key])) --key;
    return key;
}

static void advance(Animation *a, const float *times);

static void loop_with_fade(Animation *a, const float *times, float from, float to)  // 0x426290
{
    double gap = (double)a->time - from;
    a->flags |= FADING;
    a->fade = a->loop_fade;
    if (!(gap >= 0.0)) gap = -gap;
    a->faded = (float)((gap - step) / a->loop_fade);
    a->time = from;
    a->from_key = (uint32_t)find_key(a, times);
    a->from_time = whole(from);
    a->time = to;
    a->key = find_key(a, times);
    advance(a, times);
}

static void advance(Animation *a, const float *times)  // 0x426330
{
    a->flags &= ~(uint32_t)MOVED_ON;
    if (a->flags & RESET) {
        a->flags &= ~(uint32_t)RESET;
    } else if (a->flags & FADING) {
        a->flags |= MOVED_ON;
        const double faded = step / a->fade + a->faded;
        a->faded = (float)faded;
        if (faded >= 1.0) {
            a->flags &= ~(uint32_t)FADING;
            a->time = (float)(((double)a->faded - 1.0) * a->speed * speed * a->fade + a->time);
        }
    } else {
        a->time = (float)((double)a->speed * speed * step + a->time);
    }
    float start = a->start, end = a->end, length = a->length;
    if (a->flags & (TO_LOOP | TO_STOP)) {
        if (!(a->time >= a->start) || a->time > a->end) {
            start = 0.0f;
            end = length = a->whole;
        } else if (a->flags & TO_LOOP) {
            a->flags = (a->flags & ~(uint32_t)TO_LOOP) | LOOP;
        } else {
            a->flags &= ~(uint32_t)(TO_STOP | LOOP);
        }
    }
    const bool after = a->time > end;
    if (after || !(a->time >= start)) {
        if (!(a->flags & LOOP)) {
            a->time = after ? end : start;
        } else if (a->flags & LOOP_FADES) {
            loop_with_fade(a, times, after ? end : start, after ? start : end);
        } else {
            double time;
            a->flags |= MOVED_ON;
            do {
                time = after ? (double)a->time - length : (double)length + a->time;
                a->time = (float)time;
            } while (after ? time > end : !(time >= start));
        }
        a->key = find_key(a, times);
        return;
    }
    int32_t key = a->key;
    while (!(a->time >= times[key]) && key > 0) --key;
    while (a->time > times[key + 1] && key < a->keys - 2) ++key;
    a->key = key;
}

static inline void fade_vector(float now[3], const Job *job)
{
    const Animation *const a = job->animation;
    if (!(a->flags & FADING)) return;
    float from[3];
    value_vector(from, job, (float)a->from_time, (int32_t)a->from_key);
    const float rest = 1.0f - a->faded;
    for (unsigned i = 0; i < 3; ++i) now[i] = (float)((double)from[i] * rest + now[i] * a->faded);
}

static void turn(const Job *job)  // 0x425f00
{
    const Animation *const a = job->animation;
    float now[4];
    value_turn(now, job, a->time, a->key);
    if (a->flags & FADING) {
        float from[4], q0[4], q1[4], q[4];
        value_turn(from, job, (float)a->from_time, (int32_t)a->from_key);
        turn_to_quaternion(q0, from);
        turn_to_quaternion(q1, now);
        between_quaternions(q, q0, q1, a->faded);
        quaternion_to_turn(now, q);
    }
    Node *const node = job->target;
    if (!node) return;
    ++model_animation_counts.turned;
    node->flags3 |= 3;
    if (!(now[3] >= 0x1.a36e2eb1c432dp-14 || !(now[3] > -0x1.a36e2eb1c432dp-14))) {
        // swrModel_NodeSetRotationByEulerAngles with three zeros, the signs as they come out there.
        static const float none[3][3] = {{1.0f, 0.0f, -0.0f}, {-0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
        memcpy(node->place, none, sizeof(none));
        return;
    }
    // rdMatrix_BuildFromVectorAngle44 (0x431150)
    const float x = now[0], y = now[1], z = now[2];
    float s, c, m[3][3];
    sine(now[3], &s, &c);
    if (z >= 0x1.ff7ceep-1f || !(z > -0x1.ff7ceep-1f)) {
        const float up = z >= 0x1.ff7ceep-1f ? s : -s;
        memcpy(m, (const float[3][3]){{c, up, 0.0f}, {-up, c, 0.0f}, {0.0f, 0.0f, 1.0f}}, sizeof(m));
    } else {
        const float xx = x * x, yy = y * y;
        const float zz = (float)((1.0 - xx) - yy);
        const double yyc = (double)y * y * c, xxc = (double)xx * c, rest = 1.0 - zz;
        const float yyc_stored = (float)yyc, xxc_stored = (float)xxc;
        const double first = (xxc * zz + yyc_stored) / rest, second = (yyc * zz + xxc_stored) / rest;
        const float open = 1.0f - c;
        const double xy = (double)x * y * open, xz = (double)x * z * open, yz = (double)y * z * open;
        const float xy_stored = (float)xy, xz_stored = (float)xz, yz_stored = (float)yz;
        const float sx = s * x, sy = s * y, sz = s * z;
        m[0][0] = (float)(first + xx);
        m[0][1] = sz + xy_stored;
        m[0][2] = (float)(xz - sy);
        m[1][0] = (float)(xy - sz);
        m[1][1] = (float)(second + yy);
        m[1][2] = (float)((double)s * x + yz_stored);
        m[2][0] = sy + xz_stored;
        m[2][1] = yz_stored - sx;
        m[2][2] = (float)(((double)xxc_stored + yyc_stored) + zz);
    }
    for (unsigned row = 0; row < 3; ++row) {
        const float scale = length3(node->place[row]);
        for (unsigned i = 0; i < 3; ++i) node->place[row][i] = m[row][i] * scale;
    }
    for (unsigned i = 0; i < 3; ++i) node->place[3][i] += 0.0f;
}

static void move(const Job *job)  // 0x425d10
{
    float now[3];
    value_vector(now, job, job->animation->time, job->animation->key);
    fade_vector(now, job);
    Node *const node = job->target;
    if (!node) return;
    memcpy(node->place[3], now, sizeof(now));
    node->flags3 |= 3;
}

static void scale(const Job *job)  // 0x425de0
{
    float now[3];
    value_vector(now, job, job->animation->time, job->animation->key);
    fade_vector(now, job);
    Node *const node = job->target;
    if (!node) return;
    for (unsigned row = 0; row < 3; ++row) {
        const float one = 1.0f / length3(node->place[row]);
        for (unsigned i = 0; i < 3; ++i) node->place[row][i] = node->place[row][i] * one * now[row];
    }
    for (unsigned i = 0; i < 3; ++i) node->place[3][i] += 0.0f;
    node->flags3 |= 3;
}

static void scroll(const Job *job, unsigned axis)  // 0x4260f0
{
    const Animation *const a = job->animation;
    const float *const values = job->values;
    float share, now;
    const unsigned where = between_keys(job->times, a->time, a->key, &share);
    if (where < 2) now = values[a->key + (int32_t)where];
    else now = (float)((double)values[a->key + 1] * share + (1.0 - share) * values[a->key]);
    Material *const material = job->target;
    // Read here: a flipbook before it in the list may have changed the texture.
    const int16_t *const sizes = material && material->texture ? model_animation_read(material->texture + 4, 2 * sizeof(*sizes)) : NULL;
    if (!sizes || sizes[axis] <= 0) return;
    const int16_t size = sizes[axis];
    int16_t offset = (int16_t)whole((double)size * now);
    while (offset > size) offset = (int16_t)(offset - size);
    while (offset < 0) offset = (int16_t)(offset + size);
    material->offset[axis] = offset;
}

static void flip(const Job *job)  // 0x426080
{
    const Animation *const a = job->animation;
    const uint32_t *const values = job->values, picture = values[a->key + (a->time > job->times[a->key + 1])];
    for (uint32_t at = a->target; at; at += sizeof(uint32_t)) {
        const uint32_t *const material = model_animation_read(at, sizeof(*material));
        uint32_t *const texture = material && *material ? model_animation_write(*material + 8, sizeof(*texture)) : NULL;
        if (!texture) return;
        *texture = picture;
    }
}

// Whether the original stays within the keys of this animation, and this code with it.
static bool covered(const Animation *a)
{
    if (!isfinite(a->time) || !isfinite(a->start) || !isfinite(a->end) || !isfinite(a->speed)) return false;
    const uint32_t mode = a->flags & (TO_LOOP | TO_STOP);
    // Both modes at once: the original goes on with whatever lies on its stack.
    if (mode == (TO_LOOP | TO_STOP)) return false;
    if ((a->flags & LOOP || mode) && !(a->length > 0.0f && (!mode || a->whole > 0.0f))) return false;
    const int32_t last = a->keys - 2;
    if (a->keys > 1) return a->key >= 0 && a->key <= last && (!(a->flags & FADING) || a->from_key <= (uint32_t)last);
    // A single key (scene 283): the search answers -1 behind it.
    return !mode && !(a->flags & (FADING | LOOP_FADES)) && (a->key == 0 || a->key == -1);
}

bool model_animations_prepare(const ModelAnimations *all)
{
    static const uint8_t value_words[16] = {[FLIPBOOK] = 1, [TURN] = 4, [MOVE] = 3, [SCALE] = 3, [SCROLL_U] = 1, [SCROLL_V] = 1};
    enum { MOST_KEYS = 0x4000 };
    job_count = 0;
    step = all->step;
    speed = all->speed;
    if (all->count > MODEL_ANIMATIONS || !isfinite(step) || !isfinite(speed)) return false;
    for (unsigned i = 0; i < all->count; ++i) {
        if (!all->list[i]) continue;
        const Animation *const seen = model_animation_read(all->list[i], sizeof(*seen));
        if (!seen) return false;
        if ((seen->flags & DISABLED) || !(seen->flags & ENABLED)) continue;
        const unsigned type = seen->flags & TYPE, words = value_words[type];
        // Nothing in the game lies askew, but the processor would not read a number there.
        if ((all->list[i] | seen->times | seen->values | seen->target) & 3) return false;
        // A scroll that fades writes over its own stack in the original.
        if (seen->keys < 1 || seen->keys > MOST_KEYS || (words && type >= SCROLL_U && (seen->flags & (FADING | LOOP_FADES)))) return false;
        Job *const job = &jobs[job_count++];
        *job = (Job){.animation = model_animation_write(all->list[i], sizeof(*job->animation))};
        // One more key on both sides: the original looks at them, too.
        const size_t keys = (size_t)seen->keys + 2, value = words * sizeof(float);
        const float *const times = model_animation_read(seen->times - sizeof(*times), keys * sizeof(*times));
        const uint8_t *const values = words ? model_animation_read(seen->values - value, keys * value) : NULL;
        if (!job->animation || !times || (words && !values) || !covered(seen)) return false;
        job->times = times + 1;
        job->values = words ? values + value : NULL;
        if (!seen->target || !words) continue;
        if (type == FLIPBOOK) continue;
        if (type >= SCROLL_U) {
            const Material *const material = job->target = model_animation_write(seen->target, sizeof(*material));
            if (material && material->texture) {
                const int16_t *const sizes = model_animation_read(material->texture + 4, 2 * sizeof(*sizes));
                if (!sizes || sizes[type - SCROLL_U] <= 0) return false;
            }
        } else {
            job->target = model_animation_write(seen->target + 0xc, sizeof(Node));
        }
        if (!job->target) return false;
    }
    return true;
}

void model_animations_run(void)
{
    ++model_animation_counts.calls;
    model_animation_counts.updated += job_count;
    for (unsigned i = 0; i < job_count; ++i) {
        const Job *const job = &jobs[i];
        advance(job->animation, job->times);
        switch (job->animation->flags & TYPE) {
            case FLIPBOOK: flip(job); break;
            case TURN: turn(job); break;
            case MOVE: move(job); break;
            case SCALE: scale(job); break;
            case SCROLL_U: scroll(job, 0); break;
            case SCROLL_V: scroll(job, 1); break;
        }
    }
}

unsigned model_animations_pieces(void)
{
    return 2 * job_count;
}

void *model_animations_piece(unsigned index, size_t *bytes)
{
    const Job *const job = &jobs[index / 2];
    if (!(index & 1)) {
        *bytes = sizeof(*job->animation);
        return job->animation;
    }
    const unsigned type = job->animation->flags & TYPE;
    *bytes = type >= SCROLL_U ? sizeof(Material) : sizeof(Node);
    return type >= TURN && type <= SCROLL_V ? job->target : NULL;
}
