#include "static_track.h"

#include "face_pack.h"
#include "gog_start.h"
#include "mesh_transform.h"
#include "race_tick.h"

#include <inttypes.h>
#include <math.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum {
    CAMERA_REF = 0x00df7f2c, PROJECT_SQUARE = 0x00490310, CAMERA_ORIGIN = 0x00ecc464,
    MIRROR = 0x00ecc434, LIGHT_FLAGS = 0x00ecc438, FACE_FLAGS = 0x00df7f18, DRAW_MODE = 0x0050c530,
    SCENE_LIGHT_MODE = 0x00df7cf0, DRAW_LIGHT_LIMIT = 0x00ecc424, LOCAL_ORIGIN = 0x00deb118,
    SOURCE_MESH = 0x44, MAX_MESHES = 128, MARKS = 1024,
    MAX_VERTICES = 192, MAX_INDICES = MAX_VERTICES * 3, QUEUE_LIMIT = 48,
    MODEL_QUEUE_LIMIT = 128, OPAQUE_CACHE = 0x005330c0, OPAQUE_COUNT = 0x006930c8,
    OPAQUE_FLUSH = 0x0048dce0, OPAQUE_FACES = 1024, SCENE_OPAQUE_FACES = 4096, SLICE_INDICES = 24576,
    OPAQUE_STRIDE = 64, OPAQUE_VERTEX_OFFSET = 8,
};

typedef struct {
    uint32_t header[16]; // Mesh mode, vertex streams, material data, counts and radius.
    uint32_t light_flags, face_flags, draw_mode, light_mode, uv_bias[2];
    int16_t orientation;
    float model[12];
} MeshKey;

typedef struct {
    uint32_t number, flags, geometry_mode;
    int32_t lighting;
    uint32_t count, xyz_indices, uv_indices, material, cel;
    float uv_offset[2], color[4], normal[3];
} ModelFace;

_Static_assert(sizeof(ModelFace) == 72, "GOG converted model face layout");

typedef struct {
    uint32_t header[16];
    unsigned first[STATIC_TRACK_FACES + 1], first_index[STATIC_TRACK_FACES + 1];
    ModelFace face[STATIC_TRACK_FACES];
    VitaGraphicsVertex vertex[MAX_VERTICES];
    uint8_t index[MAX_INDICES];
} DecodedModel;

typedef struct {
    uint32_t mesh, texture_object;
    MeshKey key;
    unsigned faces, vertices, elements, seen_frame;
    bool blocked, recorded, model_probe, bounds_read, source_checked;
    DecodedModel *decoded;
    VitaRetainedMesh buffer;
    VitaGraphicsState state;
    StaticTrackFace face[STATIC_TRACK_FACES];
    VitaGraphicsVertex vertex[MAX_VERTICES];
    uint16_t index[MAX_INDICES];
    float min[3], max[3];
    uint32_t source_hash;
    uint32_t diffuse[MAX_VERTICES], uploaded_diffuse[MAX_VERTICES];
} MeshPacket;

typedef struct {
    unsigned generation;
    uint32_t address;
    MeshPacket *mesh;
    unsigned face;
} Mark;

typedef struct {
    MeshPacket *mesh;
    VitaMeshProjection projection;
} Pending;

typedef struct {
    Pending draw;
    unsigned after_faces;
    uint32_t placement;
    RenderPodDraw scene_draw;
    unsigned scene, tick;
    bool direct, world;
    uint32_t diffuse[MAX_VERTICES];
} ModelDraw;

typedef struct {
    unsigned examined, requests, complete, observed, captured, residents, replayed, rejected_view, rejected_state, flushed, triangles;
    unsigned ready_model, missing_target, bypassed_transform, retried_transform, reused_lighting;
    uint64_t guard_us, submit_us;
} FrameStats;

static Win32Draw *renderer;
static MeshPacket packets[MAX_MESHES];
static MeshPacket *recording;
static Mark marks[MARKS];
static struct {
    MeshPacket *mesh;
    unsigned face, first, count;
} spans[STATIC_TRACK_FACES * 6];
static Pending queue[QUEUE_LIMIT];
static Pending model_draw;
static ModelDraw model_queue[MODEL_QUEUE_LIMIT];
static unsigned model_count, model_sent, opaque_count, opaque_consumed, model_audit_image;
static unsigned opaque_vertices[SCENE_OPAQUE_FACES], opaque_prefix[SCENE_OPAQUE_FACES + 1];
static bool lean_pod, profile_pod, replay_ordered_reference;
static struct {
    unsigned keys, views, setup, color_checks, cache_faces, slices, pod_draws, uploads, batches;
    uint64_t key_us, view_us, setup_us, colors_us, cache_us, partition_us, draw_us;
} pod_cost;
static uint16_t *slice_indices;
static struct {
    unsigned draws, fallback;
    uint64_t saved_bytes, reindex_us;
} list_slices[RETAINED_PLANET + 1];
static bool model_flushing, scene_draw_pending, skip_scene_world_draw;
static unsigned scene_draw_reservations;
static MeshPacket *model_candidate;
static float model_placement[12];
static unsigned generation, frames, pending, span_count, draw_vertices, draw_indices, reported_states;
static bool measure, enabled, model_frame, model_diagnostics, planet_tight_bounds;
static unsigned planet_vertex_checks, planet_vertex_accepts;
static uint64_t planet_vertex_check_us;
static RetainedModelScene model_scene;
static const char *const model_scene_names[] = {"race", "racer", "planet"};
static unsigned model_decisions[TRACK_DECISION_COUNT];
static FrameStats stats;
static struct {
    unsigned decoded, rejected, capture_mismatch, validated, drawn, fallback, resets, decoded_before_draw;
    size_t heap_bytes, gpu_bytes, peak_heap, peak_gpu;
    uint64_t decode_us, race_color_bytes;
} native_model_stats;

static bool read_guest(uc_engine *uc, uint32_t address, void *result, size_t size)
{
    const void *mapped = race_tick_mapped_read(address, size);
    if (mapped) {
        memcpy(result, mapped, size);
        return true;
    }
#if VITA_GOG_RACE_PLAY
    if (race_tick_scene_tail_producer()) return false;
#endif
    return uc && address && uc_mem_read(uc, address, result, size) == UC_ERR_OK;
}

static unsigned mark_slot(uint32_t address)
{
    return (address / 12 * UINT32_C(2654435761)) >> 22;
}

static MeshPacket *mesh_packet(uint32_t mesh)
{
    const unsigned hash = (mesh * UINT32_C(2654435761)) >> 25;
    for (unsigned i = 0; i < 8; ++i) {
        MeshPacket *packet = &packets[(hash + i) % MAX_MESHES];
        if (packet->mesh == mesh || !packet->mesh) return packet;
    }
    return NULL;
}

static bool lean_race_model(void)
{
    return lean_pod && !replay_ordered_reference && model_scene == RETAINED_RACE;
}

static uint64_t sample_pod_cost(void)
{
    return profile_pod && model_scene == RETAINED_RACE ? sceKernelGetSystemTimeWide() : 0;
}

static StaticTrackDecision read_key(uc_engine *uc, uint32_t mesh, uint32_t model, MeshKey *key, StaticTrackPath path)
{
    static const float identity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    uint32_t mirror;
    const unsigned bytes = 0x94 - SOURCE_MESH;
    const unsigned char *source = path == STATIC_TRACK_NATIVE_MODEL && lean_race_model()
        ? race_tick_mapped_read(mesh + SOURCE_MESH, bytes) : NULL;
    if (source) {
        memcpy(key->header, source, sizeof(key->header));
        memcpy(&key->orientation, source + 0x86 - SOURCE_MESH, sizeof(key->orientation));
        memcpy(key->uv_bias, source + 0x8c - SOURCE_MESH, sizeof(key->uv_bias));
    } else if (!read_guest(uc, mesh + SOURCE_MESH, key->header, sizeof(key->header))) {
        return TRACK_INPUT;
    }
    if (!key->header[0]) return TRACK_INPUT;
    if (!key->header[14] || key->header[14] > STATIC_TRACK_FACES) return TRACK_FACE_LIMIT;
    if (!read_guest(uc, model, key->model, sizeof(key->model))) return TRACK_INPUT;
    const bool rotated = memcmp(key->model, identity, sizeof(identity)) != 0;
    if (path != STATIC_TRACK_NATIVE_MODEL && rotated != (path == STATIC_TRACK_POD)) return TRACK_ROTATED;
    if (!source && (!read_guest(uc, mesh + 0x86, &key->orientation, sizeof(key->orientation))
        || !read_guest(uc, mesh + 0x8c, key->uv_bias, sizeof(key->uv_bias)))) return TRACK_INPUT;
    const uint32_t *light = source ? race_tick_mapped_read(MIRROR, 2 * sizeof(*light)) : NULL;
    if (light) {
        mirror = light[0];
        key->light_flags = light[1];
    } else if (!read_guest(uc, MIRROR, &mirror, sizeof(mirror))
        || !read_guest(uc, LIGHT_FLAGS, &key->light_flags, sizeof(key->light_flags))) return TRACK_INPUT;
    if (mirror == 1) return TRACK_MIRROR;
    if (!read_guest(uc, FACE_FLAGS, &key->face_flags, sizeof(key->face_flags))
        || !read_guest(uc, DRAW_MODE, &key->draw_mode, sizeof(key->draw_mode))) return TRACK_INPUT;
    const bool track_path = path == STATIC_TRACK_LEGACY || path == STATIC_TRACK_GROUP;
    if ((track_path && key->draw_mode == 1) || key->draw_mode > 1) return TRACK_DRAW_MODE;
    if (!read_guest(uc, SCENE_LIGHT_MODE, &key->light_mode, sizeof(key->light_mode))) return TRACK_INPUT;
    if (track_path && (int32_t)(key->header[1] < key->light_mode ? key->header[1] : key->light_mode) > 1) return TRACK_LIGHT;
    return TRACK_GPU;
}

