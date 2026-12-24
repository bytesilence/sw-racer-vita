#include "menu_quad.h"

#include "gog_start.h"
#include "race_tick.h"
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST && VITA_GOG_RACE_PLAY
#include "face_pack_live.h"
#endif

#include <inttypes.h>
#include <math.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <string.h>

enum {
    CAMERA = 0x00df7f2c, CURRENT_COLOR = 0x00e37530, CURRENT_MATERIAL = 0x00e996a4,
    FACE_COUNT = 0x006930c8, FACE_CACHE = 0x005330c0, CURSORS = 0x00deb0f0,
    XY_STREAM = 0x009630d0, UV_STREAM = 0x00a530d8, COLOR_STREAM = 0x005430c8,
    FACE_LIMIT = 1024, CURSOR_LIMIT = 0x14000, CACHE_SIZE = 256, VERIFY_QUADS = 32,
    FPU_COMPARE_AND_ROUND_UP = 0x4700, ARITHMETIC_FLAGS = 0x08d5,
    GLYPH_ENTRY = 0x0042d990, GLYPH_BOUNDS = 0x0050c09c, GLYPH_HALF = 0x0050c0ac,
    GLYPH_CLIPPING = 0x0050c0b0, GLYPH_FONT_MODE = 0x0050c0c8, GLYPH_CLIP = 0x00e99750,
    GLYPH_DISPLAY_WIDTH = 0x00ec86c4, GLYPH_DISPLAY_HEIGHT = 0x00ec85e8, VERIFY_GLYPHS = 64,
};

typedef struct {
    uint32_t args[8], near_bits;
} QuadKey;

typedef struct {
    QuadKey key;
    float xyz[4][3];
    uint32_t uv[4][2];
    bool valid;
} QuadGeometry;

typedef struct {
    uint32_t face, cursor[3], stack;
    uint32_t scratch[4];
    MenuQuadRegisters registers;
    uint32_t face_words[16], color[4][4];
    const QuadGeometry *geometry;
} QuadCommit;

static QuadGeometry geometry_cache[CACHE_SIZE];
static QuadCommit expected;
static FILE *report;
static bool enabled, menu_enabled, active, race_hud_active, checking, rejected;
static unsigned checked, native, arm_calls, reused, misses, fallback, frames;
static int previous_screen = -1;

static struct {
    QuadCommit quad;
    int16_t bounds[4];
    uint32_t resume;
} glyph_expected;
static bool glyph_scope, glyph_pending, glyph_rejected;
static unsigned glyph_checked, glyph_native;

static bool read32(uint32_t address, uint32_t *value)
{
    const void *data = race_tick_mapped_read(address, sizeof(*value));
    if (!data) return false;
    memcpy(value, data, sizeof(*value));
    return true;
}

static const QuadGeometry *quad_geometry(const QuadKey *key)
{
    uint32_t hash = key->near_bits;
    for (unsigned i = 0; i < 8; ++i) hash = (hash ^ key->args[i]) * UINT32_C(16777619);
    QuadGeometry *item = &geometry_cache[(hash ^ (hash >> 16)) % CACHE_SIZE];
    if (item->valid && !memcmp(&item->key, key, sizeof(*key))) {
        ++reused;
        return item;
    }

    ++misses;
    float z;
    memcpy(&z, &key->near_bits, sizeof(z));
    const float x0 = (int16_t)key->args[0], y0 = (int16_t)key->args[1];
    const float x1 = (int16_t)key->args[2], y1 = (int16_t)key->args[3];
    *item = (QuadGeometry){.key = *key, .valid = true,
        .xyz = {{x0, y0, z}, {x0, y1, z}, {x1, y1, z}, {x1, y0, z}},
        .uv = {{key->args[4], key->args[5]}, {key->args[4], key->args[7]},
            {key->args[6], key->args[7]}, {key->args[6], key->args[5]}}};
    return item;
}

