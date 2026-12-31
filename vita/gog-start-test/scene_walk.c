// The walk through the scene tree on CPU2 as C (scene_walk.h). It leaves the same words in the game's memory as the translation, in the
// same order as seen by every C hook and every translation it calls: matrix stack, nesting, node counter, node settings, light. What it
// does not write are the registers and return addresses the original saves on its stack; nobody reads them.
//
// Heights on the stack, E being the entry of 44d7c0 (its return address): child of a branch and mesh group E - 4c, frame of 44d240
// F = E - 54, its children F - 1c. A pivot with offset (flag 10) builds its matrix at E - 30.
//
// The push of a matrix and the rare kinds (5065, 5066, d064, d066: 10 to 12 visits per picture) stay translations. Their children come back
// through the hook.
//
// 11.61: the mesh groups (rdModel_AddMeshGroupToScene 44ca00) as well, see walk_group. Floating point as the original: in double, rounded
// when it stores, the sums in its order. No NEON and no fused operations: the world renderer compares the clip matrix bit by bit.
#define RACE_NATIVE_WORKER 1
#include "race_native_worker.h"
#include "native_runtime.h"
#include "frame_image.h"
#include "scene_walk.h"

NX_FUNC(00409040);
NX_FUNC(00409230);
NX_FUNC(00409290);
NX_FUNC(00409510);
NX_FUNC(0042F950);
NX_FUNC(00432B80);
NX_FUNC(00432D30);
NX_FUNC(0044B7E0);
NX_FUNC(0044BFB0);
NX_FUNC(0044C3B0);
NX_FUNC(0044C510);
NX_FUNC(0044CA00);
NX_FUNC(0044D1E0);
NX_FUNC(0044D7C0);

enum {
    MESH_GROUP = 0x3064, BRANCH = 0x5064, PIVOT = 0xd065,
    NODE_FLAGS = 0x04, NODE_SWITCHES = 0x0c, NODE_LIGHT = 0x0e, NODE_SETTINGS = 0x10, NODE_COUNT = 0x14, NODE_CHILDREN = 0x18,
    NODE_MATRIX = 0x1c, NODE_PIVOT = 0x4c, PIVOT_OFFSET = 0x10, MATRIX_WORDS = 12,
    SETTING_MIRROR = 1, SETTING_LIGHT = 4, SETTING_NO_BOUNDS = 8,
    VIEWPORT = 0xe67c04, VIEWPORT_EXACT = 0x158, VIEWPORT_ANY = 0x15c,
    NODE_COUNTER = 0x50c710, BOUNDS_ON = 0x4c3b98, MIRRORED = 0x50c6d0,
    LIGHT_SET = 0x50c704, LIGHT_NUMBER = 0x50c708, LIGHT_CHANGED = 0x50c70c, LIGHT_TABLE = 0x4c3ba0, LIGHT_VALUE = 0x4c3c10,
    NESTING = 0x50c6e0, MATRICES_ON = 0x4c3c04, MATRIX_DEPTH = 0x50c6f4, MATRIX_DIRTY = 0x4c3c0c, NESTING_LIMIT = 0x20,
    PREFETCH_AHEAD = 2,
    // The matrices: stack, camera, clip matrix (model times view times projection), ring of 4x4 copies the groups point to.
    MATRIX_STACK = 0xe375c0, MATRIX_BYTES = 48, CAMERA_MATRIX = 0xe37580, CLIP_MATRIX = 0xe37480, CLIP_READY = 0x50c6f8,
    ORIGIN_MOVED = 0x4c3c08, ORIGIN = 0x50c6e8, RING_INDEX = 0x50c6b8, RING = 0xe37c00, RING_PLACES = 3072, RING_MODEL = 0xe3752c,
    RING_CLIP = 0xe37520,
    GROUP_BOX = 0x1c, GROUP_MODEL = 0x34, GROUP_CLIP = 0x38, HIDDEN = 0, PARTLY = 1, WHOLE = 2,
    // The list of the scene: one entry of 124 bytes for every mesh of a visible group.
    SCENE_LIST = 0x50c6b0, LIST_COUNT = 0x74, LIST_ENTRIES = 0x78, ENTRY_BYTES = 0x124, ENTRY_COLORS = 0x4c3c18, ENTRY_NUMBER = 0x80,
    ENTRY_MESH = 0x88, ENTRY_LAST = 0x90, ENTRY_FIRST = 0x94, ENTRY_NEXT = 0x98, ENTRY_MATRIX = 0xc0, ENTRY_EXTRA = 0xf0,
    MESH_BOX = 0x08, MESH_PLACE = 0x28, MESH_CONVERTED = 0x30, MESH_PLACE_KIND = 0x3e,
    CONVERTED_NUMBER = 0x40, CONVERTED_MODE = 0x44, CONVERTED_FACES = 0x6c, CONVERTED_FACE_COUNT = 0x7c, CONVERTED_RADIUS = 0x80,
    CONVERTED_OPEN = 0x84, CONVERTED_PICTURE = 0x86, CONVERTED_COLORS = 0x88, CONVERTED_LIT = 0x89, CONVERTED_SHIFT = 0x8c,
    CONVERTED_BYTES = 0x94, CONVERTED_MODEL = 0xe37bf0, FACE_BYTES = 0x48, FACE_MATERIAL = 0x1c, FACES_AHEAD = 3,
    NAME = 0x4c3c14, NAME_MASK = 0xffffff,  // "aes", the first three bytes of a converted mesh
    DRAW_FLAGS = 0xe996dc, DRAW_TWO_SIDED = 0x2000, DRAW_PLAIN = 0x10, SIDES = 0x50c0d0,
    CURRENT_MATERIAL = 0xe996a4, MATERIAL_CHANGED = 0x50c0cc, DEFAULT_MATERIAL = 0x4d6c60, LIGHT_OFF = 0x50c530,
    RADIUS_FACTOR = 0x4acc94, ONE = 0x4acc98,
};