static bool model_origin(float origin[3], const float m[12])
{
    const float cross[3][3] = {
        {m[4] * m[8] - m[5] * m[7], m[5] * m[6] - m[3] * m[8], m[3] * m[7] - m[4] * m[6]},
        {m[7] * m[2] - m[8] * m[1], m[8] * m[0] - m[6] * m[2], m[6] * m[1] - m[7] * m[0]},
        {m[1] * m[5] - m[2] * m[4], m[2] * m[3] - m[0] * m[5], m[0] * m[4] - m[1] * m[3]},
    };
    const float determinant = (m[0] * cross[0][0] + m[1] * cross[0][1]) + m[2] * cross[0][2];
    if (!isfinite(determinant) || fabsf(determinant) < 0.00001f) return false;
    const float x = origin[0] - m[9], y = origin[1] - m[10], z = origin[2] - m[11];
    for (unsigned i = 0; i < 3; ++i) {
        origin[i] = ((x * cross[i][0] + y * cross[i][1]) + z * cross[i][2]) / determinant;
    }
    return true;
}

static bool point_inside_view(const float point[3], const ClipFrustum *frustum)
{
    const float x = point[0], y = point[1], z = point[2];
    return y > frustum->near_y + 0.001f && (!frustum->far_enabled || y < frustum->far_y - 0.001f)
        && x > y * frustum->min_x + 0.001f && x < y * frustum->max_x - 0.001f
        && z > y * frustum->min_z + 0.001f && z < y * frustum->max_z - 0.001f;
}

static bool planet_vertices_inside_view(const DecodedModel *model, float matrix[12], const ClipFrustum *frustum)
{
    enum { BATCH = 16 };
    float source[BATCH][3], camera[BATCH][3];
    const unsigned total = model->first[model->header[14]];
    for (unsigned start = 0; start < total; start += BATCH) {
        const unsigned left = total - start;
        const unsigned count = left < BATCH ? left : BATCH;
        for (unsigned i = 0; i < count; ++i) {
            const VitaGraphicsVertex *vertex = &model->vertex[start + i];
            source[i][0] = vertex->x;
            source[i][1] = vertex->y;
            source[i][2] = vertex->z;
        }
        mesh_transform_points(matrix, source, camera, count);
        for (unsigned i = 0; i < count; ++i) {
            if (!point_inside_view(camera[i], frustum)) return false;
        }
    }
    return total != 0;
}

static StaticTrackDecision visible_packet(uc_engine *uc, const MeshPacket *packet,
    const float model[12], VitaMeshProjection *view)
{
    uint32_t camera, canvas, frustum_address, project, camera_type;
    float camera_matrix[12], origin[3];
    ClipFrustum frustum;
    if (!read_guest(uc, CAMERA_REF, &camera, sizeof(camera))) return TRACK_CAMERA;
    const unsigned char *source = packet->model_probe && lean_race_model()
        ? race_tick_mapped_read(camera, 0x54) : NULL;
    if (source) {
        memcpy(&camera_type, source, sizeof(camera_type));
        memcpy(&canvas, source + 4, sizeof(canvas));
        memcpy(camera_matrix, source + 8, sizeof(camera_matrix));
        memcpy(&view->focal, source + 0x3c, sizeof(view->focal));
        memcpy(&frustum_address, source + 0x48, sizeof(frustum_address));
        memcpy(&project, source + 0x50, sizeof(project));
    } else if (!read_guest(uc, camera, &camera_type, sizeof(camera_type))
        || !read_guest(uc, camera + 4, &canvas, sizeof(canvas))
        || !read_guest(uc, camera + 8, camera_matrix, sizeof(camera_matrix))
        || !read_guest(uc, camera + 0x3c, &view->focal, sizeof(view->focal))
        || !read_guest(uc, camera + 0x48, &frustum_address, sizeof(frustum_address))
        || !read_guest(uc, camera + 0x50, &project, sizeof(project))) {
        return TRACK_CAMERA;
    }
    if (camera_type != 1 || !(view->focal > 0) || project != PROJECT_SQUARE
        || !read_guest(uc, canvas + 8, view->center, sizeof(view->center))
        || !read_guest(uc, frustum_address, &frustum, sizeof(frustum))
        || ((!source || !packet->model_probe) && !read_guest(uc, CAMERA_ORIGIN, origin, sizeof(origin)))) {
        return TRACK_CAMERA;
    }
    if (!packet->model_probe && !model_origin(origin, model)) return TRACK_CAMERA;
    for (unsigned i = 0; !packet->model_probe && i < packet->faces; ++i) {
        const StaticTrackFace *face = &packet->face[i];
        if (face->check_side) {
            const double side = (((double)origin[0] - face->xyz[0][0]) * face->normal[0]
                + ((double)origin[2] - face->xyz[0][2]) * face->normal[2])
                + ((double)origin[1] - face->xyz[0][1]) * face->normal[1];
            if (!(face->reverse_side ? side < -0.001 : side > 0.001)) return TRACK_FACE_SIDE;
        }
    }
    mesh_transform_matrix(view->matrix, camera_matrix, model);
    view->near_plane = frustum.near_y;
    view->world_clip = false;
    view->reciprocal_depth = false;
    view->far_plane = 0;
    float corner[8][3], transformed[8][3];
    for (unsigned i = 0; i < 8; ++i) {
        for (unsigned j = 0; j < 3; ++j) {
            corner[i][j] = (i & (1u << j)) ? packet->max[j] : packet->min[j];
        }
    }
    mesh_transform_points(view->matrix, corner, transformed, 8);
    for (unsigned i = 0; i < 8; ++i) {
        if (point_inside_view(transformed[i], &frustum)) continue;
        // A rotated box can cross a plane even when the opaque geometry is fully inside.
        if (!planet_tight_bounds || model_scene != RETAINED_PLANET || !packet->decoded) return TRACK_FRUSTUM;
        const uint64_t began = sceKernelGetSystemTimeWide();
        ++planet_vertex_checks;
        const bool visible = planet_vertices_inside_view(packet->decoded, view->matrix, &frustum);
        planet_vertex_accepts += visible;
        planet_vertex_check_us += sceKernelGetSystemTimeWide() - began;
        return visible ? TRACK_GPU : TRACK_FRUSTUM;
    }
    return TRACK_GPU;
}

void static_track_install(Win32Draw *draw)
{
    renderer = draw;
    lean_pod = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/model-race-lean.txt") >= 0;
    profile_pod = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/model-race-profile.txt") >= 0;
    replay_ordered_reference = false;
    if (lean_pod || profile_pod) fprintf(draw->log, "ordered_pod_modes lean=%u profile=%u\n", lean_pod, profile_pod);
    planet_tight_bounds = sceIoRemove("ux0:/data/SW_RACER/planet-tight-bounds.txt") >= 0;
    if (planet_tight_bounds) fputs("planet_tight_bounds=vertices\n", draw->log);
    if (sceIoRemove("ux0:/data/SW_RACER/model-list-slices.txt") >= 0) {
        slice_indices = malloc(SLICE_INDICES * sizeof(*slice_indices));
        fprintf(draw->log, "model_list_slices=%s bytes=%u\n", slice_indices ? "scoped" : "out_of_memory",
            slice_indices ? (unsigned)(SLICE_INDICES * sizeof(*slice_indices)) : 0);
    }
}

void static_track_close(void)
{
    static_track_reset_meshes();
    free(slice_indices);
    slice_indices = NULL;
    renderer = NULL;
}

void static_track_reset_meshes(void)
{
    for (unsigned i = 0; i < MAX_MESHES; ++i) {
        if (packets[i].buffer.count) vita_graphics_release_mesh(&packets[i].buffer);
        free(packets[i].decoded);
    }
    if (native_model_stats.heap_bytes || native_model_stats.gpu_bytes) ++native_model_stats.resets;
    native_model_stats.heap_bytes = native_model_stats.gpu_bytes = 0;
    memset(packets, 0, sizeof(packets));
    ++generation;
    recording = NULL;
    pending = 0;
    model_draw = (Pending){0};
    model_candidate = NULL;
    model_count = model_sent = scene_draw_reservations = 0;
    scene_draw_pending = model_flushing = false;
    static_track_list_begin();
}

