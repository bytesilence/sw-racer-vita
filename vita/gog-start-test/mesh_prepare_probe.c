#include "mesh_prepare_probe.h"

#include "mesh_transform.h"
#include "projection_math.h"
#if VITA_GOG_MESH_STATIC_CACHE
#include "vita_graphics.h"
#include <math.h>
#endif

#include <inttypes.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

enum { MAX_MESHES = 384, MAX_POINTS = 8192, MAX_FACES = 2048, MAX_OUTPUT = 8192,
    MAX_MESH_POINTS = 2048, CPU3_MASK = 0x80000 };

typedef struct {
    unsigned first_point, points, first_face, faces, first_output, lane;
#if VITA_GOG_MESH_STATIC_CACHE
    uint32_t address;
    float camera[12];
#endif
    float matrix[12], focal, center[2], opacity;
    ClipFrustum frustum;
} MeshJob;

typedef struct {
    unsigned count, first_output, outputs;
    uint16_t indices[CLIP_INPUT_LIMIT];
    bool near_depth;
    float uv[CLIP_INPUT_LIMIT][2], light[CLIP_INPUT_LIMIT][4];
} FaceJob;

typedef struct {
    float xyz[3], uv[2], light[4];
} PreparedVertex;

typedef struct {
    unsigned meshes, points, faces, outputs, excess, skipped;
    uint64_t capture_us;
    MeshJob mesh[MAX_MESHES];
    FaceJob face[MAX_FACES];
    float points_in[MAX_POINTS][3];
    PreparedVertex expected[MAX_OUTPUT];
} MeshPacket;

static const unsigned measured_frames[] = {8, 18};
static MeshPacket packets[sizeof(measured_frames) / sizeof(measured_frames[0])], *capture;
static MeshJob *pending;
static float transformed[2][MAX_MESH_POINTS][3];
static unsigned frame;
static bool overflowed;
#if !VITA_GOG_MESH_STATIC_CACHE
static PreparedVertex prepared[MAX_OUTPUT];
static int worker_cpu;
#endif

void mesh_prepare_probe_begin(uc_engine *uc, const ClipImage *image, uint32_t stack_base,
    uint32_t mesh_address, const float camera[12], const float (*points)[3], unsigned count, const ClipFrustum *frustum, float focal,
    const float center[2], float opacity)
{
#if !VITA_GOG_MESH_STATIC_CACHE
    (void)mesh_address;
    (void)camera;
#endif
    if (!capture) {
        return;
    }
    overflowed = false;
    if (capture->meshes == MAX_MESHES || count > MAX_POINTS - capture->points || count > MAX_MESH_POINTS) {
        ++capture->excess;
        return;
    }
    const uint64_t start = sceKernelGetSystemTimeWide();
    MeshJob *mesh = &capture->mesh[capture->meshes];
    if (stack_base < 0x70 || !clip_read_guest(uc, image, stack_base - 0x70, mesh->matrix, sizeof(mesh->matrix))) {
        ++capture->skipped;
        return;
    }
    mesh->first_point = capture->points;
    mesh->points = count;
    mesh->first_face = capture->faces;
    mesh->first_output = capture->outputs;
    mesh->faces = 0;
#if VITA_GOG_MESH_STATIC_CACHE
    mesh->address = mesh_address;
    memcpy(mesh->camera, camera, sizeof(mesh->camera));
#endif
    mesh->focal = focal;
    memcpy(mesh->center, center, sizeof(mesh->center));
    mesh->opacity = opacity;
    mesh->frustum = *frustum;
    memcpy(capture->points_in + capture->points, points, count * sizeof(points[0]));
    capture->capture_us += sceKernelGetSystemTimeWide() - start;
    pending = mesh;
}

void mesh_prepare_probe_face(const ClipGeometry *input, const uint32_t *indices, bool near_depth,
    const float (*xyz)[3], const float (*uv)[2], const float (*light)[4], unsigned count)
{
    if (!pending || overflowed) {
        return;
    }
    if (capture->faces == MAX_FACES || count > MAX_OUTPUT - capture->outputs) {
        ++capture->excess;
        overflowed = true;
        return;
    }
    const uint64_t start = sceKernelGetSystemTimeWide();
    FaceJob *face = &capture->face[capture->faces++];
    face->count = input->count;
    face->first_output = capture->outputs;
    face->outputs = count;
    face->near_depth = near_depth;
    for (unsigned i = 0; i < input->count; ++i) {
        face->indices[i] = indices[i];
    }
    memcpy(face->uv, input->uv, input->count * sizeof(face->uv[0]));
    memcpy(face->light, input->light, input->count * sizeof(face->light[0]));
    for (unsigned i = 0; i < count; ++i) {
        PreparedVertex *out = &capture->expected[capture->outputs++];
        memcpy(out->xyz, xyz[i], sizeof(out->xyz));
        memcpy(out->uv, uv[i], sizeof(out->uv));
        memcpy(out->light, light[i], sizeof(out->light));
    }
    ++pending->faces;
    capture->capture_us += sceKernelGetSystemTimeWide() - start;
}