typedef struct {
    CPU *g;
    uint32_t exact, any;  // which nodes this viewport shows; fixed during the walk
    SceneWalkClip *clip;
} Walk;

SceneWalkCounts race_scene_walk_counts;
bool race_scene_walk_groups;

static void walk_child(const Walk *w, uint32_t node, uint32_t esp, uint32_t back);

static inline bool shown(const Walk *w, uint32_t node)
{
    const uint32_t flags = rd32(node + NODE_FLAGS);
    return (flags & w->exact) == w->exact && (flags & w->any);
}

// The tree is scattered over the heap, a hidden child still costs the read of its flags.
static inline void prefetch(uint32_t address)
{
    const uintptr_t offset = race_native_worker_page[address >> 12];
    if (!(offset & 1)) __builtin_prefetch((const void *)((uintptr_t)address + (offset & ~(uintptr_t)2)));
}

static inline uint32_t child_at(uint32_t node, uint32_t index, uint32_t count)
{
    const uint32_t list = rd32(node + NODE_CHILDREN);  // read again for every child, as the original does
    if (index + PREFETCH_AHEAD < count) {
        const uint32_t later = rd32(list + 4 * (index + PREFETCH_AHEAD));
        if (later) {
            prefetch(later);
            prefetch(later + 0x20);  // box and matrices of a group, matrix of a pivot
        }
    }
    return rd32(list + 4 * index);
}

// Some words in one piece where they lie in one page, otherwise word by word: a neighbouring page may belong to another copy.
static inline __attribute__((always_inline)) void load(uint32_t from, void *to, const unsigned words)
{
    if (__builtin_expect((from & 4095u) + 4 * words <= 4096u, 1)) nx_read(from, to, 4 * words);
    else for (unsigned i = 0; i < words; ++i) nx_read(from + 4 * i, (uint8_t *)to + 4 * i, 4);
}