void static_track_set_frame(bool active, bool use_gpu)
{
    measure = active;
    enabled = use_gpu;
}

void static_track_set_model_diagnostics(bool active)
{
    model_diagnostics = active;
}

void static_track_set_model_frame(bool active, RetainedModelScene scene)
{
    if (planet_tight_bounds && model_frame && model_scene == RETAINED_PLANET && (!active || scene != model_scene)) {
        fprintf(renderer->log, "planet_tight_bounds_result tested=%u accepted=%u time_us=%" PRIu64 "\n",
            planet_vertex_checks, planet_vertex_accepts, planet_vertex_check_us);
    }
    if (model_diagnostics && (model_frame != active || model_scene != scene)) {
        for (unsigned i = 0; i < TRACK_DECISION_COUNT; ++i) {
            if (model_decisions[i]) fprintf(renderer->log, "retained_model_decision scene=%s reason=%s calls=%u\n",
                model_scene_names[model_scene], static_track_decision_name((StaticTrackDecision)i), model_decisions[i]);
        }
        memset(model_decisions, 0, sizeof(model_decisions));
    }
    model_frame = active;
    model_scene = scene;
}

static bool model_source_hash(const MeshKey *key, uint32_t *hash)
{
    const uint32_t points = key->header[12], uv = key->header[13], faces = key->header[14];
    if (!points || points > MAX_VERTICES || uv > MAX_VERTICES || faces > STATIC_TRACK_FACES) return false;
    const uint32_t addresses[] = {key->header[2], key->header[3], key->header[4], key->header[10]};
    const unsigned counts[] = {points * 3, uv * 2, key->header[4] ? points * 4 : 0, faces * 18};
    *hash = UINT32_C(2166136261);
    for (unsigned i = 0; i < sizeof(addresses) / sizeof(addresses[0]); ++i) {
        if (!counts[i]) continue;
        if (addresses[i] & 3) return false;
        const uint32_t *words = race_tick_mapped_read(addresses[i], counts[i] * sizeof(*words));
        if (!words) return false;
        for (unsigned j = 0; j < counts[i]; ++j) *hash = (*hash ^ words[j]) * UINT32_C(16777619);
    }
    return true;
}

static bool model_pending_colors(uc_engine *uc, MeshPacket *packet, bool check_visibility)
{
    const MeshKey *key = &packet->key;
    const unsigned count = key->header[14], points = key->header[12];
    const ModelFace *faces = race_tick_mapped_read(key->header[10], count * sizeof(*faces));
    const float (*xyz)[3] = race_tick_mapped_read(key->header[2], points * sizeof(*xyz));
    const float (*rgba)[4] = race_tick_mapped_read(key->header[5], points * sizeof(*rgba));
    uint32_t camera;
    int32_t draw_limit;
    float ambient[4], origin[3];
    if (!faces || !xyz || !rgba
        || !read_guest(uc, CAMERA_REF, &camera, sizeof(camera)) || !camera
        || !read_guest(uc, camera + 0x5c, ambient, sizeof(ambient))
        || !read_guest(uc, DRAW_LIGHT_LIMIT, &draw_limit, sizeof(draw_limit))
        || (check_visibility && !read_guest(uc, LOCAL_ORIGIN, origin, sizeof(origin)))) return false;
    unsigned selected = 0, at = 0;
    for (unsigned i = 0; i < count; ++i) {
        const ModelFace *face = &faces[i];
        if (packet->decoded) {
            const ModelFace *loaded = &packet->decoded->face[i];
            if (memcmp(face, loaded, offsetof(ModelFace, color))
                || memcmp(face->normal, loaded->normal, sizeof(face->normal))) return false;
        }
        const bool was_visible = selected < packet->faces && packet->face[selected].source_face == i;
        if (!check_visibility && !was_visible) continue;
        if (face->count < 3 || face->count > CLIP_INPUT_LIMIT) return false;
        const uint32_t *indices = race_tick_mapped_read(face->xyz_indices, face->count * sizeof(*indices));
        if (!indices || indices[0] >= points) return false;
        if (check_visibility && !(face->flags & 1)) {
            const float *v = xyz[indices[0]];
            const double side = (((double)origin[0] - v[0]) * face->normal[0]
                + ((double)origin[2] - v[2]) * face->normal[2]) + ((double)origin[1] - v[1]) * face->normal[1];
            if (!isfinite(side) || fabs(side) < 0.001) return false;
            const bool reversed = (face->flags & 0x800) != 0;
            const bool visible = ((side <= 0) != (key->orientation > 1)) == reversed
                || (key->draw_mode == 1 && reversed);
            if (visible != was_visible) return false;
        } else if (check_visibility && !was_visible) {
            return false;
        }
        if (!was_visible) continue;
        if (face->count != packet->face[selected++].count || at + face->count > MAX_VERTICES
            || ((face->flags | key->face_flags) & (2u | 0x400u))) return false;
        int32_t lighting = face->lighting;
        if (lighting > (int32_t)key->light_mode) lighting = (int32_t)key->light_mode;
        if (lighting > draw_limit) lighting = draw_limit;
        if (lighting == 2 || lighting < 0 || lighting > 3) return false;
        float bias[4];
        for (unsigned j = 0; j < 4; ++j) {
            bias[j] = face->color[j] + ((key->light_flags & 2) ? ambient[j] : 0.0f);
        }
        for (unsigned j = 0; j < face->count; ++j) {
            if (indices[j] >= points) return false;
            const float *color = rgba[indices[j]];
            if (lighting > 0) {
                for (unsigned c = 0; c < 3; ++c) {
                    const float value = color[c] + (lighting == 3 ? bias[c] : 0.0f);
                    if (!(value >= 0.0f && value <= 64.0f)) return false;
                }
            }
            packet->diffuse[at++] = pack_opaque_face_color(color, bias, lighting);
        }
    }
    return selected == packet->faces && (!packet->vertices || at == packet->vertices);
}

static bool read_group_bounds(MeshPacket *packet, const MeshKey *key)
{
    if (packet->bounds_read) return true;
    const unsigned count = key->header[12];
    if (!count || count > MAX_VERTICES) return false;
    const float (*points)[3] = race_tick_mapped_read(key->header[2], count * sizeof(*points));
    if (!points) return false;
    memcpy(packet->min, points[0], sizeof(packet->min));
    memcpy(packet->max, points[0], sizeof(packet->max));
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float value = points[i][axis];
            if (!isfinite(value)) return false;
            if (value < packet->min[axis]) packet->min[axis] = value;
            if (value > packet->max[axis]) packet->max[axis] = value;
        }
    }
    packet->bounds_read = true;
    return true;
}

static bool decode_model_vertices(DecodedModel *data)
{
    const uint32_t *header = data->header;
    if (!header[0] || header[9] != UINT32_C(0x3f800000) || !header[12] || header[12] > MAX_VERTICES
        || !header[13] || header[13] > MAX_VERTICES || !header[14] || header[14] > STATIC_TRACK_FACES) return false;
    const float (*xyz)[3] = race_tick_mapped_read(header[2], header[12] * sizeof(*xyz));
    const float (*uv)[2] = race_tick_mapped_read(header[3], header[13] * sizeof(*uv));
    const ModelFace *faces = race_tick_mapped_read(header[10], header[14] * sizeof(*faces));
    if (!xyz || !uv || !faces) return false;
    unsigned at = 0, index = 0;
    for (unsigned i = 0; i < header[14]; ++i) {
        const ModelFace *face = &faces[i];
        if (face->count < 3 || face->count > CLIP_INPUT_LIMIT || at + face->count > MAX_VERTICES
            || (face->flags & (2 | 0x200 | 0x400))) return false;
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (!isfinite(face->normal[axis])) return false;
        }
        const uint32_t *points = race_tick_mapped_read(face->xyz_indices, face->count * sizeof(*points));
        const uint32_t *texels = race_tick_mapped_read(face->uv_indices, face->count * sizeof(*texels));
        if (!points || !texels) return false;
        data->first[i] = at;
        data->first_index[i] = index;
        data->face[i] = *face;
        unsigned current = 0, left = 1, right = face->count - 1;
        for (unsigned j = 0; j < face->count - 2; ++j) {
            data->index[index++] = current;
            data->index[index++] = left;
            data->index[index++] = right;
            current = (j & 1) ? right-- : left++;
        }
        for (unsigned j = 0; j < face->count; ++j) {
            if (points[j] >= header[12] || texels[j] >= header[13]) return false;
            const float *point = xyz[points[j]], *texel = uv[texels[j]];
            for (unsigned axis = 0; axis < 3; ++axis) {
                if (!isfinite(point[axis])) return false;
            }
            if (!isfinite(texel[0]) || !isfinite(texel[1])) return false;
            data->vertex[at++] = (VitaGraphicsVertex){.x = point[0], .y = point[1], .z = point[2],
                .reciprocal_w = -1.0f, .u = texel[0], .v = texel[1]};
        }
    }
    data->first[header[14]] = at;
    data->first_index[header[14]] = index;
    return true;
}

