#include "mesh_face_batch.h"
#include "thread_load.h"
#include "projection_math.h"
#include "stat_clock.h"
#include "worker_samples.h"
// A step inside a condition chain: `WHERE_IN(place) || ...` notes the place and goes on.
#define WHERE_IN(place) (WORKER_WHERE(place), false)
#if VITA_GOG_RACE_PLAY
#include "gog_start.h"
#include "static_track.h"
#include <psp2/io/fcntl.h>
#endif
#if VITA_GOG_RACE_PLAY
#include "race_tick.h"
#endif
#if VITA_GOG_TRACK_CACHE
#include "track_cache.h"
#endif
#if VITA_GOG_MESH_PREPARE_PROBE
#include "mesh_prepare_probe.h"
#endif
#if VITA_GOG_MESH_GROUP_WORKER
#include "mesh_transform.h"
#include <psp2/io/fcntl.h>
#include <stdlib.h>
#endif

#include "neon_compare.h"
#include <float.h>
#include <stddef.h>
#include <unicorn/x86.h>
#if VITA_GOG_RACE_PLAY || VITA_GOG_WORLD_PROFILE || VITA_GOG_MESH_FACE_WORKER || VITA_GOG_MESH_GROUP_WORKER
#include <inttypes.h>
#include <psp2/kernel/processmgr.h>
#endif
#if VITA_GOG_MESH_FACE_WORKER || VITA_GOG_MESH_GROUP_WORKER
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#endif

enum {
    MESH_LOOP = 0x0048f5f1, MESH_DONE = 0x0048f6d8, CURRENT_MESH = 0x00df7ce8,
    CAMERA_REF = 0x00df7f2c, PROJECT_SQUARE = 0x00490310, MODEL_ORIGIN = 0x00deb118,
    MIRROR = 0x00ecc434, LIGHT_FLAGS = 0x00ecc438, LIGHT_MODE = 0x00df7efc,
    FACE_FLAGS = 0x00df7f18, DRAW_MODE = 0x0050c530, DRAWN_FACES = 0x00ecc470,
    STREAM_IN = 0x00ecc4a0, STREAM_OUT = 0x00ecc480, PROJECTED_REF = 0x00ecc49c,
    WORLD_POINTS = 0x00debce8, RAW_POINTS = 0x00deb128,
    CLIP_SCRATCH = 0x00dfaa04, CLIP_LIGHT_REFS = 0x00df7f7c,
    CACHE_ENTRIES = 0x005330c0, CACHE_COUNT = 0x006930c8, CACHE_CURSORS = 0x00deb0f0,
    CACHE_XYZ = 0x009630d0, CACHE_UV = 0x00a530d8, CACHE_LIGHT = 0x005430c8,
    CACHE_MAX_FACES = 1024, CACHE_MAX_VERTICES = 0x14000, CACHE_RESERVE = 0x50,
    GATE = 0x12012000, MODE = 0x12013000, PAGE = 4096, X87_COMPARE = 0x4500,
    MAX_FACES = 512, MAX_POINTS = 2048, MAX_VERTICES = 4096,
    VERIFY_MESHES = 128, VERIFY_FACES = 1024,
};

typedef struct {
    uint32_t vertices, uv, base_light, light;
    float color[4];
    uint32_t faces, normals, vertex_count, uv_count, face_count;
    float radius;
    uint16_t remaining;
    int16_t orientation;
    uint32_t reserved;
    uint32_t uv_bias[2];
} Mesh;

typedef struct {
    uint32_t number, flags, geometry_mode;
    int32_t lighting_mode;
    uint32_t count, indices, uv_indices, material, cel;
    float uv_offset[2], color[4], normal[3];
} Face;

typedef struct {
    uint32_t type, canvas;
    float transform[12], fov, focal, aspect, ortho;
    uint32_t frustum, project_point, project_list;
    float light, depth, ambient[4];
} Camera;

typedef struct {
    uint32_t flags, raster;
    float center[2];
} Canvas;

typedef struct {
    uint32_t flags;
    int32_t lighting_mode;
    uint32_t count, reserved, xyz, uv, light, material, cel;
    float color[4], depth;
    uint32_t uv_bias[2];
} CacheFace;

typedef struct {
    uint32_t cache_count, cursors[3], drawn, projected, clip_light[2], scratch[9];
    ClipStreams input, output;
    unsigned faces, attempts, vertices, stream_extent, raw_extent;
    uint16_t status;
    CacheFace entries[MAX_FACES];
    float xyz[MAX_VERTICES][3], uv[MAX_VERTICES][2], light[MAX_VERTICES][4];
    float raw[CLIP_OUTPUT_LIMIT][3];
} Batch;

typedef struct {
    uint32_t address;
    size_t size;
    const void *expected;
    void *guest;
} Output;

typedef struct {
    uint32_t indices[CLIP_INPUT_LIMIT];
    ClipGeometry geometry;
    ClipResult clipped;
    bool unclipped;
    float projected[CLIP_OUTPUT_LIMIT][3], depth;
    uint16_t frustum_status, clip_status, projection_status;
    bool visible, ready;
} FaceGeometry;

#if VITA_GOG_MESH_GROUP_WORKER
static const FaceGeometry *group_face(uc_engine *uc, const Face *face, const Mesh *mesh,
    const ClipFrustum *frustum, bool *live_lighting);
#endif

_Static_assert(offsetof(Mesh, faces) == 0x20 && offsetof(Mesh, uv_bias) == 0x40, "GOG mesh layout");
_Static_assert(sizeof(Face) == 0x48 && sizeof(CacheFace) == 0x40, "GOG face layouts");
_Static_assert(offsetof(Camera, focal) == 0x3c && offsetof(Camera, ambient) == 0x5c, "GOG camera layout");

static FILE *report;
static ClipImage image;
static Batch batch;
static Face faces[MAX_FACES];
#if VITA_GOG_RACE_PLAY
static StaticTrackFace static_faces[STATIC_TRACK_FACES];
#endif
#if VITA_GOG_TRACK_CACHE
static TrackFace track_faces[MAX_FACES];
#endif
static float model[MAX_POINTS][3], transformed[MAX_POINTS][3], uv[MAX_POINTS][2], light[MAX_POINTS][4];
static struct {
    const Face *faces;
    const float (*model)[3], (*transformed)[3], (*uv)[2], (*light)[4];
} inputs;
#if VITA_GOG_RACE_PLAY
static unsigned mapped_inputs, measured_views, verified_views;
static uint64_t measured_mesh_us;
static bool direct_inputs_failed, scalar_reads_failed, measure_mesh_frame, mapped_value_reads;
static unsigned verified_scalar_reads, measured_scalar_reads, slow_faces;
static uint32_t slow_mesh;
static uint64_t slow_mesh_us;
static bool fused_failed;
static unsigned verified_fused;
static unsigned verified_projection, fast_faces, reused_projection, frame_fast_faces, frame_reused_projection;
static bool project_mesh, projection_failed;
static float projected_vertices[MAX_POINTS][3];
static uint8_t projection_ready[MAX_POINTS];
// 11.15 diagnostic (marker mesh-face-trace, point 61): which meshes take the face loop on CPU2, what each costs and what
// repeats from one picture to the next (candidates for a cache). Pictures 8k and 8k+1 hash the inputs and the staged output of
// each mesh's first draw in the picture; equal hashes in both pictures count as "same". Reported every 512 pictures.
enum { FACE_TRACE_SLOTS = 1024, FACE_TRACE_REPORT = 512, FACE_TRACE_HASHES = 4 };
typedef struct {
    uint32_t mesh, calls, repeats, failed, faces, selected, visible, fast, clipped, drawn, vertices, fused;
    uint32_t vertex_count, uv_count, face_count, translucent, secondary;
    uint64_t us;
    uint32_t seen_scene, hash_scene, hash[FACE_TRACE_HASHES], pairs, same[FACE_TRACE_HASHES];
    uint32_t twice;          // marker mesh-face-twice: calls with a second pass, and both passes' time
    uint64_t first_us, again_us;
    char name[33];
} FaceTrace;
static FaceTrace face_trace_table[FACE_TRACE_SLOTS];
static bool face_trace_printed[FACE_TRACE_SLOTS];
static int face_trace = -1, face_twice = -1, face_bench = -1;
static unsigned face_bench_done;
static uint64_t face_twice_first, face_twice_again;  // this call: first and second pass of prepare_data, 0 without
static unsigned face_trace_scene, face_trace_reported, face_trace_distinct, face_trace_overflow;
static struct { unsigned selected, visible, fast, clipped; } face_trace_count;
static int32_t face_trace_secondary;
static uint32_t face_trace_vertices, face_trace_uv, face_trace_faces;
static float face_trace_alpha;
#endif
static Output outputs[13];
static unsigned output_count;
static uc_hook reference_hook;
static unsigned checked, checked_faces, native_meshes, native_faces, native_vertices, fallback;
static unsigned skipped[5];
static uint32_t mesh_address, stack;
static bool racing, hangar, active, failed, pending;
static uint8_t gate_mode;
#if VITA_GOG_WORLD_PROFILE
static bool profiling;
static uint64_t preparation_us, write_us;
#endif

#if VITA_GOG_RACE_PLAY && VITA_GOG_MESH_GROUP_WORKER
static bool mesh_group_scene_copying(void);
#endif

#if VITA_GOG_RACE_PLAY
// 11.16 (point 61): during one mesh CPU2 resolves its reads in up to four guest ranges itself (race_tick_mapped_span gives the
// range around a read that resolves the same way). The general lookup per read made the side test cost 1.3 µs per face and the
// header 12 µs per mesh on Spice Mine Run (11.15). Marker mesh-face-old: the old reads and the scalar bounded test.
enum { SPANS = 4, SPAN_CHECKS = 64, SPAN_CHECK_EVERY = 4096 };
static struct {
    uint32_t first, extent;  // extent = size - 1
    uintptr_t host;          // host address of first
} spans[SPANS];
static unsigned span_count, span_next, span_hits, verified_spans, span_meshes;
static bool span_reads, span_reads_failed, face_old;
static int face_old_marker = -1;

static const void *span_read(uint32_t address, size_t size)
{
    for (unsigned i = 0; i < span_count; ++i) {
        const uint32_t offset = address - spans[i].first;
        if (offset <= spans[i].extent && size - 1 <= spans[i].extent - offset) {
            ++span_hits;
            RACE_READ_COUNT(RACE_COUNT_SPAN_HIT);
            return (const void *)(spans[i].host + offset);
        }
    }
    uint32_t first, last;
    const void *mapped = race_tick_mapped_span(address, size, &first, &last);
    if (mapped && last > first && last - first >= size) {
        spans[span_next].first = first;
        spans[span_next].extent = last - first;
        spans[span_next].host = (uintptr_t)mapped - (address - first);
        span_next = (span_next + 1) % SPANS;
        if (span_count < SPANS) ++span_count;
    }
    return mapped;
}
#endif

// 11.34 (main list step 2): inline, the page table first (race_tick_inline_read), small sizes as fixed copies.
static inline __attribute__((always_inline)) bool get(uc_engine *uc, uint32_t address, void *out, size_t size)
{
    RACE_READ_COUNT(RACE_COUNT_GET);
    if (!address || (uint64_t)address + size > UINT64_C(0x100000000)) {
        return false;
    }
#if VITA_GOG_RACE_PLAY
    if (mapped_value_reads
#if VITA_GOG_MESH_GROUP_WORKER
        || mesh_group_scene_copying()
#endif
    ) {
        const void *mapped = race_tick_inline_read(address, size);
        if (!mapped) mapped = span_reads && size ? span_read(address, size) : race_tick_mapped_read_call(address, size);
        if (mapped) {
            switch (size) {
            case 4: memcpy(out, mapped, 4); break;
            case 2: memcpy(out, mapped, 2); break;
            default: memcpy(out, mapped, size); break;
            }
            if (measure_mesh_frame) {
                ++measured_scalar_reads;
            }
            return true;
        }
    }
#endif
    return clip_read_guest(uc, &image, address, out, size);
}

static const void *mesh_input(uc_engine *uc, uint32_t address, void *copy, size_t size, bool direct)
{
#if VITA_GOG_RACE_PLAY
    // Read synchronously. The staged outputs are published after the mesh is complete.
    if (direct && address && !(address & 3)) {
        RACE_READ_COUNT(RACE_COUNT_MESH_INPUT);
        const void *mapped = race_tick_inline_read(address, size);
        if (!mapped) mapped = span_reads && size ? span_read(address, size) : race_tick_mapped_read_call(address, size);
        if (mapped) {
            ++mapped_inputs;
            return mapped;
        }
    }
#else
    (void)direct;
#endif
    return get(uc, address, copy, size) ? copy : NULL;
}