static inline __attribute__((always_inline)) void store(uint32_t to, const void *from, const unsigned words)
{
    if (__builtin_expect((to & 4095u) + 4 * words <= 4096u, 1)) nx_write(to, from, 4 * words);
    else for (unsigned i = 0; i < words; ++i) nx_write(to + 4 * i, (const uint8_t *)from + 4 * i, 4);
}

// Arguments first to last from esp + 4 on. The return address is the real one: a part of the callee may run on the old path, which stops
// when the game comes back there.
static void call(CPU *g, void (*run)(CPU *), uint32_t esp, uint32_t back)
{
    wr32(esp, back);
    g->esp = esp;
    run(g);
    if (__builtin_expect(g->esp != esp + 4, 0)) race_native_worker_fault(back, 24);
}

// 44c440. Returns what has to be taken back.
static uint32_t apply_settings(uint32_t settings, int32_t light)
{
    uint32_t applied = 0;
    if ((settings & SETTING_NO_BOUNDS) && rd32(BOUNDS_ON)) {
        wr32(BOUNDS_ON, 0);
        applied = SETTING_NO_BOUNDS;
    }
    if (settings & SETTING_MIRROR) {
        wr32(MIRRORED, !rd32(MIRRORED));
        applied |= SETTING_MIRROR;
    }
    if ((settings & SETTING_LIGHT) && !rd32(LIGHT_SET)) {
        wr32(LIGHT_SET, 1);
        wr32(LIGHT_CHANGED, 1);
        const uint32_t value = rd32(LIGHT_TABLE + 4 * (uint32_t)light);
        wr32(LIGHT_NUMBER, (uint32_t)light + 1);
        wr32(LIGHT_VALUE, value);
        applied |= SETTING_LIGHT;
    }
    return applied;
}

// 44c4c0, called with its return address at E - 4c.
static void revert_settings(CPU *g, uint32_t applied, uint32_t entry)
{
    if (applied & SETTING_MIRROR) wr32(MIRRORED, !rd32(MIRRORED));
    if (applied & SETTING_NO_BOUNDS) wr32(BOUNDS_ON, 1);
    if (applied & SETTING_LIGHT) {
        wr32(LIGHT_SET, 0);
        wr32(LIGHT_CHANGED, 0);
        const uint32_t esp = entry - 0x4c - 0x10;
        wr32(esp + 4, 0);
        wr32(esp + 8, 1);
        call(g, NX_NAME(00409510), esp, 0x44c504);
    }
}

static void walk_branch(const Walk *w, uint32_t node, uint32_t entry)
{
    CPU *const g = w->g;
    const uint32_t count = rd32(node + NODE_COUNT);
    // The hook comes before the count is looked at. Where it goes on, the original does not look at the count again.
    g->esp = entry - 0x48;
    uint32_t i = race_scene_walk_subtrees(g, node, count, 0);
    if (i ? i >= count : (int32_t)count <= 0) return;
    for (;;) {
        const uint32_t child = child_at(node, i, count);
        uint32_t next = i + 1;
        if (child && shown(w, child)) {
            walk_child(w, child, entry - 0x4c, 0x44d8d1);
            g->esp = entry - 0x48;
            next = race_scene_walk_subtrees(g, node, count, i + 1);
            if (next > i + 1) {
                if (next >= count) return;
                i = next;
                continue;
            }
            next = i + 1;
        }
        i = next;
        if ((int32_t)i >= (int32_t)count) return;
    }
}