void mesh_prepare_probe_end(bool used)
{
    if (!pending) {
        return;
    }
    if (used && !overflowed && pending->faces) {
        capture->points += pending->points;
        ++capture->meshes;
    } else {
        capture->faces = pending->first_face;
        capture->outputs = pending->first_output;
    }
    pending = NULL;
}

void mesh_prepare_probe_present(bool driving)
{
    if (!driving) {
        capture = NULL;
        return;
    }
    ++frame;
    capture = NULL;
    for (unsigned i = 0; i < sizeof(measured_frames) / sizeof(measured_frames[0]); ++i) {
        if (frame + 1 == measured_frames[i]) {
            capture = &packets[i];
        }
    }
}

#if !VITA_GOG_MESH_STATIC_CACHE
static bool prepare_face(const MeshJob *mesh, const FaceJob *face, const float (*points)[3])
{
    ClipGeometry input = {.count = face->count};
    for (unsigned i = 0; i < face->count; ++i) {
        memcpy(input.xyz[i], points[face->indices[i]], sizeof(input.xyz[i]));
    }
    uint16_t status;
    if (!clip_frustum_keeps_face(&input, &mesh->frustum, &status)) {
        return false;
    }
    memcpy(input.uv, face->uv, face->count * sizeof(input.uv[0]));
    memcpy(input.light, face->light, face->count * sizeof(input.light[0]));
    memcpy(&input.plane[0], &mesh->frustum.far_enabled, sizeof(float));
    input.plane[1] = mesh->frustum.near_y;
    ClipResult result;
    clip_lift(&input, &result);
    if (result.count != face->outputs) {
        return false;
    }
    for (unsigned i = 0; i < result.count; ++i) {
        PreparedVertex *out = &prepared[face->first_output + i];
        if (!project_square_point(result.xyz[i], mesh->focal, mesh->center, false, 0, out->xyz)) {
            return false;
        }
        if (face->near_depth) {
            out->xyz[2] = mesh->frustum.near_y;
        }
        if (mesh->opacity != 1.0f) {
            result.light[i][3] = (float)(((double)result.light[i][3] * mesh->opacity) * 0.5);
        }
        memcpy(out->uv, result.uv[i], sizeof(out->uv));
        memcpy(out->light, result.light[i], sizeof(out->light));
    }
    return true;
}

static bool prepare_meshes(MeshPacket *packet, int lane)
{
    float (*points)[3] = transformed[lane == 1];
    for (unsigned i = 0; i < packet->meshes; ++i) {
        MeshJob *mesh = &packet->mesh[i];
        if (lane >= 0 && mesh->lane != (unsigned)lane) {
            continue;
        }
        mesh_transform_points(mesh->matrix, packet->points_in + mesh->first_point, points, mesh->points);
        for (unsigned j = 0; j < mesh->faces; ++j) {
            if (!prepare_face(mesh, &packet->face[mesh->first_face + j], points)) {
                return false;
            }
        }
    }
    return true;
}

static int prepare_worker(SceSize size, void *args)
{
    MeshPacket *packet;
    if (size != sizeof(packet)) {
        return -1;
    }
    memcpy(&packet, args, sizeof(packet));
    SceKernelThreadInfo info = {.size = sizeof(info)};
    worker_cpu = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0 ? info.currentCpuId : -1;
    return prepare_meshes(packet, 1) ? 0 : -1;
}