static bool bounded(const void *values, size_t size)
{
    const uint8_t *bytes = values;
    size_t i = 0;
#if defined(__ARM_NEON)
    // 11.16 (point 61): the same test as projection_regular_value, four values at a time over the whole mesh arrays (model,
    // camera space, UV, light). Regular means zero or an exponent of 103..151, i.e. |bits| - 0x33800000 <= 0x187fffff unsigned.
#if VITA_GOG_RACE_PLAY
    if (size >= 64 && !face_old) {
#else
    if (size >= 64) {
#endif
        const uint32x4_t magnitude = vdupq_n_u32(UINT32_C(0x7fffffff)), low = vdupq_n_u32(UINT32_C(0x33800000));
        const uint32x4_t span = vdupq_n_u32(UINT32_C(0x187fffff)), zero = vdupq_n_u32(0);
        uint32x4_t all = vdupq_n_u32(UINT32_MAX);
        for (; i + 16 <= size; i += 16) {
            const uint32x4_t bits = vandq_u32(vld1q_u32((const uint32_t *)(const void *)(bytes + i)), magnitude);
            all = vandq_u32(all, vorrq_u32(vceqq_u32(bits, zero), vcleq_u32(vsubq_u32(bits, low), span)));
        }
        const uint32x2_t half = vand_u32(vget_low_u32(all), vget_high_u32(all));
        if ((vget_lane_u32(half, 0) & vget_lane_u32(half, 1)) != UINT32_MAX) return false;
    }
#endif
    for (; i < size; i += sizeof(float)) {
        float value;
        memcpy(&value, bytes + i, sizeof(value));
        if (!projection_regular_value(value)) {
            return false;
        }
    }
    return true;
}

static uint16_t compare(double value, double limit)
{
    return value < limit ? 0x0100 : value == limit ? 0x4000 : 0;
}

static bool read_face_geometry(uc_engine *uc, const Face *face, const Mesh *mesh,
    const ClipFrustum *frustum, FaceGeometry *work)
{
    WORKER_SCOPE(WORKER_IN_FACE_READ);
    ClipGeometry *geometry = &work->geometry;
    geometry->count = face->count;
    if (face->count < 3 || face->count > CLIP_INPUT_LIMIT
        || !get(uc, face->indices, work->indices, face->count * sizeof(work->indices[0]))) {
        return false;
    }
    for (unsigned i = 0; i < face->count; ++i) {
        if (work->indices[i] >= mesh->vertex_count) {
            return false;
        }
        memcpy(geometry->xyz[i], inputs.transformed[work->indices[i]], sizeof(geometry->xyz[i]));
    }
    work->visible = clip_frustum_keeps_face(geometry, frustum, &work->frustum_status);
    if (!work->visible) {
        return true;
    }
    uint32_t uv_indices[CLIP_INPUT_LIMIT];
    if (!get(uc, face->uv_indices, uv_indices, face->count * sizeof(*uv_indices))) {
        return false;
    }
    for (unsigned i = 0; i < face->count; ++i) {
        if (uv_indices[i] >= mesh->uv_count) {
            return false;
        }
        memcpy(geometry->uv[i], inputs.uv[uv_indices[i]], sizeof(geometry->uv[i]));
        memcpy(geometry->light[i], inputs.light[work->indices[i]], sizeof(geometry->light[i]));
    }
    memcpy(&geometry->plane[0], &frustum->far_enabled, sizeof(float));
    geometry->plane[1] = frustum->near_y;
    return true;
}

#if VITA_GOG_RACE_PLAY
static bool face_inside_near_plane(const ClipGeometry *geometry)
{
    for (unsigned i = 0; i < geometry->count; ++i) {
        if (geometry->xyz[i][1] <= geometry->plane[1]) return false;
    }
    return true;
}
#endif

static void project_face_geometry(FaceGeometry *work, float focal, const float center[2], bool near_depth, bool reuse)
{
    WORKER_SCOPE(WORKER_IN_FACE_PROJECT);
    work->ready = true;
    if (!work->visible) {
        return;
    }
#if VITA_GOG_RACE_PLAY
    const bool unclipped = reuse && face_inside_near_plane(&work->geometry);
    if (unclipped) ++fast_faces;
#else
    const bool unclipped = false;
    (void)reuse;
#endif
    work->unclipped = unclipped;
    work->clip_status = unclipped ? 0 : clip_lift(&work->geometry, &work->clipped);
    const unsigned n = unclipped ? work->geometry.count : work->clipped.count;
    if (n > CLIP_OUTPUT_LIMIT) {
        work->ready = false;
        return;
    }
    if (n < 3) {
        return;
    }
    work->depth = FLT_MAX;
    for (unsigned i = 0; i < n; ++i) {
        float *position = work->projected[i];
#if VITA_GOG_RACE_PLAY
        if (unclipped) {
            const unsigned index = work->indices[i];
            float *cached = projected_vertices[index];
            if (projection_ready[index]) {
                ++reused_projection;
            } else {
                if (!project_square_point(work->geometry.xyz[i], focal, center, false, 0, cached)) {
                    work->ready = false;
                    return;
                }
                projection_ready[index] = 1;
            }
            memcpy(position, cached, sizeof(projected_vertices[0]));
        } else
#endif
        if (!project_square_point(work->clipped.xyz[i], focal, center, false, 0, position)) {
            work->ready = false;
            return;
        }
        if (near_depth) {
            position[2] = work->geometry.plane[1];
        }
        work->projection_status = compare(position[2], work->depth);
        if (position[2] < work->depth) {
            work->depth = position[2];
        }
    }
}

static bool stage_face(uc_engine *uc, const Face *face, const Mesh *mesh, const Camera *camera,
    const Canvas *canvas, const ClipFrustum *frustum, int32_t light_mode, uint32_t light_flags, uint32_t face_flags,
    const FaceGeometry *prepared)
{
    WORKER_SCOPE(WORKER_IN_MESH_STAGE);
    const unsigned at = batch.vertices;
    if (face->count < 3 || face->count > CLIP_INPUT_LIMIT || at + CLIP_OUTPUT_LIMIT > MAX_VERTICES
        || batch.cache_count + batch.faces >= CACHE_MAX_FACES) {
        return false;
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (batch.cursors[i] + at > CACHE_MAX_VERTICES - CACHE_RESERVE) {
            return false;
        }
    }
    CacheFace *entry = &batch.entries[batch.faces];
    if (batch.attempts == batch.faces) {
        const uint32_t address = CACHE_ENTRIES + (batch.cache_count + batch.faces) * sizeof(*entry);
        WORKER_WHERE(WORKER_IN_FACE_ENTRY);
        if (!get(uc, address, entry, sizeof(*entry))) {
            return false;
        }
        WORKER_WHERE(WORKER_IN_MESH_STAGE);
        batch.attempts++;
    }
    entry->xyz = CACHE_XYZ + (batch.cursors[0] + at) * sizeof(batch.xyz[0]);
    entry->uv = CACHE_UV + (batch.cursors[1] + at) * sizeof(batch.uv[0]);
    entry->light = CACHE_LIGHT + (batch.cursors[2] + at) * sizeof(batch.light[0]);
    entry->lighting_mode = face->lighting_mode < light_mode ? face->lighting_mode : light_mode;
    batch.projected = entry->xyz;
    batch.input.count = face->count;
    batch.input.xyz_indices = face->indices;
    batch.input.uv_indices = face->uv_indices;
    batch.output.uv = entry->uv;
    batch.output.light = entry->light;
    batch.clip_light[0] = entry->light;
    batch.clip_light[1] = batch.input.light;

    FaceGeometry local;
    bool live_lighting = false;
#if VITA_GOG_MESH_GROUP_WORKER
    if (!prepared) prepared = group_face(uc, face, mesh, frustum, &live_lighting);
#endif
    if (!prepared) {
        if (!read_face_geometry(uc, face, mesh, frustum, &local)) return false;
        const bool near_depth = (face->flags & 0x400) != 0;
#if VITA_GOG_RACE_PLAY
        project_face_geometry(&local, camera->focal, canvas->center, near_depth, project_mesh);
#else
        project_face_geometry(&local, camera->focal, canvas->center, near_depth, false);
#endif
        prepared = &local;
    }
    if (!prepared->ready) {
        return false;
    }
#if VITA_GOG_RACE_PLAY
    face_trace_count.visible += prepared->visible;
    face_trace_count.fast += prepared->visible && prepared->unclipped;
    face_trace_count.clipped += prepared->visible && !prepared->unclipped;
#endif
    batch.scratch[5] = face->indices;
    batch.scratch[6] = batch.input.xyz;
    batch.output.count = 0;
    batch.status = prepared->frustum_status;
    if (!prepared->visible) {
        return true;
    }

    const ClipResult *clipped = &prepared->clipped;
    const ClipGeometry *geometry = &prepared->geometry;
    const float (*xyz)[3] = prepared->unclipped ? geometry->xyz : clipped->xyz;
    const float (*uv)[2] = prepared->unclipped ? geometry->uv : clipped->uv;
    const float (*light)[4] = prepared->unclipped ? geometry->light : clipped->light;
    batch.status = prepared->clip_status;
    const unsigned n = prepared->unclipped ? geometry->count : clipped->count;
    batch.output.count = n;
    const uint32_t scratch[] = {prepared->unclipped ? 0 : clipped->status, batch.input.uv, entry->uv, entry->light, batch.output.xyz,
        face->indices, batch.input.xyz, batch.input.light, face->uv_indices};
    memcpy(batch.scratch, scratch, sizeof(scratch));
    memcpy(batch.raw, xyz, n * sizeof(batch.raw[0]));
    memcpy(batch.uv + at, uv, n * sizeof(batch.uv[0]));
    if (live_lighting) {
        for (unsigned i = 0; i < n; ++i)
            memcpy(batch.light[at + i], inputs.light[prepared->indices[i]], sizeof(batch.light[0]));
    } else {
        memcpy(batch.light + at, light, n * sizeof(batch.light[0]));
    }
    if (n > batch.raw_extent) {
        batch.raw_extent = n;
    }
    if (at + n > batch.stream_extent) {
        batch.stream_extent = at + n;
    }
    if (n < 3) {
        return true;
    }
    if (entry->lighting_mode == 2 || !bounded(face->color, sizeof(face->color))) {
        return false;
    }

    memcpy(entry->color, face->color, sizeof(entry->color));
    if (light_flags & 2) {
        for (unsigned i = 0; i < 4; ++i) {
            entry->color[i] = camera->ambient[i] + entry->color[i];
        }
    }
    entry->flags = face->flags | face_flags;
    const bool translucent = mesh->color[3] != 1.0f;
    if (translucent) {
        entry->flags |= 2;
        entry->color[3] = (float)(((double)entry->color[3] * mesh->color[3]) * 0.5);
    }
    memcpy(batch.xyz + at, prepared->projected, n * sizeof(batch.xyz[0]));
    if (translucent) {
        for (unsigned i = 0; i < n; ++i) {
            float *alpha = &batch.light[at + i][3];
            *alpha = (float)(((double)*alpha * mesh->color[3]) * 0.5);
        }
    }
    batch.status = prepared->projection_status;
    entry->depth = prepared->depth;
    entry->count = n;
    entry->material = face->material;
    entry->cel = face->cel;
    memcpy(entry->uv_bias, mesh->uv_bias, sizeof(entry->uv_bias));
#if VITA_GOG_RACE_PLAY
    if (batch.faces < STATIC_TRACK_FACES && static_track_recording(mesh_address)) {
        StaticTrackFace *saved = &static_faces[batch.faces];
        saved->count = 0;
        if (!translucent && !(entry->flags & (2 | 0x400)) && n == face->count
            && n <= CLIP_INPUT_LIMIT && !memcmp(geometry->xyz, xyz, n * sizeof(xyz[0]))) {
            saved->cache_xyz = entry->xyz;
            saved->count = n;
            saved->source_face = (unsigned)(face - inputs.faces);
            saved->check_side = (face->flags & 1) == 0;
            saved->reverse_side = (mesh->orientation > 1) != ((face->flags & 0x800) != 0);
            memcpy(saved->normal, face->normal, sizeof(saved->normal));
            for (unsigned i = 0; i < n; ++i) {
                memcpy(saved->xyz[i], inputs.model[prepared->indices[i]], sizeof(saved->xyz[i]));
            }
        }
    }
#endif
#if VITA_GOG_TRACK_CACHE
    if (track_cache_recording()) {
        TrackFace *track = &track_faces[batch.faces];
        track->count = 0;
        if (mesh->color[3] == 1 && !(entry->flags & (2 | 0x400)) && n == face->count
            && n <= TRACK_FACE_VERTICES
            && !memcmp(geometry->xyz, xyz, n * sizeof(xyz[0]))) {
            track->address = entry->xyz;
            track->mesh = mesh_address;
            track->face = face - inputs.faces;
            track->count = n;
            memcpy(track->view.matrix, camera->transform, sizeof(track->view.matrix));
            memcpy(track->view.center, canvas->center, sizeof(track->view.center));
            track->view.focal = camera->focal;
            memcpy(track->xyz, xyz, n * sizeof(track->xyz[0]));
        }
    }
#endif
#if VITA_GOG_MESH_PREPARE_PROBE
    ClipGeometry probe_geometry;
    const ClipGeometry *probe_input = geometry;
    if (live_lighting && prepared->unclipped) {
        probe_geometry = *geometry;
        for (unsigned i = 0; i < n; ++i)
            memcpy(probe_geometry.light[i], inputs.light[prepared->indices[i]], sizeof(probe_geometry.light[0]));
        probe_input = &probe_geometry;
    }
    mesh_prepare_probe_face(probe_input, prepared->indices, (face->flags & 0x400) != 0,
        batch.xyz + at, batch.uv + at, batch.light + at, n);
#endif
    batch.faces++;
    batch.vertices += n;
    return true;
}

static bool output(uint32_t address, const void *expected, size_t size)
{
    if (!size) {
        return true;
    }
    void *guest = clip_image_pointer(&image, address, size);
    if (!guest || output_count == sizeof(outputs) / sizeof(outputs[0])) {
        return false;
    }
    outputs[output_count++] = (Output){address, size, expected, guest};
    return true;
}

static bool finish_batch(void)
{
    WORKER_SCOPE(WORKER_IN_MESH_FINISH);
    output_count = 0;
    if (batch.attempts == 0) {
        return true;
    }
    const uint32_t count = batch.cache_count, *cursor = batch.cursors;
    const bool ready =
        output(CACHE_ENTRIES + count * sizeof(CacheFace), batch.entries, batch.attempts * sizeof(CacheFace))
        && output(CACHE_XYZ + cursor[0] * sizeof(batch.xyz[0]), batch.xyz, batch.vertices * sizeof(batch.xyz[0]))
        && output(CACHE_UV + cursor[1] * sizeof(batch.uv[0]), batch.uv, batch.stream_extent * sizeof(batch.uv[0]))
        && output(CACHE_LIGHT + cursor[2] * sizeof(batch.light[0]), batch.light, batch.stream_extent * sizeof(batch.light[0]))
        && output(RAW_POINTS, batch.raw, batch.raw_extent * sizeof(batch.raw[0]))
        && output(CACHE_COUNT, &batch.cache_count, sizeof(batch.cache_count))
        && output(CACHE_CURSORS, batch.cursors, sizeof(batch.cursors))
        && output(DRAWN_FACES, &batch.drawn, sizeof(batch.drawn))
        && output(STREAM_IN, &batch.input, sizeof(batch.input))
        && output(STREAM_OUT, &batch.output, sizeof(batch.output))
        && output(PROJECTED_REF, &batch.projected, sizeof(batch.projected))
        && output(CLIP_SCRATCH, batch.scratch, sizeof(batch.scratch))
        && output(CLIP_LIGHT_REFS, batch.clip_light, sizeof(batch.clip_light));
    batch.cache_count += batch.faces;
    batch.drawn += batch.faces;
    for (unsigned i = 0; i < 3; ++i) {
        batch.cursors[i] += batch.vertices;
    }
    return ready;
}

static bool select_face(uc_engine *uc, const Face *face, const Mesh *mesh, const float origin[3],
    uint32_t draw_mode, int32_t secondary_vertices, uint16_t *status, bool *selected)
{
    WORKER_SCOPE(WORKER_IN_MESH_SIDE);
    uint32_t first;
    if (!get(uc, face->indices, &first, sizeof(first)) || first >= mesh->vertex_count
        || !bounded(face->normal, sizeof(face->normal))) {
        return false;
    }
    const float *v = inputs.model[first];
    const double side = (((double)origin[0] - v[0]) * face->normal[0]
        + ((double)origin[2] - v[2]) * face->normal[2]) + ((double)origin[1] - v[1]) * face->normal[1];
    *status = compare(side, 0);
    const bool back = (side <= 0) != (mesh->orientation > 1);
    const bool reversed = (face->flags & 0x800) != 0;
    *selected = back == reversed || (face->flags & 1) || (draw_mode == 1 && reversed) || secondary_vertices > 0;
    return true;
}

#if VITA_GOG_MESH_FACE_WORKER || VITA_GOG_MESH_GROUP_WORKER
enum { CPU3_MASK = 0x80000, WORKER_MIN_FACES = 16, WORKER_MIN_VISIBLE = 6, WORKER_VERIFY_PACKETS = 8 };

#if VITA_GOG_MESH_FACE_WORKER
typedef struct {
    FaceGeometry output;
    uint16_t side_status;
    bool selected, near_depth;
} FaceJob;

static FaceJob jobs[MAX_FACES / 2];
static unsigned job_count, worker_checked, queued_meshes, queued_faces;
static uint64_t packet_us, wait_us, work_us, worker_elapsed;
static float job_focal, job_center[2];
#else
enum { GEOSET = 0x00deb110,
    MESH_STRIDE = 0x94, GROUP_BASE_MESHES = 32, GROUP_BASE_FACES = 768, GROUP_BASE_POINTS = 8192,
    GROUP_MESHES = 192, GROUP_FACES = 3072, GROUP_POINTS = 16384, GROUP_NODES = 256,
    SCENE_CHUNK = 8, SCENE_PLACEMENT_SLOTS = 512 };

typedef struct {
    uint32_t count, meshes;
} GeoSet;

typedef struct {
    uint32_t number, type;
    int32_t mesh_index;
    uint32_t parent, count, child, sibling;
    float unused[9], matrix[12];
    int32_t secondary_vertices;
} DrawNode;

typedef struct {
    uint16_t point[CLIP_INPUT_LIMIT], uv[CLIP_INPUT_LIMIT];
    uint8_t count;
    bool near_depth;
} CachedGroupFace;

typedef struct {
    uint32_t address, placement;
    unsigned first_point, points, uvs, first_face, faces;
    float matrix[12], composed[12];
    const float (*point_data)[3];
    const float (*uv_data)[2];
    const CachedGroupFace *topology;
} GroupMesh;

typedef struct {
    FaceGeometry output;
    uint32_t uv_indices[CLIP_INPUT_LIMIT];
    bool valid, near_depth;
} GroupFace;

static bool snapshot_face(const CachedGroupFace *cached, GroupFace *job);

_Static_assert(offsetof(DrawNode, matrix) == 0x40 && offsetof(DrawNode, secondary_vertices) == 0x70,
    "GOG model hierarchy node");

enum { TOPOLOGY_MODELS = 128, TOPOLOGY_FACES = 4096 };

typedef struct {
    uint32_t mesh, faces;
    unsigned count, first, points, uvs;
} GroupTopology;

static GroupTopology topology[TOPOLOGY_MODELS];
static CachedGroupFace topology_faces[TOPOLOGY_FACES];
static unsigned topology_models, topology_used, topology_hits, topology_misses;

enum { SOURCE_POINTS = 16384 };
typedef struct {
    uint32_t point_address, uv_address;
    unsigned point_count, uv_count, first_point, first_uv;
} GroupSource;
static struct {
    GroupSource entries[TOPOLOGY_MODELS];
    float points[SOURCE_POINTS][3], uv[SOURCE_POINTS][2];
    unsigned entries_used, points_used, uv_used;
} *cached_source;
static unsigned source_hits, source_misses, source_saved_bytes;
static bool reuse_transform, transform_rejected;
enum { FRUSTUM_REFERENCE, FRUSTUM_SCALAR_CACHE, FRUSTUM_NEON_CACHE };
static unsigned frustum_kernel;
static atomic_uint frustum_scalar_vertices, frustum_neon_vertices;
static int8_t frustum_order[GROUP_POINTS][6];
#if VITA_GOG_RACE_PLAY
static bool group_fast_clip;
static float group_projected[GROUP_POINTS][3];
static uint8_t group_projected_ready[GROUP_POINTS];
static atomic_uint group_fast_clip_faces, group_fast_clip_vertices, group_fast_clip_reuse;
#endif
static unsigned transform_verified, transform_hits, transform_points;
static uint64_t transform_reference_us, transform_verify_us, transform_reuse_us;
enum { TRANSFORM_CHECKS = 64 };

static void close_scene_stream(void);
static void drain_scene_stream(void);

void mesh_group_reset_topology(void)
{
    drain_scene_stream();
    topology_models = topology_used = 0;
    if (cached_source) cached_source->entries_used = cached_source->points_used = cached_source->uv_used = 0;
}

static GroupMesh group_meshes[GROUP_MESHES];
static GroupFace group_faces_base[GROUP_BASE_FACES], *group_faces = group_faces_base;
static CachedGroupFace group_topology[GROUP_FACES];
static float group_points[GROUP_POINTS][3], group_transformed[GROUP_POINTS][3];
static float group_uv[GROUP_POINTS][2], group_light[GROUP_POINTS][4];
static unsigned group_mesh_count, group_face_count, group_point_count, group_uv_count, nodes_seen;
static Camera group_camera;
static Canvas group_canvas;
static ClipFrustum group_frustum;
static const GroupMesh *group_current;
static bool group_for_root, group_race_mode, group_race_packet, group_light_changed, group_scene_mode;
static bool scene_enqueuing, scene_submitted, scene_copying;
static SceUID scene_more = -1;
static atomic_uint scene_published;
static atomic_bool scene_open;
static unsigned scene_jobs_seen, scene_fallbacks, scene_ready_hits, scene_transform_begin, scene_positions[SCENE_PLACEMENT_SLOTS];
static uint64_t scene_copy_bytes, scene_work_us, scene_early_us, scene_first_need_wait;
static int scene_cpu = -1;

#if VITA_GOG_RACE_PLAY
static bool mesh_group_scene_copying(void)
{
    return scene_copying;
}
#endif
static uint32_t race_current_mesh, race_current_placement;
static const GroupMesh *race_reused_transform;
static unsigned race_pose_conflicts, race_pose_recovered, race_same_mesh_jobs;
static unsigned race_stream_mismatch, race_topology_mismatch, race_clip_light_mismatch;
#if VITA_GOG_RACE_PLAY
static struct { uint32_t mesh, model; } race_models[2][GROUP_MESHES];
static unsigned race_models_used[2];
static bool race_snapshot_open, race_replay_enabled = true;
#endif
static unsigned group_queued, group_collected, group_jobs, group_prepared_faces, group_reused, group_stale;
static unsigned group_verified;
static uint64_t packet_us, work_us, overlap_us, first_result_us;
static unsigned group_late, group_frame;
static bool worker_rejected, first_result_seen;
static int group_mode = -1;
static unsigned group_workers;
static uint32_t group_fpscr;
static uint64_t group_submitted, group_root_end;
static atomic_bool group_stopping;
static atomic_uint group_generation, group_next, group_remaining;
static atomic_bool mesh_ready[GROUP_MESHES];

typedef struct {
    SceUID thread, wake;
    unsigned completed;
    int cpu;
    uint64_t start, finish, work, early;
} GroupWorker;

static GroupWorker group_worker[2] = {{.thread = -1, .wake = -1}, {.thread = -1, .wake = -1}};

enum { GEOMETRY_TRACE_FRAMES = 8192 };
typedef struct {
    uint64_t begin[MESH_TRACE_COUNT], end[MESH_TRACE_COUNT];
    uint64_t snapshot_us, worker_us, producer_overlap_us;
    unsigned packets, used, late;
    int8_t cpu[MESH_TRACE_COUNT];
} GeometryFrame;
static GeometryFrame geometry_frame, geometry_trace[GEOMETRY_TRACE_FRAMES];
static unsigned geometry_trace_count, geometry_trace_dropped;
static SceUID geometry_producer;

void mesh_group_trace(MeshTracePhase phase, bool enter)
{
    if (group_mode < 0 || sceKernelGetThreadId() != geometry_producer) return;
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (enter) {
        if (!geometry_frame.begin[phase]) {
            SceKernelThreadInfo info = {.size = sizeof(info)};
            geometry_frame.begin[phase] = now;
            geometry_frame.cpu[phase] = sceKernelGetThreadInfo(geometry_producer, &info) == 0 ? info.currentCpuId : -1;
        }
    } else {
        geometry_frame.end[phase] = now;
    }
}

static void trace_geometry_frame(void)
{
    if (!geometry_frame.end[MESH_TRACE_PRESENT]) return;
    geometry_frame.snapshot_us = packet_us;
    geometry_frame.worker_us = work_us;
    geometry_frame.producer_overlap_us = overlap_us;
    geometry_frame.packets = group_queued;
    geometry_frame.used = group_reused;
    geometry_frame.late = group_late;
    if (geometry_trace_count < GEOMETRY_TRACE_FRAMES) geometry_trace[geometry_trace_count++] = geometry_frame;
    else ++geometry_trace_dropped;
    geometry_frame = (GeometryFrame){0};
}

static void report_geometry_trace(void)
{
    if (group_mode < 0) return;
    fprintf(report, "geometry_trace thread=%d frames=%u dropped=%u time=wall\n",
        geometry_producer, geometry_trace_count, geometry_trace_dropped);
    for (unsigned i = 0; i < geometry_trace_count; ++i) {
        const GeometryFrame *f = &geometry_trace[i];
        fprintf(report, "geometry_trace_frame=%u snapshot_us=%" PRIu64 " worker_us=%" PRIu64
            " overlap_us=%" PRIu64 " packets=%u used=%u late=%u", i + 1, f->snapshot_us, f->worker_us,
            f->producer_overlap_us, f->packets, f->used, f->late);
        static const char *const phases[] = {"tick", "hud", "list", "present"};
        for (unsigned phase = 0; phase < MESH_TRACE_COUNT; ++phase) {
            fprintf(report, " %s=%" PRIu64 ",%" PRIu64 ",%d", phases[phase],
                f->begin[phase], f->end[phase], f->cpu[phase]);
        }
        fputc('\n', report);
    }
}


static bool bounded_matrix(const float matrix[12])
{
    for (unsigned i = 0; i < 12; ++i) {
        if (!(matrix[i] >= -0x1p30f && matrix[i] <= 0x1p30f)) {
            return false;
        }
    }
    return true;
}

static void point_frustum(const float point[3], int8_t order[6])
{
    const double x = point[0], y = point[1], z = point[2];
    const double bounds[] = {group_frustum.near_y, group_frustum.far_y, y * group_frustum.min_x,
        y * group_frustum.max_x, y * group_frustum.max_z, y * group_frustum.min_z};
    const double coordinates[] = {y, y, x, x, z, z};
    for (unsigned i = 0; i < 6; ++i) order[i] = (coordinates[i] > bounds[i]) - (coordinates[i] < bounds[i]);
}

static void prepare_frustum(const float (*points)[3], unsigned count, int8_t (*order)[6])
{
    unsigned i = 0, scalar = 0, neon = 0;
    if (frustum_kernel == FRUSTUM_NEON_CACHE && projection_regular_value(group_frustum.min_x)
        && projection_regular_value(group_frustum.max_x) && projection_regular_value(group_frustum.min_z)
        && projection_regular_value(group_frustum.max_z) && projection_regular_value(group_frustum.near_y)
        && projection_regular_value(group_frustum.far_y)) {
        for (; i + 4 <= count; i += 4) {
            const float32x4x3_t xyz = vld3q_f32(points[i]);
            const float32x4_t x = xyz.val[0], y = xyz.val[1], z = xyz.val[2];
            const float32x4_t coordinate[6] = {y, y, x, x, z, z};
            const float32x4_t limit[6] = {vdupq_n_f32(group_frustum.near_y), vdupq_n_f32(group_frustum.far_y),
                vmulq_n_f32(y, group_frustum.min_x), vmulq_n_f32(y, group_frustum.max_x),
                vmulq_n_f32(y, group_frustum.max_z), vmulq_n_f32(y, group_frustum.min_z)};
            int32_t lanes[6][4];
            for (unsigned plane = 0; plane < 6; ++plane) {
                const int32x4_t below = vreinterpretq_s32_u32(neon_below(coordinate[plane], limit[plane]));
                const int32x4_t above = vreinterpretq_s32_u32(neon_above(coordinate[plane], limit[plane]));
                vst1q_s32(lanes[plane], vsubq_s32(below, above));
            }
            for (unsigned lane = 0; lane < 4; ++lane) {
                // A distinct float is on the same side of the rounded and exact product.
                // Recompute ties and any exceptional inputs in the original precision.
                const float *point = points[i + lane];
                bool exact = projection_regular_value(point[0]) && projection_regular_value(point[1])
                    && projection_regular_value(point[2]);
                for (unsigned plane = 0; plane < 6; ++plane) {
                    exact &= lanes[plane][lane] != 0;
                    order[i + lane][plane] = (int8_t)lanes[plane][lane];
                }
                if (!exact) {
                    point_frustum(point, order[i + lane]);
                    ++scalar;
                } else {
                    ++neon;
                }
            }
        }
    }
    for (; i < count; ++i) {
        point_frustum(points[i], order[i]);
        ++scalar;
    }
    atomic_fetch_add_explicit(&frustum_scalar_vertices, scalar, memory_order_relaxed);
    atomic_fetch_add_explicit(&frustum_neon_vertices, neon, memory_order_relaxed);
}

static unsigned cached_plane(const FaceGeometry *face, const int8_t (*orders)[6], unsigned plane,
    bool lower, uint16_t *status)
{
    const unsigned count = face->geometry.count;
    for (unsigned i = 0; i < count; ++i) {
        const int order = orders[face->indices[i ? count - i : 0]][plane];
        const int compare_order = i && plane >= 2 ? -order : order;
        *status = compare_order < 0 ? 0x0100 : compare_order == 0 ? 0x4000 : 0;
        if (lower ? order >= 0 : order <= 0) return i ? 2 : 1;
    }
    return 0;
}

static bool cached_frustum(const FaceGeometry *face, const int8_t (*orders)[6], uint16_t *status)
{
    const unsigned near = cached_plane(face, orders, 0, true, status);
    if (!near || (near == 1 && group_frustum.far_enabled && !cached_plane(face, orders, 1, false, status))) return false;
    const unsigned left = cached_plane(face, orders, 2, true, status);
    if (!left || (left == 1 && !cached_plane(face, orders, 3, false, status))) return false;
    const unsigned top = cached_plane(face, orders, 4, false, status);
    return top == 2 || (top == 1 && cached_plane(face, orders, 5, true, status));
}

#if VITA_GOG_RACE_PLAY
static bool project_group_unclipped(FaceGeometry *face, const GroupMesh *mesh, bool near_depth,
    unsigned *vertices, unsigned *reused)
{
    if (!group_fast_clip || !face->visible || group_frustum.far_enabled || !face_inside_near_plane(&face->geometry)) return false;
    face->depth = FLT_MAX;
    for (unsigned i = 0; i < face->geometry.count; ++i) {
        const unsigned index = mesh->first_point + face->indices[i];
        if (!group_projected_ready[index]) {
            if (!project_square_point(group_transformed[index], group_camera.focal, group_canvas.center,
                    false, 0, group_projected[index])) return false;
            group_projected_ready[index] = true;
            ++*vertices;
        } else {
            ++*reused;
        }
        float *position = face->projected[i];
        memcpy(position, group_projected[index], sizeof(group_projected[0]));
        if (near_depth) position[2] = group_frustum.near_y;
        face->projection_status = compare(position[2], face->depth);
        if (position[2] < face->depth) face->depth = position[2];
    }
    face->ready = face->unclipped = true;
    face->clip_status = 0;
    return true;
}
#endif

static void prepare_group_mesh(unsigned i)
{
    GroupMesh *mesh = &group_meshes[i];
    float (*transformed)[3] = group_transformed + mesh->first_point;
#if VITA_GOG_RACE_PLAY
    if (frustum_kernel) {
        mesh_transform_native_kernel(mesh->composed, group_camera.transform, mesh->matrix,
            mesh->point_data, transformed, mesh->points);
    } else
#endif
    {
        mesh_transform_matrix(mesh->composed, group_camera.transform, mesh->matrix);
        mesh_transform_points(mesh->composed, mesh->point_data, transformed, mesh->points);
    }
    const bool valid_points = bounded(transformed, mesh->points * sizeof(transformed[0]));
    int8_t (*orders)[6] = frustum_order + mesh->first_point;
    if (valid_points && frustum_kernel) prepare_frustum(transformed, mesh->points, orders);
#if VITA_GOG_RACE_PLAY
    unsigned shortcuts = 0, vertices = 0, reused = 0;
    if (group_fast_clip) memset(group_projected_ready + mesh->first_point, 0, mesh->points);
#endif
    for (unsigned j = 0; j < mesh->faces; ++j) {
        GroupFace *face = &group_faces[mesh->first_face + j];
        face->valid = valid_points && snapshot_face(&mesh->topology[j], face);
        if (!face->valid) continue;
        FaceGeometry *out = &face->output;
        for (unsigned v = 0; v < out->geometry.count; ++v) {
            const unsigned point = out->indices[v];
            memcpy(out->geometry.xyz[v], transformed[point], sizeof(out->geometry.xyz[v]));
            memcpy(out->geometry.uv[v], mesh->uv_data[face->uv_indices[v]], sizeof(out->geometry.uv[v]));
            memcpy(out->geometry.light[v], group_light[mesh->first_point + point], sizeof(out->geometry.light[v]));
        }
        out->visible = frustum_kernel ? cached_frustum(out, orders, &out->frustum_status)
            : clip_frustum_keeps_face(&out->geometry, &group_frustum, &out->frustum_status);
#if VITA_GOG_RACE_PLAY
        if (project_group_unclipped(out, mesh, face->near_depth, &vertices, &reused)) {
            ++shortcuts;
            continue;
        }
#endif
        project_face_geometry(out, group_camera.focal, group_canvas.center, face->near_depth, false);
    }
#if VITA_GOG_RACE_PLAY
    if (shortcuts) {
        atomic_fetch_add_explicit(&group_fast_clip_faces, shortcuts, memory_order_relaxed);
        atomic_fetch_add_explicit(&group_fast_clip_vertices, vertices, memory_order_relaxed);
        atomic_fetch_add_explicit(&group_fast_clip_reuse, reused, memory_order_relaxed);
    }
#endif
    atomic_store_explicit(&mesh_ready[i], true, memory_order_release);
}

static unsigned run_group(void)
{
    unsigned completed = 0;
    for (;;) {
        const unsigned i = atomic_fetch_add_explicit(&group_next, 1, memory_order_relaxed);
        if (i >= group_mesh_count) return completed;
        prepare_group_mesh(i);
        ++completed;
    }
}

static unsigned run_scene_stream(GroupWorker *worker)
{
    unsigned done = 0;
    worker->work = worker->early = 0;
    for (;;) {
        const unsigned ready_jobs = atomic_load_explicit(&scene_published, memory_order_acquire);
        if (done < ready_jobs) {
            const bool early = atomic_load_explicit(&scene_open, memory_order_acquire);
            const uint64_t start = sceKernelGetSystemTimeWide();
            while (done < ready_jobs) prepare_group_mesh(done++);
            const uint64_t elapsed = sceKernelGetSystemTimeWide() - start;
            worker->work += elapsed;
            if (early && atomic_load_explicit(&scene_open, memory_order_acquire)) worker->early += elapsed;
            continue;
        }
        if (!atomic_load_explicit(&scene_open, memory_order_acquire)) {
            if (done == atomic_load_explicit(&scene_published, memory_order_acquire)) return done;
            continue;
        }
        if (sceKernelWaitSema(scene_more, 1, NULL) < 0) return done;
    }
}

static int prepare_group_worker(SceSize size, void *args)
{
    if (size != sizeof(unsigned)) return -1;
    const unsigned index = *(const unsigned *)args;
    GroupWorker *worker = &group_worker[index];
    while (sceKernelWaitSema(worker->wake, 1, NULL) >= 0) {
        if (atomic_load_explicit(&group_stopping, memory_order_acquire)) return 0;
        atomic_load_explicit(&group_generation, memory_order_acquire);
        uint32_t previous_fpscr;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(previous_fpscr));
        __asm__ volatile("vmsr fpscr, %0" : : "r"(group_fpscr) : "memory");
        SceKernelThreadInfo info = {.size = sizeof(info)};
        worker->cpu = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0 ? info.currentCpuId : -1;
        worker->start = sceKernelGetSystemTimeWide();
        worker->completed = group_scene_mode ? run_scene_stream(worker) : run_group();
        worker->finish = sceKernelGetSystemTimeWide();
        __asm__ volatile("vmsr fpscr, %0" : : "r"(previous_fpscr) : "memory");
        atomic_fetch_sub_explicit(&group_remaining, 1, memory_order_acq_rel);
    }
    return -1;
}

