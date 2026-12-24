#include "race_scene_world_mesh.h"

#include <string.h>

enum {
    MESH_COLORS = 0x54, MESH_LIGHT = 0x58, MESH_FACES = 0x6c, MESH_VERTICES = 0x74,
    MESH_FACE_COUNT = 0x7c, MESH_COLOR_MODE = 0x88, MESH_BYTES = 0x89,
    FACE_BYTES = 0x48, FACE_MATERIAL = 0x1c, FACE_LIMIT = 65536, VERTEX_LIMIT = 8192,
    RAW_MATERIAL = 0, RAW_VERTICES = 0x34, RAW_VERTEX_COUNT = 0x3a, RAW_BYTES = 0x3c,
    MATERIAL_TINT = 0x0c, MATERIAL_BYTES = 0x10, TINT_RGBA = 0x22,
    VERTEX_BYTES = 16, VERTEX_RGBA = 12,
};

static uint32_t mesh_word(const uint8_t *mesh, unsigned offset)
{
    uint32_t value;
    memcpy(&value, mesh + offset, sizeof(value));
    return value;
}

static unsigned mesh_half(const uint8_t *mesh, unsigned offset)
{
    uint16_t value;
    memcpy(&value, mesh + offset, sizeof(value));
    return value;
}

static void *resolve_range(RaceSceneResolve *resolve, uint32_t address, size_t bytes)
{
    return address && bytes && bytes <= UINT32_MAX - address ? resolve(address, bytes) : NULL;
}

static bool overlaps(uint32_t a, size_t a_bytes, uint32_t b, size_t b_bytes)
{
    return (uint64_t)a + a_bytes > b && (uint64_t)b + b_bytes > a;
}

bool race_scene_world_mesh_material(uint32_t mesh, uint32_t material,
    RaceSceneResolve *read, RaceSceneResolve *write, unsigned *faces)
{
    const uint8_t *header = resolve_range(read, mesh, MESH_FACE_COUNT + sizeof(uint32_t));
    if (!header || memcmp(header, "aes", 3)) return false;
    const unsigned count = mesh_word(header, MESH_FACE_COUNT);
    if (!count) {
        *faces = 0;
        return true;
    }
    const uint32_t entries_address = mesh_word(header, MESH_FACES);
    if (count > FACE_LIMIT || (entries_address & 3)) return false;
    const size_t bytes = (size_t)count * FACE_BYTES;
    if (overlaps(entries_address, bytes, mesh, MESH_BYTES)) return false;
    uint8_t *entries = resolve_range(write, entries_address, bytes);
    if (!entries) return false;
    for (unsigned index = 0; index < count; ++index)
        memcpy(entries + index * FACE_BYTES + FACE_MATERIAL, &material, sizeof(material));
    *faces = count;
    return true;
}

static bool color_output_overlaps(uint32_t address, size_t bytes, uint32_t mesh, uint32_t raw_mesh,
    uint32_t material, uint32_t tint, uint32_t raw_vertices, bool reads_vertices)
{
    return overlaps(address, bytes, mesh, MESH_BYTES) || overlaps(address, bytes, raw_mesh, RAW_BYTES)
        || overlaps(address, bytes, material, MATERIAL_BYTES)
        || (tint && tint <= UINT32_MAX - TINT_RGBA - 4 && overlaps(address, bytes, tint + TINT_RGBA, 4))
        || (reads_vertices && overlaps(address, bytes, raw_vertices, bytes));
}

static float vertex_channel(uint8_t value, float tint)
{
    // Both multiplies use double precision. Only the tint and final
    // output are rounded to single precision, like the GOG stores.
    return (float)((double)value * tint * 0x1.010102p-8f);
}

bool race_scene_world_mesh_colors(uint32_t mesh, uint32_t raw_mesh,
    RaceSceneResolve *read, RaceSceneResolve *write, unsigned *vertices)
{
    const uint8_t *header = resolve_range(read, mesh, MESH_BYTES);
    const uint8_t *raw = resolve_range(read, raw_mesh, RAW_BYTES);
    if (!header || !raw || memcmp(header, "aes", 3)) return false;
    const unsigned count = mesh_word(header, MESH_VERTICES);
    const uint32_t material_address = mesh_word(raw, RAW_MATERIAL);
    if (!material_address) {
        *vertices = 0;
        return true;
    }
    if (count > VERTEX_LIMIT) return false;
    const uint8_t *material = resolve_range(read, material_address, MATERIAL_BYTES);
    if (!material) return false;

    const unsigned mode = header[MESH_COLOR_MODE];
    const bool vertex_alpha = (mode & 4) != 0;
    const bool flat = (material[0] & 0x11) != 0 || vertex_alpha;
    const bool reads_vertices = !flat || vertex_alpha;
    const uint32_t tint_address = mesh_word(material, MATERIAL_TINT);
    const uint32_t source_address = mesh_word(raw, RAW_VERTICES);
    const size_t bytes = count * VERTEX_BYTES;
    float tint[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    if (tint_address && (mode & 3)) {
        if (tint_address > UINT32_MAX - TINT_RGBA) return false;
        const uint8_t *rgba = resolve_range(read, tint_address + TINT_RGBA, 4);
        if (!rgba) return false;
        if (mode & 1) {
            for (unsigned i = 0; i < 3; ++i) tint[i] = rgba[i] * 0x1.010102p-8f;
        }
        if (mode & 2) tint[3] = rgba[3] * 0x1.010102p-8f;
    }
    if (!count) {
        *vertices = 0;
        return true;
    }
    const uint8_t *source = NULL;
    if (reads_vertices) {
        if (count > mesh_half(raw, RAW_VERTEX_COUNT)) return false;
        source = resolve_range(read, source_address, bytes);
        if (!source) return false;
    }

    const uint32_t colors_address = mesh_word(header, MESH_COLORS), light_address = mesh_word(header, MESH_LIGHT);
    if ((colors_address | light_address) & 3) return false;
    if (colors_address != light_address && overlaps(colors_address, bytes, light_address, bytes)) return false;
    if (color_output_overlaps(colors_address, bytes, mesh, raw_mesh, material_address,
        tint_address, source_address, reads_vertices)
        || color_output_overlaps(light_address, bytes, mesh, raw_mesh, material_address,
            tint_address, source_address, reads_vertices)) return false;

    float (*colors)[4] = resolve_range(write, colors_address, bytes);
    float (*light)[4] = colors_address == light_address ? colors : resolve_range(write, light_address, bytes);
    if (!colors || !light) return false;
    if (flat && !vertex_alpha) {
        for (unsigned index = 0; index < count; ++index) {
            memcpy(colors[index], tint, sizeof(tint));
            memcpy(light[index], tint, sizeof(tint));
        }
    } else {
        for (unsigned index = 0; index < count; ++index) {
            const uint8_t *rgba = source + index * VERTEX_BYTES + VERTEX_RGBA;
            const float color[4] = {flat ? tint[0] : vertex_channel(rgba[0], tint[0]),
                flat ? tint[1] : vertex_channel(rgba[1], tint[1]), flat ? tint[2] : vertex_channel(rgba[2], tint[2]),
                vertex_channel(rgba[3], tint[3])};
            memcpy(colors[index], color, sizeof(color));
            memcpy(light[index], color, sizeof(color));
        }
    }
    *vertices = count;
    return true;
}