// 44d240 with its entry (the return address 44dabd) at F.
static void walk_transformed(const Walk *w, uint32_t node, uint32_t matrix, uint32_t frame)
{
    NX_WHERE(0x44d240);
    CPU *const g = w->g;
    const uint16_t nesting = (uint16_t)(rd16(NESTING) + 1);
    wr16(NESTING, nesting);
    const bool deep = (int16_t)nesting > NESTING_LIMIT;
    if (!deep && rd32(MATRICES_ON)) {
        wr32(frame - 0x18, matrix);
        call(g, NX_NAME(0044B7E0), frame - 0x1c, 0x44d27e);
    }
    const uint32_t count = rd32(node + NODE_COUNT);
    for (uint32_t i = 0; (int32_t)i < (int32_t)count; ++i) {
        const uint32_t child = child_at(node, i, count);
        if (child && shown(w, child)) walk_child(w, child, frame - 0x1c, 0x44d2de);
    }
    if (!deep && rd32(MATRICES_ON)) {  // 44bab0
        const int32_t depth = (int32_t)rd32(MATRIX_DEPTH);
        wr32(MATRIX_DIRTY, 1);
        if (depth > 0) wr32(MATRIX_DEPTH, (uint32_t)depth - 1);
    }
    wr16(NESTING, (uint16_t)(rd16(NESTING) - 1));
}

static void walk_pivot(const Walk *w, uint32_t node, uint32_t entry)
{
    if ((int32_t)rd32(node + NODE_COUNT) <= 0) return;
    uint32_t matrix = node + NODE_MATRIX;
    if (rd8(node + NODE_SWITCHES) & PIVOT_OFFSET) {
        for (unsigned i = 0; i < MATRIX_WORDS; ++i) wr32(entry - 0x30 + 4 * i, rd32(matrix + 4 * i));
        wr32(entry - 0x50, entry - 0x30);
        wr32(entry - 0x4c, matrix);
        wr32(entry - 0x48, node + NODE_PIVOT);
        call(w->g, NX_NAME(0044D1E0), entry - 0x54, 0x44daa6);
        matrix = entry - 0x30;
    }
    walk_transformed(w, node, matrix, entry - 0x54);
}

static uint32_t ring_place(void)
{
    uint32_t index = rd32(RING_INDEX) + 1;
    if ((int32_t)index >= RING_PLACES) index = 0;
    wr32(RING_INDEX, index);
    return RING + 64 * index;
}

// 44bc20 and 44bbe0: the clip matrix of the top of the stack, then both as 4x4 into the ring. With the origin moved the original takes it
// off the matrix and puts it back on, which changes the last bits of the matrix.
static void clip_matrix(void)
{
    NX_WHERE(0x44bc20);
    const uint32_t top = MATRIX_STACK + MATRIX_BYTES * rd32(MATRIX_DEPTH);
    const bool moved = rd32(ORIGIN_MOVED) != 0;
    wr32(MATRIX_DIRTY, 0);
    wr32(CLIP_READY, 1);
    float model[4][3], camera[4][4], clip[4][4], origin[3];
    load(top, model, 12);
    load(CAMERA_MATRIX, camera, 16);
    if (moved) {
        load(ORIGIN, origin, 3);
        for (unsigned i = 0; i < 3; ++i) model[3][i] = (float)((double)model[3][i] - (double)origin[i]);
    }
    double view[3][4];
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned k = 0; k < 4; ++k) view[i][k] = camera[i][k];
    // The sum in every row has its own order.
    #define CLIP_ROW(row, sum) for (unsigned k = 0; k < 4; ++k) { \
            const double a = (double)model[row][0] * view[0][k], b = (double)model[row][1] * view[1][k], \
                c = (double)model[row][2] * view[2][k]; \
            clip[row][k] = (float)(sum); \
        }
    CLIP_ROW(0, a + (b + c))
    CLIP_ROW(1, (a + b) + c)
    CLIP_ROW(2, (a + c) + b)
    CLIP_ROW(3, ((a + b) + c) + (double)camera[3][k])
    #undef CLIP_ROW
    store(CLIP_MATRIX, clip, 16);
    if (moved) {
        for (unsigned i = 0; i < 3; ++i) model[3][i] = (float)((double)origin[i] + (double)model[3][i]);
        store(top + 0x24, model[3], 3);
    }
    float whole[4][4];
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned k = 0; k < 3; ++k) whole[row][k] = model[row][k];
        whole[row][3] = row == 3 ? 1.0f : 0.0f;
    }
    const uint32_t model_place = ring_place();
    wr32(RING_MODEL, model_place);
    store(model_place, whole, 16);
    const uint32_t clip_place = ring_place();
    wr32(RING_CLIP, clip_place);
    store(clip_place, clip, 16);
    ++race_scene_walk_counts.matrices;
}