static uint32_t add_stack_flags(uint32_t flags, uint32_t before, uint32_t add)
{
    const uint32_t after = before + add;
    const uint32_t parity = !__builtin_parity(after & 0xff) << 2;
    const uint32_t aux = (before ^ after ^ add) & 0x10;
    const uint32_t sign = (after >> 24) & 0x80;
    const uint32_t overflow = ((~before & (before ^ after)) >> 20) & 0x800;
    return (flags & ~ARITHMETIC_FLAGS) | parity | aux | sign | overflow | (after < before)
        | ((after == 0) << 6);
}

static bool plan_quad_words(QuadCommit *job, uint32_t sp, uint32_t flags, uint16_t status, uint16_t control,
    const uint32_t args[8])
{
    if ((flags & 0x400) || (control & 0x0c00) || (status & 0x3800) || sp < 32 || (sp & 3)) return false;
    uint32_t camera, frustum, material, count;
    QuadKey key;
    if (!read32(CAMERA, &camera) || !camera || !read32(camera + 0x48, &frustum)
        || !frustum || !read32(frustum + 4, &key.near_bits) || !read32(CURRENT_MATERIAL, &material)
        || !read32(FACE_COUNT, &count) || count >= FACE_LIMIT) return false;
    float z;
    memcpy(&z, &key.near_bits, sizeof(z));
    if (!(z >= 0x1p-16f && z <= 1048576.0f)) return false;
    memcpy(key.args, args, sizeof(key.args));
    const uint32_t *cursor = race_tick_mapped_read(CURSORS, 3 * sizeof(*cursor));
    const uint32_t *color = race_tick_mapped_read(CURRENT_COLOR, 4 * sizeof(*color));
    if (!cursor || !color) return false;
    for (unsigned i = 0; i < 3; ++i) {
        if (cursor[i] > CURSOR_LIMIT - 80) return false;
    }
    const unsigned xyz = XY_STREAM + cursor[0] * 12, uv = UV_STREAM + cursor[1] * 8;
    const unsigned rgba = COLOR_STREAM + cursor[2] * 16;
    job->face = count;
    job->stack = sp;
    memcpy(job->cursor, cursor, sizeof(job->cursor));
    const uint32_t address = FACE_CACHE + count * 64;
    const void *old_face = race_tick_mapped_read(address, sizeof(job->face_words));
    if (!old_face) return false;
    memcpy(job->face_words, old_face, sizeof(job->face_words));
    job->geometry = quad_geometry(&key);
    const uint32_t head[9] = {0x2e, 1, 4, job->face_words[3], xyz, uv, rgba, material, 0};
    memcpy(job->face_words, head, sizeof(head));
    job->face_words[13] = key.near_bits;
    job->face_words[14] = job->face_words[15] = 0;
    for (unsigned i = 0; i < 4; ++i) memcpy(job->color[i], color, sizeof(job->color[i]));
    memcpy(&job->scratch[0], &job->geometry->xyz[2][0], sizeof(uint32_t));
    memcpy(&job->scratch[1], &job->geometry->xyz[0][1], sizeof(uint32_t));
    job->scratch[2] = args[2];
    job->scratch[3] = (int32_t)(int16_t)args[2];
    job->registers = (MenuQuadRegisters){.eax = 1, .ecx = xyz + 56, .esp = sp + 4,
        .flags = add_stack_flags(flags, sp - 24, 8), .status = (status & ~FPU_COMPARE_AND_ROUND_UP) | 0x4000};
    return true;
}

static bool plan_quad(QuadCommit *job, uint32_t sp, uint32_t flags, uint16_t status, uint16_t control)
{
    const uint32_t *call = race_tick_mapped_read(sp, 9 * sizeof(*call));
    return call && call[0] == MENU_QUAD_RETURN && plan_quad_words(job, sp, flags, status, control, call + 1);
}

static bool same_guest(uint32_t address, const void *value, size_t size)
{
    const void *data = race_tick_mapped_read(address, size);
    return data && !memcmp(data, value, size);
}