void static_track_decode_model(uc_engine *uc, uint32_t mesh, bool before_draw)
{
    MeshPacket *packet = mesh ? mesh_packet(mesh) : NULL;
    if (!packet || packet->source_checked || packet->mesh) return;
    packet->mesh = mesh;
    packet->source_checked = true;
    packet->model_probe = true;
    const uint64_t start = sceKernelGetSystemTimeWide();
    DecodedModel data;
    if (read_guest(uc, mesh + SOURCE_MESH, data.header, sizeof(data.header)) && decode_model_vertices(&data)) {
        packet->decoded = malloc(sizeof(*packet->decoded));
        if (packet->decoded) {
            const unsigned faces = data.header[14], vertices = data.first[faces], indices = data.first_index[faces];
            memcpy(packet->decoded->header, data.header, sizeof(data.header));
            memcpy(packet->decoded->first, data.first, (faces + 1) * sizeof(data.first[0]));
            memcpy(packet->decoded->first_index, data.first_index, (faces + 1) * sizeof(data.first_index[0]));
            memcpy(packet->decoded->face, data.face, faces * sizeof(data.face[0]));
            memcpy(packet->decoded->vertex, data.vertex, vertices * sizeof(data.vertex[0]));
            memcpy(packet->decoded->index, data.index, indices * sizeof(data.index[0]));
            ++native_model_stats.decoded;
            native_model_stats.decoded_before_draw += before_draw;
            native_model_stats.heap_bytes += sizeof(*packet->decoded);
            if (native_model_stats.peak_heap < native_model_stats.heap_bytes)
                native_model_stats.peak_heap = native_model_stats.heap_bytes;
        }
    }
    native_model_stats.rejected += !packet->decoded;
    native_model_stats.decode_us += sceKernelGetSystemTimeWide() - start;
}

StaticTrackDecision static_track_group_eligibility(uc_engine *uc, uint32_t mesh, uint32_t model, int32_t secondary)
{
    if (secondary > 0) return TRACK_SECONDARY;
    if (!mesh || !model) return TRACK_INPUT;
    MeshKey key = {0};
    const StaticTrackDecision result = read_key(uc, mesh, model, &key, STATIC_TRACK_GROUP);
    return result == TRACK_GPU ? TRACK_CAPTURE : result;
}

static StaticTrackResult static_track_prepare(uc_engine *uc, uint32_t mesh, uint32_t model,
    int32_t secondary, bool opaque_pending, StaticTrackPath path)
{
    const bool model_probe = path != STATIC_TRACK_LEGACY;
    const bool native_source = path == STATIC_TRACK_NATIVE_MODEL;
    recording = NULL;
    if (model_probe) {
        model_candidate = NULL;
        model_draw = (Pending){0};
    }
    if (!(measure || model_frame) || !mesh || !model) return (StaticTrackResult){.decision = TRACK_INPUT};
    if (secondary > 0) return (StaticTrackResult){.decision = TRACK_SECONDARY};
    ++stats.examined;
    if (native_source) static_track_decode_model(uc, mesh, false);
    MeshPacket *packet = mesh_packet(mesh);
    if (!packet) return (StaticTrackResult){.decision = TRACK_CACHE_FULL};
    if (packet->blocked) return (StaticTrackResult){.decision = TRACK_CACHE_BLOCKED};
    MeshKey key = {0};
    const uint64_t began_key = native_source ? sample_pod_cost() : 0;
    const StaticTrackDecision eligibility = read_key(uc, mesh, model, &key, path);
    if (began_key) {
        ++pod_cost.keys;
        pod_cost.key_us += sceKernelGetSystemTimeWide() - began_key;
    }
    if (eligibility != TRACK_GPU) return (StaticTrackResult){.decision = eligibility};
    float placement[12];
    memcpy(placement, key.model, sizeof(placement));
    if (model_probe) memset(key.model, 0, sizeof(key.model));
    ++stats.requests;
    if (native_source) {
        // 0x432b80 updates the guest color streams for this mesh. In-flight colors still come
        // from the original lighting setup. Retain only the source geometry and opaque render pass.
        if (!packet->decoded || key.header[9] != UINT32_C(0x3f800000)
            || memcmp(packet->decoded->header + 2, key.header + 2, 4 * sizeof(key.header[0]))
            || memcmp(packet->decoded->header + 10, key.header + 10, 5 * sizeof(key.header[0]))
            || (key.face_flags & (2 | 0x200 | 0x400))) return (StaticTrackResult){.decision = TRACK_MODEL_DATA};
        memset(key.header + 6, 0, 3 * sizeof(key.header[0]));
    }
    if (packet->key.header[0] && memcmp(&packet->key, &key, sizeof(key))) {
        return (StaticTrackResult){.decision = TRACK_KEY_CHANGED};
    }
    uint32_t source_hash = 0;
    if (model_probe && !native_source && (!model_source_hash(&key, &source_hash)
            || (packet->mesh && packet->source_hash != source_hash))) {
        return (StaticTrackResult){.decision = TRACK_MODEL_DATA};
    }
    if (!packet->key.header[0]) {
        packet->mesh = mesh;
        packet->key = key;
        packet->source_hash = source_hash;
        packet->model_probe = model_probe;
    }
    if (model_probe && packet->buffer.count) {
        model_candidate = packet;
        memcpy(model_placement, placement, sizeof(model_placement));
        return (StaticTrackResult){.decision = TRACK_GPU};
    }
    if (!packet->buffer.count) {
        if (path == STATIC_TRACK_GROUP || native_source) {
            if (!read_group_bounds(packet, &key)) return (StaticTrackResult){.decision = TRACK_MODEL_DATA};
            VitaMeshProjection view;
            const StaticTrackDecision visible = visible_packet(uc, packet, placement, &view);
            if (visible != TRACK_GPU) return (StaticTrackResult){.decision = visible};
        }
        recording = packet;
        return (StaticTrackResult){.decision = TRACK_CAPTURE};
    }
    if (!enabled) return (StaticTrackResult){.decision = TRACK_CPU_FRAME};
    if (!opaque_pending) return (StaticTrackResult){.decision = TRACK_OPAQUE_ORDER};
    if (pending == QUEUE_LIMIT) return (StaticTrackResult){.decision = TRACK_QUEUE_FULL};
    if (!win32_draw_retained_texture(renderer, packet->texture_object, packet->state.texture)) {
        ++stats.rejected_state;
        return (StaticTrackResult){.decision = TRACK_TEXTURE};
    }
    const uint64_t began = sceKernelGetSystemTimeWide();
    VitaMeshProjection view;
    const StaticTrackDecision visibility = visible_packet(uc, packet, placement, &view);
    stats.guard_us += sceKernelGetSystemTimeWide() - began;
    if (visibility != TRACK_GPU) {
        ++stats.rejected_view;
        return (StaticTrackResult){.decision = visibility};
    }
    queue[pending++] = (Pending){packet, view};
    ++stats.replayed;
    return (StaticTrackResult){TRACK_GPU, packet->faces, packet->elements / 3};
}

bool static_track_model_visible(uc_engine *uc)
{
    if (!model_candidate) return false;
    const uint64_t began = model_diagnostics ? sceKernelGetSystemTimeWide() : 0;
    VitaMeshProjection view;
    const uint64_t sample = sample_pod_cost();
    const StaticTrackDecision decision = visible_packet(uc, model_candidate, model_placement, &view);
    if (began) stats.guard_us += sceKernelGetSystemTimeWide() - began;
    if (sample) {
        ++pod_cost.views;
        pod_cost.view_us += sceKernelGetSystemTimeWide() - sample;
    }
    if (decision != TRACK_GPU) {
        ++model_decisions[decision];
        model_candidate = NULL;
        return false;
    }
    model_draw = (Pending){model_candidate, view};
    return true;
}

unsigned static_track_model_faces(uc_engine *uc)
{
    if (!model_candidate || model_draw.mesh != model_candidate) return 0;
    MeshPacket *packet = model_candidate;
    model_candidate = NULL;
    const uint64_t began = model_diagnostics ? sceKernelGetSystemTimeWide() : 0;
    const uint64_t sample = sample_pod_cost();
    const bool eligible = model_pending_colors(uc, packet, true);
    if (began) stats.guard_us += sceKernelGetSystemTimeWide() - began;
    if (sample) {
        ++pod_cost.color_checks;
        pod_cost.colors_us += sceKernelGetSystemTimeWide() - sample;
    }
    if (!eligible) {
        ++model_decisions[TRACK_FACE_SIDE];
        model_draw = (Pending){0};
        return 0;
    }
    ++stats.ready_model;
    return packet->faces;
}

uint64_t static_track_model_setup_start(void)
{
    return sample_pod_cost();
}