// 44c510 for the box of a group (whole: also tells 2, completely inside) or of one of its meshes. The hook answers, or during the checks
// at the start of a race the translation.
static unsigned box_shown(const Walk *w, uint32_t box, bool whole, uint32_t esp, uint32_t back)
{
    float corners[2][3];
    load(box, corners, 6);
    const int shown = race_scene_walk_cull(w->g, box, corners, w->clip, whole);
    if (__builtin_expect(shown >= 0, 1)) return (unsigned)shown;
    ++race_scene_walk_counts.declined;
    wr32(esp - 4, whole);
    wr32(esp - 8, box);
    call(w->g, NX_NAME(0044C510), esp - 12, back);
    return w->g->eax & 0xffff;
}

// The entries of a group in the list of the scene, one for every mesh, also for those that turn out hidden. Even without a mesh the entry
// before is linked to the first new place. The list is a block of its own, writing it changes none of the values read before the loop.
// Returns the address of the first entry.
static uint32_t add_entries(uint32_t group, uint32_t matrix)
{
    NX_WHERE(0x44caf7);
    const uint32_t scene = rd32(SCENE_LIST), meshes = rd32(group + NODE_COUNT), first = rd32(scene + LIST_COUNT);
    const uint32_t entries = rd32(scene + LIST_ENTRIES), count = first + meshes, start = entries + ENTRY_BYTES * first;
    wr32(entries + ENTRY_LAST, count - 1);
    const uint32_t before = start - ENTRY_BYTES;
    wr32(before + (before == entries ? ENTRY_FIRST : ENTRY_NEXT), start);
    uint32_t colors[2], placed[13], entry = start;
    load(ENTRY_COLORS, colors, 2);
    load(matrix, placed, 12);
    placed[12] = 0;  // ENTRY_EXTRA
    for (uint32_t i = first; (int32_t)i < (int32_t)count; ++i, entry += ENTRY_BYTES) {
        const uint32_t links[7] = {i, 1, UINT32_MAX, entries, 0, 0, (int32_t)i < (int32_t)(count - 1) ? entry + ENTRY_BYTES : 0};
        store(entry, colors, 2);
        store(entry + ENTRY_NUMBER, links, 7);
        store(entry + ENTRY_MATRIX, placed, 13);
        ++race_scene_walk_counts.entries;
    }
    wr32(scene + LIST_COUNT, count);
    return start;
}

// 409040: the white texture of everything without one. The original makes it when it is first asked for.
static uint32_t default_material(CPU *g, uint32_t owner, uint32_t esp, uint32_t back)
{
    const uint32_t material = rd32(DEFAULT_MATERIAL);
    if (__builtin_expect(material != 0, 1)) return material;
    wr32(esp - 12, owner);
    call(g, NX_NAME(00409040), esp - 16, back);
    return g->eax;
}

// 432580. Nearly every value is there already; reading it brings the face into the cache for the drawing right after.
static void face_materials(uint32_t converted, uint32_t material)
{
    NX_WHERE(0x432580);
    const uint32_t count = rd32(converted + CONVERTED_FACE_COUNT);
    uint32_t face = rd32(converted + CONVERTED_FACES) + FACE_MATERIAL;
    for (uint32_t i = 0; i < count; ++i, face += FACE_BYTES) {
        prefetch(face + FACES_AHEAD * FACE_BYTES);
        if (rd32(face) != material) wr32(face, material);
    }
}

