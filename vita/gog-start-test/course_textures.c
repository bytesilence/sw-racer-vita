#include "course_textures.h"

#include <inttypes.h>
#include <malloc.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>

#include "vita_graphics.h"

enum {
    TABLE = 0xe93860, TABLE_COUNT = 0x6a4,  // where the game keeps each texture of the loaded models: address of a pointer to its material
    MATERIAL_FORMAT = 0x7c, MATERIAL_TEXTURE = 0x90,  // RdMaterial
    TEXTURE_SOURCE = 0x7c, TEXTURE_CACHED = 0x80,  // tSystemTexture, 0x84: bytes
    CACHE_DEVICE = 0x52e618, DEVICE_LEFT = 0x138,  // what the game may still use for its copies; with less it throws out others (0x48bb50)
    MEGABYTE = 1024 * 1024,
    // What has to be left behind the copies of a course. 29 December: 31, 10 and 19 MB were free in the fullest moment of a race.
    GAME_LEFT = 4 * MEGABYTE, GPU_LEFT = 4 * MEGABYTE, MAIN_LEFT = 8 * MEGABYTE, SURFACES_LEFT = 256,
};
_Static_assert(MATERIAL_TEXTURE - MATERIAL_FORMAT == 5 * sizeof(uint32_t) && TEXTURE_CACHED - TEXTURE_SOURCE == sizeof(uint32_t),
    "read in one piece");

extern unsigned int _newlib_heap_size_user;  // main.c

static FILE *report;
static bool off;

static bool words(uc_engine *uc, uint32_t address, uint32_t *out, unsigned count)
{
    return uc_mem_read(uc, address, out, count * sizeof(*out)) == UC_ERR_OK;
}

// Which memory is too small for all of them, NULL: there is room.
static const char *no_room(uc_engine *uc, const Win32Draw *draw, unsigned count, uint32_t bytes)
{
    uint32_t device, left;
    if (!words(uc, CACHE_DEVICE, &device, 1) || !device || !words(uc, device + DEVICE_LEFT, &left, 1) || left < bytes + GAME_LEFT)
        return "game";
    if (draw->live_surfaces + count + SURFACES_LEFT > WIN32_DRAW_SURFACE_COUNT) return "surfaces";
    const struct mallinfo heap = mallinfo();
    const unsigned used = (unsigned)heap.uordblks;
    if (used > _newlib_heap_size_user || _newlib_heap_size_user - used < bytes + MAIN_LEFT) return "main";
    // An upload that fails stops the render thread for good (render_thread.c, render_failed): never try one that might.
    return vita_graphics_texture_room() < bytes + GPU_LEFT ? "gpu" : NULL;
}

void course_textures_open(FILE *log)
{
    report = log;
    off = sceIoRemove("ux0:/data/SW_RACER/course-textures-off.txt") >= 0;
    fprintf(log, "course_textures=%s\n", off ? "first_draw" : "load");
}

void course_textures_load(uc_engine *uc, Win32Draw *draw, CourseTexturesRun run, void *owner, unsigned load)
{
    static uint32_t table[TABLE_COUNT];
    static CourseTexture list[TABLE_COUNT];
    if (off || !words(uc, TABLE, table, TABLE_COUNT)) return;
    const uint64_t began = sceKernelGetSystemTimeWide();
    unsigned all = 0, there = 0, without_source = 0, count = 0, loaded = 0;
    uint32_t bytes = 0;
    for (unsigned i = 0; i < TABLE_COUNT; ++i) {
        uint32_t material, from_format[6], from_source[3];
        if (!table[i] || !words(uc, table[i], &material, 1) || !material || !words(uc, material + MATERIAL_FORMAT, from_format, 6)
            || !from_format[5] || !words(uc, from_format[5] + TEXTURE_SOURCE, from_source, 3)) continue;
        ++all;
        there += from_source[1] != 0;
        without_source += !from_source[0];
        if (from_source[1] || !from_source[0]) continue;
        const CourseTexture texture = {.texture = from_format[5], .format = from_format[0], .source = from_source[0],
            .bytes = from_source[2]};
        // A second copy of the same texture would never be released.
        unsigned same = 0;
        while (same < count && list[same].texture != texture.texture) ++same;
        if (same < count) continue;
        list[count++] = texture;
        bytes += texture.bytes;
    }
    const char *stopped = count ? no_room(uc, draw, count, bytes) : NULL;
    const uint64_t looked = sceKernelGetSystemTimeWide();
    for (unsigned first = 0; first < count && !stopped; first += COURSE_TEXTURES_AT_ONCE) {
        const unsigned part = count - first < COURSE_TEXTURES_AT_ONCE ? count - first : COURSE_TEXTURES_AT_ONCE;
        if (!run(uc, owner, list + first, part)) {
            stopped = "call";
            off = true;
        }
        for (unsigned i = first; i < first + part; ++i) {
            uint32_t copy = 0;
            if (!words(uc, list[i].texture + TEXTURE_CACHED, &copy, 1) || !copy) {
                if (!stopped) stopped = "no_copy";
            } else if (win32_draw_early_texture(draw, list[i].source, copy)) {
                ++loaded;
            } else if (!stopped) {
                stopped = "gpu_copy";
            }
        }
    }
    const uint64_t ended = sceKernelGetSystemTimeWide();
    fprintf(report, "course_textures load=%u textures=%u there=%u without_source=%u wanted=%u loaded=%u kb=%" PRIu32 " us=%" PRIu64
        " look_us=%" PRIu64 " surfaces=%u edited_later=%u stopped=%s\n", load, all, there, without_source, count, loaded, bytes / 1024,
        ended - began, looked - began, draw->live_surfaces, draw->early_edits, stopped ? stopped : "-");
}