static void verify_quad_output(const MenuQuadRegisters *actual)
{
    if (!checking || actual->esp != expected.registers.esp) return;
    checking = false;
    const QuadCommit *job = &expected;
    const QuadGeometry *geometry = job->geometry;
    const MenuQuadRegisters *wanted = &job->registers;
    uint32_t count;
    const uint32_t cursor[] = {job->cursor[0] + 4, job->cursor[1] + 4, job->cursor[2] + 4};
    const bool state = read32(FACE_COUNT, &count) && count == job->face + 1 && same_guest(CURSORS, cursor, sizeof(cursor))
        && same_guest(FACE_CACHE + job->face * 64, job->face_words, sizeof(job->face_words));
    const bool streams = same_guest(job->face_words[4], geometry->xyz, sizeof(geometry->xyz))
        && same_guest(job->face_words[5], geometry->uv, sizeof(geometry->uv))
        && same_guest(job->face_words[6], job->color, sizeof(job->color));
    const bool regs = actual->eax == wanted->eax && actual->ecx == wanted->ecx && actual->edx == wanted->edx
        && actual->status == wanted->status && !((actual->flags ^ wanted->flags) & ARITHMETIC_FLAGS);
    const bool scratch = same_guest(job->stack + 4, job->scratch, sizeof(job->scratch));
    if (!(state && streams && regs && scratch)) {
        rejected = true;
        fprintf(report, "menu_quad_verify=FAIL checked=%u cache=%u streams=%u regs=%u scratch=%u\n",
            checked, state, streams, regs, scratch);
        if (!regs) {
            fprintf(report, "menu_quad_registers expected=%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32
                "/%08" PRIx32 "/%04x actual=%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32
                "/%08" PRIx32 "/%04x\n", wanted->eax, wanted->ecx, wanted->edx, wanted->esp,
                wanted->flags, wanted->status, actual->eax, actual->ecx, actual->edx,
                actual->esp, actual->flags, actual->status);
        }
    } else if (++checked == VERIFY_QUADS) {
        fprintf(report, "menu_quad_verify=PASS checked=%u\n", checked);
    }
}

static bool write_quad(const QuadCommit *job, bool write_scratch)
{
    const QuadGeometry *geometry = job->geometry;
    void *face = race_tick_mapped_write(FACE_CACHE + job->face * 64, sizeof(job->face_words));
    void *xyz = race_tick_mapped_write(job->face_words[4], sizeof(geometry->xyz));
    void *uv = race_tick_mapped_write(job->face_words[5], sizeof(geometry->uv));
    void *color = race_tick_mapped_write(job->face_words[6], sizeof(job->color));
    void *scratch = write_scratch ? race_tick_mapped_write(job->stack + 4, sizeof(job->scratch)) : NULL;
    uint32_t *count = race_tick_mapped_write(FACE_COUNT, sizeof(*count));
    uint32_t *cursor = race_tick_mapped_write(CURSORS, sizeof(job->cursor));
    if (!face || !xyz || !uv || !color || (write_scratch && !scratch) || !count || !cursor) {
        ++fallback;
        return false;
    }
    memcpy(face, job->face_words, sizeof(job->face_words));
    memcpy(xyz, geometry->xyz, sizeof(geometry->xyz));
    memcpy(uv, geometry->uv, sizeof(geometry->uv));
    memcpy(color, job->color, sizeof(job->color));
    if (write_scratch) memcpy(scratch, job->scratch, sizeof(job->scratch));
    for (unsigned i = 0; i < 3; ++i) cursor[i] = job->cursor[i] + 4;
    *count = job->face + 1;
    if (write_scratch) ++native;
    return true;
}

static bool prepare_quad(uint32_t esp, uint32_t flags, uint16_t status, uint16_t control, bool fpu_empty)
{
    if ((!active && !race_hud_active) || rejected || checking) return false;
    if (!fpu_empty || !plan_quad(&expected, esp, flags, status, control)) {
        ++fallback;
        return false;
    }
    if (checked == VERIFY_QUADS) return true;
    checking = true;
    return false;
}

bool menu_quad_arm_boundary(uint32_t address)
{
    return (active || race_hud_active) && !rejected && (address == MENU_QUAD_ENTRY || address == MENU_QUAD_RETURN);
}

bool menu_quad_arm(uint32_t address, MenuQuadRegisters *registers, uint16_t control, bool fpu_empty)
{
    if (address == MENU_QUAD_RETURN) {
        verify_quad_output(registers);
        return false;
    }
    ++arm_calls;
    if (!prepare_quad(registers->esp, registers->flags, registers->status, control, fpu_empty)
        || !write_quad(&expected, true)) return false;
    *registers = expected.registers;
    return true;
}