// 44cd4f to 44cdbe: the game's own mesh behind the raw one, made at its first draw. Loads do this in advance, in a race it is rare.
static uint32_t convert_mesh(CPU *g, uint32_t mesh, uint32_t entry, uint32_t raw, uint32_t flags, uint32_t esp)
{
    wr32(esp - 4, raw);
    call(g, NX_NAME(00409230), esp - 8, 0x44cd55);
    const uint32_t number = g->eax, converted = rd32(rd32(CONVERTED_MODEL) + 4) + CONVERTED_BYTES * number;
    wr32(converted + CONVERTED_MODE, 3);
    wr32(entry + ENTRY_MESH, number);
    wr32(converted + CONVERTED_NUMBER, number);
    wr32(esp - 4, flags);
    wr32(esp - 8, mesh);
    wr32(esp - 12, converted);
    wr32(esp - 16, raw);
    wr8(converted, 'a');
    wr8(converted + 1, 'e');
    wr8(converted + 2, 's');
    call(g, NX_NAME(00432D30), esp - 20, 0x44cd90);
    wr32(converted + 0xa, rd32(mesh + MESH_CONVERTED));
    wr32(mesh + MESH_CONVERTED, converted);
    wr32(esp - 4, mesh + MESH_BOX + 12);
    wr32(esp - 8, mesh + MESH_BOX);
    call(g, NX_NAME(0042F950), esp - 12, 0x44cda9);
    const double length = g->st[g->fpu_top];  // the function returns it on the x87 stack
    g->fpu_valid = (uint8_t)(g->fpu_valid & ~(1u << g->fpu_top));
    g->fpu_top = (g->fpu_top + 1) & 7;
    wrf32(converted + CONVERTED_RADIUS, length * rdf32(RADIUS_FACTOR));
    wr32(esp - 4, converted);
    call(g, NX_NAME(00409290), esp - 8, 0x44cdbe);
    ++race_scene_walk_counts.converted;
    return converted;
}

// 432b80 through its hook: 1 done in C, 0 translation, 2 translation and then compared with the C (every 61st mesh).
static void base_colors(CPU *g, uint32_t converted, uint32_t mesh, uint32_t esp)
{
    wr32(esp - 4, mesh);
    wr32(esp - 8, converted);
    wr32(esp - 12, 0x44ce37);
    g->esp = esp - 12;
    const unsigned how = race_worker_enter(g, 0x432b80);
    if (how != 1) {
        NX_NAME(00432B80)(g);
        if (how) race_worker_leave(g, 0x432b80);
    }
    if (__builtin_expect(g->esp != esp - 8, 0)) race_native_worker_fault(0x44ce37, 24);
}

// Kept from mesh to mesh: one without a texture takes the size quotients of the mesh before it.
typedef struct {
    uint32_t flags;
    float shift[2];
} GroupState;