bool mesh_group_dispatch_enabled(void)
{
    return group_mode >= 0 && !worker_rejected && !group_race_mode;
}

static void take_group_mode(void)
{
    static const char path[] = "ux0:/data/SW_RACER/mesh-workers.txt";
#if VITA_GOG_RACE_PLAY
    group_scene_mode = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/mesh-scene-packet.txt") >= 0;
    group_race_mode = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/mesh-race-prep.txt") >= 0;
    if (group_scene_mode) {
        group_faces = calloc(GROUP_FACES, sizeof(*group_faces));
        if (!group_faces) {
            group_faces = group_faces_base;
            group_scene_mode = false;
            fputs("mesh_scene_packet=fallback_ram\n", report);
        } else {
            group_race_mode = true;
        }
    }
#endif
    static const char cache_path[] = "ux0:/data/SW_RACER/mesh-data-cache.txt";
    if (group_race_mode) {
        group_mode = group_scene_mode && sceIoRemove("ux0:/data/SW_RACER/mesh-scene-serial.txt") >= 0 ? 0 : 1;
        if (group_scene_mode && group_mode) {
            scene_more = sceKernelCreateSema("RacerSceneMeshes", 0, 0, 1, NULL);
            if (scene_more < 0) group_mode = 0;
        }
    } else {
        FILE *file = fopen(path, "rb");
        if (!file) return;
        const int count = fgetc(file);
        const bool valid = fgetc(file) == '\n' && fgetc(file) == EOF && count >= '0' && count <= '2';
        fclose(file);
        if (!valid || sceIoRemove(path) < 0) return;
        group_mode = count - '0';
    }
    geometry_producer = sceKernelGetThreadId();
    if (sceIoRemove(cache_path) >= 0 || group_race_mode) {
        cached_source = calloc(1, sizeof(*cached_source));
        fprintf(report, "mesh_data_cache bytes=%u\n", cached_source ? (unsigned)sizeof(*cached_source) : 0);
    }
    reuse_transform = sceIoRemove("ux0:/data/SW_RACER/mesh-transform-reuse.txt") >= 0 || group_race_mode;
#if VITA_GOG_RACE_PLAY
    group_fast_clip = sceIoRemove("ux0:/data/SW_RACER/mesh-clip-fast.txt") >= 0;
    if (group_fast_clip) fputs("mesh_group_clip=shared_projection\n", report);
#endif
    static const char frustum_path[] = "ux0:/data/SW_RACER/mesh-frustum.txt";
    FILE *frustum = fopen(frustum_path, "rb");
    if (frustum) {
        char mode[12];
        const bool complete = fgets(mode, sizeof(mode), frustum) && fgetc(frustum) == EOF;
        fclose(frustum);
        if (complete && sceIoRemove(frustum_path) >= 0) {
            if (!strcmp(mode, "scalar\n")) frustum_kernel = FRUSTUM_SCALAR_CACHE;
            if (!strcmp(mode, "neon\n")) frustum_kernel = FRUSTUM_NEON_CACHE;
        }
        fprintf(report, "mesh_frustum_kernel=%u\n", frustum_kernel);
    }
    const unsigned masks[] = {0x40000, CPU3_MASK};
    for (unsigned i = 0; i < (unsigned)group_mode; ++i) {
        GroupWorker *worker = &group_worker[i];
        worker->wake = sceKernelCreateSema("RacerMeshReady", 0, 0, 1, NULL);
        if (worker->wake >= 0) {
            worker->thread = sceKernelCreateThread("RacerMeshGroup", prepare_group_worker,
                sceKernelGetThreadCurrentPriority(), 64 * 1024, 0, masks[i], NULL);
        }
        const int result = worker->thread < 0 ? worker->thread : sceKernelStartThread(worker->thread, sizeof(i), &i);
        fprintf(report, "mesh_group_worker=%u thread=%d mask=0x%x status=%d\n", i, worker->thread, masks[i], result);
        thread_load_note("RacerMeshGroup", worker->thread);
        if (result < 0) {
            if (worker->thread >= 0) sceKernelDeleteThread(worker->thread);
            if (worker->wake >= 0) sceKernelDeleteSema(worker->wake);
            *worker = (GroupWorker){.thread = -1, .wake = -1};
            break;
        }
        ++group_workers;
    }
    fprintf(report, "mesh_group_mode=%d active_workers=%u\n", group_mode, group_workers);
    if (group_scene_mode) fprintf(report, "mesh_scene_packet=%s capacity=%u faces=%u backing_bytes=%u\n",
        group_workers ? "stream_cpu2" : "serial", GROUP_MESHES, GROUP_FACES,
        (unsigned)(GROUP_FACES * sizeof(*group_faces)));
    else if (group_race_mode) fprintf(report, "mesh_race_prep=%s\n", group_workers ? "queued_pod_models" : "fallback");
}

