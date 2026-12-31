// The walks through the tree of the course model as C (tree_walk.h).
#include "native_runtime.h"
#include "tree_walk.h"

#include <inttypes.h>
#include <string.h>
#include <psp2/kernel/processmgr.h>

NX_FUNC(00443F10);
NX_FUNC(004440E0);
NX_FUNC(00444910);
NX_FUNC(00444BF0);

enum {
    MESH_GROUP = 0x3064, BRANCH = 0x4000, MOVES = 0x8000,
    NODE_FLAGS = 0x08, NODE_COUNT = 0x14, NODE_CHILDREN = 0x18, GROUP_BOX = 0x1c, MESH_BOX = 0x08,
    ALL_FLAGS = 0x50c5dc, ANY_FLAGS = 0x4c177c,
    MOVED = 0xe98e70,       // the question has to be put into the space of the next group
    HIT_PENDING = 0xe98250, // a face of this group was hit, the point goes back into the space of the course after the group
    RAY = 0xe98e40, RAY_WAY = 0xe98e4c, RAY_LENGTH = 0xe98e58, RAY_MAXIMUM = 0xe98260, RAY_MINIMUM = 0xe98270,
    BALL = 0xe98e30, BALL_RADIUS = 0xe985b0,
    RETURN_RAY_GROUP = 0x444c1b, RETURN_RAY = 0x444ce4, RETURN_BALL_GROUP = 0x44410b, RETURN_BALL = 0x4441d4,
    DEEPEST = 32,
};

typedef struct {
    CPU *g;
    uint32_t question, all, any;
    int32_t minimum[3], maximum[3];  // see order()
    bool ray, boxed, usual;
} Walk;

static struct {
    bool old, failed, reference;
    unsigned nesting, checked, since;
    unsigned walks, groups, outside, translated, compared;
    unsigned timed;
    uint64_t own_us, translated_us;
} state;
static FILE *report;

// The bits of a float as a number with the same order, both zeros equal. Two loads, a compare: no way from the VFP to the core, which costs
// the Cortex-A9 about 20 cycles for every flag. Not for NaN: the course models have none (checked for all 25), a question with one goes to
// the translation.
static inline int32_t order(uint32_t bits)
{
    return (int32_t)bits < 0 ? (int32_t)(UINT32_C(0x80000000) - bits) : (int32_t)bits;
}

static inline bool ordinary(uint32_t bits) { return (bits & UINT32_C(0x7f800000)) != UINT32_C(0x7f800000); }

static inline uint32_t bits_of(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// The box of the question, calculated as the original does before every group: products and sums in double, rounded when stored.
static void question_box(Walk *w)
{
    float minimum[3], maximum[3];
    if (w->ray) {
        const double length = rdf32(RAY_LENGTH);
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float from = rdf32(RAY + 4 * axis), way = rdf32(RAY_WAY + 4 * axis);
            const float to = (float)((double)way * length + (double)from);
            const bool down = !(way >= 0.0f);
            minimum[axis] = down ? to : from;
            maximum[axis] = down ? from : to;
        }
    } else {
        const double radius = rdf32(BALL_RADIUS);
        for (unsigned axis = 0; axis < 3; ++axis) {
            const double middle = rdf32(BALL + 4 * axis);
            minimum[axis] = (float)(middle - radius);
            maximum[axis] = (float)(middle + radius);
        }
    }
    w->usual = true;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const uint32_t low = bits_of(minimum[axis]), high = bits_of(maximum[axis]);
        w->usual &= ordinary(low) && ordinary(high);
        w->minimum[axis] = order(low);
        w->maximum[axis] = order(high);
        if (w->ray && w->usual) {
            wrf32(RAY_MINIMUM + 4 * axis, minimum[axis]);
            wrf32(RAY_MAXIMUM + 4 * axis, maximum[axis]);
        }
    }
    w->boxed = true;
}

static inline bool outside(const Walk *w, uint32_t address)
{
    uint32_t box[6];
    nx_read(address, box, sizeof(box));
    // The height last: a ray to the ground is long in that direction.
    return w->maximum[0] < order(box[0]) || w->minimum[0] > order(box[3]) || w->maximum[1] < order(box[1])
        || w->minimum[1] > order(box[4]) || w->maximum[2] < order(box[2]) || w->minimum[2] > order(box[5]);
}

// A call as the original makes it. It may change the question and its box.
static void translation(Walk *w, bool group, uint32_t node, uint32_t space)
{
    CPU *const g = w->g;
    const uint32_t esp = g->esp;
    wr32(esp - 4u, space);
    wr32(esp - 8u, w->question);
    wr32(esp - 12u, node);
    wr32(esp - 16u, group ? w->ray ? RETURN_RAY_GROUP : RETURN_BALL_GROUP : w->ray ? RETURN_RAY : RETURN_BALL);
    g->esp = esp - 16u;
    if (group) {
        if (w->ray) NX_NAME(00444910)(g);
        else NX_NAME(00443F10)(g);
    } else if (w->ray) NX_NAME(00444BF0)(g);
    else NX_NAME(004440E0)(g);
    g->esp = esp;
    w->boxed = false;
    ++state.translated;
}

static void walk_group(Walk *w, uint32_t node, uint32_t space)
{
    ++state.groups;
    if (__builtin_expect(rd32(MOVED) != 0, 0)) {
        translation(w, true, node, space);
        return;
    }
    if (!w->boxed) question_box(w);
    if (__builtin_expect(w->usual, 1)) {
        if (outside(w, node + GROUP_BOX)) {
            ++state.outside;
            return;
        }
        const int32_t count = (int32_t)rd32(node + NODE_COUNT);
        const uint32_t meshes = rd32(node + NODE_CHILDREN);
        int32_t i = 0;
        while (i < count && outside(w, rd32(meshes + 4u * (uint32_t)i) + MESH_BOX)) ++i;
        if (i >= count && !rd32(HIT_PENDING)) return;
    }
    translation(w, true, node, space);
}

