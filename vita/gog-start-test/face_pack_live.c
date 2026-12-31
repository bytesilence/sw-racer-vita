#include "face_pack_live.h"
#include "thread_load.h"
#include "stat_clock.h"

#include "face_pack.h"
#if VITA_GOG_RACE_PLAY
#include "static_track.h"
#include "gog_start.h"
#include "race_drive.h"
#include "race_tick.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdlib.h>
#endif
#if VITA_GOG_TRACK_CACHE
#include "track_cache.h"
#endif

#include <inttypes.h>
#include <math.h>
#include <string.h>
#include <unicorn/x86.h>

enum {
    PACK_ENTRY = 0x0048e06c, PACK_RESUME = 0x0048e398,
    PACK_GATE = 0x12002000, PACK_MODE = 0x12003000, PACK_PAGE = 4096,
    VERTEX_COUNT = 0x00a530d0, VERTEX_BUFFER = 0x00b6b0e8, NEAR_PLANE = 0x005430c0,
    FOG_SETTINGS = 0x00ec8574, DATA_BEGIN = 0x004b2000, DATA_END = 0x00ecd61c,
    X87_COMPARE_FLAGS = 0x4500, VERIFY_FACES = 1024,
};

typedef struct {
    uint32_t flags, lighting, count, unused;
    uint32_t xyz, uv, rgba, material, sort;
    float color_bias[4], extra, uv_bias[2];
} FaceEntry;

typedef struct {
    uint32_t flags, first, count, current;
    int32_t lighting;
} PackLocals;

_Static_assert(sizeof(FaceEntry) == 64, "GOG proc-face layout");
_Static_assert(sizeof(PackedVertex) == 32, "D3D transformed vertex layout");

static ClipImage data_image;
static uint32_t *vertex_count;
static const float *near_plane, *fog;
static PackedVertex expected[FACE_PACK_VERTEX_LIMIT];
static PackedVertex *destination;
static FILE *report;
static uint32_t face_count, next_vertex;
static uint16_t expected_status;
static uint8_t gate_mode;
static unsigned verified, frame_native, frame_fallback, frame_vertices, reported_rejections;
static bool race, pending, failed, activation_reported, pack_installed;
#if VITA_GOG_RACE_PLAY
enum { HUD_QUAD_XYZ = 0x009630d0, HUD_QUAD_CURSOR_LIMIT = 0x14000, HUD_QUAD_PACK_CHECKS = 64 };
static uint8_t hud_quad_points[HUD_QUAD_CURSOR_LIMIT / 8];
static bool pack_hud_quads, hud_quad_failed;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
static unsigned hud_text_frame = UINT32_MAX;
#endif
static unsigned hud_quad_checked, hud_quad_packed;
enum { HUD_PACKETS = 128 };
static struct {
    uint32_t xyz, material, near, flags, uv_bias[2];
    uint16_t compare;
    PackedVertex vertices[4];
} hud_packets[HUD_PACKETS];

static bool is_hud_quad(uint32_t xyz)
{
    const uint32_t offset = xyz - HUD_QUAD_XYZ, point = offset / 12;
    return pack_hud_quads && point < HUD_QUAD_CURSOR_LIMIT && offset % 12 == 0
        && (hud_quad_points[point / 8] & (1u << (point % 8)));
}

void face_pack_hud_quad_frame(void)
{
    memset(hud_quad_points, 0, sizeof(hud_quad_points));
    memset(hud_packets, 0, sizeof(hud_packets));
    pack_hud_quads = !hud_quad_failed;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    hud_text_frame = render_thread_last_frame();
#endif
}

void face_pack_hud_quad_note(uint32_t xyz)
{
    const uint32_t offset = xyz - HUD_QUAD_XYZ, point = offset / 12;
    if (pack_hud_quads && point < HUD_QUAD_CURSOR_LIMIT && offset % 12 == 0)
        hud_quad_points[point / 8] |= 1u << (point % 8);
}

static unsigned hud_packet_slot(uint32_t xyz)
{
    return ((xyz >> 2) * UINT32_C(2654435761)) >> 25;
}

void face_pack_hud_packet_note(uint32_t xyz, uint32_t material, uint32_t near, uint32_t flags,
    const uint32_t uv_bias[2], uint16_t compare, const PackedVertex vertices[4])
{
    const unsigned slot = hud_packet_slot(xyz);
    hud_packets[slot].xyz = xyz;
    hud_packets[slot].material = material;
    hud_packets[slot].near = near;
    hud_packets[slot].flags = flags;
    memcpy(hud_packets[slot].uv_bias, uv_bias, sizeof(hud_packets[slot].uv_bias));
    hud_packets[slot].compare = compare;
    memcpy(hud_packets[slot].vertices, vertices, sizeof(hud_packets[slot].vertices));
    face_pack_hud_quad_note(xyz);
}

// 11.09 (Punkt 60): the wide HUD (wide_view.c) moved the face of a reused HUD sprite on the game thread after hud_sprite_cache.c had
// noted its packed vertices; the packer then took the noted 4:3 vertices (same face address, material and flags) and the game
// thread's pictures showed the HUD sprites in 4:3. A moved face is packed again from its moved points.
void face_pack_hud_packet_forget(uint32_t xyz)
{
    const unsigned slot = hud_packet_slot(xyz);
    if (hud_packets[slot].xyz == xyz) hud_packets[slot].xyz = 0;
}

unsigned face_pack_hud_quad_count(void)
{
    return hud_quad_packed;
}
#endif

enum { REJECT_STATE, REJECT_ENTRY, REJECT_ALIAS, REJECT_BUFFER, REJECT_ARITHMETIC };

static bool reject_face(unsigned stage)
{
    if ((reported_rejections & (1u << stage)) == 0) {
        static const char *const stages[] = {"state", "entry", "alias", "buffer", "arithmetic"};
        fprintf(report, "face_pack_fallback=%s\n", stages[stage]);
        reported_rejections |= 1u << stage;
    }
    return false;
}

static bool ranges_overlap(uint32_t a, size_t a_size, uint32_t b, size_t b_size)
{
    return (uint64_t)a < (uint64_t)b + b_size && (uint64_t)b < (uint64_t)a + a_size;
}