void static_track_model_setup_end(uint64_t began)
{
    if (!began) return;
    ++pod_cost.setup;
    pod_cost.setup_us += sceKernelGetSystemTimeWide() - began;
}

void static_track_model_transform(bool bypassed, bool reused_lighting)
{
    if (bypassed) ++stats.bypassed_transform;
    else ++stats.retried_transform;
    stats.reused_lighting += reused_lighting;
}

StaticTrackResult static_track_mesh(uc_engine *uc, uint32_t mesh, uint32_t model,
    int32_t secondary, bool opaque_pending, StaticTrackPath path)
{
    const StaticTrackResult result = static_track_prepare(uc, mesh, model, secondary, opaque_pending, path);
    if (path != STATIC_TRACK_LEGACY && model_diagnostics) ++model_decisions[result.decision];
    if (path == STATIC_TRACK_NATIVE_MODEL && result.decision != TRACK_GPU
        && result.decision != TRACK_CAPTURE) ++native_model_stats.fallback;
    return result;
}

const char *static_track_decision_name(StaticTrackDecision decision)
{
    static const char *const names[TRACK_DECISION_COUNT] = {
        [TRACK_NO_TRANSFORM] = "no_transform", [TRACK_SECONDARY] = "secondary_stream",
        [TRACK_CACHE_FULL] = "cache_slot", [TRACK_CACHE_BLOCKED] = "blocked_packet",
        [TRACK_INPUT] = "input", [TRACK_FACE_LIMIT] = "face_limit", [TRACK_ROTATED] = "rotation",
        [TRACK_MIRROR] = "mirror", [TRACK_LIGHT] = "light_or_draw_mode", [TRACK_KEY_CHANGED] = "key_changed",
        [TRACK_CAPTURE] = "awaiting_buffer", [TRACK_CPU_FRAME] = "cpu_frame", [TRACK_OPAQUE_ORDER] = "opaque_order",
        [TRACK_QUEUE_FULL] = "queue_limit", [TRACK_TEXTURE] = "texture", [TRACK_CAMERA] = "camera",
        [TRACK_FACE_SIDE] = "face_side", [TRACK_FRUSTUM] = "frustum", [TRACK_GPU] = "gpu",
        [TRACK_MODEL_DATA] = "model_data_changed", [TRACK_DRAW_MODE] = "draw_mode",
    };
    return names[decision];
}

bool static_track_recording(uint32_t mesh)
{
    return recording && recording->mesh == mesh;
}

void static_track_record(uint32_t mesh, const StaticTrackFace *faces, unsigned count)
{
    if (!static_track_recording(mesh) || !count
        || (!recording->model_probe && count != recording->key.header[14])) return;
    unsigned vertices = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!faces[i].count || vertices + faces[i].count > MAX_VERTICES) return;
        vertices += faces[i].count;
    }
    if (recording->model_probe && recording->recorded) {
        if (count != recording->faces) return;
        for (unsigned i = 0; i < count; ++i) {
            if (faces[i].source_face != recording->face[i].source_face || faces[i].count != recording->face[i].count) return;
        }
    }
    recording->faces = count;
    memcpy(recording->face, faces, count * sizeof(*faces));
    if (recording->model_probe && !model_pending_colors(NULL, recording, false)) return;
    ++stats.complete;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t address = faces[i].cache_xyz;
        marks[mark_slot(address)] = (Mark){generation, address, recording, i};
    }
}

void static_track_list_begin(void)
{
    span_count = draw_vertices = draw_indices = 0;
}

void static_track_end_scene(void)
{
    if (measure || model_frame) ++generation;
    static_track_list_begin();
}

void static_track_list_face(uint32_t address, unsigned first, unsigned count)
{
    if (!(measure || model_frame) || span_count == sizeof(spans) / sizeof(spans[0])) return;
    const Mark *mark = &marks[mark_slot(address)];
    if (mark->generation == generation && mark->address == address && mark->mesh
        && mark->mesh->face[mark->face].count == count) {
        spans[span_count].mesh = mark->mesh;
        spans[span_count].face = mark->face;
        spans[span_count].first = first;
        spans[span_count++].count = count;
    }
}

void static_track_list_ready(unsigned vertices, unsigned indices)
{
    draw_vertices = vertices;
    draw_indices = indices;
}

static bool bind_decoded_model(MeshPacket *packet, const VitaGraphicsVertex *reference,
    unsigned count, const uint16_t *reference_indices, unsigned elements)
{
    float bias[2];
    memcpy(bias, packet->key.uv_bias, sizeof(bias));
    unsigned vertices = 0, indices = 0;
    for (unsigned i = 0; i < packet->faces; ++i) {
        const StaticTrackFace *face = &packet->face[i];
        const unsigned first = packet->decoded->first[face->source_face];
        const unsigned n = packet->decoded->first[face->source_face + 1] - first;
        if (n < 3 || n != face->count || vertices + n > count || indices + 3 * (n - 2) > elements) return false;
        for (unsigned j = 0; j < n; ++j) {
            VitaGraphicsVertex source = packet->decoded->vertex[first + j];
            source.u = (float)((double)source.u + bias[0]);
            source.v = (float)((double)source.v + bias[1]);
            source.diffuse = packet->diffuse[vertices + j];
            if (memcmp(&source, &reference[vertices + j], sizeof(source))) return false;
            packet->vertex[vertices + j] = source;
        }
        const uint8_t *local = packet->decoded->index + packet->decoded->first_index[face->source_face];
        for (unsigned j = 0; j < 3 * (n - 2); ++j) {
            const unsigned index = vertices + local[j];
            if (index != reference_indices[indices]) return false;
            packet->index[indices++] = index;
        }
        vertices += n;
    }
    return vertices == count && indices == elements;
}

static void record_draw(MeshPacket *packet, const VitaGraphicsState *state, uint32_t texture_object,
    const VitaGraphicsVertex *vertices, unsigned count, const uint16_t *indices, unsigned elements)
{
    if (packet->model_probe) {
        for (unsigned i = 0; i < count; ++i) {
            if (vertices[i].diffuse != packet->diffuse[i]) return;
            packet->vertex[i].diffuse = vertices[i].diffuse;
        }
    }
    if (packet->decoded && !bind_decoded_model(packet, vertices, count, indices, elements)) {
        ++native_model_stats.capture_mismatch;
        return;
    }
    if (!packet->recorded) {
        packet->texture_object = texture_object;
        packet->state = *state;
        packet->vertices = count;
        packet->elements = elements;
        packet->seen_frame = frames;
        packet->recorded = true;
        if (!packet->decoded) {
            memcpy(packet->vertex, vertices, count * sizeof(*vertices));
            memcpy(packet->index, indices, elements * sizeof(*indices));
        }
        return;
    }
    if (packet->seen_frame == frames) return;
    if (packet->texture_object != texture_object || memcmp(&packet->state, state, sizeof(*state))
        || packet->vertices != count || packet->elements != elements
        || memcmp(packet->vertex, vertices, count * sizeof(*vertices))
        || memcmp(packet->index, indices, elements * sizeof(*indices))) {
        packet->blocked = true;
        return;
    }
    for (unsigned j = 0; j < 3; ++j) {
        packet->min[j] = packet->max[j] = packet->face[0].xyz[0][j];
    }
    for (unsigned i = 0; i < packet->faces; ++i) {
        const StaticTrackFace *face = &packet->face[i];
        for (unsigned j = 0; j < face->count; ++j) {
            for (unsigned k = 0; k < 3; ++k) {
                packet->min[k] = fminf(packet->min[k], face->xyz[j][k]);
                packet->max[k] = fmaxf(packet->max[k], face->xyz[j][k]);
            }
        }
    }
    const bool race_model = packet->decoded && model_scene == RETAINED_RACE;
    packet->blocked = !vita_graphics_retain_colored_mesh(&packet->buffer, packet->vertex, count,
        packet->index, elements, race_model);
    if (packet->decoded && !packet->blocked) {
        if (race_model && lean_pod) {
            for (unsigned i = 0; i < count; ++i) packet->uploaded_diffuse[i] = packet->vertex[i].diffuse;
        }
        ++native_model_stats.validated;
        native_model_stats.gpu_bytes += count * sizeof(*vertices) + elements * sizeof(*indices);
        if (native_model_stats.peak_gpu < native_model_stats.gpu_bytes)
            native_model_stats.peak_gpu = native_model_stats.gpu_bytes;
    }
    stats.residents += !packet->blocked;
}