static void walk_node(Walk *w, uint32_t node, uint32_t space, unsigned depth)
{
    const uint32_t kind = rd32(node);
    if (kind == MESH_GROUP) {
        walk_group(w, node, space);
        return;
    }
    if (!(kind & BRANCH)) return;
    if ((kind & MOVES) || depth == DEEPEST) {
        translation(w, false, node, space);
        return;
    }
    const int32_t count = (int32_t)rd32(node + NODE_COUNT);
    const uint32_t children = rd32(node + NODE_CHILDREN);
    for (int32_t i = 0; i < count; ++i) {
        const uint32_t child = rd32(children + 4u * (uint32_t)i);
        if (!child) continue;
        const uint32_t flags = rd32(child + NODE_FLAGS);
        if ((flags & w->all) == w->all && (flags & w->any)) walk_node(w, child, space, depth + 1);
    }
}

// False if the translation has to take the root itself: a moved node, whose children come back here.
static bool walk(CPU *g, bool ray)
{
    const uint32_t node = rd32(g->esp + 4u), space = rd32(g->esp + 12u);
    if (rd32(node) & MOVES) return false;
    Walk w = {.g = g, .question = rd32(g->esp + 8u), .all = rd32(ALL_FLAGS), .any = rd32(ANY_FLAGS), .ray = ray};
    ++state.nesting;
    walk_node(&w, node, space, 0);
    --state.nesting;
    ++state.walks;
    g->esp += 4u;
    return true;
}

// What a walk leaves behind: point, normal, node and distance of the hit, the question and its box, the sides that count.
static const struct { uint32_t address, bytes; } results[] = {
    {0x4c1770, 0x10}, {0x50c5c0, 0x30}, {0xe98240, 0x60}, {0xe985a0, 0x20}, {0xe98e10, 0x70},
};
enum { RESULT_BYTES = 0x10 + 0x30 + 0x60 + 0x20 + 0x70, RESULTS = sizeof(results) / sizeof(*results) };

static void results_read(uint8_t *out)
{
    for (unsigned i = 0; i < RESULTS; out += results[i++].bytes)
        for (uint32_t at = 0; at < results[i].bytes; at += 4) nx_read(results[i].address + at, out + at, 4);
}

static void results_write(const uint8_t *in)
{
    for (unsigned i = 0; i < RESULTS; in += results[i++].bytes)
        for (uint32_t at = 0; at < results[i].bytes; at += 4) nx_write(results[i].address + at, in + at, 4);
}

// Both, the translation last: whatever comes out, the game goes on with its own result.
static bool compare(CPU *g, bool ray)
{
    static uint8_t before[RESULT_BYTES], own[RESULT_BYTES], original[RESULT_BYTES];
    static CPU registers;
    results_read(before);
    registers = *g;
    const uint64_t began = sceKernelGetSystemTimeWide();
    if (!walk(g, ray)) return false;
    const uint64_t between = sceKernelGetSystemTimeWide();
    results_read(own);
    results_write(before);
    *g = registers;
    const uint64_t again = sceKernelGetSystemTimeWide();
    state.reference = true;
    if (ray) NX_NAME(00444BF0)(g);
    else NX_NAME(004440E0)(g);
    state.reference = false;
    state.translated_us += sceKernelGetSystemTimeWide() - again;
    state.own_us += between - began;
    ++state.timed;
    results_read(original);
    ++state.compared;
    if (memcmp(own, original, RESULT_BYTES)) {
        unsigned at = 0;
        while (own[at] == original[at]) ++at;
        state.failed = true;
        fprintf(report, "tree_walk_verify=FAIL ray=%u walks=%u byte=%u own=%02x original=%02x\n", ray, state.compared, at, own[at],
            original[at]);
    } else if (++state.checked == TREE_WALK_CHECKS) {
        fprintf(report, "tree_walk_verify=PASS walks=%u own_us=%" PRIu64 " translated_us=%" PRIu64 "\n", state.timed, state.own_us,
            state.translated_us);
    }
    return true;
}

bool tree_walk_bridge(void *cpu, uint32_t target)
{
    CPU *const g = cpu;
    if (state.old || state.failed || state.reference) return false;
    const bool ray = target == TREE_WALK_RAY;
    // Below a moved node: part of the walk that is under way.
    if (!state.nesting && ++state.since >= (state.checked < TREE_WALK_CHECKS ? TREE_WALK_YOUNG : TREE_WALK_EVERY)) {
        state.since = 0;
        return compare(g, ray);
    }
    return walk(g, ray);
}

void tree_walk_start(FILE *log, bool old)
{
    report = log;
    state.old = old;
    fprintf(log, "tree_walk=%s\n", old ? "translated" : "c");
}

void tree_walk_race(void)
{
    state.checked = 0;
}

void tree_walk_report(FILE *log)
{
    fprintf(log, "tree_walk=%s walks=%u groups=%u outside=%u translated=%u compared=%u timed=%u own_us=%" PRIu64 " translated_us=%" PRIu64
        "\n", state.old ? "translated" : state.failed ? "failed" : "c", state.walks, state.groups, state.outside, state.translated,
        state.compared, state.timed, state.own_us, state.translated_us);
}