static bool set_gate(uc_engine *uc, uint8_t mode)
{
    if (gate_mode == mode) {
        return true;
    }
    if (uc_mem_write(uc, PACK_MODE, &mode, sizeof(mode)) != UC_ERR_OK) {
        fputs("face_pack_error=gate_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
        return false;
    }
    gate_mode = mode;
    return true;
}

// CPU2's whole picture (stage B): the face arrays lie together in its image. One pointer per list instead of three lookups per face.
enum { FACE_ARRAYS = 0x005330c0, FACE_ARRAYS_END = 0x00bab0e8 };
static const uint8_t *face_arrays;

static const void *face_input(uint32_t address, size_t bytes)
{
    const uint32_t offset = address - FACE_ARRAYS;
    if (face_arrays && offset < FACE_ARRAYS_END - FACE_ARRAYS && bytes <= FACE_ARRAYS_END - FACE_ARRAYS - offset) return face_arrays + offset;
    return clip_image_pointer(&data_image, address, bytes);
}

static bool pack_entry(const FaceEntry *entry, unsigned first, int32_t lighting, float near,
    PackedVertex **target, PackedVertex *packed, uint16_t *compare)
{
    if ((entry->xyz | entry->uv | entry->rgba) & 3) {
        return reject_face(REJECT_ENTRY);
    }
    const size_t count = entry->count;
    const size_t xyz_bytes = count * 3 * sizeof(float), uv_bytes = count * 2 * sizeof(float);
    const size_t rgba_bytes = count * 4 * sizeof(float), out_bytes = count * sizeof(*destination);
    const uint32_t out_address = VERTEX_BUFFER + first * sizeof(*destination);
    if (ranges_overlap(out_address, out_bytes, entry->xyz, xyz_bytes)
        || ranges_overlap(out_address, out_bytes, entry->uv, uv_bytes)
        || ranges_overlap(out_address, out_bytes, entry->rgba, rgba_bytes)) {
        return reject_face(REJECT_ALIAS);
    }
    FacePack job = {
        .xyz = face_input(entry->xyz, xyz_bytes),
        .uv = face_input(entry->uv, uv_bytes),
        .rgba = face_input(entry->rgba, rgba_bytes),
        .count = count, .flags = entry->flags, .lighting = lighting,
        .near_plane = near, .fog_start = fog[1], .fog_end = fog[2], .fog_scale = fog[0],
    };
    *target = clip_image_pointer(&data_image, out_address, out_bytes);
    if (!job.xyz || !job.uv || !job.rgba || !*target) {
        return reject_face(REJECT_BUFFER);
    }
    memcpy(job.color_bias, entry->color_bias, sizeof(job.color_bias));
    memcpy(job.uv_bias, entry->uv_bias, sizeof(job.uv_bias));
#if VITA_GOG_RACE_PLAY
    const bool screen_quad = !hud_quad_failed && is_hud_quad(entry->xyz);
    uint32_t near_bits;
    memcpy(&near_bits, &near, sizeof(near_bits));
    const unsigned slot = hud_packet_slot(entry->xyz);
    const bool packet = screen_quad && hud_quad_checked == HUD_QUAD_PACK_CHECKS
        && entry->count == 4 && lighting == 1 && !(entry->flags & 0x200)
        && hud_packets[slot].xyz == entry->xyz && hud_packets[slot].material == entry->material
        && hud_packets[slot].near == near_bits && hud_packets[slot].flags == entry->flags
        && !memcmp(hud_packets[slot].uv_bias, entry->uv_bias, sizeof(entry->uv_bias));
    if (packet) {
        memcpy(packed, hud_packets[slot].vertices, sizeof(hud_packets[slot].vertices));
        for (unsigned i = 0; i < 4; ++i) packed[i].specular = (*target)[i].specular;
        *compare = hud_packets[slot].compare;
        ++hud_quad_packed;
        return true;
    }
    if (screen_quad && pack_face_screen_quad(&job, *target, packed, compare)) {
        if (hud_quad_checked < HUD_QUAD_PACK_CHECKS) {
            PackedVertex reference[4];
            uint16_t status;
            if (!pack_face_vertices(&job, *target, reference, &status)) return reject_face(REJECT_ARITHMETIC);
            hud_quad_failed = status != *compare || memcmp(reference, packed, sizeof(reference));
            if (hud_quad_failed || ++hud_quad_checked == HUD_QUAD_PACK_CHECKS)
                fprintf(report, "race_hud_quad_pack_verify=%s checked=%u\n",
                    hud_quad_failed ? "FAIL" : "PASS", hud_quad_checked);
            memcpy(packed, reference, sizeof(reference));
            *compare = status;
        } else {
            ++hud_quad_packed;
        }
        return true;
    }
#endif
    return pack_face_vertices(&job, *target, packed, compare) || reject_face(REJECT_ARITHMETIC);
}

static bool nearest_rounding(void)
{
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    return (fpscr & UINT32_C(0x00c00000)) == 0;
}

static bool prepare_face(uc_engine *uc)
{
    uint32_t base, face, first;
    uint16_t control, status, tags, compare;
    PackLocals locals;
    const int regs[] = {UC_X86_REG_EBP, UC_X86_REG_ESI, UC_X86_REG_ECX, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&base, &face, &first, &control, &status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff || base < 0x54
        || uc_mem_read(uc, base - 0x54, &locals, sizeof(locals)) != UC_ERR_OK
        || locals.first != first || locals.current != 0 || first != *vertex_count
        || locals.count == 0 || locals.count > FACE_PACK_VERTEX_LIMIT || first > 8192 - locals.count) {
        return reject_face(REJECT_STATE);
    }
    const FaceEntry *entry = clip_image_pointer(&data_image, face, sizeof(*entry));
    if (!entry || (face & 3) != 0 || locals.count != entry->count || locals.flags != entry->flags) {
        return reject_face(REJECT_ENTRY);
    }
    if (!nearest_rounding()) {
        return reject_face(REJECT_ARITHMETIC);
    }
    face_arrays = NULL;
    if (!pack_entry(entry, first, locals.lighting, *near_plane, &destination, expected, &compare)) {
        return false;
    }
    face_count = locals.count;
    next_vertex = first + face_count;
    expected_status = (status & ~X87_COMPARE_FLAGS) | compare;
    return true;
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    pending = false;
    if (!race || failed || !prepare_face(uc)) {
        ++frame_fallback;
        set_gate(uc, 0);
        return;
    }
    if (verified < VERIFY_FACES) {
        pending = true;
        set_gate(uc, 0);
        return;
    }
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_ECX, UC_X86_REG_FPSW};
    void *values[] = {&face_count, &face_count, &next_vertex, &expected_status};
    if (!set_gate(uc, 1)) {
        return;
    }
    if (uc_reg_write_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK) {
        fputs("face_pack_error=register_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
        return;
    }
    memcpy(destination, expected, face_count * sizeof(*destination));
    *vertex_count = next_vertex;
    ++frame_native;
    frame_vertices += face_count;
    if (!activation_reported) {
        activation_reported = true;
        fputs("face_pack=active\n", report);
        fflush(report);
    }
}

static void on_resume(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!pending) {
        return;
    }
    pending = false;
    uint32_t eax = 0, ebx = 0, ecx = 0;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_ECX, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&eax, &ebx, &ecx, &status, &tags};
    const bool read = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK;
    const bool registers = read && eax == face_count && ebx == face_count && ecx == next_vertex && *vertex_count == next_vertex;
    const bool fpu = read && status == expected_status && tags == 0xffff;
    const bool vertices = memcmp(destination, expected, face_count * sizeof(*destination)) == 0;
    if (!registers || !fpu || !vertices) {
        fprintf(report, "face_pack_verify=FAIL case=%u count=%" PRIu32 " regs=%d fpu=%d vertices=%d"
            " eax=%" PRIu32 " ebx=%" PRIu32 " ecx=%" PRIu32 "/%" PRIu32 " status=%04x/%04x tags=%04x\n",
            verified, face_count, registers, fpu, vertices, eax, ebx, ecx, next_vertex, status, expected_status, tags);
        for (uint32_t i = 0; i < face_count; ++i) {
            uint32_t actual[8], native[8];
            memcpy(actual, &destination[i], sizeof(actual));
            memcpy(native, &expected[i], sizeof(native));
            for (unsigned j = 0; j < 8; ++j) {
                if (actual[j] != native[j]) {
                    fprintf(report, "face_pack_difference vertex=%" PRIu32 " word=%u x86=%08" PRIx32 " arm=%08" PRIx32 "\n",
                        i, j, actual[j], native[j]);
                }
            }
        }
        failed = true;
        fflush(report);
    } else if (++verified == VERIFY_FACES) {
        fprintf(report, "face_pack_verify=PASS cases=%u\n", verified);
        fflush(report);
    }
}

#if VITA_GOG_FACE_LIST_BATCH
enum {
    LIST_ENTRY = 0x0048e027, LIST_SUBMIT = 0x0048e461,
    LIST_GATE = 0x12014000, LIST_MODE = 0x12015000,
    OPAQUE_CACHE = 0x005330c0, ALPHA_CACHE = 0x006830c8, CACHE_FACES = 1024,
    INDEX_BUFFER = 0x00af30e8, CACHE_XYZ_REF = 0x005430c4, CACHE_RGBA_REF = 0x00af30dc,
    DRAW_VERTEX_LIMIT = 0x0052e624, DRAW_LIGHT_LIMIT = 0x00ecc424,
    LIST_VERTICES = 8192, LIST_INDICES = 3 * LIST_VERTICES,
    VERIFY_LISTS = 128, VERIFY_LIST_FACES = 2048,
    // 11.44: 2.6 ms on the emulator for each list, so the first six menu pictures of every start took 90 ms each. The packer is the same
    // as in the race, which keeps the long check.
    VERIFY_MENU_LISTS = 32, VERIFY_MENU_FACES = 256,
    LOCAL_FLAGS = (FACE_LIST_STACK_PREFIX - 0x54) / 4, LOCAL_PROCESSED = (FACE_LIST_STACK_PREFIX - 0x28) / 4,
    LOCAL_INDICES = (FACE_LIST_STACK_PREFIX - 0x1c) / 4, LOCAL_TOTAL = (FACE_LIST_STACK_PREFIX + 8) / 4,
};

typedef struct {
    uint32_t frame, stack, next_face, processed, vertices, indices, near_bits, xyz, rgba;
    uint16_t status;
    unsigned faces;
#if VITA_GOG_RACE_PLAY
    unsigned boonta_kind;
#endif
    PackedVertex packed[LIST_VERTICES];
    uint16_t triangles[LIST_INDICES];
} FaceListBatch;

static FaceListBatch list;
static PackedVertex *list_vertices;
static uint16_t *list_indices;
static uint32_t *list_near, *list_xyz, *list_rgba;
typedef struct {
    PackedVertex *vertices;
    uint16_t *indices;
    uint32_t *count, *near_plane, *xyz, *rgba;
} FaceListOutput;
static uc_hook list_reference_hook;
static uint8_t list_mode;
typedef struct {
    unsigned lists, faces;
    bool active, failed;
} ListVerification;