void static_track_observe(const VitaGraphicsState *state, uint32_t texture_object,
    const VitaGraphicsVertex *vertices, unsigned count, const uint16_t *indices, unsigned elements)
{
    const bool matches = count == draw_vertices && elements == draw_indices;
    draw_vertices = draw_indices = 0;
    if (!(measure || model_frame) || !matches || !indices || !span_count) return;
    ++stats.observed;
    const bool opaque = !state->blend || (state->src_blend == 2 && state->dst_blend == 1)
        || (state->src_blend == 5 && state->dst_blend == 6
            && (state->texture_blend == 3 || win32_draw_retained_opaque(renderer, texture_object)));
    if ((measure || model_diagnostics) && reported_states < 12) {
        ++reported_states;
        fprintf(renderer->log, "static_track_state depth=%u write=%u func=%u blend=%u src=%u dst=%u"
            " texblend=%u textured=%u opaque=%u spans=%u\n", state->depth_test, state->depth_write,
            state->depth_func, state->blend, state->src_blend, state->dst_blend, state->texture_blend,
            state->texture != 0, opaque, span_count);
    }
    if (!opaque || !state->depth_test || !state->depth_write || (state->depth_func != 0 && state->depth_func != 4)) return;
    for (unsigned begin = 0; begin < span_count; ++begin) {
        MeshPacket *packet = spans[begin].mesh;
        if (packet->blocked || packet->buffer.count || spans[begin].face
            || begin + packet->faces > span_count) continue;
        const unsigned first = spans[begin].first;
        unsigned n = 0, expected_elements = 0;
        for (unsigned i = 0; i < packet->faces; ++i) {
            const unsigned at = begin + i;
            if (spans[at].mesh != packet || spans[at].face != i || spans[at].first != first + n) {
                n = 0;
                break;
            }
            n += spans[at].count;
            expected_elements += 3 * (spans[at].count - 2);
        }
        if (!n || first + n > count) continue;
        uint16_t selected[MAX_INDICES];
        unsigned selected_count = 0;
        for (unsigned i = 0; i < elements; i += 3) {
            const unsigned a = indices[i], b = indices[i + 1], c = indices[i + 2];
            if (a >= first && a < first + n && b >= first && b < first + n && c >= first && c < first + n
                && selected_count <= MAX_INDICES - 3) {
                selected[selected_count++] = a - first;
                selected[selected_count++] = b - first;
                selected[selected_count++] = c - first;
            }
        }
        if (selected_count != expected_elements) continue;
        VitaGraphicsVertex local[MAX_VERTICES];
        bool opaque_vertices = true;
        for (unsigned i = 0, at = 0; i < packet->faces; ++i) {
            const StaticTrackFace *face = &packet->face[i];
            for (unsigned j = 0; j < face->count; ++j, ++at) {
                local[at] = vertices[first + at];
                opaque_vertices &= (local[at].diffuse >> 24) == 255;
                local[at].x = face->xyz[j][0];
                local[at].y = face->xyz[j][1];
                local[at].z = face->xyz[j][2];
                local[at].reciprocal_w = -1;
                local[at].specular = 0;
            }
        }
        if (!opaque_vertices) continue;
        ++stats.captured;
        record_draw(packet, state, texture_object, local, n, selected, selected_count);
        begin += packet->faces - 1;
    }
}

bool static_track_flush(Win32Draw *draw, Win32Device3 *device, unsigned width, unsigned height)
{
    if (!pending) return true;
    const uint64_t began = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < pending; ++i) {
        const Pending *job = &queue[i];
        const MeshPacket *packet = job->mesh;
        if (!vita_graphics_draw_mesh(draw->graphics, &packet->state, width, height, &packet->buffer, &job->projection)) {
            pending = 0;
            fputs("static_track_error=submit\n", draw->log);
            return false;
        }
        device->scene_changed = true;
        ++draw->drawn_batches;
        draw->drawn_triangles += packet->elements / 3;
        ++stats.flushed;
        stats.triangles += packet->elements / 3;
    }
    pending = 0;
    stats.submit_us += sceKernelGetSystemTimeWide() - began;
    return true;
}

static Win32Device3 *model_device(void)
{
    Win32Device3 *device = NULL;
    for (unsigned i = 0; i < WIN32_D3D_DEVICE_COUNT; ++i) {
        Win32Device3 *candidate = &renderer->d3d_devices[i];
        if (!candidate->references || !candidate->viewport_current || !candidate->target.framebuffer) continue;
        if (candidate->scene_open) {
            device = candidate;
            break;
        }
        if (device) {
            ++stats.missing_target;
            return NULL;
        }
        device = candidate;
    }
    if (!device) ++stats.missing_target;
    return device;
}

bool static_track_model_lean_requested(void)
{
    return lean_pod;
}

void static_track_model_replay_reference(bool ordered_reference)
{
    replay_ordered_reference = ordered_reference;
}

void static_track_model_audit(unsigned image)
{
    model_audit_image = image;
}

bool static_track_model_enqueue(unsigned after_faces, uint32_t placement)
{
    MeshPacket *packet = model_draw.mesh;
    if (!packet || model_flushing || model_count + scene_draw_reservations >= MODEL_QUEUE_LIMIT || !model_device()
        || (model_count && after_faces < model_queue[model_count - 1].after_faces)) return false;
    if (!win32_draw_retained_texture(renderer, packet->texture_object, packet->state.texture)) {
        ++stats.rejected_state;
        return false;
    }
    ModelDraw *queued = &model_queue[model_count++];
    queued->draw = model_draw;
    queued->direct = false;
    queued->after_faces = after_faces;
    queued->placement = placement;
    memcpy(queued->diffuse, packet->diffuse, packet->vertices * sizeof(packet->diffuse[0]));
    model_draw = (Pending){0};
    return true;
}

void static_track_scene_debug_skip_world(bool skip)
{
    skip_scene_world_draw = skip;
}

bool static_track_scene_pending(void)
{
    return scene_draw_pending;
}

bool static_track_reserve_scene_draws(unsigned count)
{
    if (!count || count > MODEL_QUEUE_LIMIT - model_count - scene_draw_reservations
        || model_flushing || !model_device()) return false;
    scene_draw_reservations += count;
    return true;
}

void static_track_cancel_scene_draws(unsigned count)
{
    if (count <= scene_draw_reservations) scene_draw_reservations -= count;
}

bool static_track_enqueue_reserved_scene_draw(const RenderPodDraw *draw, unsigned after_faces, unsigned scene, unsigned tick)
{
    if (!scene_draw_reservations) return false;
    --scene_draw_reservations;
    return static_track_scene_enqueue(draw, 1, after_faces, scene, tick, true);
}

bool static_track_scene_enqueue(const RenderPodDraw *draws, unsigned count, unsigned after_faces,
    unsigned scene, unsigned tick, bool world)
{
    if (!count || count > MODEL_QUEUE_LIMIT - model_count - scene_draw_reservations || model_flushing || after_faces > SCENE_OPAQUE_FACES
        || !model_device() || (model_count && after_faces < model_queue[model_count - 1].after_faces))
        return false;
    for (unsigned i = 0; i < count; ++i) {
        ModelDraw *entry = &model_queue[model_count++];
        entry->scene_draw = draws[i];
        entry->after_faces = after_faces;
        entry->scene = scene;
        entry->tick = tick;
        entry->world = world;
        entry->direct = true;
    }
    scene_draw_pending = true;
    return true;
}

static bool submit_scene_meshes(Win32Device3 *device, unsigned face)
{
    RenderPodDraw packets[MODEL_QUEUE_LIMIT];
    const ModelDraw *first = &model_queue[model_sent];
    unsigned end = model_sent, count = 0, triangles = 0;
    while (end < model_count) {
        const ModelDraw *queued = &model_queue[end];
        if (!queued->direct || queued->after_faces != face || queued->world != first->world
            || queued->scene != first->scene || queued->tick != first->tick) break;
        packets[count++] = queued->scene_draw;
        triangles += queued->scene_draw.mesh.count / 3;
        ++end;
    }
    if (skip_scene_world_draw && first->world) {
        model_sent = end;
        return true;
    }
    if (render_thread_producer()) {
        if (!render_thread_run((RenderCommand){.operation = RENDER_POD_BATCH, .graphics = renderer->graphics,
                .width = 640, .height = 480, .pixels = packets, .count = count,
                .world_scene = first->world ? first->scene : 0, .world_tick = first->tick, .ordered_scene = true}))
            return false;
    } else {
        for (unsigned i = 0; i < count; ++i) {
            if (!vita_graphics_draw_mesh(renderer->graphics, &packets[i].state, 640, 480,
                    &packets[i].mesh, &packets[i].projection)) return false;
        }
    }
    renderer->drawn_triangles += triangles;
    renderer->drawn_batches += count;
    device->scene_changed = true;
    model_sent = end;
    return true;
}

