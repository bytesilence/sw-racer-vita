#include "light_geometry.h"

#include "cpu.h"

void L_00490550(CPU *cpu, const void *camera);

bool light_read_mesh(uc_engine *uc, const ClipImage *image, const LightCall *call, LightMesh *mesh)
{
    uint32_t camera;
    if (call->count == 0 || call->count > MAX_POINTS || call->light_count == 0 || call->light_count > MAX_LIGHTS
        || !clip_read_guest(uc, image, CAMERA_REF, &camera, sizeof(camera))
        || camera == 0 || camera > UINT32_MAX - CAMERA_AMBIENT - 12
        || !clip_read_guest(uc, image, camera + CAMERA_AMBIENT, mesh->camera + CAMERA_AMBIENT / sizeof(float), 12)
        || !clip_read_guest(uc, image, call->lights, mesh->light_addresses, call->light_count * sizeof(uint32_t))
        || !clip_read_guest(uc, image, call->vectors, mesh->vectors, call->light_count * sizeof(mesh->vectors[0]))
        || !clip_read_guest(uc, image, call->normals, mesh->normals, call->count * sizeof(mesh->normals[0]))
        || !clip_read_guest(uc, image, call->xyz, mesh->xyz, call->count * sizeof(mesh->xyz[0]))
        || !clip_read_guest(uc, image, call->base_color, mesh->base_color, call->count * sizeof(mesh->base_color[0]))) {
        return false;
    }
    for (uint32_t i = 0; i < call->light_count; ++i) {
        if (!clip_read_guest(uc, image, mesh->light_addresses[i], mesh->light[i], sizeof(mesh->light[i]))) {
            return false;
        }
    }
    mesh->camera_address = camera;
    mesh->count = call->count;
    mesh->light_count = call->light_count;
    mesh->falloff = call->falloff;
    return true;
}

uint16_t light_render_mesh(LightMesh *mesh, uint16_t initial_x87)
{
    uint32_t lights[MAX_LIGHTS];
    for (uint32_t i = 0; i < mesh->light_count; ++i) {
        lights[i] = (uintptr_t)mesh->light[i];
    }
    // Include room for both x86 prologues and their local variables.
    uint32_t stack[42] = {
        [33] = (uintptr_t)lights, [34] = (uintptr_t)mesh->vectors, [35] = mesh->light_count,
        [36] = (uintptr_t)mesh->normals, [37] = (uintptr_t)mesh->xyz, [38] = (uintptr_t)mesh->base_color,
        [39] = (uintptr_t)mesh->native, [40] = mesh->count, [41] = mesh->falloff,
    };
    CPU cpu = {.esp = (uintptr_t)&stack[32], .fpu_sw = initial_x87};
    L_00490550(&cpu, mesh->camera);
    return cpu.fpu_sw;
}