static ListVerification race_list_check, *pending_list_check;
static unsigned native_lists, native_list_faces, native_list_vertices, original_lists;
#if VITA_GOG_RACE_PLAY
static ListVerification hangar_list_check;
static bool hangar_preview, hangar_accelerated;
enum { BOONTA_WORLD_FACE_KEYS = 4096, OPAQUE_SIZE = 0x006930c8, ALPHA_SIZE = 0x00af30d8 };
static uint32_t boonta_face_keys[BOONTA_WORLD_FACE_KEYS];
static unsigned boonta_base_faces[2], boonta_kind, boonta_vertices, boonta_indices;
static bool boonta_tracing, boonta_scene_open;
static uint32_t hud_face_keys[BOONTA_WORLD_FACE_KEYS];
static unsigned hud_first[2], hud_vertices, hud_indices;
static uint8_t hud_vertex_tags[LIST_VERTICES];
static bool hud_trace, hud_marking, hud_tagged, hud_ready;

static uint32_t boonta_face_count(uint32_t address)
{
    const uint32_t *value = clip_image_pointer(&data_image, address, sizeof(*value));
    return value && *value <= CACHE_FACES ? *value : 0;
}

static unsigned boonta_face_slot(const uint32_t *keys, uint32_t key)
{
    unsigned slot = ((key >> 2) * UINT32_C(2654435761)) >> 20;
    while (keys[slot] && keys[slot] != key) slot = (slot + 1) % BOONTA_WORLD_FACE_KEYS;
    return slot;
}

void face_pack_hud_frame(void)
{
    memset(hud_face_keys, 0, sizeof(hud_face_keys));
    hud_trace = true;
    hud_marking = hud_ready = false;
}

void face_pack_hud_mark(bool begin)
{
    static const uint32_t arrays[] = {OPAQUE_CACHE, ALPHA_CACHE}, counts[] = {OPAQUE_SIZE, ALPHA_SIZE};
    if (begin) {
        for (unsigned i = 0; i < 2; ++i) hud_first[i] = boonta_face_count(counts[i]);
    } else if (hud_marking) {
        for (unsigned group = 0; group < 2; ++group) {
            const unsigned count = boonta_face_count(counts[group]);
            const FaceEntry *faces = clip_image_pointer(&data_image, arrays[group], count * sizeof(*faces));
            if (!faces) continue;
            const unsigned first = count < hud_first[group] ? 0 : hud_first[group];
            for (unsigned i = first; i < count; ++i) {
                const uint32_t xyz = faces[i].xyz;
                if (xyz) {
                    if (hud_trace) hud_face_keys[boonta_face_slot(hud_face_keys, xyz)] = xyz;
                    face_pack_hud_quad_note(xyz);
                }
            }
        }
    }
    hud_marking = begin;
}

const uint8_t *face_pack_hud_take(unsigned vertices, unsigned indices)
{
    const bool match = hud_ready && vertices == hud_vertices && indices == hud_indices;
    hud_ready = false;
    return match ? hud_vertex_tags : NULL;
}

void face_pack_boonta_begin(void)
{
    memset(boonta_face_keys, 0, sizeof(boonta_face_keys));
    boonta_base_faces[0] = boonta_face_count(OPAQUE_SIZE);
    boonta_base_faces[1] = boonta_face_count(ALPHA_SIZE);
    boonta_kind = 0;
    boonta_tracing = boonta_scene_open = true;
}

void face_pack_boonta_end(void)
{
    const uint32_t arrays[] = {OPAQUE_CACHE, ALPHA_CACHE}, counts[] = {OPAQUE_SIZE, ALPHA_SIZE};
    for (unsigned group = 0; group < 2; ++group) {
        const unsigned count = boonta_face_count(counts[group]);
        const FaceEntry *faces = clip_image_pointer(&data_image, arrays[group], count * sizeof(*faces));
        if (!faces) continue;
        const unsigned first = count < boonta_base_faces[group] ? 0 : boonta_base_faces[group];
        for (unsigned i = first; i < count; ++i) {
            const uint32_t xyz = faces[i].xyz;
            if (xyz) boonta_face_keys[boonta_face_slot(boonta_face_keys, xyz)] = xyz;
        }
    }
    boonta_scene_open = false;
}

unsigned face_pack_boonta_take_kind(unsigned vertices, unsigned indices)
{
    const unsigned result = vertices == boonta_vertices && indices == boonta_indices ? boonta_kind : 0;
    boonta_kind = 0;
    return result;
}

void face_pack_hangar(bool preview, bool accelerated)
{
    hangar_preview = preview;
    hangar_accelerated = accelerated;
}

bool face_pack_hangar_lists_ready(void)
{
    return hangar_list_check.active;
}

bool face_pack_hangar_lists_failed(void)
{
    return hangar_list_check.failed;
}
#endif

static ListVerification *face_list_check(void)
{
#if VITA_GOG_RACE_PLAY
    if (hangar_preview) return &hangar_list_check;
#endif
    return race ? &race_list_check : NULL;
}

#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
enum { STREAM_FACES = 2 * CACHE_FACES, STREAM_POINTS = LIST_VERTICES, STREAM_SLOTS = 2 * STREAM_FACES,
    STREAM_TRIANGLES = 3 * STREAM_POINTS, STREAM_PREFIX = 24, STREAM_FOG = 0x200,
    STREAM_CAMERA = 0x00df7f2c };

typedef struct {
    FaceEntry original;
    unsigned point, index;
    uint16_t comparison;
    atomic_bool ready;
} StagedFace;

typedef struct {
    StagedFace faces[STREAM_FACES];
    float xyz[STREAM_POINTS][3], uv[STREAM_POINTS][2], rgba[STREAM_POINTS][4];
    PackedVertex vertices[STREAM_POINTS];
    uint16_t triangles[STREAM_TRIANGLES];
    unsigned lookup[STREAM_SLOTS];
} FaceStream;

// Only the game thread replaces the input; published slots remain immutable
// until the worker completes and the original renderer has consumed the frame.
static FaceStream *stream;
static SceUID stream_thread = -1, stream_work = -1, stream_end = -1;
static atomic_uint stream_published;
static atomic_bool stream_open, stream_running, stream_stopping, stream_consumer;
static unsigned stream_faces, stream_points, stream_indices, stream_cursor[2], stream_ready_faces;
static unsigned stream_used, stream_late, stream_checked, stream_frame;
static uint32_t stream_near, stream_fpscr;
static int32_t stream_lighting;
static float stream_fog[3];
static bool stream_serial, stream_usable, stream_disabled;
static atomic_int stream_cpu = -1;
static uint64_t stream_copy_us, stream_bytes, stream_worker_us, stream_overlap_us;

static unsigned stream_slot(const FaceEntry *face)
{
    return ((face->xyz >> 2) * UINT32_C(2654435761) ^ (face->uv >> 2)) >> 20;
}

static void stream_calculate(unsigned index)
{
    StagedFace *staged = &stream->faces[index];
    const FaceEntry *face = &staged->original;
    const unsigned point = staged->point, n = face->count;
    const int32_t mode = (int32_t)face->lighting;
    FacePack job = {
        .xyz = stream->xyz + point, .uv = stream->uv + point, .rgba = stream->rgba + point,
        .count = n, .flags = face->flags, .lighting = mode < stream_lighting ? mode : stream_lighting,
        .fog_scale = stream_fog[0], .fog_start = stream_fog[1], .fog_end = stream_fog[2],
    };
    memcpy(&job.near_plane, &stream_near, sizeof(job.near_plane));
    memcpy(job.color_bias, face->color_bias, sizeof(job.color_bias));
    memcpy(job.uv_bias, face->uv_bias, sizeof(job.uv_bias));
    const PackedVertex previous[FACE_PACK_VERTEX_LIMIT] = {0};
    if (!pack_face_vertices(&job, previous, stream->vertices + point, &staged->comparison)) return;
    unsigned current = 0, left = 1, right = n - 1;
    uint16_t *out = stream->triangles + staged->index;
    for (unsigned i = 0; i < n - 2; ++i) {
        *out++ = current;
        *out++ = left;
        *out++ = right;
        current = (i & 1) ? right-- : left++;
    }
    ++stream_ready_faces;
    atomic_store_explicit(&staged->ready, true, memory_order_release);
}

static int face_stream_worker(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    SceKernelThreadInfo info = {.size = sizeof(info)};
    if (!sceKernelGetThreadInfo(sceKernelGetThreadId(), &info)) atomic_store_explicit(&stream_cpu, info.currentCpuId, memory_order_relaxed);
    while (sceKernelWaitSema(stream_work, 1, NULL) >= 0) {
        if (atomic_load_explicit(&stream_stopping, memory_order_acquire)) break;
        uint32_t previous;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(previous));
        __asm__ volatile("vmsr fpscr, %0" :: "r"(stream_fpscr) : "memory");
        unsigned done = 0;
        for (;;) {
            const unsigned count = atomic_load_explicit(&stream_published, memory_order_acquire);
            if (count > done) {
                const uint64_t start = sceKernelGetSystemTimeWide();
                while (done < count) stream_calculate(done++);
                const uint64_t elapsed = sceKernelGetSystemTimeWide() - start;
                stream_worker_us += elapsed;
                if (!atomic_load_explicit(&stream_consumer, memory_order_acquire)) stream_overlap_us += elapsed;
            }
            if (!atomic_load_explicit(&stream_open, memory_order_acquire)) {
                if (done == atomic_load_explicit(&stream_published, memory_order_acquire)) break;
            } else if (sceKernelWaitSema(stream_end, 1, NULL) < 0) {
                break;
            }
        }
        __asm__ volatile("vmsr fpscr, %0" :: "r"(previous) : "memory");
        atomic_store_explicit(&stream_running, false, memory_order_release);
    }
    return 0;
}