bool menu_quad_install(uc_engine *uc, FILE *log)
{
    const bool requested = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/menu-quad.txt") >= 0;
    report = log;
    SceIoStat marker;
    const bool race_requested = gog_isolated_saves
        && sceIoGetstat("ux0:/data/SW_RACER/race-hud-native.txt", &marker) >= 0;
    menu_enabled = !gog_headless_benchmark || requested;
    if (!menu_enabled && !race_requested) return true;
    static const uint8_t call_bytes[] = {0xe8, 0xe1, 0x4b, 0x00, 0x00};
    uint8_t actual[sizeof(call_bytes)];
    enabled = uc_mem_read(uc, MENU_QUAD_RETURN - sizeof(call_bytes), actual, sizeof(actual)) == UC_ERR_OK
        && !memcmp(actual, call_bytes, sizeof(actual));
    fprintf(log, "menu_quad=%s\n", enabled ? "trial" : "reference");
    return enabled || !requested;
}

void menu_quad_frame(int screen, bool driving)
{
    if (!enabled) return;
    if (screen != previous_screen || ++frames % 64 == 0) {
        fprintf(report, "menu_quad_stats previous=%d next=%d native=%u arm_calls=%u arm_native=%u"
            " cache_hits=%u cache_misses=%u fallback=%u verified=%u\n",
            previous_screen, screen, native, arm_calls, native, reused, misses, fallback, checked);
    }
    previous_screen = screen;
    active = menu_enabled && !driving && (screen == 1 || screen == 9 || screen == 12);
}

void menu_quad_race_hud(bool active_in_race)
{
    race_hud_active = enabled && active_in_race;
}

unsigned menu_quad_native_count(void)
{
    return native;
}

static bool plan_glyph(const MenuQuadRegisters *state, uint16_t control)
{
    const uint32_t *call = race_tick_mapped_read(state->esp, 9 * sizeof(*call));
    uint32_t width, height, font_mode, half, clip;
    if (!call || call[0] < 0x0042e400 || call[0] > 0x0042f400
        || !read32(GLYPH_DISPLAY_WIDTH, &width) || width != 640
        || !read32(GLYPH_DISPLAY_HEIGHT, &height) || height != 480
        || !read32(GLYPH_HALF, &half) || !read32(GLYPH_CLIPPING, &clip)
        || !read32(GLYPH_FONT_MODE, &font_mode)) return false;
    const int16_t *previous = race_tick_mapped_read(GLYPH_BOUNDS, 4 * sizeof(uint32_t));
    if (!previous) return false;

    const int x = (int16_t)(call[1] - call[3]), y = (int16_t)(call[2] - call[4]);
    const int right = (int16_t)(call[1] - call[3] + call[5]);
    const int bottom = (int16_t)(call[2] - call[4] + call[6]);
    if (x < -1024 || y < -1024 || right > 1024 || bottom > 1024 || x >= right || y >= bottom) return false;
    int16_t *bounds = glyph_expected.bounds;
    const bool first = previous[2] > previous[6];
    bounds[0] = first || y * 2 < previous[0] ? y * 2 : previous[0];
    bounds[1] = first || x * 2 < previous[2] ? x * 2 : previous[2];
    bounds[2] = first || bottom * 2 > previous[4] ? bottom * 2 : previous[4];
    bounds[3] = first || right * 2 > previous[6] ? right * 2 : previous[6];

    const int scale = (half & 255) ? 1 : 2;
    uint32_t args[8] = {x * scale, y * scale, right * scale, bottom * scale};
    if (clip & 255) {
        const int32_t *box = race_tick_mapped_read(GLYPH_CLIP, 4 * sizeof(*box));
        if (!box || x * scale < box[0] || y * scale < box[1] || right * scale > box[2]
            || bottom * scale > box[3]) return false;
    }
    const int u = (int16_t)call[7], v = (int16_t)call[8];
    float texcoord[4] = {u / 64.0f, v / 128.0f,
        (u + (int16_t)call[5]) / 64.0f, (v + (int16_t)call[6]) / 128.0f};
    if (font_mode == 0xbf) {
        const float first_u = texcoord[0], first_v = texcoord[1];
        texcoord[0] = texcoord[2];
        texcoord[1] = texcoord[3];
        texcoord[2] = first_u;
        texcoord[3] = first_v;
    }
    memcpy(args + 4, texcoord, sizeof(texcoord));
    if (!plan_quad_words(&glyph_expected.quad, state->esp - 76, state->flags, state->status, control, args)) return false;
    glyph_expected.resume = call[0];
    glyph_expected.quad.registers.esp = state->esp + 4;
    glyph_expected.quad.registers.flags = add_stack_flags(state->flags, state->esp - 24, 24);
    return true;
}