void mesh_face_batch_shutdown(void)
{
    drain_scene_stream();
    atomic_store_explicit(&group_stopping, true, memory_order_release);
    for (unsigned i = 0; i < group_workers; ++i) {
        GroupWorker *worker = &group_worker[i];
        sceKernelSignalSema(worker->wake, 1);
        sceKernelWaitThreadEnd(worker->thread, NULL, NULL);
        sceKernelDeleteThread(worker->thread);
        sceKernelDeleteSema(worker->wake);
    }
    group_workers = 0;
    if (scene_more >= 0) sceKernelDeleteSema(scene_more);
    if (group_faces != group_faces_base) free(group_faces);
    group_faces = group_faces_base;
    free(cached_source);
    cached_source = NULL;
    report_geometry_trace();
}
#endif

#if VITA_GOG_MESH_FACE_WORKER
static uint32_t job_fpscr;
static SceUID worker_thread = -1, work_available = -1, work_finished = -1;
static atomic_bool worker_stopping;
static atomic_uint job_ready, job_done;
static bool worker_rejected;
static int worker_cpu;

static int face_worker(SceSize size, void *args)
{
    (void)size;
    (void)args;
    while (sceKernelWaitSema(work_available, 1, NULL) >= 0) {
        if (atomic_load_explicit(&worker_stopping, memory_order_acquire)) {
            return 0;
        }
        atomic_load_explicit(&job_ready, memory_order_acquire);
        uint32_t saved_fpscr;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(saved_fpscr));
        __asm__ volatile("vmsr fpscr, %0" : : "r"(job_fpscr) : "memory");
        SceKernelThreadInfo info = {.size = sizeof(info)};
        worker_cpu = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0 ? info.currentCpuId : -1;
        const uint64_t start = sceKernelGetSystemTimeWide();
#if VITA_GOG_MESH_GROUP_WORKER
        run_group();
#else
        for (unsigned i = 0; i < job_count; ++i) {
            if (jobs[i].selected) {
                project_face_geometry(&jobs[i].output, job_focal, job_center, jobs[i].near_depth, false);
            }
        }
#endif
        worker_elapsed = sceKernelGetSystemTimeWide() - start;
        __asm__ volatile("vmsr fpscr, %0" : : "r"(saved_fpscr) : "memory");
        atomic_fetch_add_explicit(&job_done, 1, memory_order_release);
        if (sceKernelSignalSema(work_finished, 1) < 0) {
            return -1;
        }
    }
    return -1;
}

void mesh_face_batch_shutdown(void)
{
    if (worker_thread >= 0) {
        atomic_store_explicit(&worker_stopping, true, memory_order_release);
        sceKernelSignalSema(work_available, 1);
        sceKernelWaitThreadEnd(worker_thread, NULL, NULL);
        sceKernelDeleteThread(worker_thread);
        worker_thread = -1;
    }
    if (work_available >= 0) {
        sceKernelDeleteSema(work_available);
        work_available = -1;
    }
    if (work_finished >= 0) {
        sceKernelDeleteSema(work_finished);
        work_finished = -1;
    }
}

static void start_worker(void)
{
    work_available = sceKernelCreateSema("RacerMeshWork", 0, 0, 1, NULL);
    work_finished = sceKernelCreateSema("RacerMeshDone", 0, 0, 1, NULL);
    int status = work_available < 0 ? work_available : work_finished;
    if (status >= 0) {
        worker_thread = sceKernelCreateThread("RacerMeshWorker", face_worker,
            sceKernelGetThreadCurrentPriority(), 16 * 1024, 0, CPU3_MASK, NULL);
        thread_load_note("RacerMeshWorker", worker_thread);
        status = worker_thread < 0 ? worker_thread : sceKernelStartThread(worker_thread, 0, NULL);
        if (status < 0 && worker_thread >= 0) {
            sceKernelDeleteThread(worker_thread);
            worker_thread = -1;
        }
    }
    if (status < 0) {
        mesh_face_batch_shutdown();
    }
    fprintf(report, "mesh_face_worker_start=%d\n", status);
}

static bool queue_faces(uc_engine *uc, const Mesh *mesh, const ClipFrustum *frustum, const float origin[3],
    uint32_t draw_mode, int32_t secondary_vertices, float focal, const float center[2], unsigned first, uint32_t fpscr)
{
    if (worker_thread < 0 || worker_rejected || !active || mesh->face_count < WORKER_MIN_FACES) {
        return false;
    }
    const uint64_t start = sceKernelGetSystemTimeWide();
    unsigned visible = 0;
    job_count = mesh->face_count - first;
    for (unsigned i = 0; i < job_count; ++i) {
        FaceJob *job = &jobs[i];
        const Face *face = &inputs.faces[first + i];
        if (!select_face(uc, face, mesh, origin, draw_mode, secondary_vertices, &job->side_status, &job->selected)) {
            return false;
        }
        job->near_depth = (face->flags & 0x400) != 0;
        if (job->selected) {
            if (!read_face_geometry(uc, face, mesh, frustum, &job->output)) {
                return false;
            }
            visible += job->output.visible;
        }
    }
    if (visible < WORKER_MIN_VISIBLE) {
        return false;
    }
    job_focal = focal;
    memcpy(job_center, center, sizeof(job_center));
    job_fpscr = fpscr;
    atomic_fetch_add_explicit(&job_ready, 1, memory_order_release);
    if (sceKernelSignalSema(work_available, 1) < 0) {
        worker_rejected = true;
        return false;
    }
    ++queued_meshes;
    queued_faces += visible;
    packet_us += sceKernelGetSystemTimeWide() - start;
    return true;
}
#endif

static bool matching_face(const FaceGeometry *left, const FaceGeometry *right)
{
    if (left->ready != right->ready || left->visible != right->visible) {
        return false;
    }
    if (!left->visible || !left->ready) {
        return true;
    }
    const ClipResult *a = &left->clipped, *b = &right->clipped;
    const unsigned count = left->unclipped ? left->geometry.count : a->count;
    const unsigned other = right->unclipped ? right->geometry.count : b->count;
    const unsigned status = left->unclipped ? 0 : a->status;
    const unsigned other_status = right->unclipped ? 0 : b->status;
    const float (*xyz)[3] = left->unclipped ? left->geometry.xyz : a->xyz;
    const float (*other_xyz)[3] = right->unclipped ? right->geometry.xyz : b->xyz;
    const float (*uv)[2] = left->unclipped ? left->geometry.uv : a->uv;
    const float (*other_uv)[2] = right->unclipped ? right->geometry.uv : b->uv;
    const float (*light_values)[4] = left->unclipped ? left->geometry.light : a->light;
    const float (*other_light)[4] = right->unclipped ? right->geometry.light : b->light;
    if (other != count || status != other_status || left->clip_status != right->clip_status
        || memcmp(xyz, other_xyz, count * sizeof(*xyz))
        || memcmp(uv, other_uv, count * sizeof(*uv))
        || memcmp(light_values, other_light, count * sizeof(*light_values))) {
        return false;
    }
    return count < 3 || (left->projection_status == right->projection_status
        && memcmp(&left->depth, &right->depth, sizeof(left->depth)) == 0
        && memcmp(left->projected, right->projected, count * sizeof(left->projected[0])) == 0);
}

#if VITA_GOG_MESH_FACE_WORKER
static bool collect_faces(void)
{
    const uint64_t start = sceKernelGetSystemTimeWide();
    unsigned timeout_us = 1000000;
    if (sceKernelWaitSema(work_finished, 1, &timeout_us) < 0) {
        return false;
    }
    atomic_load_explicit(&job_done, memory_order_acquire);
    wait_us += sceKernelGetSystemTimeWide() - start;
    work_us += worker_elapsed;
    if (worker_checked < WORKER_VERIFY_PACKETS || worker_cpu != 3) {
        bool match = worker_cpu == 3;
        for (unsigned i = 0; i < job_count; ++i) {
            FaceJob *job = &jobs[i];
            if (job->selected) {
                FaceGeometry serial = job->output;
                project_face_geometry(&serial, job_focal, job_center, job->near_depth, false);
                match &= matching_face(&job->output, &serial);
                job->output = serial;
            }
        }
        if (!match) {
            worker_rejected = true;
            fprintf(report, "mesh_face_worker_verify=FAIL packets=%u cpu=%d\n", worker_checked, worker_cpu);
        } else if (++worker_checked == WORKER_VERIFY_PACKETS) {
            fprintf(report, "mesh_face_worker_verify=PASS packets=%u cpu=%d\n", worker_checked, worker_cpu);
        }
    }
    return true;
}
#endif
#endif

#if VITA_GOG_MESH_GROUP_WORKER
static bool group_collect(void)
{
    if (atomic_load_explicit(&group_remaining, memory_order_acquire)) return false;
    if (!group_submitted) return true;
    ++group_collected;
    const uint64_t end_of_root = group_root_end ? group_root_end : (uint64_t)sceKernelGetSystemTimeWide();
    uint64_t span_begin[2] = {0}, span_end[2] = {0};
    for (unsigned i = 0; i < group_workers; ++i) {
        const GroupWorker *worker = &group_worker[i];
        if (!worker->completed) continue;
        if (group_scene_mode) {
            scene_cpu = worker->cpu;
            scene_work_us += worker->work;
            scene_early_us += worker->early;
            work_us += worker->work;
        } else {
            work_us += worker->finish - worker->start;
        }
        span_begin[i] = worker->start;
        span_end[i] = worker->finish < end_of_root ? worker->finish : end_of_root;
        if (span_end[i] > span_begin[i]) overlap_us += span_end[i] - span_begin[i];
        if ((group_frame % 32 == 0 || group_verified < 64) && group_collected <= 2) {
            fprintf(report, "mesh_group_interval frame=%u worker=%u thread=%d cpu=%d queued_us=%" PRIu64
                " begin_us=%" PRIu64 " end_us=%" PRIu64 " meshes=%u\n", group_frame, i, worker->thread,
                worker->cpu, group_submitted, worker->start, worker->finish, worker->completed);
        }
    }
    const uint64_t intersection_begin = span_begin[0] > span_begin[1] ? span_begin[0] : span_begin[1];
    const uint64_t intersection_end = span_end[0] < span_end[1] ? span_end[0] : span_end[1];
    if (intersection_end > intersection_begin) overlap_us -= intersection_end - intersection_begin;
    group_submitted = 0;
    return true;
}

static CachedGroupFace decode_group_face(uc_engine *uc, const Mesh *mesh, const Face *face)
{
    CachedGroupFace cached = {0};
    uint32_t vertices[CLIP_INPUT_LIMIT], texels[CLIP_INPUT_LIMIT];
    if (face->count < 3 || face->count > CLIP_INPUT_LIMIT
        || !get(uc, face->indices, vertices, face->count * sizeof(*vertices))
        || !get(uc, face->uv_indices, texels, face->count * sizeof(*texels))) return cached;
    for (unsigned i = 0; i < face->count; ++i) {
        if (vertices[i] >= mesh->vertex_count || texels[i] >= mesh->uv_count) return (CachedGroupFace){0};
        cached.point[i] = vertices[i];
        cached.uv[i] = texels[i];
    }
    cached.count = face->count;
    cached.near_depth = (face->flags & 0x400) != 0;
    return cached;
}

static const CachedGroupFace *get_group_topology(uc_engine *uc, uint32_t address, const Mesh *mesh)
{
    for (unsigned i = 0; i < topology_models; ++i) {
        const GroupTopology *entry = &topology[i];
        if (entry->mesh == address && entry->faces == mesh->faces && entry->count == mesh->face_count
            && entry->points == mesh->vertex_count && entry->uvs == mesh->uv_count) {
            ++topology_hits;
            return topology_faces + entry->first;
        }
    }
    ++topology_misses;
    if (topology_models == TOPOLOGY_MODELS || mesh->face_count > TOPOLOGY_FACES - topology_used
        || !get(uc, mesh->faces, faces, mesh->face_count * sizeof(*faces))) return NULL;
    const GroupTopology entry = {address, mesh->faces, mesh->face_count, topology_used, mesh->vertex_count, mesh->uv_count};
    for (unsigned i = 0; i < mesh->face_count; ++i) {
        topology_faces[topology_used++] = decode_group_face(uc, mesh, &faces[i]);
    }
    topology[topology_models++] = entry;
    return topology_faces + entry.first;
}

static bool snapshot_face(const CachedGroupFace *cached, GroupFace *job)
{
    if (!cached->count) return false;
    FaceGeometry *out = &job->output;
    out->geometry.count = cached->count;
    for (unsigned i = 0; i < cached->count; ++i) {
        out->indices[i] = cached->point[i];
        job->uv_indices[i] = cached->uv[i];
    }
    memcpy(&out->geometry.plane[0], &group_frustum.far_enabled, sizeof(float));
    out->geometry.plane[1] = group_frustum.near_y;
    job->near_depth = cached->near_depth;
    return true;
}