static void face_stream_configure(bool neon)
{
    if (neon || !gog_isolated_saves || sceIoRemove("ux0:/data/SW_RACER/face-list-stream.txt") < 0) return;
    stream_serial = sceIoRemove("ux0:/data/SW_RACER/face-list-stream-serial.txt") >= 0;
    stream = calloc(1, sizeof(*stream));
    if (!stream) return;
    if (!stream_serial) {
        stream_work = sceKernelCreateSema("RacerListStart", 0, 0, 1, NULL);
        stream_end = sceKernelCreateSema("RacerListUpdate", 0, 0, 1, NULL);
        if (stream_work >= 0 && stream_end >= 0) {
            stream_thread = sceKernelCreateThread("RacerListPack", face_stream_worker,
                sceKernelGetThreadCurrentPriority(), 0x18000, 0, 0x40000, NULL);
            thread_load_note("RacerListPack", stream_thread);
            if (stream_thread >= 0 && sceKernelStartThread(stream_thread, 0, NULL) < 0) {
                sceKernelDeleteThread(stream_thread);
                stream_thread = -1;
            }
        }
        if (stream_thread < 0) stream_disabled = true;
    }
    fprintf(report, "face_list_stream=%s bytes=%" PRIu32 "\n", stream_disabled ? "fallback"
        : stream_serial ? "serial" : "cpu2", (uint32_t)sizeof(*stream));
}

void face_list_stream_scene_begin(uc_engine *uc)
{
    stream_usable = false;
    if (!stream || stream_disabled || !race_list_check.active) return;
    if (atomic_exchange_explicit(&stream_open, false, memory_order_acq_rel) && stream_end >= 0)
        sceKernelSignalSema(stream_end, 1);
    if (atomic_load_explicit(&stream_running, memory_order_acquire)) return;
    uint32_t camera, frustum, near;
    const int32_t *light = clip_image_pointer(&data_image, DRAW_LIGHT_LIMIT, sizeof(*light));
    if (!light || !nearest_rounding()
        || uc_mem_read(uc, STREAM_CAMERA, &camera, sizeof(camera)) != UC_ERR_OK || !camera
        || uc_mem_read(uc, camera + 0x48, &frustum, sizeof(frustum)) != UC_ERR_OK || !frustum
        || uc_mem_read(uc, frustum + 4, &near, sizeof(near)) != UC_ERR_OK) {
        static bool camera_unavailable_reported;
        if (!camera_unavailable_reported) {
            fputs("face_list_stream_input=camera_unavailable\n", report);
            camera_unavailable_reported = true;
        }
        return;
    }
    stream_near = near;
    stream_lighting = *light;
    memcpy(stream_fog, fog, sizeof(stream_fog));
    __asm__ volatile("vmrs %0, fpscr" : "=r"(stream_fpscr));
    memset(stream->lookup, 0, sizeof(stream->lookup));
    stream_faces = stream_points = stream_indices = stream_ready_faces = 0;
    stream_cursor[0] = stream_cursor[1] = stream_used = stream_late = 0;
    stream_copy_us = stream_bytes = stream_worker_us = stream_overlap_us = 0;
    atomic_store_explicit(&stream_consumer, false, memory_order_relaxed);
    atomic_store_explicit(&stream_published, 0, memory_order_relaxed);
    atomic_store_explicit(&stream_open, true, memory_order_release);
    stream_usable = true;
}

void face_list_stream_scene_stage(bool final)
{
    if (!stream_usable || !atomic_load_explicit(&stream_open, memory_order_relaxed)) return;
    const uint32_t starts[2] = {OPAQUE_CACHE, ALPHA_CACHE}, sizes[2] = {OPAQUE_SIZE, ALPHA_SIZE};
    unsigned counts[2] = {boonta_face_count(sizes[0]), boonta_face_count(sizes[1])};
    if (!final && counts[0] < stream_cursor[0] + STREAM_PREFIX
        && counts[1] < stream_cursor[1] + STREAM_PREFIX) return;
    const uint64_t began = sceKernelGetSystemTimeWide();
    for (unsigned group = 0; group < 2; ++group) {
        const FaceEntry *faces = clip_image_pointer(&data_image, starts[group], counts[group] * sizeof(*faces));
        if (!faces) continue;
        if (stream_cursor[group] > counts[group]) stream_cursor[group] = 0;
        for (unsigned i = stream_cursor[group]; i < counts[group] && stream_faces < STREAM_FACES; ++i) {
            const FaceEntry face = faces[i];
            const unsigned n = face.count;
            if (n < 3 || n > FACE_PACK_VERTEX_LIMIT || n > STREAM_POINTS - stream_points
                || 3 * (n - 2) > STREAM_TRIANGLES - stream_indices || ((face.xyz | face.uv | face.rgba) & 3)) continue;
            const size_t xyz_bytes = n * sizeof(stream->xyz[0]), uv_bytes = n * sizeof(stream->uv[0]);
            const size_t rgba_bytes = n * sizeof(stream->rgba[0]);
            const void *xyz = clip_image_pointer(&data_image, face.xyz, xyz_bytes);
            const void *uv = clip_image_pointer(&data_image, face.uv, uv_bytes);
            const void *rgba = clip_image_pointer(&data_image, face.rgba, rgba_bytes);
            if (!xyz || !uv || !rgba) continue;
            StagedFace *job = &stream->faces[stream_faces];
            job->original = face;
            job->point = stream_points;
            job->index = stream_indices;
            atomic_store_explicit(&job->ready, false, memory_order_relaxed);
            memcpy(stream->xyz + stream_points, xyz, xyz_bytes);
            memcpy(stream->uv + stream_points, uv, uv_bytes);
            memcpy(stream->rgba + stream_points, rgba, rgba_bytes);
            unsigned slot = stream_slot(&face);
            while (stream->lookup[slot]) slot = (slot + 1) % STREAM_SLOTS;
            stream->lookup[slot] = ++stream_faces;
            stream_points += n;
            stream_indices += 3 * (n - 2);
            stream_bytes += sizeof(face) + xyz_bytes + uv_bytes + rgba_bytes;
        }
        stream_cursor[group] = counts[group];
    }
    stream_copy_us += sceKernelGetSystemTimeWide() - began;
    const unsigned previous = atomic_exchange_explicit(&stream_published, stream_faces, memory_order_release);
    if (final) atomic_store_explicit(&stream_open, false, memory_order_release);
    if (stream_serial) {
        if (final) {
            const uint64_t started = sceKernelGetSystemTimeWide();
            for (unsigned i = 0; i < stream_faces; ++i) stream_calculate(i);
            stream_worker_us = sceKernelGetSystemTimeWide() - started;
        }
    } else if (!previous && stream_faces) {
        atomic_store_explicit(&stream_running, true, memory_order_release);
        if (sceKernelSignalSema(stream_work, 1) < 0) {
            atomic_store_explicit(&stream_running, false, memory_order_release);
            stream_disabled = true;
        }
    } else if (previous) {
        sceKernelSignalSema(stream_end, 1);
    }
}

static const StagedFace *face_stream_take(const FaceEntry *face, int32_t lighting, uint32_t near_bits)
{
    if (!stream_usable || stream_disabled || near_bits != stream_near
        || lighting != ((int32_t)face->lighting < stream_lighting ? (int32_t)face->lighting : stream_lighting)
        || memcmp(stream_fog, fog, sizeof(stream_fog))) return NULL;
    atomic_store_explicit(&stream_consumer, true, memory_order_release);
    unsigned slot = stream_slot(face);
    const unsigned n = face->count;
    for (; stream->lookup[slot]; slot = (slot + 1) % STREAM_SLOTS) {
        const StagedFace *job = &stream->faces[stream->lookup[slot] - 1];
        const FaceEntry *original = &job->original;
        if (original->xyz != face->xyz || original->uv != face->uv || original->rgba != face->rgba
            || original->count != n || original->flags != face->flags || original->material != face->material
            || memcmp(original->color_bias, face->color_bias, sizeof(face->color_bias))
            || memcmp(original->uv_bias, face->uv_bias, sizeof(face->uv_bias))) continue;
        if (!atomic_load_explicit(&job->ready, memory_order_acquire)) {
            ++stream_late;
            continue;
        }
        const size_t xyz_bytes = n * sizeof(stream->xyz[0]), uv_bytes = n * sizeof(stream->uv[0]);
        const size_t rgba_bytes = n * sizeof(stream->rgba[0]);
        const void *xyz = clip_image_pointer(&data_image, face->xyz, xyz_bytes);
        const void *uv = clip_image_pointer(&data_image, face->uv, uv_bytes);
        const void *rgba = clip_image_pointer(&data_image, face->rgba, rgba_bytes);
        if (xyz && uv && rgba && !memcmp(xyz, stream->xyz + job->point, xyz_bytes)
            && !memcmp(uv, stream->uv + job->point, uv_bytes)
            && !memcmp(rgba, stream->rgba + job->point, rgba_bytes)) return job;
    }
    return NULL;
}