static bool measure_packet(FILE *report, MeshPacket *packet, unsigned measured_frame)
{
    const size_t bytes = packet->outputs * sizeof(prepared[0]);
    if (!bytes) {
        fprintf(report, "mesh_prepare_packet=%u meshes=0\n", measured_frame);
        return true;
    }
    memset(prepared, 0xcd, bytes);
    uint64_t start = sceKernelGetSystemTimeWide();
    const bool serial = prepare_meshes(packet, -1);
    const uint64_t serial_us = sceKernelGetSystemTimeWide() - start;
    const bool serial_ok = serial && memcmp(prepared, packet->expected, bytes) == 0;
    unsigned weight[2] = {0};
    for (unsigned i = 0; i < packet->meshes; ++i) {
        MeshJob *mesh = &packet->mesh[i];
        mesh->lane = weight[0] > weight[1];
        weight[mesh->lane] += mesh->points + 8 * mesh->faces;
    }
    memset(prepared, 0xcd, bytes);
    worker_cpu = -1;
    start = sceKernelGetSystemTimeWide();
    const SceUID worker = sceKernelCreateThread("RacerPrepareProbe", prepare_worker,
        sceKernelGetThreadCurrentPriority(), 16 * 1024, 0, CPU3_MASK, NULL);
    const int launched = worker < 0 ? worker : sceKernelStartThread(worker, sizeof(packet), &packet);
    int joined = launched, worker_result = -1;
    bool foreground_ok = false;
    if (launched >= 0) {
        foreground_ok = prepare_meshes(packet, 0);
        joined = sceKernelWaitThreadEnd(worker, &worker_result, NULL);
    }
    if (worker >= 0 && (launched < 0 || joined >= 0)) {
        sceKernelDeleteThread(worker);
    }
    const uint64_t parallel_us = sceKernelGetSystemTimeWide() - start;
    const bool parallel_ok = joined >= 0 && worker_result == 0 && worker_cpu == 3 && foreground_ok
        && memcmp(prepared, packet->expected, bytes) == 0;
    fprintf(report, "mesh_prepare_packet=%u meshes=%u points=%u faces=%u output=%u excess=%u skipped=%u"
        " capture_us=%" PRIu64 " serial_us=%" PRIu64 " parallel_us=%" PRIu64
        " serial_ok=%d parallel_ok=%d worker_cpu=%d worker_result=%d\n", measured_frame,
        packet->meshes, packet->points, packet->faces, packet->outputs, packet->excess, packet->skipped,
        packet->capture_us, serial_us, parallel_us, serial_ok, parallel_ok, joined >= 0 ? worker_cpu : -1,
        joined < 0 ? joined : worker_result);
    return launched < 0 || joined >= 0;
}
#endif

#if VITA_GOG_MESH_STATIC_CACHE
enum { RETAINED_VERTICES = 4096, RETAINED_MESHES = 64 };

static VitaMeshCacheVertex retained[RETAINED_VERTICES], reference_vertices[2][RETAINED_VERTICES];
static bool fixed_world_mesh(const MeshJob *a, const MeshJob *b)
{
    if (a->address != b->address || a->points != b->points || a->opacity != 1.0f || b->opacity != 1.0f
        || !memcmp(a->camera, b->camera, sizeof(a->camera))) {
        return false;
    }
    // The camera axes are orthonormal. Project each model axis and the camera-relative
    // translation back onto them to compare the two object-to-world transforms.
    for (unsigned column = 0; column < 4; ++column) {
        for (unsigned row = 0; row < 3; ++row) {
            double world_a = 0, world_b = 0;
            for (unsigned k = 0; k < 3; ++k) {
                const double offset_a = column == 3 ? a->camera[9 + k] : 0;
                const double offset_b = column == 3 ? b->camera[9 + k] : 0;
                world_a += ((double)a->matrix[3 * column + k] - offset_a) * a->camera[3 * row + k];
                world_b += ((double)b->matrix[3 * column + k] - offset_b) * b->camera[3 * row + k];
            }
            if (!(fabs(world_a - world_b) <= (column == 3 ? 0.005 : 0.00002))) {
                return false;
            }
        }
    }
    return true;
}

static bool uncut_face(const MeshJob *mesh, const FaceJob *face, const PreparedVertex *expected,
    const float (*points)[3])
{
    if (face->near_depth || face->count < 3 || face->outputs != face->count) {
        return false;
    }
    for (unsigned i = 0; i < face->count; ++i) {
        float xyz[3];
        if (face->indices[i] >= mesh->points
            || !project_square_point(points[face->indices[i]], mesh->focal, mesh->center, false, 0, xyz)
            || xyz[2] <= mesh->frustum.near_y
            || memcmp(xyz, expected[i].xyz, sizeof(xyz))
            || memcmp(face->uv[i], expected[i].uv, sizeof(face->uv[i]))) {
            return false;
        }
    }
    return true;
}

static bool same_view(const MeshJob *mesh, const VitaMeshCacheView *view)
{
    return !memcmp(mesh->camera, view->matrix, sizeof(mesh->camera))
        && !memcmp(mesh->center, view->center, sizeof(mesh->center)) && mesh->focal == view->focal;
}