static bool snapshot_sources(uc_engine *uc, const Mesh *mesh, const float (**points)[3], const float (**uv)[2])
{
    const size_t point_bytes = mesh->vertex_count * sizeof(group_points[0]);
    const size_t uv_bytes = mesh->uv_count * sizeof(group_uv[0]);
    if (cached_source) {
#if VITA_GOG_RACE_PLAY
        const float (*live_points)[3] = race_tick_mapped_read(mesh->vertices, point_bytes);
        const float (*live_uv)[2] = race_tick_mapped_read(mesh->uv, uv_bytes);
#else
        const float (*live_points)[3] = clip_image_pointer(&image, mesh->vertices, point_bytes);
        const float (*live_uv)[2] = clip_image_pointer(&image, mesh->uv, uv_bytes);
#endif
        if (live_points && live_uv) {
            bool found = false;
            for (unsigned i = 0; i < cached_source->entries_used; ++i) {
                const GroupSource *entry = &cached_source->entries[i];
                if (entry->point_address != mesh->vertices || entry->uv_address != mesh->uv
                    || entry->point_count != mesh->vertex_count || entry->uv_count != mesh->uv_count) continue;
                found = true;
                const float (*saved_points)[3] = cached_source->points + entry->first_point;
                const float (*saved_uv)[2] = cached_source->uv + entry->first_uv;
                if (!memcmp(saved_points, live_points, point_bytes) && !memcmp(saved_uv, live_uv, uv_bytes)) {
                    *points = saved_points;
                    *uv = saved_uv;
                    ++source_hits;
                    source_saved_bytes += point_bytes + uv_bytes;
                    return true;
                }
                break;
            }
            if (!found && cached_source->entries_used < TOPOLOGY_MODELS
                && mesh->vertex_count <= SOURCE_POINTS - cached_source->points_used
                && mesh->uv_count <= SOURCE_POINTS - cached_source->uv_used
                && bounded(live_points, point_bytes) && bounded(live_uv, uv_bytes)) {
                const unsigned p = cached_source->points_used, t = cached_source->uv_used;
                cached_source->entries[cached_source->entries_used++] = (GroupSource){
                    mesh->vertices, mesh->uv, mesh->vertex_count, mesh->uv_count, p, t};
                memcpy(cached_source->points + p, live_points, point_bytes);
                memcpy(cached_source->uv + t, live_uv, uv_bytes);
                cached_source->points_used += mesh->vertex_count;
                cached_source->uv_used += mesh->uv_count;
                *points = cached_source->points + p;
                *uv = cached_source->uv + t;
                ++source_misses;
                return true;
            }
        }
        ++source_misses;
    }
    float (*copied_points)[3] = group_points + group_point_count;
    float (*copied_uv)[2] = group_uv + group_uv_count;
    if (!get(uc, mesh->vertices, copied_points, point_bytes) || !bounded(copied_points, point_bytes)
        || !get(uc, mesh->uv, copied_uv, uv_bytes) || !bounded(copied_uv, uv_bytes)) return false;
    *points = copied_points;
    *uv = copied_uv;
    return true;
}

static void snapshot_mesh_at(uc_engine *uc, uint32_t address, uint32_t placement, const float matrix[12])
{
    const unsigned mesh_limit = group_scene_mode ? GROUP_MESHES : GROUP_BASE_MESHES;
    const unsigned face_limit = group_scene_mode ? GROUP_FACES : GROUP_BASE_FACES;
    const unsigned point_limit = group_scene_mode ? GROUP_POINTS : GROUP_BASE_POINTS;
    if (group_mesh_count == mesh_limit || !bounded_matrix(matrix)) return;
    Mesh mesh;
    const float (*points)[3], (*uv)[2];
    if (address > UINT32_MAX - 0x4c || !get(uc, (uint32_t)address + 0x4c, &mesh, sizeof(mesh))
        || (!group_scene_mode && !mesh.remaining) || !mesh.vertex_count || mesh.vertex_count > MAX_POINTS
        || mesh.vertex_count > point_limit - group_point_count || !mesh.uv_count || mesh.uv_count > MAX_POINTS
        || mesh.uv_count > point_limit - group_uv_count
        || !mesh.face_count || mesh.face_count > MAX_FACES || mesh.face_count > face_limit - group_face_count
        || !snapshot_sources(uc, &mesh, &points, &uv)
        || !get(uc, mesh.light, group_light + group_point_count, mesh.vertex_count * sizeof(group_light[0]))
        || !bounded(group_light + group_point_count, mesh.vertex_count * sizeof(group_light[0]))) {
        return;
    }
    const CachedGroupFace *cached = get_group_topology(uc, address, &mesh);
    if (!cached) {
        if (!get(uc, mesh.faces, faces, mesh.face_count * sizeof(*faces))) return;
        CachedGroupFace *snapshot = group_topology + group_face_count;
        for (unsigned i = 0; i < mesh.face_count; ++i)
            snapshot[i] = decode_group_face(uc, &mesh, &faces[i]);
        cached = snapshot;
    }
    unsigned first_usable = 0;
    while (first_usable < mesh.face_count && !cached[first_usable].count) ++first_usable;
    if (first_usable == mesh.face_count) return;
    GroupMesh *job = &group_meshes[group_mesh_count++];
    *job = (GroupMesh){
        .address = address, .placement = placement, .first_point = group_point_count, .points = mesh.vertex_count,
        .uvs = mesh.uv_count, .first_face = group_face_count, .faces = mesh.face_count,
        .point_data = points, .uv_data = uv, .topology = cached,
    };
    memcpy(job->matrix, matrix, sizeof(job->matrix));
    group_point_count += mesh.vertex_count;
    group_uv_count += mesh.uv_count;
    group_face_count += mesh.face_count;
    if (group_scene_mode) scene_copy_bytes += sizeof(job->matrix) + mesh.vertex_count * sizeof(group_light[0])
        + ((const void *)points == (const void *)(group_points + job->first_point)
            ? mesh.vertex_count * sizeof(group_points[0]) + mesh.uv_count * sizeof(group_uv[0]) : 0);
}

static void snapshot_mesh(uc_engine *uc, const GeoSet *set, const DrawNode *node)
{
    if (node->mesh_index < 0 || (unsigned)node->mesh_index >= set->count || node->secondary_vertices > 0) return;
    const uint64_t address = (uint64_t)set->meshes + (unsigned)node->mesh_index * (uint64_t)MESH_STRIDE;
    if (address <= UINT32_MAX) snapshot_mesh_at(uc, (uint32_t)address, 0, node->matrix);
}

static uint32_t snapshot_tree(uc_engine *uc, const GeoSet *set, uint32_t address, unsigned depth)
{
    DrawNode node;
    if (depth == 24 || nodes_seen >= GROUP_NODES || group_mesh_count == GROUP_BASE_MESHES
        || !address || address > UINT32_MAX - 0x80 || !get(uc, address + 0x80, &node, sizeof(node))) {
        return 0;
    }
    ++nodes_seen;
    snapshot_mesh(uc, set, &node);
    uint32_t child = node.child;
    for (unsigned i = 0; child && i < node.count && i < GROUP_NODES; ++i) {
        child = snapshot_tree(uc, set, child, depth + 1);
    }
    return node.sibling;
}

static bool snapshot_camera(uc_engine *uc)
{
    uint32_t address, mirror;
    return get(uc, CAMERA_REF, &address, sizeof(address)) && get(uc, address, &group_camera, sizeof(group_camera))
        && group_camera.type == 1 && group_camera.project_list == PROJECT_SQUARE
        && get(uc, group_camera.canvas, &group_canvas, sizeof(group_canvas))
        && get(uc, group_camera.frustum, &group_frustum, sizeof(group_frustum))
        && bounded_matrix(group_camera.transform) && projection_regular_value(group_camera.focal)
        && bounded(group_canvas.center, sizeof(group_canvas.center))
        && bounded(&group_frustum.near_y, 2 * sizeof(float)) && bounded(&group_frustum.min_z, 5 * sizeof(float))
        && get(uc, MIRROR, &mirror, sizeof(mirror)) && mirror != 1;
}

static void submit_group(bool race_packet)
{
    group_race_packet = race_packet;
    if (group_mesh_count < 2) {
        return;
    }
    group_for_root = true;
    first_result_seen = false;
    group_root_end = 0;
    group_submitted = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < group_mesh_count; ++i) {
        atomic_store_explicit(&mesh_ready[i], false, memory_order_relaxed);
    }
    atomic_store_explicit(&group_next, 0, memory_order_relaxed);
    __asm__ volatile("vmrs %0, fpscr" : "=r"(group_fpscr));
    atomic_store_explicit(&group_remaining, group_workers, memory_order_relaxed);
    atomic_fetch_add_explicit(&group_generation, 1, memory_order_release);
    if (!group_workers) {
        run_group();
        work_us += sceKernelGetSystemTimeWide() - group_submitted;
    }
    for (unsigned i = 0; i < group_workers; ++i) {
        if (sceKernelSignalSema(group_worker[i].wake, 1) < 0) {
            atomic_fetch_sub_explicit(&group_remaining, 1, memory_order_acq_rel);
            worker_rejected = true;
        }
    }
    ++group_queued;
    group_jobs += group_mesh_count;
    group_prepared_faces += group_face_count;
}
void mesh_group_begin(uc_engine *uc, uint32_t stack)
{
    if (!active || failed || !mesh_group_dispatch_enabled()) return;
    uint32_t args[2];
    if (!get(uc, stack, args, sizeof(args)) || args[0] != MESH_GROUP_RETURN) return;
    group_for_root = false;
    if (!group_collect()) {
        ++group_late;
        return;
    }
    const uint64_t started = sceKernelGetSystemTimeWide();
    uint32_t geoset_address;
    GeoSet set;
    if (!get(uc, GEOSET, &geoset_address, sizeof(geoset_address)) || !get(uc, geoset_address, &set, sizeof(set))
        || !set.meshes || !set.count || set.count > 4096 || !snapshot_camera(uc)) return;
    group_mesh_count = group_face_count = group_point_count = group_uv_count = nodes_seen = 0;
    snapshot_tree(uc, &set, args[1], 0);
    packet_us += sceKernelGetSystemTimeWide() - started;
    submit_group(false);
}

static void close_scene_stream(void)
{
    if (!scene_enqueuing) return;
    scene_enqueuing = false;
    atomic_store_explicit(&scene_published, group_mesh_count, memory_order_release);
    atomic_store_explicit(&scene_open, false, memory_order_release);
    if (scene_submitted) sceKernelSignalSema(scene_more, 1);
}

static void drain_scene_stream(void)
{
    if (!group_scene_mode) return;
    close_scene_stream();
    while (atomic_load_explicit(&group_remaining, memory_order_acquire)) sceKernelDelayThread(20);
}

#if VITA_GOG_RACE_PLAY
bool mesh_group_whole_scene(void)
{
    return group_scene_mode;
}

bool mesh_group_race_requested(void)
{
    return group_race_mode && race_replay_enabled && (group_workers || group_scene_mode) && !worker_rejected;
}

void mesh_group_race_replay(bool active)
{
    race_replay_enabled = active;
}

void mesh_group_race_begin(uc_engine *uc)
{
    if (!mesh_group_race_requested()) return;
    race_models_used[0] = race_models_used[1] = 0;
    race_current_mesh = race_current_placement = 0;
    race_reused_transform = NULL;
    race_snapshot_open = active && !failed;
    if (!group_scene_mode || !race_snapshot_open) return;
    if (!group_collect() || !snapshot_camera(uc)) {
        race_snapshot_open = false;
        ++scene_fallbacks;
        return;
    }
    group_mesh_count = group_face_count = group_point_count = group_uv_count = 0;
    group_for_root = scene_submitted = first_result_seen = false;
    group_root_end = 0;
    scene_enqueuing = true;
    group_race_packet = true;
    memset(scene_positions, 0, sizeof(scene_positions));
    atomic_store_explicit(&scene_published, 0, memory_order_relaxed);
    atomic_store_explicit(&scene_open, true, memory_order_release);
}

static unsigned scene_position(uint32_t mesh, uint32_t model)
{
    unsigned slot = ((mesh >> 2) ^ ((model >> 2) * UINT32_C(2654435761) >> 13)) % SCENE_PLACEMENT_SLOTS;
    for (unsigned i = 0; i < SCENE_PLACEMENT_SLOTS; ++i) {
        const unsigned stored = scene_positions[slot];
        if (!stored || (group_meshes[stored - 1].address == mesh && group_meshes[stored - 1].placement == model)) return slot;
        slot = (slot + 1) % SCENE_PLACEMENT_SLOTS;
    }
    return SCENE_PLACEMENT_SLOTS;
}

static void queue_scene_mesh(uc_engine *uc, uint32_t mesh, uint32_t model)
{
    if (!scene_enqueuing) return;
    ++scene_jobs_seen;
    const unsigned slot = scene_position(mesh, model);
    if (slot == SCENE_PLACEMENT_SLOTS || scene_positions[slot]) return;
    const uint64_t began = sceKernelGetSystemTimeWide();
    const unsigned before = group_mesh_count;
    float pose[12];
    scene_copying = true;
    if (get(uc, model, pose, sizeof(pose))) snapshot_mesh_at(uc, mesh, model, pose);
    scene_copying = false;
    packet_us += sceKernelGetSystemTimeWide() - began;
    if (before == group_mesh_count) return;
    scene_positions[slot] = group_mesh_count;
    atomic_store_explicit(&mesh_ready[before], false, memory_order_relaxed);
    // Publish chunks while the guest is still traversing later models.
    if (group_workers && group_mesh_count % SCENE_CHUNK == 0) {
        atomic_store_explicit(&scene_published, group_mesh_count, memory_order_release);
        if (!scene_submitted) {
            scene_submitted = true;
            group_submitted = sceKernelGetSystemTimeWide();
            __asm__ volatile("vmrs %0, fpscr" : "=r"(group_fpscr));
            atomic_store_explicit(&group_remaining, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&group_generation, 1, memory_order_release);
            if (sceKernelSignalSema(group_worker[0].wake, 1) < 0) {
                atomic_store_explicit(&group_remaining, 0, memory_order_release);
                worker_rejected = true;
                scene_submitted = false;
            }
        } else {
            sceKernelSignalSema(scene_more, 1);
        }
    }
}

void mesh_group_race_queue(uc_engine *uc, uint32_t mesh, uint32_t model, bool player)
{
    if (!race_snapshot_open || !mesh || !model) return;
    if (group_scene_mode) {
        queue_scene_mesh(uc, mesh, model);
        return;
    }
    const unsigned side = player ? 1 : 0;
    unsigned slot = race_models_used[side];
    if (slot == GROUP_BASE_MESHES) return;
    for (unsigned i = 0; i < slot; ++i) {
        if (race_models[side][i].mesh == mesh && race_models[side][i].model == model) return;
    }
    race_models[side][slot].mesh = mesh;
    race_models[side][slot].model = model;
    ++race_models_used[side];
}

void mesh_group_race_prepare(uc_engine *uc)
{
    if (!race_snapshot_open) return;
    race_snapshot_open = false;
    group_for_root = false;
    if (group_scene_mode) {
        close_scene_stream();
        if (!group_mesh_count || worker_rejected) return;
        group_for_root = true;
        if (!scene_submitted) {
            const uint64_t started = sceKernelGetSystemTimeWide();
            atomic_store_explicit(&group_next, 0, memory_order_relaxed);
            run_group();
            scene_work_us += sceKernelGetSystemTimeWide() - started;
            if (group_workers) scene_first_need_wait += sceKernelGetSystemTimeWide() - started;
        }
        ++group_queued;
        group_jobs += group_mesh_count;
        group_prepared_faces += group_face_count;
        return;
    }
    if (!group_collect()) {
        ++group_late;
        return;
    }
    const uint64_t started = sceKernelGetSystemTimeWide();
    if (!snapshot_camera(uc)) return;
    group_mesh_count = group_face_count = group_point_count = group_uv_count = 0;
    unsigned staged[2] = {0, 0};
    // Keep a share of the group for each side of the pack. The original list
    // owns ordering, reference counts, material state and all guest writes.
    for (unsigned i = 0; i < GROUP_BASE_MESHES && group_mesh_count < GROUP_BASE_MESHES; ++i) {
        for (unsigned side = 0; side < 2; ++side) {
            if (i >= race_models_used[side]) continue;
            float pose[12];
            const unsigned before = group_mesh_count;
            if (get(uc, race_models[side][i].model, pose, sizeof(pose)))
                snapshot_mesh_at(uc, race_models[side][i].mesh, race_models[side][i].model, pose);
            staged[side] += group_mesh_count != before;
        }
    }
    for (unsigned i = 0; i < group_mesh_count; ++i) {
        for (unsigned j = 0; j < i; ++j) {
            if (group_meshes[i].address == group_meshes[j].address && group_meshes[i].placement != group_meshes[j].placement) {
                ++race_same_mesh_jobs;
                break;
            }
        }
    }
    const uint64_t snapshot_us = sceKernelGetSystemTimeWide() - started;
    packet_us += snapshot_us;
    submit_group(true);
    if (group_for_root && (group_frame % 32 == 0 || group_verified < 64))
        fprintf(report, "mesh_race_packet frame=%u opponent=%u player=%u points=%u faces=%u snapshot_us=%" PRIu64 "\n",
            group_frame, staged[0], staged[1], group_point_count, group_face_count, snapshot_us);
}