static bool face_stream_apply(const FaceEntry *face, unsigned first, int32_t lighting, float near,
    uint16_t *compare)
{
    const StagedFace *job = face_stream_take(face, lighting, list.near_bits);
    if (!job) return false;
    const unsigned n = face->count;
    PackedVertex *packed = list.packed + first;
    memcpy(packed, stream->vertices + job->point, n * sizeof(*packed));
    if (!(face->flags & STREAM_FOG)) {
        // The old packed list leaves this destination word untouched.
        for (unsigned i = 0; i < n; ++i) packed[i].specular = list_vertices[first + i].specular;
    }
    const unsigned indices = 3 * (n - 2);
    const uint16_t *ready = stream->triangles + job->index;
    if (stream_checked < 256) {
        PackedVertex expected[FACE_PACK_VERTEX_LIMIT], *destination;
        uint16_t comparison;
        face_arrays = NULL;
        if (!pack_entry(face, first, lighting, near, &destination, expected, &comparison)
            || comparison != job->comparison || memcmp(expected, packed, n * sizeof(*packed))) {
            stream_disabled = true;
            fprintf(report, "face_list_stream_verify=FAIL checked=%u\n", stream_checked);
            return false;
        }
        if (++stream_checked == 256) fputs("face_list_stream_verify=PASS checked=256\n", report);
    }
    for (unsigned i = 0; i < indices; ++i) list.triangles[list.indices + i] = first + ready[i];
    list.indices += indices;
    *compare = job->comparison;
    ++stream_used;
    return true;
}

static void face_stream_present(void)
{
    ++stream_frame;
    if (!stream || !stream_usable) return;
    if (atomic_load_explicit(&stream_open, memory_order_relaxed)) face_list_stream_scene_stage(true);
    const bool done = !atomic_load_explicit(&stream_running, memory_order_acquire);
    fprintf(report, "face_list_stream_live frame=%u race_marker=%u staged=%u points=%u ready=%u used_faces=%u late=%u core=%d"
        " bytes=%" PRIu64 " snapshot_us=%" PRIu64 " work_us=%" PRIu64 " overlap_us=%" PRIu64 " done=%u\n",
        stream_frame, race_drive_boonta_frame(), stream_faces, stream_points, done ? stream_ready_faces : 0,
        stream_used, stream_late, stream_serial ? -1 : atomic_load_explicit(&stream_cpu, memory_order_relaxed), stream_bytes, stream_copy_us, done ? stream_worker_us : 0,
        done ? stream_overlap_us : 0, done);
    stream_usable = false;
}

void face_list_stream_shutdown(void)
{
    if (!stream) return;
    if (stream_thread >= 0) {
        atomic_store_explicit(&stream_open, false, memory_order_release);
        atomic_store_explicit(&stream_stopping, true, memory_order_release);
        sceKernelSignalSema(stream_end, 1);
        sceKernelSignalSema(stream_work, 1);
        sceKernelWaitThreadEnd(stream_thread, NULL, NULL);
        sceKernelDeleteThread(stream_thread);
    }
    if (stream_work >= 0) sceKernelDeleteSema(stream_work);
    if (stream_end >= 0) sceKernelDeleteSema(stream_end);
    free(stream);
    stream = NULL;
}
#endif

static bool face_list_accelerated(const ListVerification *check)
{
#if VITA_GOG_RACE_PLAY
    if (check == &hangar_list_check) return hangar_accelerated;
#endif
    return check == &race_list_check;
}

static bool overlaps_list(uint32_t address, size_t bytes)
{
    return ranges_overlap(address, bytes, VERTEX_BUFFER, sizeof(list.packed))
        || ranges_overlap(address, bytes, INDEX_BUFFER, sizeof(list.triangles));
}

#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
static FacePack deferred_faces[CACHE_FACES];
static RenderFaceList deferred_list;
static bool deferred_pending, hud_text_packets, outer_tail;
static unsigned timed_lists, timed_faces, queued_lists, queued_faces, queued_hud_lists, queued_hud_faces;

static uint64_t list_producer_us;

static bool stage_face_input(const FaceEntry *entry, int32_t lighting, float near,
    FacePack *face, bool *has_world_vertex, uint16_t *compare)
{
    const unsigned n = entry->count;
    if ((entry->flags & STREAM_FOG) || ((entry->xyz | entry->uv | entry->rgba) & 3)
        || !(near > 0) || !isfinite(near)) return false;
    *face = (FacePack){.count = n, .flags = entry->flags, .lighting = lighting, .near_plane = near,
        .xyz = clip_image_pointer(&data_image, entry->xyz, n * sizeof(*face->xyz)),
        .uv = clip_image_pointer(&data_image, entry->uv, n * sizeof(*face->uv)),
        .rgba = clip_image_pointer(&data_image, entry->rgba, n * sizeof(*face->rgba))};
    if (!face->xyz || !face->uv || !face->rgba) return false;
    for (unsigned i = 0; i < 4; ++i) {
        if (!(fabsf(entry->color_bias[i]) <= 16.0f)) return false;
    }
    if (!isfinite(entry->uv_bias[0]) || !isfinite(entry->uv_bias[1])) return false;
    memcpy(face->color_bias, entry->color_bias, sizeof(face->color_bias));
    memcpy(face->uv_bias, entry->uv_bias, sizeof(face->uv_bias));
    for (unsigned i = 0; i < n; ++i) {
        const float z = face->xyz[i][2];
        if (!(z >= 0.0f && z <= 1048576.0f) || (z != 0.0f && z < 0x1p-16f)
            || !isfinite(face->uv[i][0]) || !isfinite(face->uv[i][1])) return false;
        for (unsigned j = 0; j < 4; ++j) {
            if (!(fabsf(face->rgba[i][j]) <= 16.0f)) return false;
        }
        // Leave screen-space and borderline groups to the original HUD
        // ordering. This bound is stricter than its packed-depth test.
        *has_world_vertex |= z > 1.03f * near;
    }
    const bool colored = lighting >= 1 && lighting <= 3;
    double alpha = face->rgba[colored ? n - 1 : 0][3];
    if (lighting == 3 && face->color_bias[3] != 1.0f) alpha += face->color_bias[3];
    *compare = alpha < 1.0 ? 0x0100 : alpha == 1.0 ? 0x4000 : 0;
    return true;
}

static void materialize_worker_list(void)
{
    unsigned point = 0, index = 0;
    for (unsigned i = 0; i < deferred_list.face_count; ++i) {
        const FacePack *face = &deferred_faces[i];
        uint16_t status;
        pack_face_vertices(face, list_vertices + point, list_vertices + point, &status);
        pack_face_indices(point, face->count, list_indices + index);
        point += face->count;
        index += 3 * (face->count - 2);
    }
}

void face_list_outer_tail(bool active)
{
    outer_tail = active;
}

void face_list_hud_text_packets(bool enabled)
{
    hud_text_packets = enabled;
}

const RenderFaceList *face_list_worker_draw(bool original_buffers, unsigned vertices, unsigned indices, bool allow_screen)
{
    if (!deferred_pending) return NULL;
    deferred_pending = false;
    if (original_buffers && vertices == deferred_list.vertex_count && indices == deferred_list.index_count
        && (allow_screen || !deferred_list.screen_hud)) {
        if (deferred_list.screen_hud) {
            ++queued_hud_lists;
            queued_hud_faces += deferred_list.face_count;
        }
        ++queued_lists;
        queued_faces += deferred_list.face_count;
        return &deferred_list;
    }
    materialize_worker_list();
    return NULL;
}
#endif

#if VITA_GOG_RACE_PLAY
// 10.27: why a list of a menu picture goes to the emulator's packer (about 10 ms each on screen 8). One line per reason and material.
static struct {
    const char *reason;
    unsigned at, total;
    FaceEntry face;
} list_refusal;
#endif

static bool refuse_list(const char *reason, unsigned at, unsigned total, const FaceEntry *face)
{
#if VITA_GOG_RACE_PLAY
    if (hangar_preview) {
        list_refusal.reason = reason;
        list_refusal.at = at;
        list_refusal.total = total;
        list_refusal.face = face ? *face : (FaceEntry){0};
    }
#else
    (void)reason, (void)at, (void)total, (void)face;
#endif
    return false;
}