static void walk_mesh(CPU *g, uint32_t mesh, uint32_t entry, GroupState *state, uint32_t esp)
{
    const uint32_t before = rd32(mesh + MESH_CONVERTED), draw = rd32(DRAW_FLAGS), material = rd32(mesh);
    if (draw & DRAW_TWO_SIDED) wr32(SIDES, 0);
    if (material) {
        const uint32_t kind = rd32(material);
        if (!(kind & 8)) state->flags |= kind & 0x40 ? 0x800 : 1;
    }
    const uint32_t texture = material && !(draw & DRAW_PLAIN) ? rd32(material + 8) : 0;
    uint32_t face_material;
    if (texture) {
        for (unsigned i = 0; i < 2; ++i)
            state->shift[i] = (float)((double)(int16_t)rd16(material + 4 + 2 * i) / (double)(int16_t)rd16(texture + 4 + 2 * i));
        face_material = rd32(texture + 0x1c) ? rd32(texture + 0x38) : default_material(g, material, esp, 0x44ccf1);
    } else face_material = default_material(g, mesh, esp, 0x44cd11);
    wr32(CURRENT_MATERIAL, face_material);
    uint32_t converted = before;
    if (__builtin_expect(((rd32(before) ^ rd32(NAME)) & NAME_MASK) == 0, 1)) {
        wr32(entry + ENTRY_EXTRA, 0);
        wr32(entry + ENTRY_MESH, rd32(before + CONVERTED_NUMBER));
        face_materials(before, face_material);
    } else {
        wr32(MATERIAL_CHANGED, 1);
        converted = convert_mesh(g, mesh, entry, before, state->flags, esp);
    }
    wr16(converted + CONVERTED_OPEN, (uint16_t)(rd16(converted + CONVERTED_OPEN) + 1));
    wr16(converted + CONVERTED_PICTURE, (uint16_t)(rd16(converted + CONVERTED_PICTURE) + 1));
    const double one = rdf32(ONE);
    wrf32(converted + CONVERTED_SHIFT, one - (double)state->shift[0]);
    wrf32(converted + CONVERTED_SHIFT + 4, one - (double)state->shift[1]);
    wr8(converted + CONVERTED_LIT, rd32(LIGHT_CHANGED) && !rd32(LIGHT_OFF));
    wr32(MATERIAL_CHANGED, 0);
    if (rd8(converted + CONVERTED_COLORS)) base_colors(g, converted, mesh, esp);
    const int32_t kind = before ? (int16_t)rd16(mesh + MESH_PLACE_KIND) : 0;
    if (!kind) return;
    const uint32_t place = rd32(mesh + MESH_PLACE);
    wr32(esp - 4, (uint32_t)kind);
    wr32(esp - 8, entry);
    if (place) {
        wr32(esp - 12, place);
        call(g, NX_NAME(0044C3B0), esp - 16, 0x44ce5f);
    } else call(g, NX_NAME(0044BFB0), esp - 12, 0x44ce74);
}

static void walk_meshes(const Walk *w, uint32_t group, unsigned visibility, uint32_t entry, uint32_t esp)
{
    NX_WHERE(0x44cbff);
    CPU *const g = w->g;
    uint32_t count = rd32(group + NODE_COUNT);
    GroupState state = {0};
    for (uint32_t i = 0; (int32_t)i < (int32_t)count; ++i, entry += ENTRY_BYTES) {
        const uint32_t list = rd32(group + NODE_CHILDREN), mesh = rd32(list + 4 * i);
        if (i + 1 < count) {
            const uint32_t later = rd32(list + 4 * (i + 1));
            prefetch(later);
            prefetch(later + 0x20);
        }
        if (visibility == WHOLE || box_shown(w, mesh + MESH_BOX, false, esp, 0x44cc17)) {
            const uint32_t converted = rd32(mesh + MESH_CONVERTED);
            prefetch(converted);
            prefetch(converted + CONVERTED_FACES);
            prefetch(converted + CONVERTED_OPEN);
            g->esp = esp;
            if (!race_scene_walk_mesh(g, group, mesh, i, converted, rd32(BOUNDS_ON) != 0)) {
                walk_mesh(g, mesh, entry, &state, esp);
                ++race_scene_walk_counts.meshes;
            }
        }
        count = rd32(group + NODE_COUNT);
    }
}

