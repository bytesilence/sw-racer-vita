#include "clip_geometry.h"
#if VITA_GOG_RACE_PLAY
#include "race_tick.h"
#endif

#include <string.h>

#include "cpu.h"

void L_0049C9F0(CPU *cpu, uint32_t scratch[9]);

void *clip_image_pointer(const ClipImage *image, uint32_t address, size_t size)
{
#if VITA_GOG_RACE_PLAY
    if (__builtin_expect(race_tick_scene_scratch_live, false)) {
        void *scene = race_tick_scene_scratch_at(address, size);
        if (scene) return scene;
    }
#endif
    if (!image || address < image->base) {
        return NULL;
    }
    const uint32_t offset = address - image->base;
    return offset <= image->size && size <= image->size - offset ? image->bytes + offset : NULL;
}

bool clip_read_guest(uc_engine *uc, const ClipImage *image, uint32_t address, void *out, size_t size)
{
#if VITA_GOG_RACE_PLAY
    // CPU2's whole picture (stage B): a read must not count as a write of the page, each one costs a copy and a comparison.
    const void *mapped = race_tick_scene_image_read(address, size);
    if (!mapped) mapped = clip_image_pointer(image, address, size);
#else
    const void *mapped = clip_image_pointer(image, address, size);
#endif
    if (mapped) {
        memcpy(out, mapped, size);
        return true;
    }
#if VITA_GOG_RACE_PLAY
    if (race_tick_scene_tail_producer()) {
        const void *owned = race_tick_mapped_read(address, size);
        if (!owned) return false;
        memcpy(out, owned, size);
        return true;
    }
#endif
    return uc_mem_read(uc, address, out, size) == UC_ERR_OK;
}

static bool read_element(uc_engine *uc, const ClipImage *image, uint32_t base, uint32_t index,
    void *out, size_t size, ClipRange *source)
{
    const uint64_t address = (uint64_t)base + (uint64_t)index * size;
    if (base == 0 || address + size > UINT64_C(0x100000000)
        || !clip_read_guest(uc, image, (uint32_t)address, out, size)) {
        return false;
    }
    if (source != NULL) {
        if (address < source->start) {
            source->start = address;
        }
        if (address + size > source->end) {
            source->end = address + size;
        }
    }
    return true;
}

bool clip_read_positions(uc_engine *uc, const ClipImage *image, const ClipStreams *input,
    ClipGeometry *geometry, uint32_t indices[CLIP_INPUT_LIMIT], ClipRange *source)
{
    if (input->count == 0 || input->count > CLIP_INPUT_LIMIT
        || !clip_read_guest(uc, image, input->xyz_indices, indices, input->count * sizeof(*indices))) {
        return false;
    }
    for (unsigned i = 0; i < input->count; ++i) {
        if (!read_element(uc, image, input->xyz, indices[i], geometry->xyz[i], sizeof(geometry->xyz[i]), source)) {
            return false;
        }
    }
    geometry->count = input->count;
    return true;
}

bool clip_read_attributes(uc_engine *uc, const ClipImage *image, const ClipStreams *input,
    ClipGeometry *geometry, const uint32_t indices[CLIP_INPUT_LIMIT], ClipRange sources[2])
{
    uint32_t uv_indices[CLIP_INPUT_LIMIT];
    if (input->count == 0 || input->count > CLIP_INPUT_LIMIT
        || !clip_read_guest(uc, image, input->uv_indices, uv_indices, input->count * sizeof(*uv_indices))) {
        return false;
    }
    for (unsigned i = 0; i < input->count; ++i) {
        if (!read_element(uc, image, input->uv, uv_indices[i], geometry->uv[i], sizeof(geometry->uv[i]), sources)
            || !read_element(uc, image, input->light, indices[i], geometry->light[i],
                sizeof(geometry->light[i]), sources ? sources + 1 : NULL)) {
            return false;
        }
    }
    return true;
}

bool clip_read_geometry(uc_engine *uc, const ClipImage *image, const ClipStreams *input,
    ClipGeometry *geometry, ClipRange sources[3])
{
    uint32_t indices[CLIP_INPUT_LIMIT];
    return clip_read_positions(uc, image, input, geometry, indices, sources)
        && clip_read_attributes(uc, image, input, geometry, indices, sources ? sources + 1 : NULL);
}

typedef enum { NONE_INSIDE, FIRST_INSIDE, OTHER_INSIDE } PlaneResult;

static PlaneResult plane_keeps_face(const ClipGeometry *geometry, unsigned axis, float plane,
    bool sloped, bool lower, uint16_t *status)
{
    // GOG compares vertex zero first and the remaining vertices in reverse order.
    for (unsigned i = 0; i < geometry->count; ++i) {
        const float *point = geometry->xyz[i == 0 ? 0 : geometry->count - i];
        const double limit = sloped ? (double)point[1] * plane : plane;
        const double coordinate = point[axis];
        const int order = (coordinate > limit) - (coordinate < limit);
        const int x87_order = sloped && i != 0 ? -order : order;
        *status = x87_order < 0 ? 0x0100 : x87_order == 0 ? 0x4000 : 0;
        if (lower ? order >= 0 : order <= 0) {
            return i == 0 ? FIRST_INSIDE : OTHER_INSIDE;
        }
    }
    return NONE_INSIDE;
}

bool clip_frustum_keeps_face(const ClipGeometry *geometry, const ClipFrustum *frustum, uint16_t *status)
{
    // The original skips the opposing plane after accepting a later vertex on the first plane.
    const PlaneResult near = plane_keeps_face(geometry, 1, frustum->near_y, false, true, status);
    if (near == NONE_INSIDE || (near == FIRST_INSIDE && frustum->far_enabled
        && plane_keeps_face(geometry, 1, frustum->far_y, false, false, status) == NONE_INSIDE)) {
        return false;
    }
    const PlaneResult left = plane_keeps_face(geometry, 0, frustum->min_x, true, true, status);
    if (left == NONE_INSIDE || (left == FIRST_INSIDE
        && plane_keeps_face(geometry, 0, frustum->max_x, true, false, status) == NONE_INSIDE)) {
        return false;
    }
    const PlaneResult top = plane_keeps_face(geometry, 2, frustum->max_z, true, false, status);
    return top == OTHER_INSIDE || (top == FIRST_INSIDE
        && plane_keeps_face(geometry, 2, frustum->min_z, true, true, status) != NONE_INSIDE);
}

uint16_t clip_lift(const ClipGeometry *input, ClipResult *output)
{
    // The original advances the index pointer at the end of its final iteration.
    static const uint32_t indices[CLIP_INPUT_LIMIT + 1] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0};
    ClipStreams in = {input->count, (uintptr_t)indices, (uintptr_t)indices,
        (uintptr_t)input->xyz, (uintptr_t)input->uv, (uintptr_t)input->light};
    ClipStreams destination = {0, 0, 0, (uintptr_t)output->xyz, (uintptr_t)output->uv, (uintptr_t)output->light};
    // Leave space below ESP for the original prologue and local variables.
    uint32_t stack[20] = {[17] = (uintptr_t)input->plane, [18] = (uintptr_t)&in, [19] = (uintptr_t)&destination};
    CPU cpu = {.esp = (uintptr_t)&stack[16]};
    uint32_t scratch[9] = {0};
    L_0049C9F0(&cpu, scratch);
    output->count = cpu.eax;
    output->status = scratch[0];
    return cpu.fpu_sw;
}