#if VITA_GOG_RACE_PLAY
static void report_list_refusal(void)
{
    enum { LINES = 24 };
    static struct {
        const char *reason;
        uint32_t material;
    } seen[LINES];
    static unsigned lines;
    const FaceEntry *face = &list_refusal.face;
    if (!hangar_preview || !list_refusal.reason || lines == LINES) return;
    for (unsigned i = 0; i < lines; ++i)
        if (seen[i].reason == list_refusal.reason && seen[i].material == face->material) return;
    seen[lines].reason = list_refusal.reason;
    seen[lines++].material = face->material;

    // What pack_face_vertices tests.
    const unsigned n = face->count <= FACE_PACK_VERTEX_LIMIT ? face->count : 0;
    const float (*xyz)[3] = n ? clip_image_pointer(&data_image, face->xyz, n * sizeof(*xyz)) : NULL;
    const float (*uv)[2] = n ? clip_image_pointer(&data_image, face->uv, n * sizeof(*uv)) : NULL;
    const float (*rgba)[4] = n ? clip_image_pointer(&data_image, face->rgba, n * sizeof(*rgba)) : NULL;
    unsigned bad_depth = 0, bad_uv = 0, bad_color = 0;
    float near, z_low = INFINITY, z_high = -INFINITY, color_high = 0;
    memcpy(&near, &list.near_bits, sizeof(near));
    for (unsigned i = 0; i < n; ++i) {
        if (xyz) {
            const float z = xyz[i][2];
            z_low = fminf(z_low, z);
            z_high = fmaxf(z_high, z);
            bad_depth += !(z >= 0.0f && z <= 1048576.0f) || (z != 0.0f && z < 0x1p-16f);
        }
        if (uv) bad_uv += !isfinite(uv[i][0]) || !isfinite(uv[i][1]);
        for (unsigned j = 0; rgba && j < 4; ++j) {
            const float value = rgba[i][j] + ((int32_t)face->lighting == 3 ? face->color_bias[j] : 0.0f);
            color_high = fmaxf(color_high, fabsf(value));
            bad_color += !(value >= -64.0f);  // 11.29: values above 1 clamp to 1 as in the original
        }
    }
    fprintf(report, "face_list_refused reason=%s face=%u of=%u corners=%" PRIu32 " flags=%08" PRIx32 " lighting=%" PRId32
        " material=%08" PRIx32 " mapped=%u%u%u near=%g z=%g..%g color=%g bias=%g,%g,%g,%g bad_depth=%u bad_uv=%u bad_color=%u\n",
        list_refusal.reason, list_refusal.at, list_refusal.total, face->count, face->flags, (int32_t)face->lighting,
        face->material, xyz != NULL, uv != NULL, rgba != NULL, (double)near, (double)z_low, (double)z_high, (double)color_high,
        (double)face->color_bias[0], (double)face->color_bias[1], (double)face->color_bias[2], (double)face->color_bias[3],
        bad_depth, bad_uv, bad_color);
}
#endif

static bool prepare_list_data(uc_engine *uc, uint32_t first_face, uint32_t indices, uint32_t vertices,
    uint16_t status, const uint32_t *locals, bool defer, bool private_output)
{
    uint32_t block[FACE_LIST_STACK_BYTES / sizeof(uint32_t)];
    const uint32_t *count = private_output ? clip_image_pointer(&data_image, VERTEX_COUNT, sizeof(*count)) : vertex_count;
    if (!nearest_rounding() || indices || vertices || !count || *count != 0 || list.frame < FACE_LIST_STACK_PREFIX) {
        return refuse_list("state", indices, vertices, NULL);
    }
    if (!locals) {
        if (uc_mem_read(uc, list.frame - FACE_LIST_STACK_PREFIX, block, sizeof(block)) != UC_ERR_OK) {
            return false;
        }
        locals = block;
    }
    const uint32_t material = locals[0], flags = locals[LOCAL_FLAGS];
    const unsigned already_processed = locals[LOCAL_PROCESSED], total = locals[LOCAL_TOTAL];
    if (already_processed >= total || total > CACHE_FACES || locals[LOCAL_INDICES] != 0
        || first_face < already_processed * sizeof(FaceEntry)) {
        return refuse_list("total", already_processed, total, NULL);
    }
    const uint32_t base = first_face - already_processed * sizeof(FaceEntry);
    bool allow_hud_text = false, tail_list = false;
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
    allow_hud_text = hud_text_packets && pack_hud_quads && hud_text_frame == render_thread_last_frame();
    tail_list = outer_tail && render_thread_list_worker_enabled();
#endif
    if ((base != OPAQUE_CACHE && base != ALPHA_CACHE)
        || (defer && base != OPAQUE_CACHE && !allow_hud_text && !tail_list)) {
        return refuse_list("cache", already_processed, total, NULL);
    }
#if VITA_GOG_RACE_PLAY
    face_arrays = private_output ? race_tick_scene_image_read(FACE_ARRAYS, FACE_ARRAYS_END - FACE_ARRAYS) : NULL;
#endif
    const unsigned remaining = total - already_processed;
    const FaceEntry *entry = clip_image_pointer(&data_image, first_face, remaining * sizeof(*entry));
    const uint32_t *limit = clip_image_pointer(&data_image, DRAW_VERTEX_LIMIT, sizeof(*limit));
    const int32_t *light_limit = clip_image_pointer(&data_image, DRAW_LIGHT_LIMIT, sizeof(*light_limit));
    if (!entry || !limit || !light_limit || entry->flags != flags || entry->material != material) {
        return refuse_list("entry", already_processed, total, entry);
    }

    float near;
    memcpy(&near, &list.near_bits, sizeof(near));
    list.vertices = list.indices = list.faces = 0;
#if VITA_GOG_RACE_PLAY
    list.boonta_kind = boonta_kind = 0;
    hud_tagged = hud_ready = false;
    static_track_list_begin();
#endif
    uint16_t compare = 0;
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
    bool has_world_vertex = false;
    bool only_hud_text = allow_hud_text;
#endif
    while (list.faces < remaining) {
        const FaceEntry *face = &entry[list.faces];
        const unsigned n = face->count, first = list.vertices;
        if (list.faces && (face->flags != flags || face->material != material
                || (uint64_t)list.indices + 3 * (uint64_t)n - 6 >= *limit)) {
            break;
        }
        if (n < 3 || n > FACE_PACK_VERTEX_LIMIT || first > LIST_VERTICES - n
            || overlaps_list(face->xyz, n * 3 * sizeof(float))
            || overlaps_list(face->uv, n * 2 * sizeof(float))
            || overlaps_list(face->rgba, n * 4 * sizeof(float))) {
            return refuse_list(n < 3 || n > FACE_PACK_VERTEX_LIMIT ? "corners" : first > LIST_VERTICES - n ? "vertices" : "overlap",
                already_processed + list.faces, total, face);
        }
        const int32_t mode = (int32_t)face->lighting;
        const int32_t lighting = mode < *light_limit ? mode : *light_limit;
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
        if (defer) {
            only_hud_text = only_hud_text && is_hud_quad(face->xyz);
            if (!stage_face_input(face, lighting, near, &deferred_faces[list.faces], &has_world_vertex, &compare))
                return false;
            list.indices += 3 * (n - 2);
            list.vertices += n;
            list.xyz = face->xyz;
            list.rgba = face->rgba;
            ++list.faces;
            continue;
        }
#endif
        PackedVertex *actual;
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
        const bool prepared = !private_output && face_stream_apply(face, first, lighting, near, &compare);
#else
        const bool prepared = false;
#endif
        if (!prepared && !pack_entry(face, first, lighting, near, &actual, list.packed + first, &compare)) {
            return refuse_list("face", already_processed + list.faces, total, face);
        }
#if VITA_GOG_TRACK_CACHE
        track_cache_read_face(face->xyz, n, face->material);
#endif
#if VITA_GOG_RACE_PLAY
        if (base == OPAQUE_CACHE) static_track_list_face(face->xyz, first, n);
        if (hud_trace) {
            const bool tagged = face->xyz && hud_face_keys[boonta_face_slot(hud_face_keys, face->xyz)];
            memset(hud_vertex_tags + first, tagged, n);
            hud_tagged |= tagged;
        }
        if (boonta_tracing) {
            const bool world = boonta_scene_open || (face->xyz && boonta_face_keys[boonta_face_slot(boonta_face_keys, face->xyz)]);
            list.boonta_kind |= world ? BOONTA_FACE_WORLD : BOONTA_FACE_HUD;
        }
#endif
        // The index order alternates between the two ends of each polygon.
        if (!prepared) {
            pack_face_indices(first, n, list.triangles + list.indices);
            list.indices += 3 * (n - 2);
        }
        list.vertices += n;
        list.xyz = face->xyz;
        list.rgba = face->rgba;
        ++list.faces;
    }
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
    if (defer) {
        // The outer screen-only lists still use the same materialized
        // fallback in the draw adapter if an earlier HUD transfer is pending.
        const bool screen_text = (only_hud_text || tail_list) && !has_world_vertex;
        if (!screen_text && (!has_world_vertex || (base != OPAQUE_CACHE && !tail_list))) return false;
        deferred_list.screen_hud = screen_text;
        deferred_list.tail = tail_list;
        deferred_list.alpha = base == ALPHA_CACHE;
    }
#endif
    list.next_face = first_face + list.faces * sizeof(FaceEntry);
    list.processed = already_processed + list.faces;
    list.status = (status & ~X87_COMPARE_FLAGS) | compare;
    return list.faces != 0;
}