void mesh_group_race_use(uint32_t mesh, uint32_t model)
{
    race_current_mesh = mesh;
    race_current_placement = model;
    race_reused_transform = NULL;
}

void mesh_group_race_end(void)
{
    race_snapshot_open = false;
    close_scene_stream();
    if (group_race_mode) mesh_group_end();
}
#endif

bool mesh_group_transform_calibrating(void)
{
    return reuse_transform && group_for_root && !worker_rejected && !transform_rejected && transform_verified < TRANSFORM_CHECKS;
}

bool mesh_group_prepared_transform(const float camera[12], const float model[12], const float (*source)[3],
    unsigned count, float composed[12], float (*transformed)[3], float expected[12], float (*expected_points)[3], bool verify, uint64_t reference_us)
{
    if (!reuse_transform || transform_rejected || !group_for_root || worker_rejected
        || memcmp(camera, group_camera.transform, sizeof(group_camera.transform))) return false;
    if (verify == (transform_verified >= TRANSFORM_CHECKS)) return false;
    const uint64_t start = sceKernelGetSystemTimeWide();
    const size_t bytes = count * sizeof(*source);
    unsigned first = 0, end = group_mesh_count;
#if VITA_GOG_RACE_PLAY
    if (group_scene_mode) {
        const unsigned slot = scene_position(race_current_mesh, race_current_placement);
        if (slot == SCENE_PLACEMENT_SLOTS || !scene_positions[slot]) return false;
        end = scene_positions[slot];
        first = end - 1;
    }
#endif
    for (unsigned i = first; i < end; ++i) {
        const GroupMesh *mesh = &group_meshes[i];
        if (group_race_packet && (mesh->address != race_current_mesh || mesh->placement != race_current_placement))
            continue;
        if (mesh->points != count || memcmp(mesh->matrix, model, sizeof(mesh->matrix))
            || !atomic_load_explicit(&mesh_ready[i], memory_order_acquire)
            || memcmp(mesh->point_data, source, bytes)) continue;
        if (verify) {
            const bool same = !memcmp(expected, mesh->composed, sizeof(mesh->composed))
                && !memcmp(expected_points, group_transformed + mesh->first_point, bytes);
            transform_verify_us += sceKernelGetSystemTimeWide() - start;
            transform_reference_us += reference_us;
            if (!same || ++transform_verified == TRANSFORM_CHECKS) {
                fprintf(report, "mesh_group_transform_verify=%s checked=%u\n", same ? "PASS" : "FAIL", transform_verified);
            }
            transform_rejected = !same;
            return false;
        }
        memcpy(composed, mesh->composed, sizeof(mesh->composed));
        memcpy(transformed, group_transformed + mesh->first_point, bytes);
        if (group_race_packet) race_reused_transform = mesh;
        ++transform_hits;
        transform_points += count;
        transform_reuse_us += sceKernelGetSystemTimeWide() - start;
        return true;
    }
    return false;
}

static const GroupMesh *find_group_mesh(uint32_t address, const Mesh *mesh, const Camera *camera,
    const Canvas *canvas, const ClipFrustum *frustum)
{
    group_light_changed = false;
    if (!group_for_root || worker_rejected || camera->focal != group_camera.focal
        || memcmp(camera->transform, group_camera.transform, sizeof(camera->transform))
        || memcmp(canvas->center, group_canvas.center, sizeof(canvas->center))
        || memcmp(frustum, &group_frustum, sizeof(*frustum))) return NULL;
    bool wrong_placement = false, not_ready = false, changed = false;
    unsigned first = 0, end = group_mesh_count;
#if VITA_GOG_RACE_PLAY
    if (group_scene_mode) {
        const unsigned slot = scene_position(address, race_current_placement);
        if (slot == SCENE_PLACEMENT_SLOTS || !scene_positions[slot]) return NULL;
        end = scene_positions[slot];
        first = end - 1;
    }
#endif
    for (unsigned i = first; i < end; ++i) {
        const GroupMesh *job = &group_meshes[i];
        if (job->address != address || job->faces != mesh->face_count || job->points != mesh->vertex_count) continue;
        if (group_race_packet && (race_current_mesh != address || job->placement != race_current_placement)) {
            wrong_placement = true;
            continue;
        }
        if (!first_result_seen) {
            first_result_seen = true;
            first_result_us += sceKernelGetSystemTimeWide() - group_submitted;
        }
        if (!atomic_load_explicit(&mesh_ready[i], memory_order_acquire)) {
            not_ready = true;
            continue;
        }
        // The original geometry, UVs and lighting remain authoritative.
        // A transform committed from this same job has already been checked.
        if (job->uvs != mesh->uv_count
            || (race_reused_transform != job
                && memcmp(inputs.transformed, group_transformed + job->first_point, job->points * sizeof(group_transformed[0])))
            || memcmp(inputs.uv, job->uv_data, job->uvs * sizeof(group_uv[0]))) {
            changed = true;
            continue;
        }
        group_light_changed = memcmp(inputs.light, group_light + job->first_point,
            job->points * sizeof(group_light[0])) != 0;
        if (group_light_changed && !group_race_packet) {
            changed = true;
            continue;
        }
        if (wrong_placement) {
            ++race_pose_conflicts;
            ++race_pose_recovered;
        }
        if (group_scene_mode) ++scene_ready_hits;
        return job;
    }
    if (wrong_placement) ++race_pose_conflicts;
    if (not_ready) ++group_late;
    if (changed) {
        ++group_stale;
        if (group_race_packet) ++race_stream_mismatch;
    }
    return NULL;
}

void mesh_group_end(void)
{
    if (!group_for_root) return;
    group_root_end = sceKernelGetSystemTimeWide();
    group_for_root = false;
    group_collect();
}

static void on_draw_node(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    uint32_t stack;
    if (mesh_group_dispatch_enabled() && uc_reg_read(uc, UC_X86_REG_ESP, &stack) == UC_ERR_OK) {
        mesh_group_begin(uc, stack);
    }
}

static void on_draw_return(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)uc;
    (void)address;
    (void)size;
    (void)unused;
    if (!group_race_mode) mesh_group_end();
}

static const FaceGeometry *group_face(uc_engine *uc, const Face *face, const Mesh *mesh,
    const ClipFrustum *frustum, bool *live_lighting)
{
    const unsigned index = face - inputs.faces;
    if (!group_current || worker_rejected || index >= group_current->faces) return NULL;
    const GroupFace *job = &group_faces[group_current->first_face + index];
    const FaceGeometry *out = &job->output;
    uint32_t indices[CLIP_INPUT_LIMIT], uv_indices[CLIP_INPUT_LIMIT];
    if (!job->valid || !out->ready || out->geometry.count != face->count
        || job->near_depth != ((face->flags & 0x400) != 0)
        || !get(uc, face->indices, indices, face->count * sizeof(*indices))
        || !get(uc, face->uv_indices, uv_indices, face->count * sizeof(*uv_indices))
        || memcmp(indices, out->indices, face->count * sizeof(*indices))
        || memcmp(uv_indices, job->uv_indices, face->count * sizeof(*uv_indices))) {
        ++group_stale;
        if (group_race_packet) ++race_topology_mismatch;
        return NULL;
    }
    const bool update_light = group_light_changed && out->visible;
    const unsigned n = out->geometry.count;
    if (update_light && !out->unclipped && (out->clipped.count != n
        || memcmp(out->clipped.xyz, out->geometry.xyz, n * sizeof(out->geometry.xyz[0]))
        || memcmp(out->clipped.uv, out->geometry.uv, n * sizeof(out->geometry.uv[0])))) {
        ++group_stale;
        ++race_clip_light_mismatch;
        return NULL;
    }
    if (group_verified < 64) {
        FaceGeometry serial, checked;
        const bool ready = read_face_geometry(uc, face, mesh, frustum, &serial);
        if (ready) project_face_geometry(&serial, group_camera.focal, group_canvas.center, job->near_depth, false);
        const FaceGeometry *parallel = out;
        if (update_light) {
            checked = *out;
            float (*light)[4] = out->unclipped ? checked.geometry.light : checked.clipped.light;
            for (unsigned i = 0; i < n; ++i) memcpy(light[i], inputs.light[out->indices[i]], sizeof(light[0]));
            parallel = &checked;
        }
        const bool equivalent = ready && (serial.visible && parallel->visible ? matching_face(parallel, &serial)
            : serial.visible == parallel->visible && serial.frustum_status == parallel->frustum_status);
        if (!equivalent) {
            worker_rejected = true;
            fprintf(report, "mesh_group_worker_verify=FAIL faces=%u\n", group_verified);
            return NULL;
        }
        if (++group_verified == 64) {
            fprintf(report, "mesh_group_worker_verify=PASS faces=%u\n", group_verified);
        }
    }
    *live_lighting = update_light;
    ++group_reused;
    return out;
}
#endif

static bool prepare_data(uc_engine *uc, uint32_t edi, uint32_t edx, uint32_t ebp, uint16_t status, bool direct,
    const float (*camera_points)[3], uint32_t camera_source, unsigned camera_count)
{
    WORKER_SCOPE(WORKER_IN_MESH_HEAD);
    uint32_t current;
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if ((fpscr & 0x00c00000)
        || !get(uc, CURRENT_MESH, &current, sizeof(current)) || current != edi || edi != edx) {
        ++skipped[0];
        return false;
    }
    mesh_address = edi;
    Mesh mesh;
    if (edi > UINT32_MAX - 0x4c || !get(uc, edi + 0x4c, &mesh, sizeof(mesh))
        || !mesh.face_count || mesh.face_count > MAX_FACES || !mesh.vertex_count || mesh.vertex_count > MAX_POINTS
        || !mesh.uv_count || mesh.uv_count > MAX_POINTS || !bounded(&mesh.color[3], sizeof(float))) {
        ++skipped[1];
        return false;
    }
    uint32_t camera_address, mirror, driver, uv_bias, light_flags, face_flags, draw_mode;
    int32_t light_mode, secondary_vertices;
    Camera camera;
    Canvas canvas;
    ClipFrustum frustum;
    float origin[3];
    if (WHERE_IN(WORKER_IN_HEAD_CAMERA) || ebp > UINT32_MAX - 0x14 || !get(uc, ebp + 0x14, &secondary_vertices, sizeof(secondary_vertices))
        || !get(uc, CAMERA_REF, &camera_address, sizeof(camera_address))
        || !get(uc, camera_address, &camera, sizeof(camera)) || camera.type != 1 || camera.project_list != PROJECT_SQUARE
        || !get(uc, camera.canvas, &canvas, sizeof(canvas)) || canvas.raster > UINT32_MAX - 0x24
        || !get(uc, canvas.raster + 0x24, &driver, sizeof(driver)) || driver == 8
        || WHERE_IN(WORKER_IN_HEAD_FRUSTUM) || !get(uc, MIRROR, &mirror, sizeof(mirror)) || mirror == 1
        || !get(uc, camera.frustum, &frustum, sizeof(frustum))
        || !bounded(&frustum.near_y, 2 * sizeof(float)) || !bounded(&frustum.min_z, 5 * sizeof(float))
        || !bounded(camera.ambient, sizeof(camera.ambient)) || !projection_regular_value(camera.focal)
        || !bounded(canvas.center, sizeof(canvas.center)) || WHERE_IN(WORKER_IN_HEAD_FLAGS) || !get(uc, MODEL_ORIGIN, origin, sizeof(origin))
        || !bounded(origin, sizeof(origin)) || !get(uc, STREAM_IN + sizeof(ClipStreams), &uv_bias, sizeof(uv_bias)) || uv_bias
        || !get(uc, LIGHT_FLAGS, &light_flags, sizeof(light_flags)) || !get(uc, LIGHT_MODE, &light_mode, sizeof(light_mode))
        || !get(uc, FACE_FLAGS, &face_flags, sizeof(face_flags)) || !get(uc, DRAW_MODE, &draw_mode, sizeof(draw_mode))) {
        ++skipped[2];
        return false;
    }
    WORKER_WHERE(WORKER_IN_HEAD_STREAMS);
#if VITA_GOG_RACE_PLAY
    if (project_mesh) memset(projection_ready, 0, mesh.vertex_count);
#endif
    batch.faces = batch.attempts = batch.vertices = batch.raw_extent = batch.stream_extent = 0;
    if (!get(uc, STREAM_IN, &batch.input, sizeof(batch.input)) || batch.input.xyz != WORLD_POINTS
        || batch.input.uv != mesh.uv || batch.input.light != mesh.light
        || !get(uc, STREAM_OUT, &batch.output, sizeof(batch.output)) || batch.output.xyz != RAW_POINTS
        || !get(uc, DRAWN_FACES, &batch.drawn, sizeof(batch.drawn))
        || !get(uc, CACHE_COUNT, &batch.cache_count, sizeof(batch.cache_count))
        || !get(uc, CACHE_CURSORS, batch.cursors, sizeof(batch.cursors))
        || !get(uc, CLIP_SCRATCH, batch.scratch, sizeof(batch.scratch))) {
        ++skipped[3];
        return false;
    }
    WORKER_WHERE(WORKER_IN_MESH_INPUTS);
#if VITA_GOG_RACE_PLAY
    face_trace_secondary = secondary_vertices;
    face_trace_vertices = mesh.vertex_count;
    face_trace_uv = mesh.uv_count;
    face_trace_faces = mesh.face_count;
    face_trace_alpha = mesh.color[3];
#endif
    inputs.faces = mesh_input(uc, mesh.faces, faces, mesh.face_count * sizeof(*faces), direct);
    inputs.model = mesh_input(uc, mesh.vertices, model, mesh.vertex_count * sizeof(model[0]), direct);
    inputs.transformed = camera_points && secondary_vertices <= 0 && mesh.vertices == camera_source
        && mesh.vertex_count == camera_count ? camera_points
        : mesh_input(uc, batch.input.xyz, transformed, mesh.vertex_count * sizeof(transformed[0]), direct);
    inputs.uv = mesh_input(uc, mesh.uv, uv, mesh.uv_count * sizeof(uv[0]), direct);
    inputs.light = mesh_input(uc, mesh.light, light, mesh.vertex_count * sizeof(light[0]), direct);
    if (!inputs.faces || !inputs.model || !inputs.transformed || !inputs.uv || !inputs.light) {
        ++skipped[3];
        return false;
    }
    WORKER_WHERE(WORKER_IN_MESH_BOUNDED);
    if (!bounded(inputs.model, mesh.vertex_count * sizeof(model[0]))
        || !bounded(inputs.transformed, mesh.vertex_count * sizeof(transformed[0]))
        || !bounded(inputs.uv, mesh.uv_count * sizeof(uv[0]))
        || !bounded(inputs.light, mesh.vertex_count * sizeof(light[0]))) {
        ++skipped[3];
        return false;
    }
#if VITA_GOG_MESH_PREPARE_PROBE
    if (secondary_vertices <= 0) {
        mesh_prepare_probe_begin(uc, &image, ebp, edi, camera.transform, inputs.model, mesh.vertex_count, &frustum,
            camera.focal, canvas.center, mesh.color[3]);
    }
#endif
#if VITA_GOG_MESH_GROUP_WORKER
    group_current = secondary_vertices <= 0 ? find_group_mesh(edi, &mesh, &camera, &canvas, &frustum) : NULL;
#endif
    unsigned end = mesh.face_count;
#if VITA_GOG_MESH_FACE_WORKER
    const unsigned split = (mesh.face_count + 1) / 2;
    const bool queued = queue_faces(uc, &mesh, &frustum, origin, draw_mode, secondary_vertices,
        camera.focal, canvas.center, split, fpscr);
    if (queued) {
        end = split;
    }
#endif
    bool valid = true;
    WORKER_WHERE(WORKER_IN_MESH_SIDE);
    for (unsigned i = 0; valid && i < end; ++i) {
        bool selected = false;
        valid = select_face(uc, &inputs.faces[i], &mesh, origin, draw_mode, secondary_vertices, &batch.status, &selected)
            && (!selected || stage_face(uc, &inputs.faces[i], &mesh, &camera, &canvas, &frustum, light_mode,
                light_flags, face_flags, NULL));
#if VITA_GOG_RACE_PLAY
        face_trace_count.selected += selected;
#endif
    }
#if VITA_GOG_MESH_FACE_WORKER
    if (queued) {
        if (!collect_faces()) {
            worker_rejected = true;
            fputs("mesh_face_worker_error=wait\n", report);
            uc_emu_stop(uc);
            return false;
        }
        for (unsigned i = 0; valid && i < job_count; ++i) {
            const FaceJob *job = &jobs[i];
            batch.status = job->side_status;
            valid = !job->selected || stage_face(uc, &inputs.faces[split + i], &mesh, &camera, &canvas,
                &frustum, light_mode, light_flags, face_flags, &job->output);
        }
    }
#endif
    if (!valid) {
        ++skipped[4];
        return false;
    }
    batch.status |= status & ~X87_COMPARE;
    return finish_batch();
}