static bool submit_model(Win32Device3 *device, const ModelDraw *queued)
{
    const Pending *job = &queued->draw;
    MeshPacket *packet = job->mesh;
    if (!win32_draw_retained_texture(renderer, packet->texture_object, packet->state.texture)) return false;
    const uint64_t began = model_diagnostics ? sceKernelGetSystemTimeWide() : 0;
    const uint64_t sample = sample_pod_cost();
    const bool separate_colors = packet->buffer.colors != 0;
    bool changed = false;
    if (lean_pod && model_scene == RETAINED_RACE && separate_colors) {
        // The original diffuse remains in the immutable vertex buffer.
        // Store the current GPU color stream separately for the next instance.
        changed = memcmp(packet->uploaded_diffuse, queued->diffuse, packet->vertices * sizeof(queued->diffuse[0])) != 0;
        if (changed) memcpy(packet->uploaded_diffuse, queued->diffuse, packet->vertices * sizeof(queued->diffuse[0]));
    } else {
        for (unsigned i = 0; i < packet->vertices; ++i) {
            changed |= packet->vertex[i].diffuse != queued->diffuse[i];
            packet->vertex[i].diffuse = queued->diffuse[i];
        }
    }
    if (changed) {
        if (sample) ++pod_cost.uploads;
        const bool uploaded = separate_colors
            ? vita_graphics_update_mesh_colors(&packet->buffer, queued->diffuse, packet->vertices)
            : vita_graphics_update_mesh_vertices(&packet->buffer, packet->vertex, packet->vertices);
        if (!uploaded) {
            packet->blocked = true;
            return false;
        }
        if (model_scene == RETAINED_RACE) {
            native_model_stats.race_color_bytes += packet->vertices * (separate_colors
                ? sizeof(queued->diffuse[0]) : sizeof(packet->vertex[0]));
        }
    }
    if (!vita_graphics_draw_mesh(renderer->graphics, &packet->state, 640, 480, &packet->buffer, &job->projection)) {
        fputs("retained_model_error=submit\n", renderer->log);
        return false;
    }
    if (model_audit_image) {
        fprintf(renderer->log, "ordered_pod_draw image=%u mesh=%08" PRIx32 " placement=%08" PRIx32
            " after_faces=%u faces=%u texture=%08" PRIx32 " depth=%u/%u/%u blend=%u cull=%u\n",
            model_audit_image, packet->mesh, queued->placement, queued->after_faces, packet->faces,
            packet->texture_object, packet->state.depth_test, packet->state.depth_write,
            packet->state.depth_func, packet->state.blend, packet->state.cull);
    }
    device->scene_changed = true;
    ++renderer->drawn_batches;
    renderer->drawn_triangles += packet->elements / 3;
    native_model_stats.drawn += packet->decoded != NULL;
    ++stats.flushed;
    stats.triangles += packet->elements / 3;
    if (began) stats.submit_us += sceKernelGetSystemTimeWide() - began;
    if (sample) {
        ++pod_cost.pod_draws;
        pod_cost.draw_us += sceKernelGetSystemTimeWide() - sample;
    }
    return true;
}

static bool submit_models_at(Win32Device3 *device, unsigned face)
{
    const bool batch = !scene_draw_pending && lean_race_model() && model_sent + 1 < model_count
        && model_queue[model_sent].after_faces == face && model_queue[model_sent + 1].after_faces == face
        && vita_graphics_mesh_batch_begin();
    if (batch && profile_pod) ++pod_cost.batches;
    bool result = true;
    while (model_sent < model_count && model_queue[model_sent].after_faces == face) {
        if (model_queue[model_sent].direct) {
            if (!submit_scene_meshes(device, face)) {
                result = false;
                break;
            }
            continue;
        }
        if (!submit_model(device, &model_queue[model_sent])) {
            result = false;
            break;
        }
        ++model_sent;
    }
    if (batch) result = vita_graphics_mesh_batch_end(renderer->graphics) && result;
    return result;
}

bool static_track_model_opaque(uc_engine *uc)
{
    if (!model_count || model_flushing) return true;
    if (!read_guest(uc, OPAQUE_COUNT, &opaque_count, sizeof(opaque_count))
        || opaque_count > (scene_draw_pending ? SCENE_OPAQUE_FACES : OPAQUE_FACES)
        || model_queue[model_count - 1].after_faces > opaque_count) return false;
    model_sent = opaque_consumed = 0;
    if (!opaque_count) {
        Win32Device3 *device = model_device();
        if (!device || !vita_graphics_target_begin(&device->target, 640, 480)) return false;
        const bool submitted = submit_models_at(device, 0);
        const bool closed = vita_graphics_target_end();
        if (submitted && closed) device->frame_ready = true;
        model_count = model_sent = 0;
        scene_draw_pending = false;
        return submitted && closed;
    }
    const uint64_t sample = sample_pod_cost();
    const unsigned char *cache = (scene_draw_pending || lean_race_model()) ? race_tick_mapped_read(OPAQUE_CACHE, OPAQUE_STRIDE * opaque_count) : NULL;
    opaque_prefix[0] = 0;
    for (unsigned i = 0; i < opaque_count; ++i) {
        const unsigned offset = OPAQUE_STRIDE * i + OPAQUE_VERTEX_OFFSET;
        if (cache) memcpy(&opaque_vertices[i], cache + offset, sizeof(opaque_vertices[i]));
        else if (!read_guest(uc, OPAQUE_CACHE + offset, &opaque_vertices[i], sizeof(opaque_vertices[i]))) return false;
        const unsigned n = opaque_vertices[i];
        if (n < 3 || n > CLIP_OUTPUT_LIMIT) return false;
        if (scene_draw_pending || lean_race_model()) opaque_prefix[i + 1] = opaque_prefix[i] + n;
    }
    if (sample) {
        pod_cost.cache_faces += opaque_count;
        pod_cost.cache_us += sceKernelGetSystemTimeWide() - sample;
    }
    model_flushing = true;
    return true;
}

static void start_model_opaque(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)address;
    (void)size;
    (void)user;
    if (!static_track_model_opaque(uc)) {
        fputs("retained_model_error=opaque_cache\n", renderer->log);
        uc_emu_stop(uc);
    }
}

bool static_track_install_model_hook(uc_engine *uc)
{
    uc_hook hook;
    return uc_hook_add(uc, &hook, UC_HOOK_CODE, start_model_opaque, NULL, OPAQUE_FLUSH, OPAQUE_FLUSH) == UC_ERR_OK;
}

static bool draw_model_list_slice(const VitaGraphicsState *state, const VitaGraphicsVertex *vertices,
    unsigned count, const uint16_t *indices, unsigned elements, unsigned first_vertex, unsigned end_vertex)
{
    if (profile_pod && model_scene == RETAINED_RACE) ++pod_cost.slices;
    if (slice_indices && end_vertex - first_vertex < count && elements <= SLICE_INDICES) {
        const uint64_t began = sceKernelGetSystemTimeWide();
        bool local = true;
        for (unsigned i = 0; i < elements; ++i) {
            const unsigned index = indices[i];
            if (index < first_vertex || index >= end_vertex) {
                local = false;
                break;
            }
            if (first_vertex) slice_indices[i] = index - first_vertex;
        }
        list_slices[model_scene].reindex_us += sceKernelGetSystemTimeWide() - began;
        if (local) {
            ++list_slices[model_scene].draws;
            list_slices[model_scene].saved_bytes += (count - (end_vertex - first_vertex)) * sizeof(*vertices);
            return vita_graphics_draw(renderer->graphics, state, 640, 480,
                vertices + first_vertex, end_vertex - first_vertex, first_vertex ? slice_indices : indices, elements);
        }
        ++list_slices[model_scene].fallback;
    }
    return vita_graphics_draw(renderer->graphics, state, 640, 480, vertices, count, indices, elements);
}

static int draw_model_prefix(Win32Device3 *device, const VitaGraphicsState *state,
    const VitaGraphicsVertex *vertices, unsigned count, const uint16_t *indices, unsigned elements)
{
    const uint64_t sample = sample_pod_cost();
    const unsigned base = opaque_prefix[opaque_consumed];
    if (!indices || !count || count > opaque_prefix[opaque_count] - base) return -1;
    const unsigned limit = base + count;
    unsigned first = opaque_consumed, end = opaque_count;
    while (first < end) {
        const unsigned middle = first + (end - first) / 2;
        if (opaque_prefix[middle] < limit) first = middle + 1;
        else end = middle;
    }
    if (opaque_prefix[end] != limit || 3 * (count - 2 * (end - opaque_consumed)) != elements) {
        fprintf(renderer->log, "retained_model_error=prefix_partition faces=%u consumed=%u observed=%u/%u\n",
            opaque_count, opaque_consumed, count, elements);
        return -1;
    }
    if (sample) pod_cost.partition_us += sceKernelGetSystemTimeWide() - sample;
    first = opaque_consumed;
    while (first < end) {
        const unsigned next = model_sent < model_count && model_queue[model_sent].after_faces < end
            ? model_queue[model_sent].after_faces : end;
        if (next < first) return -1;
        const unsigned from = opaque_prefix[first] - base, to = opaque_prefix[next] - base;
        const unsigned first_element = 3 * (from - 2 * (first - opaque_consumed));
        const unsigned last_element = 3 * (to - 2 * (next - opaque_consumed));
        if (first != next && !draw_model_list_slice(state, vertices, count,
                indices + first_element, last_element - first_element, from, to)) return -1;
        if (next != end && !submit_models_at(device, next)) return -1;
        first = next;
    }
    opaque_consumed = end;
    return end != opaque_count || submit_models_at(device, end) ? 1 : -1;
}