static bool prepare_list(uc_engine *uc)
{
    uint32_t first_face, indices, vertices;
    uint16_t control, tags, status;
    const int regs[] = {UC_X86_REG_EBP, UC_X86_REG_ESP, UC_X86_REG_ESI, UC_X86_REG_EDX,
        UC_X86_REG_EDI, UC_X86_REG_ECX, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&list.frame, &list.stack, &first_face, &list.near_bits,
        &indices, &vertices, &control, &status, &tags};
    return uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && (control & 0x0f00) == 0x0200 && tags == 0xffff
        && prepare_list_data(uc, first_face, indices, vertices, status, NULL, false, false);
}

static bool store_list_locals(uc_engine *uc, uint32_t *locals)
{
    if (locals) {
        locals[LOCAL_PROCESSED] = list.processed;
        locals[LOCAL_INDICES] = list.indices;
        return true;
    }
    return uc_mem_write(uc, list.frame - 0x28, &list.processed, sizeof(list.processed)) == UC_ERR_OK
        && uc_mem_write(uc, list.frame - 0x1c, &list.indices, sizeof(list.indices)) == UC_ERR_OK;
}

static FaceListOutput resolve_list_output(bool private_output)
{
    if (!private_output)
        return (FaceListOutput){list_vertices, list_indices, vertex_count, list_near, list_xyz, list_rgba};
    return (FaceListOutput){
        .vertices = clip_image_pointer(&data_image, VERTEX_BUFFER, list.vertices * sizeof(*list_vertices)),
        .indices = clip_image_pointer(&data_image, INDEX_BUFFER, list.indices * sizeof(*list_indices)),
        .count = clip_image_pointer(&data_image, VERTEX_COUNT, sizeof(*vertex_count)),
        .near_plane = clip_image_pointer(&data_image, NEAR_PLANE, sizeof(*list_near)),
        .xyz = clip_image_pointer(&data_image, CACHE_XYZ_REF, sizeof(*list_xyz)),
        .rgba = clip_image_pointer(&data_image, CACHE_RGBA_REF, sizeof(*list_rgba)),
    };
}

static void publish_list(bool deferred, const FaceListOutput *output)
{
    if (!deferred) {
        memcpy(output->vertices, list.packed, list.vertices * sizeof(*list_vertices));
        memcpy(output->indices, list.triangles, list.indices * sizeof(*list_indices));
    }
#if VITA_GOG_TRACK_CACHE
    float near;
    memcpy(&near, &list.near_bits, sizeof(near));
    track_cache_offer(list.packed, list.triangles, list.vertices, list.indices, near);
#endif
#if VITA_GOG_RACE_PLAY
    static_track_list_ready(list.vertices, list.indices);
    hud_vertices = list.vertices;
    hud_indices = list.indices;
    hud_ready = hud_tagged;
    boonta_kind = list.boonta_kind;
    boonta_vertices = list.vertices;
    boonta_indices = list.indices;
#endif
    *output->count = list.vertices;
    *output->near_plane = list.near_bits;
    *output->xyz = list.xyz;
    *output->rgba = list.rgba;
    ++native_lists;
    native_list_faces += list.faces;
    native_list_vertices += list.vertices;
}

 #if VITA_GOG_RACE_LIST
bool face_list_recompiled(uc_engine *uc, FaceListState *state)
{
    const ListVerification *check = face_list_check();
    if (!check || !check->active || !face_list_accelerated(check)) {
        return false;
    }
    list.frame = state->frame;
    list.near_bits = state->near_bits;
    bool deferred = false;
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
    const uint64_t began = stat_clock();
    if (!state->private_output && deferred_pending) face_list_worker_draw(false, 0, 0, false);
#if !VITA_GOG_TRACK_CACHE
    if (!state->private_output && race && !hangar_preview && !hud_trace && !boonta_tracing && !face_pack_neon_enabled()
        && render_thread_face_lists() && !race_drive_native_models() && !race_drive_retained_track()) {
        deferred = prepare_list_data(uc, state->face, state->index_count, state->vertex_count, state->status,
            state->mapped_locals, true, false);
    }
#endif
#endif
    if (!deferred && !prepare_list_data(uc, state->face, state->index_count, state->vertex_count, state->status,
        state->mapped_locals, false, state->private_output)) {
#if VITA_GOG_RACE_PLAY
        report_list_refusal();
#endif
        return false;
    }
    const FaceListOutput output = resolve_list_output(state->private_output);
    if (!output.vertices || !output.indices || !output.count || !output.near_plane || !output.xyz || !output.rgba
        || !store_list_locals(uc, state->mapped_locals)) return false;
    publish_list(deferred, &output);
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
    if (deferred) {
        deferred_list.faces = deferred_faces;
        deferred_list.face_count = list.faces;
        deferred_list.vertex_count = list.vertices;
        deferred_list.index_count = list.indices;
        deferred_pending = true;
    }
    if (!hangar_preview) {
        ++timed_lists;
        timed_faces += list.faces;
        if (began) list_producer_us += sceKernelGetSystemTimeWide() - began;
    }
#endif
    state->face = list.next_face;
    state->vertex_count = list.vertices;
    state->index_count = list.indices;
    state->status = list.status;
    return true;
}
#endif

static void list_error(uc_engine *uc, const char *message)
{
    fprintf(report, "face_list_batch_error=%s\n", message);
    fflush(report);
    uc_emu_stop(uc);
}

static void on_list_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
#if VITA_GOG_TRACK_CACHE
    track_cache_start_list();
#endif
    ListVerification *check = face_list_check();
    const bool prepared = check && !check->failed && (!check->active || face_list_accelerated(check)) && prepare_list(uc);
    const uint8_t use_native = prepared && check->active;
    pending_list_check = prepared && !use_native ? check : NULL;
    if (use_native != list_mode && uc_mem_write(uc, LIST_MODE, &use_native, sizeof(use_native)) != UC_ERR_OK) {
        list_error(uc, "gate_write");
        return;
    }
    list_mode = use_native;
    if (!use_native) {
        ++original_lists;
        return;
    }
    const int regs[] = {UC_X86_REG_ESI, UC_X86_REG_ECX, UC_X86_REG_EDI, UC_X86_REG_FPSW};
    void *values[] = {&list.next_face, &list.vertices, &list.indices, &list.status};
    if (uc_reg_write_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || !store_list_locals(uc, NULL)) {
        list_error(uc, "state_write");
        return;
    }
    const FaceListOutput output = resolve_list_output(false);
    publish_list(false, &output);
}

static void on_list_reference(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    ListVerification *check = pending_list_check;
    if (!check) {
        return;
    }
    pending_list_check = NULL;
    const char *scope = check == &race_list_check ? "race" : "hangar";
    uint32_t next = 0, count = 0, indices = 0, frame_pointer = 0, sp = 0, processed = 0, stored_indices = 0;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_ESI, UC_X86_REG_ECX, UC_X86_REG_EDI, UC_X86_REG_EBP,
        UC_X86_REG_ESP, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&next, &count, &indices, &frame_pointer, &sp, &status, &tags};
    const bool state = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && uc_mem_read(uc, list.frame - 0x28, &processed, sizeof(processed)) == UC_ERR_OK
        && uc_mem_read(uc, list.frame - 0x1c, &stored_indices, sizeof(stored_indices)) == UC_ERR_OK
        && next == list.next_face && count == list.vertices && indices == list.indices
        && processed == list.processed && stored_indices == list.indices && frame_pointer == list.frame && sp == list.stack
        && *vertex_count == list.vertices && *list_near == list.near_bits && *list_xyz == list.xyz && *list_rgba == list.rgba;
    const bool vertices = memcmp(list_vertices, list.packed, list.vertices * sizeof(*list_vertices)) == 0;
    const bool triangles = memcmp(list_indices, list.triangles, list.indices * sizeof(*list_indices)) == 0;
    if (!state || !vertices || !triangles || status != list.status || tags != 0xffff) {
        check->failed = true;
        fprintf(report, "face_list_batch_verify=FAIL scope=%s lists=%u faces=%u state=%d vertices=%d triangles=%d"
            " count=%" PRIu32 "/%" PRIu32 " indices=%" PRIu32 "/%" PRIu32 " status=%04x/%04x tags=%04x\n",
            scope, check->lists, check->faces, state, vertices, triangles, count, list.vertices,
            indices, list.indices, status, list.status, tags);
    } else {
        ++check->lists;
        check->faces += list.faces;
        const bool race = check == &race_list_check;
        if (check->lists < (race ? VERIFY_LISTS : VERIFY_MENU_LISTS) || check->faces < (race ? VERIFY_LIST_FACES : VERIFY_MENU_FACES)) {
            return;
        }
        check->active = true;
        fprintf(report, "face_list_batch_verify=PASS scope=%s lists=%u faces=%u\n", scope, check->lists, check->faces);
    }
    fflush(report);
    bool finished = race_list_check.active || race_list_check.failed;