static bool prepare(uc_engine *uc)
{
    uint32_t edi, edx, ebp;
    uint16_t control, status, tags;
    const int regs[] = {UC_X86_REG_EDI, UC_X86_REG_EDX, UC_X86_REG_EBP, UC_X86_REG_ESP,
        UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&edi, &edx, &ebp, &stack, &control, &status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff) {
        ++skipped[0];
        return false;
    }
    return prepare_data(uc, edi, edx, ebp, status, false, NULL, 0, 0);
}

static void publish_faces(void)
{
    WORKER_SCOPE(WORKER_IN_MESH_PUBLISH);
    for (unsigned i = 0; i < output_count; ++i) {
        memcpy(outputs[i].guest, outputs[i].expected, outputs[i].size);
    }
#if VITA_GOG_TRACK_CACHE
    if (track_cache_recording()) {
        for (unsigned i = 0; i < batch.faces; ++i) {
            if (track_faces[i].count) {
                track_cache_mark(&track_faces[i]);
            }
        }
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (batch.faces <= STATIC_TRACK_FACES) static_track_record(mesh_address, static_faces, batch.faces);
#endif
    ++native_meshes;
    native_faces += batch.faces;
    native_vertices += batch.vertices;
}

#if VITA_GOG_RACE_SCENE
#if VITA_GOG_RACE_PLAY
enum { VERIFY_MESH_INPUTS = 8 };

static bool verify_mesh_inputs(uc_engine *uc, uint32_t edi, uint32_t edx, uint32_t ebp, uint16_t status, bool *same)
{
    WORKER_SCOPE(WORKER_IN_MESH_VERIFY);
    static Batch direct_batch;
    Output direct_output[sizeof(outputs) / sizeof(outputs[0])];
    const unsigned count = output_count;
    direct_batch = batch;
    memcpy(direct_output, outputs, count * sizeof(*outputs));

    // Both passes read the same guest state. Keep the copy-based result until the check passes.
    const bool reference_ok = prepare_data(uc, edi, edx, ebp, status, false, NULL, 0, 0);
    *same = reference_ok && count == output_count && direct_batch.status == batch.status;
    for (unsigned i = 0; *same && i < count; ++i) {
        const uintptr_t offset = (uintptr_t)direct_output[i].expected - (uintptr_t)&batch;
        *same = direct_output[i].address == outputs[i].address && direct_output[i].size == outputs[i].size
            && offset < sizeof(direct_batch) && outputs[i].size <= sizeof(direct_batch) - offset
            && memcmp((const uint8_t *)&direct_batch + offset, outputs[i].expected, outputs[i].size) == 0;
    }
    return reference_ok;
}

static uint32_t face_trace_hash(uint32_t hash, const void *data, size_t bytes)
{
    const uint32_t *words = data;
    for (size_t i = 0; i < bytes / 4; ++i) hash = (hash ^ words[i]) * UINT32_C(16777619);
    return hash;
}

static void face_trace_report(void)
{
    FaceTrace total = {0};
    for (unsigned i = 0; i < FACE_TRACE_SLOTS; ++i) {
        const FaceTrace *t = &face_trace_table[i];
        if (!t->mesh) continue;
        total.calls += t->calls;
        total.repeats += t->repeats;
        total.failed += t->failed;
        total.faces += t->faces;
        total.selected += t->selected;
        total.visible += t->visible;
        total.fast += t->fast;
        total.clipped += t->clipped;
        total.drawn += t->drawn;
        total.vertices += t->vertices;
        total.fused += t->fused;
        total.us += t->us;
        total.pairs += t->pairs;
        total.twice += t->twice;
        total.first_us += t->first_us;
        total.again_us += t->again_us;
        for (unsigned h = 0; h < FACE_TRACE_HASHES; ++h) total.same[h] += t->same[h];
        face_trace_printed[i] = false;
    }
    fprintf(report, "mesh_face_trace_summary scenes=%u distinct=%u overflow=%u calls=%u repeats=%u failed=%u faces=%u selected=%u"
        " visible=%u fast=%u clipped=%u drawn=%u vertices=%u fused=%u us=%" PRIu64 " pairs=%u same_static=%u same_light=%u"
        " same_view=%u same_output=%u twice=%u first_us=%" PRIu64 " again_us=%" PRIu64 "\n", face_trace_scene, face_trace_distinct,
        face_trace_overflow, total.calls, total.repeats, total.failed, total.faces, total.selected, total.visible, total.fast,
        total.clipped, total.drawn, total.vertices, total.fused, total.us, total.pairs, total.same[0], total.same[1], total.same[2],
        total.same[3], total.twice, total.first_us, total.again_us);
    for (unsigned rank = 0; rank < 80; ++rank) {
        int best = -1;
        for (unsigned i = 0; i < FACE_TRACE_SLOTS; ++i)
            if (face_trace_table[i].mesh && !face_trace_printed[i] && (best < 0 || face_trace_table[i].us > face_trace_table[best].us))
                best = (int)i;
        if (best < 0) break;
        face_trace_printed[best] = true;
        const FaceTrace *t = &face_trace_table[best];
        fprintf(report, "mesh_face_trace_mesh rank=%u us=%" PRIu64 " calls=%u repeats=%u failed=%u faces=%u selected=%u visible=%u"
            " fast=%u clipped=%u drawn=%u vertices=%u fused=%u points=%u uvs=%u mesh_faces=%u translucent=%u secondary=%u"
            " pairs=%u same_static=%u same_light=%u same_view=%u same_output=%u twice=%u first_us=%" PRIu64 " again_us=%" PRIu64
            " mesh=%08" PRIx32 " name=%s\n", rank, t->us,
            t->calls, t->repeats, t->failed, t->faces, t->selected, t->visible, t->fast, t->clipped, t->drawn, t->vertices,
            t->fused, t->vertex_count, t->uv_count, t->face_count, t->translucent, t->secondary, t->pairs, t->same[0], t->same[1],
            t->same[2], t->same[3], t->twice, t->first_us, t->again_us, t->mesh, t->name[0] ? t->name : "-");
    }
    fflush(report);
}

static void face_trace_record(uc_engine *uc, uint32_t mesh, bool ready, uint64_t elapsed, bool fused)
{
    WORKER_SCOPE(WORKER_IN_MESH_TRACE);
    unsigned slot = ((mesh >> 2) * UINT32_C(2654435761)) >> 22;
    FaceTrace *t = NULL;
    for (unsigned probe = 0; probe < FACE_TRACE_SLOTS; ++probe, slot = (slot + 1) & (FACE_TRACE_SLOTS - 1)) {
        if (face_trace_table[slot].mesh == mesh) {
            t = &face_trace_table[slot];
            break;
        }
        if (face_trace_table[slot].mesh) continue;
        if (face_trace_distinct >= FACE_TRACE_SLOTS * 3 / 4) break;
        ++face_trace_distinct;
        t = &face_trace_table[slot];
        t->mesh = mesh;
        if (get(uc, mesh, t->name, 32))
            for (unsigned c = 0; c < 32 && t->name[c]; ++c)
                if (t->name[c] < 0x21 || t->name[c] > 0x7e) t->name[c] = '_';
        t->name[32] = 0;
        break;
    }
    if (!t) {
        ++face_trace_overflow;
        return;
    }
    const bool first = t->seen_scene != face_trace_scene || !t->calls;
    t->seen_scene = face_trace_scene;
    ++t->calls;
    t->repeats += !first;
    t->us += elapsed;
    if (face_twice_again) {
        ++t->twice;
        t->first_us += face_twice_first;
        t->again_us += face_twice_again;
    }
    t->vertex_count = face_trace_vertices;
    t->uv_count = face_trace_uv;
    t->face_count = face_trace_faces;
    if (!ready) {
        ++t->failed;
        return;
    }
    t->faces += face_trace_faces;
    t->selected += face_trace_count.selected;
    t->visible += face_trace_count.visible;
    t->fast += face_trace_count.fast;
    t->clipped += face_trace_count.clipped;
    t->drawn += batch.faces;
    t->vertices += batch.vertices;
    t->fused += fused;
    t->translucent += face_trace_alpha != 1.0f;
    t->secondary += face_trace_secondary > 0;
    const unsigned phase = face_trace_scene & 7;
    if (!first || phase > 1) return;
    uint32_t hash[FACE_TRACE_HASHES];
    hash[0] = face_trace_hash(UINT32_C(2166136261), inputs.faces, face_trace_faces * sizeof(*inputs.faces));
    hash[0] = face_trace_hash(hash[0], inputs.model, face_trace_vertices * sizeof(inputs.model[0]));
    hash[0] = face_trace_hash(hash[0], inputs.uv, face_trace_uv * sizeof(inputs.uv[0]));
    hash[1] = face_trace_hash(UINT32_C(2166136261), inputs.light, face_trace_vertices * sizeof(inputs.light[0]));
    hash[2] = face_trace_hash(UINT32_C(2166136261), inputs.transformed, face_trace_vertices * sizeof(inputs.transformed[0]));
    uint32_t out = UINT32_C(2166136261);
    for (unsigned i = 0; i < batch.faces; ++i) {
        const CacheFace *e = &batch.entries[i];
        out = face_trace_hash(out, &e->flags, 3 * sizeof(uint32_t));
        out = face_trace_hash(out, &e->material, offsetof(CacheFace, uv_bias) + sizeof(e->uv_bias) - offsetof(CacheFace, material));
    }
    out = face_trace_hash(out, batch.xyz, batch.vertices * sizeof(batch.xyz[0]));
    out = face_trace_hash(out, batch.uv, batch.stream_extent * sizeof(batch.uv[0]));
    hash[3] = face_trace_hash(out, batch.light, batch.stream_extent * sizeof(batch.light[0]));
    if (phase == 1 && t->hash_scene + 1 == face_trace_scene) {
        ++t->pairs;
        for (unsigned h = 0; h < FACE_TRACE_HASHES; ++h) t->same[h] += hash[h] == t->hash[h];
    }
    memcpy(t->hash, hash, sizeof(hash));
    t->hash_scene = face_trace_scene;
}
#endif


#if VITA_GOG_RACE_PLAY
// 11.18 diagnostic (marker mesh-face-bench, point 61): what the basic steps of the face loop cost on CPU2 itself, in a race picture.
// For the first 8 meshes after picture 300 (with mesh-face-trace for the picture count): each step many times in a row (warm),
// then the whole prepare_data of that mesh 20 times. Result in ns per step.
static void face_bench_run(uc_engine *uc, uint32_t edi, uint32_t edx, uint32_t ebp, uint16_t status, bool direct,
    const MeshTransformView *view)
{
    enum { N = 2000 };
    volatile uint32_t sink = 0;
    volatile size_t size64 = 64, size4 = 4;
    uint8_t buffer[128];
    const uint32_t mesh = edi;
    const Face *face = inputs.faces;
    uint64_t t[10];
    t[0] = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < N; ++i) sink += i;
    t[1] = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < N; ++i) { uint32_t v; get(uc, CURRENT_MESH, &v, size4); sink += v; }
    t[2] = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < N; ++i) sink += *(const uint32_t *)race_tick_mapped_read(CURRENT_MESH, 4);
    t[3] = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < N; ++i) { memcpy(buffer, inputs.faces, size64); sink += buffer[3]; }
    t[4] = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < N; ++i) sink += (uint32_t)sceKernelGetSystemTimeWide();
    t[5] = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < N; ++i) { uint32_t v; get(uc, mesh + 0x4c, &v, size4); sink += v; }
    t[6] = sceKernelGetSystemTimeWide();
    Mesh header;
    get(uc, mesh + 0x4c, &header, sizeof(header));
    const float origin[3] = {0, 0, 0};
    for (unsigned i = 0; i < N; ++i) {
        uint16_t st;
        bool selected;
        sink += select_face(uc, face, &header, origin, 0, 0, &st, &selected);
    }
    t[7] = sceKernelGetSystemTimeWide();
    const unsigned passes = 20;
    for (unsigned i = 0; i < passes; ++i)
        sink += prepare_data(uc, edi, edx, ebp, status, direct, view ? view->camera_points : NULL, view ? view->source : 0,
            view ? view->count : 0);
    t[8] = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < N; ++i) sink += bounded(face->normal, 12);
    t[9] = sceKernelGetSystemTimeWide();
    const double n = N / 1000.0;  // µs -> ns per step
    fprintf(report, "mesh_face_bench mesh=%08" PRIx32 " faces=%u points=%u loop_ns=%.1f get_data_ns=%.1f mapped_ns=%.1f memcpy64_ns=%.1f"
        " clock_ns=%.1f get_heap_ns=%.1f side_ns=%.1f prepare_us=%.1f bounded12_ns=%.1f spans=%u sink=%u\n", mesh,
        header.face_count, header.vertex_count, (t[1] - t[0]) / n, (t[2] - t[1]) / n, (t[3] - t[2]) / n, (t[4] - t[3]) / n,
        (t[5] - t[4]) / n, (t[6] - t[5]) / n, (t[7] - t[6]) / n, (double)(t[8] - t[7]) / passes, (t[9] - t[8]) / n, span_count,
        (unsigned)sink);
}
#endif

// CPU2 at the start of a picture (worker_begin_job): counts pictures for the diagnostic above.
void mesh_face_batch_scene_begin(void)
{
#if VITA_GOG_RACE_PLAY
    if (face_trace <= 0 || !racing) return;
    ++face_trace_scene;
    if (face_trace_scene - face_trace_reported >= FACE_TRACE_REPORT) {
        face_trace_reported = face_trace_scene;
        face_trace_report();
    }
#endif
}