// 44ca00 with its return address at entry: a group of meshes. The order of the steps is that of the original wherever a hook or a
// translation can see it. esp: the original's after its frame and four saved registers.
static void walk_group(const Walk *w, uint32_t group, uint32_t entry)
{
    NX_WHERE(0x44ca00);
    CPU *const g = w->g;
    const uint32_t esp = entry - 0x2c;
    g->esp = esp;
    if (rd32(MATRICES_ON) && rd32(MATRIX_DIRTY)) clip_matrix();
    const uint32_t model = rd32(RING_MODEL), clip = rd32(RING_CLIP);
    const unsigned left = frame_image_early ? frame_image_store_early(group + GROUP_MODEL, model, clip) : 3;
    if (left & 1) wr32(group + GROUP_MODEL, model);
    if (left & 2) wr32(group + GROUP_CLIP, clip);
    ++race_scene_walk_counts.groups;
    unsigned visibility = WHOLE;
    if (rd32(BOUNDS_ON)) {
        if (!rd32(MATRIX_DEPTH)) race_scene_walk_clip_ready(g, group);  // only looks at groups of the course itself, never moved
        // The hook of an earlier node may have written the matrix (publish_root_clip): compare before every use.
        uint32_t clip[16];
        load(CLIP_MATRIX, clip, 16);
        if (w->clip->state == SCENE_CLIP_NONE || memcmp(clip, w->clip->values, sizeof(clip))) {
            memcpy(w->clip->values, clip, sizeof(clip));
            w->clip->state = SCENE_CLIP_NEW;
        }
        visibility = box_shown(w, group + GROUP_BOX, true, esp, 0x44ca5c);
    }
    if (visibility == HIDDEN) return;
    ++race_scene_walk_counts.visible;
    g->esp = esp;
    if (race_scene_walk_replaces(g, group, visibility, rd32(BOUNDS_ON) != 0)) {
        ++race_scene_walk_counts.taken;
        return;
    }
    uint32_t matrix = group;  // without matrices the original copies from the start of the node
    if (rd32(MATRICES_ON)) {
        matrix = MATRIX_STACK + MATRIX_BYTES * rd32(MATRIX_DEPTH);
        wr32(CLIP_READY, 0);
    }
    walk_meshes(w, group, visibility, add_entries(group, matrix), esp);
}

// 44d7c0 after its hook. False before anything has been written.
static bool walk_node(const Walk *w, uint32_t node, uint32_t entry)
{
    NX_WHERE(0x44d7c0);
    CPU *const g = w->g;
    if (g->fpu_valid || g->fpu_top) return false;
    if (node && shown(w, node)) {
        const uint32_t type = rd32(node);
        if (type != BRANCH && type != PIVOT && type != MESH_GROUP) return false;
        const uint32_t visited = rd32(NODE_COUNTER);
        wr32(NODE_COUNTER, (int32_t)visited > 10 ? 0 : visited + 1);
        const uint32_t applied = apply_settings(rd32(node + NODE_SETTINGS), (int16_t)rd16(node + NODE_LIGHT));
        if (type == BRANCH) walk_branch(w, node, entry);
        else if (type == PIVOT) walk_pivot(w, node, entry);
        else if (race_scene_walk_groups) walk_group(w, node, entry - 0x4c);
        else {
            wr32(entry - 0x48, node);
            call(g, NX_NAME(0044CA00), entry - 0x4c, 0x44d86f);
        }
        if (applied) revert_settings(g, applied, entry);
    }
    return true;
}

static void walk_child(const Walk *w, uint32_t node, uint32_t esp, uint32_t back)
{
    CPU *const g = w->g;
    g->esp = esp;
    if (race_scene_walk_hook(g, node) || walk_node(w, node, esp)) return;
    wr32(esp + 4, node);
    call(g, NX_NAME(0044D7C0), esp, back);
}

bool scene_walk_node(void *state, uint32_t node)
{
    CPU *const g = state;
    const uint32_t entry = g->esp, viewport = rd32(VIEWPORT);
    SceneWalkClip clip;
    clip.state = SCENE_CLIP_NONE;
    const Walk walk = {g, rd32(viewport + VIEWPORT_EXACT), rd32(viewport + VIEWPORT_ANY), &clip};
    if (!walk_node(&walk, node, entry)) {
        g->esp = entry;
        return false;
    }
    g->esp = entry + 4;
    return true;
}