static void probe_static_meshes(FILE *report)
{
    MeshPacket *a = &packets[0], *b = &packets[1];
    unsigned used = 0, mesh_count = 0, stable = 0;
    VitaMeshCacheView camera[2];
    for (unsigned i = 0; i < a->meshes && mesh_count < RETAINED_MESHES; ++i) {
        MeshJob *first = &a->mesh[i], *second = NULL;
        float (*points)[3] = a->points_in + first->first_point;
        for (unsigned j = 0; j < b->meshes; ++j) {
            MeshJob *candidate = &b->mesh[j];
            if (fixed_world_mesh(first, candidate)
                && !memcmp(points, b->points_in + candidate->first_point, first->points * sizeof(*points))) {
                second = candidate;
                break;
            }
        }
        if (!second) {
            continue;
        }
        ++stable;
        mesh_transform_points(first->matrix, points, transformed[0], first->points);
        mesh_transform_points(second->matrix, points, transformed[1], second->points);
        const MeshJob *views[] = {first, second};
        if (used && (!same_view(first, &camera[0]) || !same_view(second, &camera[1]))) {
            continue;
        }
        for (unsigned v = 0; v < 2; ++v) {
            memcpy(camera[v].matrix, views[v]->camera, sizeof(camera[v].matrix));
            memcpy(camera[v].center, views[v]->center, sizeof(camera[v].center));
            camera[v].focal = views[v]->focal;
        }
        const unsigned first_vertex = used;
        const float shade = 0.35f + ((first->address >> 3) & 15) * 0.035f;
        for (unsigned j = 0; j < first->faces; ++j) {
            const FaceJob *face = &a->face[first->first_face + j];
            const PreparedVertex *output_a = a->expected + face->first_output;
            if (!uncut_face(first, face, output_a, transformed[0])
                || 3 * (face->count - 2) > RETAINED_VERTICES - used) {
                continue;
            }
            for (unsigned k = 0; k < second->faces; ++k) {
                const FaceJob *other = &b->face[second->first_face + k];
                const PreparedVertex *output_b = b->expected + other->first_output;
                if (other->count != face->count
                    || memcmp(face->indices, other->indices, face->count * sizeof(face->indices[0]))
                    || memcmp(face->uv, other->uv, face->count * sizeof(face->uv[0]))
                    || !uncut_face(second, other, output_b, transformed[1])) {
                    continue;
                }
                for (unsigned t = 1; t + 1 < face->count; ++t) {
                    const unsigned fan[] = {0, t, t + 1};
                    for (unsigned v = 0; v < 3; ++v, ++used) {
                        const unsigned index = fan[v];
                        VitaMeshCacheVertex *vertex = &retained[used];
                        const float *view_point = transformed[0][face->indices[index]];
                        for (unsigned axis = 0; axis < 3; ++axis) {
                            double world = 0;
                            for (unsigned k = 0; k < 3; ++k) {
                                world += ((double)view_point[k] - first->camera[9 + k]) * first->camera[3 * axis + k];
                            }
                            vertex->position[axis] = (float)world;
                        }
                        memcpy(vertex->uv, face->uv[index], sizeof(vertex->uv));
                        vertex->shade = shade;
                        reference_vertices[0][used] = *vertex;
                        reference_vertices[1][used] = *vertex;
                        memcpy(reference_vertices[0][used].position, output_a[index].xyz, sizeof(vertex->position));
                        memcpy(reference_vertices[1][used].position, output_b[index].xyz, sizeof(vertex->position));
                    }
                }
                break;
            }
        }
        mesh_count += used > first_vertex;
    }
    fprintf(report, "static_mesh_capture stable=%u retained=%u vertices=%u frame_a=%u frame_b=%u\n",
        stable, mesh_count, used, measured_frames[0], measured_frames[1]);
    if (used) {
        const VitaMeshCacheVertex *reference[] = {reference_vertices[0], reference_vertices[1]};
        vita_graphics_mesh_cache_probe(report, retained, used, reference, camera);
    }
}
#endif

void mesh_prepare_probe_run(FILE *report)
{
#if VITA_GOG_MESH_STATIC_CACHE
    probe_static_meshes(report);
#else
    for (unsigned i = 0; i < sizeof(measured_frames) / sizeof(measured_frames[0]); ++i) {
        if (!measure_packet(report, &packets[i], measured_frames[i])) {
            break;
        }
    }
#endif
}