#if VITA_GOG_RACE_PLAY
    finished = finished && (hangar_list_check.active || hangar_list_check.failed);
#endif
    if (finished && uc_hook_del(uc, list_reference_hook) != UC_ERR_OK) {
        list_error(uc, "remove_reference_hook");
    }
}

static bool install_list_batch(uc_engine *uc)
{
    list_vertices = clip_image_pointer(&data_image, VERTEX_BUFFER, sizeof(list.packed));
    list_indices = clip_image_pointer(&data_image, INDEX_BUFFER, sizeof(list.triangles));
    list_near = clip_image_pointer(&data_image, NEAR_PLANE, sizeof(*list_near));
    list_xyz = clip_image_pointer(&data_image, CACHE_XYZ_REF, sizeof(*list_xyz));
    list_rgba = clip_image_pointer(&data_image, CACHE_RGBA_REF, sizeof(*list_rgba));
    // Start once per render batch, immediately before the normal near-plane store.
    const uint8_t displaced[] = {0x89, 0x15, 0xc0, 0x30, 0x54, 0x00};
    uint8_t original[sizeof(displaced)], jump[] = {0xe9, 0, 0, 0, 0, 0x90};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 12, 0x9d,
        0, 0, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0, 0x9d, 0xe9, 0, 0, 0, 0};
    const uint32_t mode = LIST_MODE, start = LIST_GATE - (LIST_ENTRY + 5);
    const uint32_t normal = LIST_ENTRY + sizeof(displaced) - (LIST_GATE + 22);
    const uint32_t submit = LIST_SUBMIT - (LIST_GATE + sizeof(gate));
    memcpy(jump + 1, &start, sizeof(start));
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 11, displaced, sizeof(displaced));
    memcpy(gate + 18, &normal, sizeof(normal));
    memcpy(gate + 24, &submit, sizeof(submit));
    uc_hook hook;
    return list_vertices && list_indices && list_near && list_xyz && list_rgba
        && uc_mem_read(uc, LIST_ENTRY, original, sizeof(original)) == UC_ERR_OK
        && memcmp(original, displaced, sizeof(displaced)) == 0
        && uc_mem_map(uc, LIST_GATE, PACK_PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, LIST_MODE, PACK_PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, LIST_GATE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, LIST_ENTRY, jump, sizeof(jump)) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_list_gate, NULL, LIST_GATE, LIST_GATE) == UC_ERR_OK
        && uc_hook_add(uc, &list_reference_hook, UC_HOOK_CODE, on_list_reference, NULL, LIST_SUBMIT, LIST_SUBMIT) == UC_ERR_OK;
}
#endif

bool face_pack_install(uc_engine *uc, FILE *log, ClipImage image)
{
    report = log;
#if VITA_GOG_RACE_PLAY
    const bool neon = sceIoRemove("ux0:/data/SW_RACER/face-pack-neon.txt") >= 0;
    face_pack_set_neon(neon);
    if (neon) fputs("face_pack_neon=enabled\n", log);
    const bool color_limit = sceIoRemove("ux0:/data/SW_RACER/face-pack-color-limit.txt") >= 0;
    face_pack_set_color_limit(color_limit);
    fprintf(log, "face_pack_colors=%s\n", color_limit ? "limit64" : "clamped");
    const bool scalar = sceIoRemove("ux0:/data/SW_RACER/face-pack-scalar.txt") >= 0;
    face_pack_set_scalar(scalar);
    fprintf(log, "face_pack_vertices=%s\n", scalar ? "scalar" : "regular");
#endif
    data_image = (ClipImage){clip_image_pointer(&image, DATA_BEGIN, DATA_END - DATA_BEGIN), DATA_BEGIN, DATA_END - DATA_BEGIN};
    if (!data_image.bytes) {
        return false;
    }
    vertex_count = clip_image_pointer(&data_image, VERTEX_COUNT, sizeof(*vertex_count));
    near_plane = clip_image_pointer(&data_image, NEAR_PLANE, sizeof(*near_plane));
    fog = clip_image_pointer(&data_image, FOG_SETTINGS, 3 * sizeof(*fog));

    // Both branches restore flags. The x86 path executes the two displaced instructions first.
    const uint8_t displaced[] = {0x8b, 0x45, 0xac, 0x25, 0x00, 0x02, 0x00, 0x00};
    uint8_t original[sizeof(displaced)], jump[] = {0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 14, 0x9d,
        0, 0, 0, 0, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0, 0x9d, 0xe9, 0, 0, 0, 0};
    const uint32_t mode = PACK_MODE, jump_into_gate = PACK_GATE - (PACK_ENTRY + 5);
    const uint32_t continue_original = PACK_ENTRY + sizeof(displaced) - (PACK_GATE + 24);
    const uint32_t continue_native = PACK_RESUME - (PACK_GATE + sizeof(gate));
    memcpy(jump + 1, &jump_into_gate, sizeof(jump_into_gate));
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 11, displaced, sizeof(displaced));
    memcpy(gate + 20, &continue_original, sizeof(continue_original));
    memcpy(gate + 26, &continue_native, sizeof(continue_native));
#if VITA_GOG_FACE_LIST_BATCH
    if (!install_list_batch(uc)) {
        return false;
    }
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
    face_stream_configure(neon);
#endif
#endif
    uc_hook entry, exit;
    pack_installed = vertex_count && near_plane && fog
        && uc_mem_read(uc, PACK_ENTRY, original, sizeof(original)) == UC_ERR_OK
        && memcmp(original, displaced, sizeof(original)) == 0
        && uc_mem_map(uc, PACK_GATE, PACK_PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, PACK_MODE, PACK_PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, PACK_GATE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, PACK_ENTRY, jump, sizeof(jump)) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_gate, NULL, PACK_GATE, PACK_GATE) == UC_ERR_OK
        && uc_hook_add(uc, &exit, UC_HOOK_CODE, on_resume, NULL, PACK_RESUME, PACK_RESUME) == UC_ERR_OK;
    return pack_installed;
}

void face_pack_race_start(void)
{
    race = true;
}

// 09.39: the face packs and the race face lists switch to native code only after their checks against the x86 path.
bool face_pack_verification_pending(void)
{
    if (!pack_installed || !race) return false;
    bool pending = !failed && verified < VERIFY_FACES;
#if VITA_GOG_FACE_LIST_BATCH
    pending = pending || (!race_list_check.active && !race_list_check.failed);
#endif
    return pending;
}

void face_pack_presented(bool driving)
{
#if VITA_GOG_RACE_PLAY
    static unsigned observed_frames;
    if ((++observed_frames & 127) == 0 && face_pack_neon_vertices()) {
        fprintf(report, "face_pack_neon_vertices=%u frame=%u\n", face_pack_neon_vertices(), observed_frames);
    }
#endif
    if (driving) {
        fprintf(report, "face_pack_frame arm=%u x86=%u vertices=%u checked=%u\n",
            frame_native, frame_fallback, frame_vertices, verified);
    }
#if VITA_GOG_FACE_LIST_BATCH
    if (driving) {
        fprintf(report, "face_list_batch_frame arm=%u x86=%u faces=%u vertices=%u\n",
            native_lists, original_lists, native_list_faces, native_list_vertices);
    }
#if VITA_GOG_RACE_PLAY
    if (hangar_preview) {
        fprintf(report, "hangar_pack_batches arm=%u x86=%u faces=%u verified=%u\n",
            native_lists, original_lists, native_list_faces, hangar_list_check.active);
    }
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
    face_stream_present();
    const unsigned list_frame = race_drive_boonta_frame();
    if (list_frame && timed_lists)
        fprintf(report, "face_list_producer frame=%u lists=%u faces=%u queued_lists=%u queued_faces=%u"
            " queued_hud_lists=%u queued_hud_faces=%u us=%" PRIu64 "\n",
            list_frame, timed_lists, timed_faces, queued_lists, queued_faces, queued_hud_lists, queued_hud_faces, list_producer_us);
    timed_lists = timed_faces = queued_lists = queued_faces = queued_hud_lists = queued_hud_faces = 0;
    list_producer_us = 0;
#endif
    native_lists = original_lists = native_list_faces = native_list_vertices = 0;
#endif
    frame_native = frame_fallback = frame_vertices = 0;
}