int static_track_model_list(Win32Device3 *device, const VitaGraphicsState *state,
    const VitaGraphicsVertex *vertices, unsigned count, const uint16_t *indices, unsigned elements)
{
    if (!model_flushing) return 0;
    if (scene_draw_pending || lean_race_model()) return draw_model_prefix(device, state, vertices, count, indices, elements);
    const uint64_t sample = sample_pod_cost();
    unsigned end = opaque_consumed, packed_vertices = 0, packed_elements = 0;
    while (end < opaque_count && packed_vertices < count) {
        const unsigned n = opaque_vertices[end++];
        packed_vertices += n;
        packed_elements += 3 * (n - 2);
    }
    if (!indices || packed_vertices != count || packed_elements != elements) {
        fprintf(renderer->log, "retained_model_error=list_partition faces=%u consumed=%u observed=%u/%u expected=%u/%u\n",
            opaque_count, opaque_consumed, count, elements, packed_vertices, packed_elements);
        return -1;
    }
    if (sample) pod_cost.partition_us += sceKernelGetSystemTimeWide() - sample;
    unsigned first_element = 0, at_element = 0;
    unsigned first_vertex = 0, at_vertex = 0;
    for (unsigned face = opaque_consumed; face < end; ++face) {
        if (model_sent < model_count && model_queue[model_sent].after_faces == face) {
            if (at_element != first_element && !draw_model_list_slice(state, vertices, count,
                    indices + first_element, at_element - first_element, first_vertex, at_vertex)) return -1;
            if (!submit_models_at(device, face)) return -1;
            first_element = at_element;
            first_vertex = at_vertex;
        }
        at_vertex += opaque_vertices[face];
        at_element += 3 * (opaque_vertices[face] - 2);
    }
    if (at_element != first_element && !draw_model_list_slice(state, vertices, count,
            indices + first_element, at_element - first_element, first_vertex, at_vertex)) return -1;
    opaque_consumed = end;
    // A tail entry belongs to the final opaque slice, before EndScene can
    // submit sorted effects. Keep the existing EndScene validation.
    if (model_scene == RETAINED_RACE && end == opaque_count && !submit_models_at(device, end)) return -1;
    return 1;
}

int static_track_scene_worker_list(Win32Device3 *device, const VitaGraphicsState *state, const RenderFaceList *list)
{
    if (!scene_draw_pending || !model_flushing) return 0;
    if (!list->face_count || list->face_count > opaque_count - opaque_consumed) return -1;
    const unsigned start = opaque_consumed;
    const unsigned end = start + list->face_count;
    if (opaque_prefix[end] - opaque_prefix[start] != list->vertex_count
        || 3 * (list->vertex_count - 2 * list->face_count) != list->index_count) {
        fprintf(renderer->log, "scene_order_worker_error=partition start=%u faces=%u vertices=%u elements=%u\n",
            start, list->face_count, list->vertex_count, list->index_count);
        return -1;
    }
    for (unsigned first = start; first < end;) {
        const unsigned next = model_sent < model_count && model_queue[model_sent].after_faces < end
            ? model_queue[model_sent].after_faces : end;
        if (next < first) return -1;
        if (next != first) {
            const unsigned vertices = opaque_prefix[next] - opaque_prefix[first];
            const unsigned faces = next - first;
            const RenderFaceList slice = {.faces = list->faces + first - start,
                .face_count = faces, .vertex_count = vertices, .index_count = 3 * (vertices - 2 * faces),
                .tail = list->tail, .alpha = list->alpha};
            if (!render_thread_run((RenderCommand){.operation = RENDER_FACE_LIST, .graphics = renderer->graphics,
                    .state = *state, .width = 640, .height = 480, .pixels = &slice, .vertex_count = vertices,
                    .count = slice.index_count})) return -1;
        }
        if (next != end && !submit_models_at(device, next)) return -1;
        first = next;
    }
    opaque_consumed = end;
    return end != opaque_count || submit_models_at(device, end) ? 1 : -1;
}

bool static_track_model_end(Win32Device3 *device)
{
    if (!model_flushing) return true;
    if (opaque_consumed != opaque_count || !submit_models_at(device, opaque_count) || model_sent != model_count) {
        fprintf(renderer->log, "retained_model_error=opaque_end faces=%u/%u models=%u/%u\n",
            opaque_consumed, opaque_count, model_sent, model_count);
        return false;
    }
    model_count = model_sent = 0;
    scene_draw_pending = model_flushing = false;
    return true;
}

void static_track_report(FILE *log)
{
    if (model_diagnostics && model_frame) {
        fprintf(log, "retained_model_frame scene=%s examined=%u candidates=%u captured=%u uploads=%u drawn=%u triangles=%u"
            " ready=%u missing_target=%u rejected_state=%u bypassed_transform=%u retried_transform=%u reused_lighting=%u"
            " guard_us=%" PRIu64 " submit_us=%" PRIu64 "\n",
            model_scene_names[model_scene], stats.examined, stats.requests, stats.captured, stats.residents,
            stats.flushed, stats.triangles, stats.ready_model, stats.missing_target, stats.rejected_state,
            stats.bypassed_transform, stats.retried_transform, stats.reused_lighting,
            stats.guard_us, stats.submit_us);
        if (frames % 32 == 0) {
            for (unsigned i = 0; i < TRACK_DECISION_COUNT; ++i) {
                if (model_decisions[i]) fprintf(log, "retained_model_decision scene=%s reason=%s calls=%u\n",
                    model_scene_names[model_scene], static_track_decision_name((StaticTrackDecision)i), model_decisions[i]);
            }
            memset(model_decisions, 0, sizeof(model_decisions));
        }
    }
    if (model_frame && (model_diagnostics || (frames % 120 == 0 && native_model_stats.decoded))) {
        fprintf(log, "native_model scene=%s decoded=%u early=%u rejected=%u mismatch=%u validated=%u drawn=%u fallback=%u"
            " resets=%u heap_peak=%u gpu_peak=%u decode_us=%" PRIu64 " race_color_bytes=%" PRIu64 "\n",
            model_scene_names[model_scene], native_model_stats.decoded, native_model_stats.decoded_before_draw,
            native_model_stats.rejected,
            native_model_stats.capture_mismatch, native_model_stats.validated, native_model_stats.drawn,
            native_model_stats.fallback, native_model_stats.resets, (unsigned)native_model_stats.peak_heap,
            (unsigned)native_model_stats.peak_gpu, native_model_stats.decode_us, native_model_stats.race_color_bytes);
    }
    if (slice_indices && model_frame && frames % 64 == 0) {
        fprintf(log, "model_list_slice_frame=%u scene=%s draws=%u fallback=%u saved_vertex_bytes=%" PRIu64
            " reindex_us=%" PRIu64 "\n", frames, model_scene_names[model_scene], list_slices[model_scene].draws,
            list_slices[model_scene].fallback, list_slices[model_scene].saved_bytes, list_slices[model_scene].reindex_us);
    }
    if (measure) {
        fprintf(log, "static_track_frame mode=%s examined=%u candidates=%u complete=%u lists=%u captures=%u uploads=%u bypassed=%u drawn=%u"
            " triangles=%u rejected_view=%u rejected_state=%u pending=%u guard_us=%" PRIu64 " submit_us=%" PRIu64 "\n",
            enabled ? "gpu" : "reference", stats.examined, stats.requests, stats.complete, stats.observed,
            stats.captured, stats.residents, stats.replayed, stats.flushed,
            stats.triangles, stats.rejected_view, stats.rejected_state, pending, stats.guard_us, stats.submit_us);
    }
    if (profile_pod && model_scene == RETAINED_RACE && (pod_cost.keys || pod_cost.pod_draws)) {
        fprintf(log, "ordered_pod_cost frame=%u lean=%u keys=%u key_us=%" PRIu64
            " views=%u view_us=%" PRIu64 " setup=%u setup_us=%" PRIu64
            " color_checks=%u colors_us=%" PRIu64 " cache_faces=%u cache_us=%" PRIu64
            " partition_us=%" PRIu64 " slices=%u draws=%u draw_us=%" PRIu64 " uploads=%u batches=%u\n",
            race_tick_boonta_frame(), lean_race_model(), pod_cost.keys, pod_cost.key_us, pod_cost.views, pod_cost.view_us,
            pod_cost.setup, pod_cost.setup_us, pod_cost.color_checks, pod_cost.colors_us,
            pod_cost.cache_faces, pod_cost.cache_us, pod_cost.partition_us, pod_cost.slices,
            pod_cost.pod_draws, pod_cost.draw_us, pod_cost.uploads, pod_cost.batches);
        memset(&pod_cost, 0, sizeof(pod_cost));
    }
    ++frames;
    ++generation;
    recording = NULL;
    draw_vertices = draw_indices = 0;
    stats = (FrameStats){0};
}