bool mesh_face_batch_recompiled(uc_engine *uc, uint32_t edi, uint32_t edx, uint32_t ebp, uint16_t *status,
    bool direct, bool mapped_reads, bool projection, bool measure, const MeshTransformView *view)
{
    WORKER_SCOPE(WORKER_IN_MESH_ENTRY);
    if ((!racing && !hangar) || !active || failed) {
        return false;
    }
#if VITA_GOG_RACE_PLAY
    const uint64_t trace_start = face_trace > 0 && racing ? sceKernelGetSystemTimeWide() : 0;
    memset(&face_trace_count, 0, sizeof(face_trace_count));
#if VITA_GOG_TRACK_CACHE || VITA_GOG_MESH_PREPARE_PROBE || VITA_GOG_MESH_FACE_WORKER
    direct = false;
#else
    direct = direct && !direct_inputs_failed;
#endif
    measure_mesh_frame |= measure;
    mapped_inputs = 0;
    fast_faces = reused_projection = 0;
    if (fused_failed) view = NULL;
    project_mesh = (projection || view) && direct && !projection_failed;
    mapped_value_reads = mapped_reads && direct && !scalar_reads_failed;
    span_reads = mapped_value_reads && !span_reads_failed && !face_old;
    span_count = span_hits = 0;
    const uint64_t measured_start = measure ? sceKernelGetSystemTimeWide() : 0;
#else
    (void)mapped_reads;
    (void)projection;
    (void)measure;
#endif
#if VITA_GOG_WORLD_PROFILE
    const uint64_t start = profiling ? sceKernelGetSystemTimeWide() : 0;
#endif
    bool ready = prepare_data(uc, edi, edx, ebp, *status, direct, view ? view->camera_points : NULL,
        view ? view->source : 0, view ? view->count : 0);
#if VITA_GOG_RACE_PLAY
    // 11.17 diagnostic (marker mesh-face-twice, with mesh-face-trace): in every 4th picture the same mesh once more right away, on
    // warm caches. Same inputs, same result; published once. The trace counts the first pass only.
    if (ready && face_bench > 0 && trace_start && face_trace_scene >= 300 && face_bench_done < 8 && racing) {
        ++face_bench_done;
        const unsigned counts[4] = {face_trace_count.selected, face_trace_count.visible, face_trace_count.fast,
            face_trace_count.clipped};
        face_bench_run(uc, edi, edx, ebp, *status, direct, view);
        ready = prepare_data(uc, edi, edx, ebp, *status, direct, view ? view->camera_points : NULL,
            view ? view->source : 0, view ? view->count : 0);
        face_trace_count.selected = counts[0];
        face_trace_count.visible = counts[1];
        face_trace_count.fast = counts[2];
        face_trace_count.clipped = counts[3];
    }
    face_twice_first = face_twice_again = 0;
    if (ready && face_twice > 0 && trace_start && (face_trace_scene & 3) == 2) {
        WORKER_SCOPE(WORKER_IN_MESH_AGAIN);
        const uint64_t first_end = sceKernelGetSystemTimeWide();
        const unsigned counts[4] = {face_trace_count.selected, face_trace_count.visible, face_trace_count.fast,
            face_trace_count.clipped};
        const unsigned hits = span_hits, mapped = mapped_inputs, fast = fast_faces, reused = reused_projection;
        ready = prepare_data(uc, edi, edx, ebp, *status, direct, view ? view->camera_points : NULL,
            view ? view->source : 0, view ? view->count : 0);
        face_twice_again = sceKernelGetSystemTimeWide() - first_end;
        face_twice_first = first_end - trace_start;
        face_trace_count.selected = counts[0];
        face_trace_count.visible = counts[1];
        face_trace_count.fast = counts[2];
        face_trace_count.clipped = counts[3];
        span_hits = hits;
        mapped_inputs = mapped;
        fast_faces = fast;
        reused_projection = reused;
    }
#endif
#if VITA_GOG_RACE_PLAY
    const bool check_inputs = ready && mapped_inputs && verified_views < VERIFY_MESH_INPUTS;
    const bool check_reads = ready && mapped_value_reads && verified_scalar_reads < VERIFY_MESH_INPUTS;
    const bool check_projection = ready && fast_faces && verified_projection < 32;
    const bool check_fused = ready && view && inputs.transformed == view->camera_points && verified_fused < 32;
    // The span reads against the reference reads: the first 64 meshes, then one in 4096.
    const bool check_spans = ready && span_reads && span_hits
        && (verified_spans < SPAN_CHECKS || ++span_meshes % SPAN_CHECK_EVERY == 0);
    mapped_value_reads = project_mesh = span_reads = false;
    if (check_inputs || check_reads || check_projection || check_fused || check_spans) {
        bool same;
        ready = verify_mesh_inputs(uc, edi, edx, ebp, *status, &same);
        if (check_inputs) {
            direct_inputs_failed = !same;
            if (!same || ++verified_views == VERIFY_MESH_INPUTS) {
                fprintf(report, "mesh_input_verify=%s meshes=%u\n", same ? "PASS" : "FAIL", verified_views);
            }
        }
        if (check_reads) {
            scalar_reads_failed = !same;
            if (!same || ++verified_scalar_reads == VERIFY_MESH_INPUTS) {
                fprintf(report, "mesh_read_verify=%s meshes=%u\n", same ? "PASS" : "FAIL", verified_scalar_reads);
            }
        }
        if (check_fused) {
            fused_failed = !same;
            if (!same || ++verified_fused == 32) {
                fprintf(report, "mesh_fused_verify=%s meshes=%u\n", same ? "PASS" : "FAIL", verified_fused);
            }
        }
        if (check_spans) {
            span_reads_failed = !same;
            if (!same || ++verified_spans == SPAN_CHECKS)
                fprintf(report, "mesh_span_verify=%s meshes=%u\n", same ? "PASS" : "FAIL", verified_spans);
        }
        if (check_projection) {
            projection_failed = !same;
            if (!same || ++verified_projection == 32) {
                fprintf(report, "mesh_projection_verify=%s meshes=%u\n", same ? "PASS" : "FAIL", verified_projection);
            }
        }
        mapped_inputs = 0;
    }
    if (measure) {
        frame_fast_faces += fast_faces;
        frame_reused_projection += reused_projection;
        const uint64_t elapsed = sceKernelGetSystemTimeWide() - measured_start;
        measured_mesh_us += elapsed;
        if (ready && elapsed > slow_mesh_us) {
            slow_mesh_us = elapsed;
            slow_mesh = edi;
            slow_faces = batch.faces;
        }
        measured_views += mapped_inputs;
    }
#endif
    if (!ready) {
#if VITA_GOG_RACE_PLAY
        if (trace_start) face_trace_record(uc, edi, false, sceKernelGetSystemTimeWide() - trace_start - face_twice_again, view != NULL);
#endif
        return false;
    }
#if VITA_GOG_WORLD_PROFILE
    const uint64_t prepared = profiling ? sceKernelGetSystemTimeWide() : 0;
    preparation_us += prepared - start;
#endif
    *status = batch.status;
    publish_faces();
#if VITA_GOG_WORLD_PROFILE
    write_us += profiling ? sceKernelGetSystemTimeWide() - prepared : 0;
#endif
#if VITA_GOG_RACE_PLAY
    if (trace_start) face_trace_record(uc, edi, true, sceKernelGetSystemTimeWide() - trace_start - face_twice_again, view != NULL);
#endif
    return true;
}
#endif

static void stop_on_error(uc_engine *uc, const char *reason)
{
    fprintf(report, "mesh_face_batch_error=%s\n", reason);
    fflush(report);
    uc_emu_stop(uc);
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
#if VITA_GOG_WORLD_PROFILE
    const uint64_t start = profiling ? sceKernelGetSystemTimeWide() : 0;
#endif
    pending = (racing || hangar) && !failed && prepare(uc);
#if VITA_GOG_WORLD_PROFILE
    const uint64_t prepared = profiling ? sceKernelGetSystemTimeWide() : 0;
    preparation_us += prepared - start;
#endif
    const uint8_t use_native = pending && active;
#if VITA_GOG_MESH_PREPARE_PROBE
    mesh_prepare_probe_end(use_native);
#endif
    if (use_native != gate_mode && uc_mem_write(uc, MODE, &use_native, sizeof(use_native)) != UC_ERR_OK) {
        stop_on_error(uc, "gate_write");
        return;
    }
    gate_mode = use_native;
    if (!use_native) {
        ++fallback;
        return;
    }
    pending = false;
    if (uc_reg_write(uc, UC_X86_REG_FPSW, &batch.status) != UC_ERR_OK) {
        stop_on_error(uc, "status_write");
        return;
    }
    publish_faces();
#if VITA_GOG_WORLD_PROFILE
    write_us += profiling ? sceKernelGetSystemTimeWide() - prepared : 0;
#endif
}

static void on_reference(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!pending) {
        return;
    }
    pending = false;
    uint32_t edx = 0, esp = 0;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_EDX, UC_X86_REG_ESP, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&edx, &esp, &status, &tags};
    const bool state = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && edx == mesh_address && esp == stack && status == batch.status && tags == 0xffff;
    unsigned differences = 0;
    for (unsigned i = 0; i < output_count; ++i) {
        const Output *out = &outputs[i];
        if (memcmp(out->guest, out->expected, out->size) != 0) {
            differences |= 1u << i;
            const uint8_t *guest = out->guest, *expected = out->expected;
            size_t offset = 0;
            while (guest[offset] == expected[offset]) {
                ++offset;
            }
            uint32_t got, want;
            offset &= ~(size_t)3;
            memcpy(&got, guest + offset, sizeof(got));
            memcpy(&want, expected + offset, sizeof(want));
            fprintf(report, "mesh_face_batch_difference address=%08x got=%08x expected=%08x\n",
                out->address + (unsigned)offset, got, want);
        }
    }
    if (!state || differences) {
        failed = true;
        fprintf(report, "mesh_face_batch_verify=FAIL meshes=%u faces=%u differences=%x state=%d x87=%04x/%04x tags=%04x\n",
            checked, checked_faces, differences, state, status, batch.status, tags);
        fflush(report);
    } else {
        ++checked;
        checked_faces += batch.faces;
        if (checked >= VERIFY_MESHES && checked_faces >= VERIFY_FACES) {
            active = true;
            fprintf(report, "mesh_face_batch_verify=PASS meshes=%u faces=%u\n", checked, checked_faces);
            fflush(report);
        } else {
            return;
        }
    }
    if (uc_hook_del(uc, reference_hook) != UC_ERR_OK) {
        stop_on_error(uc, "remove_reference_hook");
    }
}

bool mesh_face_batch_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    const uint8_t expected[] = {0x8b, 0x47, 0x7c, 0x8b, 0x77, 0x6c};
    // The original branch loads the face count and pointer. The ARM branch rejoins the mesh epilogue.
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 12, 0x9d,
        0x8b, 0x47, 0x7c, 0x8b, 0x77, 0x6c, 0xe9, 0, 0, 0, 0, 0x9d, 0xe9, 0, 0, 0, 0};
    uint8_t original[sizeof(expected)], patch[] = {0xe9, 0, 0, 0, 0, 0x90};
    const uint32_t mode = MODE, start = GATE - (MESH_LOOP + 5);
    const uint32_t normal = MESH_LOOP + sizeof(expected) - (GATE + 22), done = MESH_DONE - (GATE + sizeof(gate));
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 18, &normal, sizeof(normal));
    memcpy(gate + 24, &done, sizeof(done));
    memcpy(patch + 1, &start, sizeof(start));
    uc_hook hook;
#if VITA_GOG_MESH_GROUP_WORKER
    take_group_mode();
    const uint8_t expected_root[] = {0x53, 0x8b, 0x5c, 0x24, 0x08};
    uint8_t root[sizeof(expected_root)];
    if (uc_mem_read(uc, MESH_GROUP_ENTRY, root, sizeof(root)) != UC_ERR_OK
        || memcmp(root, expected_root, sizeof(root)) != 0
        || uc_hook_add(uc, &hook, UC_HOOK_CODE, on_draw_node, NULL, MESH_GROUP_ENTRY, MESH_GROUP_ENTRY) != UC_ERR_OK
        || uc_hook_add(uc, &hook, UC_HOOK_CODE, on_draw_return, NULL, MESH_GROUP_RETURN, MESH_GROUP_RETURN) != UC_ERR_OK) {
        return false;
    }
#endif
    return uc_mem_read(uc, MESH_LOOP, original, sizeof(original)) == UC_ERR_OK
        && memcmp(original, expected, sizeof(expected)) == 0
        && uc_mem_map(uc, GATE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, MESH_LOOP, patch, sizeof(patch)) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_gate, NULL, GATE, GATE) == UC_ERR_OK
        && uc_hook_add(uc, &reference_hook, UC_HOOK_CODE, on_reference, NULL, MESH_DONE, MESH_DONE) == UC_ERR_OK;
}

void mesh_face_batch_hangar(bool enabled)
{
    hangar = enabled;
}

bool mesh_face_batch_preview_check_complete(void)
{
    return active || failed;
}

void mesh_face_batch_race_start(void)
{
#if VITA_GOG_RACE_PLAY
    if (face_old_marker < 0) {
        face_old_marker = face_old = sceIoRemove("ux0:/data/SW_RACER/mesh-face-old.txt") >= 0;
        fprintf(report, "mesh_face_reads=%s\n", face_old ? "old" : "spans");
    }
    if (face_twice < 0) face_twice = sceIoRemove("ux0:/data/SW_RACER/mesh-face-twice.txt") >= 0;
    if (face_bench < 0) face_bench = sceIoRemove("ux0:/data/SW_RACER/mesh-face-bench.txt") >= 0;
    if (face_trace < 0) {
        face_trace = sceIoRemove("ux0:/data/SW_RACER/mesh-face-trace.txt") >= 0;
        if (face_trace) fputs("mesh_face_trace=enabled\n", report);
    }
#endif
#if VITA_GOG_MESH_FACE_WORKER
    if (!racing) {
        start_worker();
    }
#endif
    racing = true;
}

void mesh_face_batch_present(bool driving)
{
#if VITA_GOG_RACE_PLAY
    if (measure_mesh_frame) {
        fprintf(report, "mesh_input_frame prepare_us=%" PRIu64 " mapped=%u scalar_reads=%u slow_mesh=%08" PRIx32
            " slow_us=%" PRIu64 " slow_faces=%u fast_faces=%u reused_projection=%u\n",
            measured_mesh_us, measured_views, measured_scalar_reads, slow_mesh, slow_mesh_us, slow_faces,
            frame_fast_faces, frame_reused_projection);
    }
    measured_mesh_us = slow_mesh_us = 0;
    measured_views = measured_scalar_reads = slow_mesh = slow_faces = 0;
    frame_fast_faces = frame_reused_projection = 0;
    measure_mesh_frame = false;
#endif
#if VITA_GOG_MESH_PREPARE_PROBE
    mesh_prepare_probe_present(driving);
#endif
    if (driving) {
        fprintf(report, "mesh_face_batch_frame arm=%u fallback=%u faces=%u vertices=%u skipped=%u/%u/%u/%u/%u\n",
            native_meshes, fallback, native_faces, native_vertices, skipped[0], skipped[1], skipped[2], skipped[3], skipped[4]);
    }
#if VITA_GOG_WORLD_PROFILE
    if (driving) {
        fprintf(report, "mesh_face_profile prepare_us=%" PRIu64 " write_us=%" PRIu64 "\n", preparation_us, write_us);
    }
    preparation_us = write_us = 0;
    profiling = driving && stat_clock_on;  // 10.76: three timings per mesh only with the marker timer-stats
#endif
#if VITA_GOG_MESH_FACE_WORKER
    if (driving) {
        fprintf(report, "mesh_face_worker_frame meshes=%u faces=%u pack_us=%" PRIu64 " wait_us=%" PRIu64
            " worker_us=%" PRIu64 " verified=%u\n", queued_meshes, queued_faces, packet_us, wait_us,
            work_us, worker_checked);
    }
    queued_meshes = queued_faces = 0;
    packet_us = wait_us = work_us = 0;
#endif
#if VITA_GOG_MESH_GROUP_WORKER
    if (group_mode >= 0) {
        group_collect();
        trace_geometry_frame();
        ++group_frame;
        if (group_queued || group_collected) {
            fprintf(report, "mesh_group_worker_frame frame=%u packets=%u collected=%u meshes=%u faces=%u"
                " reused=%u stale=%u late=%u pack_us=%" PRIu64 " work_us=%" PRIu64
                " producer_overlap_us=%" PRIu64 " first_need_us=%" PRIu64 " verified=%u cache_hits=%u decoded=%u\n",
                group_frame, group_queued, group_collected, group_jobs, group_prepared_faces,
                group_reused, group_stale, group_late, packet_us, work_us, overlap_us, first_result_us, group_verified, topology_hits, topology_misses);
        }
        if (group_scene_mode && (group_queued || scene_fallbacks)) {
            fprintf(report, "mesh_scene_live frame=%u offered=%u staged=%u faces=%u used_meshes=%u used_faces=%u"
                " transforms=%u late=%u stale=%u skipped_scenes=%u core=%d bytes=%" PRIu64
                " snapshot_us=%" PRIu64 " work_us=%" PRIu64 " traversal_overlap_us=%" PRIu64 " wait_us=%" PRIu64 "\n",
                group_frame, scene_jobs_seen, group_jobs, group_prepared_faces, scene_ready_hits, group_reused,
                transform_hits - scene_transform_begin, group_late, group_stale, scene_fallbacks, scene_cpu,
                scene_copy_bytes, packet_us, scene_work_us, scene_early_us, scene_first_need_wait);
        }
        scene_transform_begin = transform_hits;
        scene_jobs_seen = scene_fallbacks = scene_ready_hits = 0;
        scene_copy_bytes = scene_work_us = scene_early_us = scene_first_need_wait = 0;
        if (group_race_mode && group_queued) {
            fprintf(report, "mesh_race_instance frame=%u duplicate_placements=%u earlier_wrong_pose=%u"
                " recovered=%u changed_stream=%u changed_topology=%u clipped_relight=%u\n",
                group_frame, race_same_mesh_jobs, race_pose_conflicts, race_pose_recovered,
                race_stream_mismatch, race_topology_mismatch, race_clip_light_mismatch);
        }
        race_same_mesh_jobs = race_pose_conflicts = race_pose_recovered = 0;
        race_stream_mismatch = race_topology_mismatch = race_clip_light_mismatch = 0;
        group_queued = group_collected = group_jobs = group_prepared_faces = group_reused = group_stale = group_late = 0;
        packet_us = work_us = overlap_us = first_result_us = 0;
        if ((cached_source || reuse_transform) && (group_frame == 1 || group_frame % 32 == 0)) {
            fprintf(report, "mesh_group_source frame=%u source_hits=%u source_misses=%u avoided_bytes=%u transforms=%u"
                " points=%u reuse_us=%" PRIu64 " verify_us=%" PRIu64 " reference_calls=%u reference_us=%" PRIu64 "\n",
                group_frame, source_hits, source_misses, source_saved_bytes, transform_hits, transform_points,
                transform_reuse_us, transform_verify_us, transform_verified, transform_reference_us);
        }
        if (frustum_kernel && (group_frame == 1 || group_frame % 32 == 0)) {
            fprintf(report, "mesh_frustum frame=%u scalar_vertices=%u neon_vertices=%u\n", group_frame,
                atomic_load_explicit(&frustum_scalar_vertices, memory_order_relaxed),
                atomic_load_explicit(&frustum_neon_vertices, memory_order_relaxed));
        }
#if VITA_GOG_RACE_PLAY
        if (group_fast_clip && (group_frame == 1 || group_frame % 32 == 0)) {
            fprintf(report, "mesh_group_clip frame=%u bypassed_clips=%u new_projections=%u reused_projections=%u\n", group_frame,
                atomic_load_explicit(&group_fast_clip_faces, memory_order_relaxed),
                atomic_load_explicit(&group_fast_clip_vertices, memory_order_relaxed),
                atomic_load_explicit(&group_fast_clip_reuse, memory_order_relaxed));
        }
#endif
        topology_hits = topology_misses = 0;
    }
#endif
    native_meshes = fallback = native_faces = native_vertices = 0;
    memset(skipped, 0, sizeof(skipped));
}