static void verify_glyph(const MenuQuadRegisters *actual)
{
    const QuadCommit *quad = &glyph_expected.quad;
    const MenuQuadRegisters *wanted = &quad->registers;
    if (actual->esp != wanted->esp) return;
    glyph_pending = false;
    const uint32_t cursor[] = {quad->cursor[0] + 4, quad->cursor[1] + 4, quad->cursor[2] + 4};
    const uint32_t faces = quad->face + 1;
    const bool state = same_guest(FACE_COUNT, &faces, sizeof(faces)) && same_guest(CURSORS, cursor, sizeof(cursor))
        && same_guest(FACE_CACHE + quad->face * 64, quad->face_words, sizeof(quad->face_words));
    bool bounds = true;
    for (unsigned i = 0; i < 4; ++i)
        bounds &= same_guest(GLYPH_BOUNDS + i * 4, &glyph_expected.bounds[i], sizeof(glyph_expected.bounds[i]));
    const bool geometry = same_guest(quad->face_words[4], quad->geometry->xyz, sizeof(quad->geometry->xyz))
        && same_guest(quad->face_words[5], quad->geometry->uv, sizeof(quad->geometry->uv))
        && same_guest(quad->face_words[6], quad->color, sizeof(quad->color));
    const bool registers = actual->eax == wanted->eax && actual->ecx == wanted->ecx && actual->edx == wanted->edx
        && actual->status == wanted->status && !((actual->flags ^ wanted->flags) & ARITHMETIC_FLAGS);
    glyph_rejected = !(state && bounds && geometry && registers);
    if (glyph_rejected || ++glyph_checked == VERIFY_GLYPHS)
        fprintf(report, "race_hud_glyph_verify=%s checked=%u state=%u bounds=%u geometry=%u registers=%u\n",
            glyph_rejected ? "FAIL" : "PASS", glyph_checked, state, bounds, geometry, registers);
}

void menu_quad_hud_glyphs(bool active_in_hud)
{
    glyph_scope = active_in_hud;
    if (!glyph_scope) glyph_pending = false;
}

bool menu_quad_glyph_boundary(uint32_t address)
{
    return glyph_scope && !glyph_rejected && (address == GLYPH_ENTRY || (glyph_pending && address == glyph_expected.resume));
}

bool menu_quad_glyph(uint32_t address, MenuQuadRegisters *registers, uint16_t control, bool fpu_empty, uint32_t *resume)
{
    if (address != GLYPH_ENTRY) {
        verify_glyph(registers);
        return false;
    }
    if (!fpu_empty || glyph_pending || !plan_glyph(registers, control)) return false;
    if (glyph_checked < VERIFY_GLYPHS) {
        glyph_pending = true;
        return false;
    }
    int16_t *bounds = race_tick_mapped_write(GLYPH_BOUNDS, 4 * sizeof(uint32_t));
    if (!bounds || !write_quad(&glyph_expected.quad, false)) return false;
    for (unsigned i = 0; i < 4; ++i) bounds[i * 2] = glyph_expected.bounds[i];
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST && VITA_GOG_RACE_PLAY
    face_pack_hud_quad_note(glyph_expected.quad.face_words[4]);
#endif
    *registers = glyph_expected.quad.registers;
    *resume = glyph_expected.resume;
    ++glyph_native;
    return true;
}

unsigned menu_quad_glyph_count(void)
{
    return glyph_native;
}
