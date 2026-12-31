#include "render_thread.h"
#include "thread_load.h"
#include "gpu_timing.h"
#include "race_report.h"
#include "gog_start.h"
#include "movie_start.h"
#include "race_drive.h"
#include "race_tick.h"
#include "mesh_transform.h"
#include "stat_clock.h"

#include <inttypes.h>
#include <psp2/io/fcntl.h>
#include <stdbool.h>
#include <psp2/kernel/error.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum { DRAW_PREFIX_BYTES = 96 * 1024, DRAW_PREFIX_COMMANDS = 48, COMMANDS_PER_BATCH = 2048, DATA_PER_BATCH = 2 * 1024 * 1024, DEFAULT_FRAME_SAMPLES = 9216,
    TEXTURE_SLOTS = 2048, MESH_SLOTS = 2048, BARRIER_SITES = 48 };
enum { PRESENT_WAIT_US = 10000, RELEASE_TICK = 1, RELEASE_ORDER = 2, RELEASE_LIMIT = 4 };
#define TEXTURE_HANDLE UINT32_C(0x80000000)
#define MESH_HANDLE UINT32_C(0x80000000)

typedef struct {
    RenderCommand commands[COMMANDS_PER_BATCH];
    _Alignas(VitaGraphicsVertex) unsigned char data[DATA_PER_BATCH];
    unsigned count, used;
    uint64_t submitted, released, started, completed, copy_us;
    unsigned uploads, releases, upload_bytes;
    unsigned depth_prefix, depth_command;
    bool present, draw_prefix, opaque_prefix, await_tick, list_work, list_faces;
    atomic_bool finished;
    bool *optional_result;
} RenderBatch;

typedef enum { SCENE_SPAN_IDLE, SCENE_SPAN_RESERVED, SCENE_SPAN_RECORDING, SCENE_SPAN_QUEUED } SceneSpanState;
typedef struct {
    RenderBatch *batch;
    atomic_uint state;
    SceUID producer;
    unsigned frame, generation;
    bool prequeued;
    atomic_uint published;  // commands the render thread may already play while the rest is recorded
    unsigned kept;          // commands recorded, also when the picture was given up: its buffers and textures are still made
} SceneSpan;
// Two pictures: CPU2 records one while the render thread still plays the one before (09.76; Mon Gazza built every seventh
// picture on CPU1 because the single one was busy). The producer side moves `current` only when it opens a span.
static SceneSpan scene_spans[2] = {{.producer = -1}, {.producer = -1}};
static struct {
    SceneSpan *current;
    SceUID ready;
    unsigned submitted, commands, bytes, full, interrupted, busy, reserved;
    unsigned early, cut;  // render thread: commands played before the picture was complete, pictures that stopped after that
    uint64_t tail_us;     // from the end of the recording to the end of playing
    bool stream, hold;
    bool given_up;        // render thread: the picture in the target is not complete
    unsigned held;        // and was not shown, the one before stays on the screen
    atomic_uint played;
} scene_span = {.current = scene_spans, .ready = -1, .stream = true};

typedef struct {
    uint64_t submitted, released, began, presented, ended, cpu_us;
    uint64_t prefix_began, prefix_ended, first_batch, work_us, work_cpu_us;
    unsigned commands, bytes, uploads, releases, batches, release_cause;
    unsigned upload_bytes, draws, raster_updates, pod_triangles;
    uint64_t opaque_us;
    unsigned opaque_batches, opaque_commands;
    uint64_t world_begin, world_end, world_cpu_us, world_us;
    unsigned world_packets, world_meshes, world_elements, world_scene, world_tick;
    uint32_t world_hash;
    uint64_t pod_begin, pod_end, hud_begin, hud_end;
    unsigned pod_draws, hud_draws, old_world_draws;
    uint64_t geometry_us, geometry_overlap_us, copy_us, present_us, depth_us, face_pack_us;
    uint64_t world_overlap_us, pod_overlap_us, hud_overlap_us;
    unsigned packed_lists, packed_faces, packed_vertices;
} RenderSample;

typedef struct {
    uint64_t began, ended, waits, start_cpu, cpu_us;
    unsigned number;
    uint64_t scene_first, scene_last, scene_us;
    unsigned scene_regions, legacy_nodes, legacy_meshes;
    RenderSceneWork world_plan, pod_plan;
    uint64_t pod_serial_us;
    unsigned pod_serial_meshes;
    atomic_uint began_relative, ended_relative;
} TickSample;

enum { PRODUCER_TRACE_FRAMES = 1024, PRODUCER_PHASES = 3 };
typedef struct {
    uint64_t viewport_begin, viewport_end, flip, queued, first_publish, final_publish;
    uint64_t spans[PRODUCER_SPANS][PRODUCER_PHASES];
    uint64_t outer_list_at[3];
    uint32_t outer_list_faces[2];
    uint64_t waits[PRODUCER_PHASES], copies[PRODUCER_PHASES], bridges[PRODUCER_PHASES];
    uint64_t max_bridge[PRODUCER_PHASES];
    uint32_t bridge_pc[PRODUCER_PHASES];
    unsigned bridge_count[PRODUCER_PHASES], prefixes;
} ProducerSample;
static ProducerSample *producer_samples;

static RenderBatch *batches;
static RenderSample *samples;
static atomic_uint frame_swaps[GPU_TIMING_DISPLAY_CAPACITY];
static TickSample *ticks;
static unsigned frame_capacity;
static SceUID trace_block = -1;
static uint64_t scene_entered;
static struct {
    uintptr_t caller;
    RenderOperation operation;
    unsigned count;
    uint64_t elapsed;
} sync_sites[BARRIER_SITES];
static unsigned sync_operations[RENDER_OPERATION_COUNT], sync_site_count;
static uint64_t sync_time[RENDER_OPERATION_COUNT];
typedef enum { WAIT_PREVIOUS, WAIT_PRESENT, WAIT_OPERATION, WAIT_DEPTH, WAIT_COUNT } WaitReason;
static struct { unsigned count; uint64_t elapsed; } wait_reasons[2][WAIT_COUNT];
typedef struct {
    uint32_t busy_us;
    uint64_t busy_ticks, idle_ticks;
    bool valid;
} ThreadClock;
static ThreadClock render_clock, game_clock;
static bool pipeline_meshes, pack_depth, after_present_depth, tick_handoff, synchronous_frames, driving, cpu_measurement;
static uint64_t deferred_present, render_epoch;
static bool live_frame, worker_face_lists, depth_first, frame_packed_depth;
static bool scene_depth_prefix;
static unsigned scene_depth_offers, scene_depth_moved, scene_depth_draws, scene_depth_errors;
static unsigned depth_first_releases, deadline_releases[RELEASE_LIMIT + 1];
static SceUID deadline_gate = -1;
static bool deadline_pending; // Only the producer signals this frame's release.
static unsigned tick_number, tick_frame, tick_handoffs, order_handoffs;
static bool allocated_meshes[MESH_SLOTS];
static VitaRetainedMesh renderer_meshes[MESH_SLOTS];
static uint64_t mesh_copy_bytes, mesh_color_bytes;
static unsigned mesh_uploads, mesh_releases, mesh_slot_next, depth_kicks, depth_joined;
static bool batch_textures, early_draws, prefix_issued, opaque_handoff, native_pod_prefix;
typedef enum { POD_HIERARCHY_OFF, POD_HIERARCHY_SERIAL, POD_HIERARCHY_CPU2 } PodHierarchyMode;
static PodHierarchyMode pod_hierarchy_mode;
static bool pod_hierarchy_replay_disabled;
static unsigned native_pod_submissions;
static unsigned opaque_queued;
static uint64_t prefix_began, prefix_ended;

static bool allocated_textures[TEXTURE_SLOTS]; // game-thread ownership
static uint32_t renderer_textures[TEXTURE_SLOTS]; // GL-thread ownership
static SceKernelThreadInfo owner_info;
static int owner_status;
static bool owner_reported;
static unsigned producer_affinity;
static uint64_t texture_copy_bytes, ordered_uploads, ordered_releases;
static _Atomic(RenderBatch *) submitted;
static atomic_bool stopping;
static SceUID producer = -1, worker = -1, ready = -1, complete = -1;
static atomic_int serial_producer = -1;
static FILE *report;
static unsigned recording, frames, recorded_frames, barriers, overflows;
static bool in_flight, failed, worker_failed;
static uint64_t copy_us, wait_us, worker_us, overlapped_us;

static ProducerSample *producer_sample(unsigned index)
{
    return producer_samples && driving && index < PRODUCER_TRACE_FRAMES ? &producer_samples[index] : NULL;
}

static unsigned producer_phase(unsigned index)
{
    if (scene_entered) return 1;
    return index < frame_capacity && ticks[index].scene_regions ? 2 : 0;
}

bool render_thread_producer_trace_enabled(void)
{
    return producer_samples != NULL;
}

unsigned render_thread_producer_sample(void)
{
    return producer_sample(recorded_frames) ? recorded_frames + 1 : 0;
}

uint64_t render_thread_producer_span(unsigned sample, RenderProducerSpan span, uint64_t began)
{
    if (!sample || (sample != recorded_frames + 1)) return 0;
    ProducerSample *item = producer_sample(sample - 1);
    if (!item) return 0;
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (span == PRODUCER_VIEWPORT) {
        if (began) item->viewport_end = now;
        else if (!item->viewport_begin) item->viewport_begin = now;
    }
    if (span == PRODUCER_FLIP && !began) item->flip = now;
    if (began) item->spans[span][producer_phase(sample - 1)] += now - began;
    return now;
}

void render_thread_outer_list_event(unsigned sample, unsigned boundary, uint32_t faces)
{
    if (!sample || sample != recorded_frames + 1 || boundary > 2) return;
    ProducerSample *item = producer_sample(sample - 1);
    if (!item) return;
    item->outer_list_at[boundary] = sceKernelGetSystemTimeWide();
    if (boundary < 2) item->outer_list_faces[boundary] = faces;
}

void render_thread_producer_bridge(unsigned sample, uint32_t pc, uint64_t elapsed)
{
    if (!sample || sample != recorded_frames + 1) return;
    ProducerSample *item = producer_sample(sample - 1);
    if (!item) return;
    const unsigned phase = producer_phase(sample - 1);
    item->bridges[phase] += elapsed;
    ++item->bridge_count[phase];
    if (elapsed > item->max_bridge[phase]) {
        item->max_bridge[phase] = elapsed;
        item->bridge_pc[phase] = pc;
    }
}


static uint32_t *texture_slot(uint32_t texture)
{
    const unsigned index = texture & ~TEXTURE_HANDLE;
    return (texture & TEXTURE_HANDLE) && index < TEXTURE_SLOTS ? &renderer_textures[index] : NULL;
}

uint32_t render_thread_texture_name(uint32_t texture)
{
    const uint32_t *slot = texture_slot(texture);
    return slot ? *slot : texture;
}

static VitaRetainedMesh *mesh_slot(uint32_t handle)
{
    const unsigned index = handle & ~MESH_HANDLE;
    return (handle & MESH_HANDLE) && index < MESH_SLOTS ? &renderer_meshes[index] : NULL;
}

static void read_depth_probe(const RenderCommand *command)
{
    VitaDepthFrame *depth = command->depth_frame;
    if (depth->packed) {
        vita_graphics_depth_submit(command->target, command->width, command->height, depth);
        return;
    }
    const uint64_t began = sceKernelGetSystemTimeWide();
    const bool okay = vita_graphics_depth_sample(command->target, command->width, command->height,
        depth->points, depth->values, depth->count);
    depth->elapsed = sceKernelGetSystemTimeWide() - began;
    atomic_store_explicit(&depth->status, okay ? 1 : -1, memory_order_release);
}

static bool execute_world_batch(const RenderCommand *command)
{
    const VitaWorldDraw *draws = command->pixels;
    bool okay = true;
    vita_graphics_world_batch_begin(command->graphics, command->width, command->height, &command->world_projection);
    for (unsigned i = 0; i < command->count; ++i) {
        const VitaWorldDraw *draw = &draws[i];
        const VitaRetainedMesh *slot = mesh_slot(draw->mesh.vertices);
        const VitaRetainedMesh *mesh = slot ? slot : &draw->mesh;
        okay = vita_graphics_world_batch_mesh(command->graphics, &draw->state,
            command->width, command->height, mesh, command->world_projection.direct_gxm) && okay;
    }
    vita_graphics_world_batch_end(command->graphics);
    return okay;
}

typedef struct {
    float matrices[RENDER_POD_POSES][12];
    RenderPodDraw draws[RENDER_POD_MESHES];
} PodHierarchyOutput;

static bool project_pod_hierarchy(const RenderPodHierarchy *input, PodHierarchyOutput *out)
{
    if (!input->pose_count || input->pose_count > RENDER_POD_POSES
        || !input->mesh_count || input->mesh_count > RENDER_POD_MESHES) return false;
    for (unsigned i = 0; i < input->pose_count; ++i) {
        const RenderPodPose *pose = &input->poses[i];
        if (pose->parent > i) return false;
        const float *parent = pose->parent ? out->matrices[pose->parent - 1] : input->camera.matrix;
        mesh_transform_matrix_private(out->matrices[i], parent, pose->local);
    }
    for (unsigned i = 0; i < input->mesh_count; ++i) {
        const RenderPodSource *mesh = &input->meshes[i];
        if (!mesh->pose || mesh->pose > input->pose_count) return false;
        RenderPodDraw *draw = &out->draws[i];
        *draw = (RenderPodDraw){mesh->state, mesh->mesh, input->camera};
        memcpy(draw->projection.matrix, out->matrices[mesh->pose - 1], sizeof(draw->projection.matrix));
    }
    return true;
}

static RenderPodHierarchy pod_hierarchy_input(const RenderCommand *command)
{
    const RenderPodPose *poses = command->pixels;
    return (RenderPodHierarchy){.poses = poses, .meshes = (const void *)(poses + command->vertex_count),
        .pose_count = command->vertex_count, .mesh_count = command->count, .camera = command->projection,
        .scene = command->world_tick, .generation = command->world_scene};
}

static bool execute_pod_draws(const RenderCommand *command, const RenderPodDraw *draws)
{
    const bool batch = live_frame && vita_graphics_mesh_batch_begin();
    bool okay = true;
    for (unsigned i = 0; i < command->count; ++i) {
        const RenderPodDraw *draw = &draws[i];
        const VitaRetainedMesh *slot = mesh_slot(draw->mesh.vertices);
        okay = (!slot || slot->count) && vita_graphics_draw_mesh(command->graphics, &draw->state,
            command->width, command->height, slot ? slot : &draw->mesh, &draw->projection) && okay;
    }
    return (!batch || vita_graphics_mesh_batch_end(command->graphics)) && okay;
}

static bool execute_pod_hierarchy(const RenderCommand *command)
{
    static PodHierarchyOutput output; // CPU0 fallback when the CPU2 request could not be issued.
    const RenderPodHierarchy input = pod_hierarchy_input(command);
    return project_pod_hierarchy(&input, &output) && execute_pod_draws(command, output.draws);
}

bool render_thread_pod_hierarchy_enabled(void)
{
    return pod_hierarchy_mode != POD_HIERARCHY_OFF && !pod_hierarchy_replay_disabled && render_thread_producer();
}


void render_thread_pod_hierarchy_replay(bool enabled)
{
    pod_hierarchy_replay_disabled = !enabled;
}

bool render_thread_pod_hierarchy(const VitaGraphics *graphics, const RenderPodHierarchy *input)
{
    RenderCommand command = {.operation = RENDER_POD_BATCH, .graphics = graphics,
        .width = 640, .height = 480, .count = input->mesh_count};
    if (pod_hierarchy_mode == POD_HIERARCHY_CPU2) {
        command.operation = RENDER_POD_HIERARCHY;
        command.vertex_count = input->pose_count;
        command.projection = input->camera;
        command.world_scene = input->generation;
        command.world_tick = input->scene;
        command.pixels = input;
        return render_thread_run(command);
    }
    static PodHierarchyOutput output; // CPU1 serial comparison.
    const uint64_t start = sceKernelGetSystemTimeWide();
    if (!project_pod_hierarchy(input, &output)) return false;
    if (recorded_frames < frame_capacity) {
        ticks[recorded_frames].pod_serial_us += sceKernelGetSystemTimeWide() - start;
        ticks[recorded_frames].pod_serial_meshes += input->mesh_count;
    }
    command.pixels = output.draws;
    return render_thread_run(command);
}

#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
// Only the producer reads FacePack pointers. The worker receives this header
// followed by the three copied attribute arrays for each face.
typedef struct {
    unsigned count;
    uint32_t flags;
    int32_t lighting;
    float near_plane, color_bias[4], uv_bias[2];
} RenderFaceHeader;

enum { RENDER_LIST_VERTICES = 8192, RENDER_LIST_INDICES = 3 * RENDER_LIST_VERTICES };
static union {
    PackedVertex packed[RENDER_LIST_VERTICES];
    VitaGraphicsVertex draw[RENDER_LIST_VERTICES];
} render_face_vertices;
static uint16_t render_face_indices[RENDER_LIST_INDICES];
static uint64_t command_pack_us;

_Static_assert(sizeof(PackedVertex) == sizeof(VitaGraphicsVertex), "transformed vertex layouts must agree");

static bool pack_render_face_list(const RenderCommand *command, PackedVertex *output, uint16_t *elements)
{
    const unsigned char *cursor = command->pixels;
    unsigned vertices = 0, indices = 0;
    const PackedVertex previous[FACE_PACK_VERTEX_LIMIT] = {0};
    for (unsigned i = 0; i < command->first_element; ++i) {
        RenderFaceHeader header;
        memcpy(&header, cursor, sizeof(header));
        cursor += sizeof(header);
        const unsigned n = header.count;
        FacePack face = {.count = n, .flags = header.flags, .lighting = header.lighting,
            .near_plane = header.near_plane, .xyz = (const float (*)[3])cursor};
        cursor += n * sizeof(*face.xyz);
        face.uv = (const float (*)[2])cursor;
        cursor += n * sizeof(*face.uv);
        face.rgba = (const float (*)[4])cursor;
        cursor += n * sizeof(*face.rgba);
        memcpy(face.color_bias, header.color_bias, sizeof(face.color_bias));
        memcpy(face.uv_bias, header.uv_bias, sizeof(face.uv_bias));
        uint16_t comparison;
        if (!pack_face_vertices(&face, previous, output + vertices, &comparison)) return false;
        pack_face_indices(vertices, n, elements + indices);
        indices += 3 * (n - 2);
        vertices += n;
    }
    return vertices == command->vertex_count && indices == command->count;
}

static bool execute_face_list(const RenderCommand *command)
{
    const uint64_t began = sceKernelGetSystemTimeWide();
    const bool packed = pack_render_face_list(command, render_face_vertices.packed, render_face_indices);
    command_pack_us += sceKernelGetSystemTimeWide() - began;
    return packed && vita_graphics_draw(command->graphics, &command->state, command->width, command->height,
        render_face_vertices.draw, command->vertex_count, render_face_indices, command->count);
}

enum { LIST_WORK_SIZE = 2 * RENDER_LIST_VERTICES, LIST_TRACE_SIZE = 256, LIST_TRACE_SPANS = 4 };
typedef struct {
    unsigned vertex, index;
    bool valid;
} ListSpan;

typedef struct {
    unsigned frame, core, opaque, alpha, blended, faces, consumed, fallbacks, source_bytes;
    unsigned span_count, span_overflow, moved_depth_draws;
    unsigned pod_meshes, pod_drawn, pod_poses, pod_bytes, pod_scene, pod_generation;
    uint64_t pod_begin, pod_end;
    uint64_t begin, end, worker_us, join_us, moved_depth_us;
    struct { uint64_t begin, end; } spans[LIST_TRACE_SPANS];
} ListTrace;

typedef struct {
    PodHierarchyOutput pods;
    unsigned pod_command;
    ListSpan spans[COMMANDS_PER_BATCH];
    union {
        PackedVertex packed[LIST_WORK_SIZE];
        VitaGraphicsVertex draw[LIST_WORK_SIZE];
    } vertices;
    uint16_t indices[3 * LIST_WORK_SIZE];
    ListTrace time;
} ListWork;

static ListWork *list_work;
static ListTrace list_trace[LIST_TRACE_SIZE];
static SceUID list_worker = -1, list_ready = -1, list_done = -1;
static atomic_bool list_stop, list_completed;
static _Atomic(const RenderBatch *) list_input;
static bool list_enabled, list_configured, list_depth_prefix;
static unsigned depth_prefix_offers, depth_prefix_rejects, depth_prefix_errors;

static bool list_applies(const RenderBatch *batch, const RenderCommand *command)
{
    return batch->list_faces && command->operation == RENDER_FACE_LIST && (batch->present || command->tail_list);
}

static int list_worker_main(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    while (sceKernelWaitSema(list_ready, 1, NULL) >= 0) {
        if (atomic_load_explicit(&list_stop, memory_order_acquire)) break;
        const RenderBatch *batch = atomic_load_explicit(&list_input, memory_order_acquire);
        ListTrace *trace = &list_work->time;
        SceKernelThreadInfo info = {.size = sizeof(info)};
        trace->core = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0
            ? (unsigned)info.currentCpuId : UINT32_MAX;
        trace->begin = sceKernelGetSystemTimeWide();
        list_work->pod_command = UINT32_MAX;
        unsigned vertices = 0, indices = 0;
        for (unsigned i = 0; i < batch->count; ++i) {
            const RenderCommand *command = &batch->commands[i];
            ListSpan *range = &list_work->spans[i];
            *range = (ListSpan){0};
            if (command->operation == RENDER_POD_HIERARCHY && !trace->pod_meshes) {
                const RenderPodHierarchy input = pod_hierarchy_input(command);
                trace->pod_begin = sceKernelGetSystemTimeWide();
                if (project_pod_hierarchy(&input, &list_work->pods)) {
                    list_work->pod_command = i;
                    trace->pod_meshes = input.mesh_count;
                    trace->pod_poses = input.pose_count;
                    trace->pod_scene = input.scene;
                    trace->pod_generation = input.generation;
                    trace->pod_bytes = input.pose_count * sizeof(RenderPodPose) + input.mesh_count * sizeof(RenderPodSource);
                }
                trace->pod_end = sceKernelGetSystemTimeWide();
                continue;
            }
            if (!list_applies(batch, command)) continue;
            if (command->vertex_count > LIST_WORK_SIZE - vertices || command->count > 3 * LIST_WORK_SIZE - indices
                || !pack_render_face_list(command, list_work->vertices.packed + vertices, list_work->indices + indices)) {
                ++trace->fallbacks;
                continue;
            }
            *range = (ListSpan){.vertex = vertices, .index = indices, .valid = true};
            vertices += command->vertex_count;
            indices += command->count;
            if (command->alpha_list) ++trace->alpha;
            else ++trace->opaque;
            trace->blended += command->state.blend;
            trace->faces += command->first_element;
            trace->source_bytes += command->first_element * sizeof(RenderFaceHeader) + command->vertex_count * 9 * sizeof(float);
        }
        trace->end = sceKernelGetSystemTimeWide();
        trace->worker_us = trace->end - trace->begin;
        atomic_store_explicit(&list_completed, true, memory_order_release);
        sceKernelSignalSema(list_done, 1);
    }
    return 0;
}

static void stop_list_worker(void)
{
    if (list_worker >= 0) {
        atomic_store_explicit(&list_stop, true, memory_order_release);
        sceKernelSignalSema(list_ready, 1);
        sceKernelWaitThreadEnd(list_worker, NULL, NULL);
        sceKernelDeleteThread(list_worker);
    }
    if (list_ready >= 0) sceKernelDeleteSema(list_ready);
    if (list_done >= 0) sceKernelDeleteSema(list_done);
    free(list_work);
    list_work = NULL;
}

static bool start_list_worker(void)
{
    list_work = calloc(1, sizeof(*list_work));
    list_ready = sceKernelCreateSema("RacerListsReady", 0, 0, 1, NULL);
    list_done = sceKernelCreateSema("RacerListsDone", 0, 0, 1, NULL);
    if (list_work && list_ready >= 0 && list_done >= 0) {
        list_worker = sceKernelCreateThread("RacerLists", list_worker_main, 0x10000103, 0x8000, 0, 0x40000, NULL);
        thread_load_note("RacerLists", list_worker);
        if (list_worker >= 0) {
            if (sceKernelStartThread(list_worker, 0, NULL) >= 0) return true;
            sceKernelDeleteThread(list_worker);
            list_worker = -1;
        }
    }
    stop_list_worker();
    return false;
}

static void find_list_depth_prefix(RenderBatch *batch)
{
    batch->depth_prefix = batch->depth_command = UINT32_MAX;
    if (!list_enabled || !list_depth_prefix || !driving || !batch->present) return;
    for (unsigned i = 1; i < batch->count; ++i) {
        const RenderCommand *depth = &batch->commands[i];
        if (depth->operation != RENDER_DEPTH_PREFETCH || !depth->depth_frame->packed
            || batch->commands[i - 1].operation != RENDER_TARGET_END) continue;
        ++depth_prefix_offers;
        unsigned begin = i - 1;
        bool list = false;
        while (begin) {
            const RenderCommand *draw = &batch->commands[begin - 1];
            if (draw->state.depth_write || (draw->operation != RENDER_DRAW && draw->operation != RENDER_FACE_LIST))
                break;
            list |= draw->operation == RENDER_FACE_LIST;
            --begin;
        }
        if (list) {
            batch->depth_prefix = begin;
            batch->depth_command = i;
        } else ++depth_prefix_rejects;
        return;
    }
}

static bool submit_list_work(const RenderBatch *batch, unsigned frame)
{
    if (!list_work || !driving) return false;
    bool needed = false;
    for (unsigned i = 0; i < batch->count && !needed; ++i)
        needed = list_applies(batch, &batch->commands[i]) || batch->commands[i].operation == RENDER_POD_HIERARCHY;
    if (!needed) return false;
    list_work->time = (ListTrace){.frame = frame + 1};
    atomic_store_explicit(&list_completed, false, memory_order_relaxed);
    atomic_store_explicit(&list_input, batch, memory_order_release);
    return sceKernelSignalSema(list_ready, 1) >= 0;
}

static bool join_list_work(void)
{
    const uint64_t began = sceKernelGetSystemTimeWide();
    const bool signaled = sceKernelWaitSema(list_done, 1, NULL) >= 0;
    while (!atomic_load_explicit(&list_completed, memory_order_acquire)) sceKernelDelayThread(20);
    list_work->time.join_us += sceKernelGetSystemTimeWide() - began;
    return signaled;
}

static bool draw_prepacked_list(const RenderCommand *command, unsigned index)
{
    const ListSpan *span = &list_work->spans[index];
    if (!span->valid) return execute_face_list(command);
    ++list_work->time.consumed;
    return vita_graphics_draw(command->graphics, &command->state, command->width, command->height,
        list_work->vertices.draw + span->vertex, command->vertex_count, list_work->indices + span->index, command->count);
}

static void note_list_work(void)
{
    const ListTrace *in = &list_work->time;
    ListTrace *frame = &list_trace[in->frame % LIST_TRACE_SIZE];
    if (frame->frame != in->frame) *frame = (ListTrace){.frame = in->frame, .begin = in->begin};
    frame->core = in->core;
    frame->end = in->end;
    frame->worker_us += in->worker_us;
    frame->join_us += in->join_us;
    frame->opaque += in->opaque;
    frame->alpha += in->alpha;
    frame->blended += in->blended;
    if (frame->span_count == LIST_TRACE_SPANS) ++frame->span_overflow;
    else {
        frame->spans[frame->span_count].begin = in->begin;
        frame->spans[frame->span_count++].end = in->end;
    }
    frame->faces += in->faces;
    frame->consumed += in->consumed;
    frame->fallbacks += in->fallbacks;
    frame->source_bytes += in->source_bytes;
    frame->moved_depth_draws += in->moved_depth_draws;
    if (in->moved_depth_us) frame->moved_depth_us = in->moved_depth_us;
    if (in->pod_meshes && !frame->pod_meshes) {
        frame->pod_meshes = in->pod_meshes;
        frame->pod_drawn = in->pod_drawn;
        frame->pod_poses = in->pod_poses;
        frame->pod_bytes = in->pod_bytes;
        frame->pod_scene = in->pod_scene;
        frame->pod_generation = in->pod_generation;
        frame->pod_begin = in->pod_begin;
        frame->pod_end = in->pod_end;
    }
}

static void report_list_work(FILE *log, unsigned frame, unsigned swap, const TickSample *tick)
{
    const ListTrace *work = &list_trace[frame % LIST_TRACE_SIZE];
    if (work->frame != frame) return;
    if (work->pod_meshes) {
        const uint64_t first = work->pod_begin > tick->began ? work->pod_begin : tick->began;
        const uint64_t last = work->pod_end < tick->ended ? work->pod_end : tick->ended;
        fprintf(log, "render_pod_hierarchy frame=%u swap=%u scene=%u generation=%u cpu=%u poses=%u meshes=%u drawn=%u"
            " bytes=%u begin_us=%" PRIu64 " end_us=%" PRIu64 " wait_cpu0_us=%" PRIu64
            " next_tick=%u tick_begin_us=%" PRIu64 " tick_end_us=%" PRIu64 " overlap_us=%" PRIu64 "\n",
            frame, swap, work->pod_scene, work->pod_generation, work->core, work->pod_poses, work->pod_meshes,
            work->pod_drawn, work->pod_bytes, work->pod_begin, work->pod_end, work->join_us,
            tick->number, tick->began, tick->ended, tick->began && last > first ? last - first : 0);
    }
    if (!list_enabled) return;
    uint64_t overlap = 0;
    for (unsigned i = 0; i < work->span_count && tick->began; ++i) {
        const uint64_t start = work->spans[i].begin > tick->began ? work->spans[i].begin : tick->began;
        const uint64_t end = work->spans[i].end < tick->ended ? work->spans[i].end : tick->ended;
        if (end > start) overlap += end - start;
    }
    fprintf(log, "render_list_cpu2 frame=%u swap=%u cpu=%u opaque=%u alpha=%u blend=%u faces=%u consumed=%u fallbacks=%u"
        " input_bytes=%u begin_us=%" PRIu64 " end_us=%" PRIu64 " worker_us=%" PRIu64 " join_us=%" PRIu64
        " next_tick=%u tick_begin_us=%" PRIu64 " tick_end_us=%" PRIu64 " overlap_us=%" PRIu64 " span_overflow=%u"
        " depth_prefix_draws=%u depth_prefix_at_us=%" PRIu64 "\n",
        frame, swap, work->core, work->opaque, work->alpha, work->blended, work->faces, work->consumed, work->fallbacks,
        work->source_bytes, work->begin, work->end, work->worker_us, work->join_us, tick->number,
        tick->began, tick->ended, overlap, work->span_overflow, work->moved_depth_draws, work->moved_depth_us);
}

#endif

static bool execute(const RenderCommand *c);

static void note_target(const RenderCommand *command, bool okay, const VitaGraphicsTarget **active)
{
    if (okay && command->operation == RENDER_TARGET_BEGIN) *active = command->target;
    if (command->operation == RENDER_TARGET_END || command->operation == RENDER_TARGET_CLOSE) *active = NULL;
}

// Buffers and textures made while CPU2 records a picture (09.89). Until then every new mesh and texture was refused, decoded again
// in the next picture and refused again until a picture happened to be drawn on CPU1. Their handles are valid for the producer as
// soon as the command is recorded, so they are executed even when the picture around them is given up.
static bool scene_span_resource(const RenderCommand *c)
{
    switch (c->operation) {
        case RENDER_MESH_RETAIN:
        case RENDER_MESH_FREE: return !c->mesh && mesh_slot(c->read_mesh.vertices);
        case RENDER_MESH_UPDATE:
        case RENDER_MESH_COLOR: return mesh_slot(c->read_mesh.vertices) != NULL;
        case RENDER_TEXTURE_UPLOAD:
        case RENDER_TEXTURE_CLOSE: return texture_slot(c->texture) != NULL;
        default: return false;
    }
}

static bool execute_scene_span(const RenderCommand *command, const RenderCommand *depth,
    const VitaGraphicsTarget **active, bool *moved)
{
    SceneSpan *const span = &scene_spans[command->first_element];
    bool okay = true;
    unsigned first = 0, played = 0;
    if (!command->count && scene_span.stream && !depth) {
        // Play along (09.78): the picture is on the screen a few milliseconds after CPU2's last command instead of after the whole
        // replay, and the game thread no longer waits for this one before it can hand over the next.
        enum { LOOK_AGAIN_US = 400 };
        if (command->world_tick != span->generation || command->world_scene != span->frame) return false;
        int closed;
        while ((closed = sceKernelPollSema(scene_span.ready, 1)) < 0) {
            const unsigned published = atomic_load_explicit(&span->published, memory_order_acquire);
            if (first == published) {
                sceKernelDelayThread(LOOK_AGAIN_US);
                continue;
            }
            for (; first < published; ++first) {
                const RenderCommand *item = &span->batch->commands[first];
                const bool drawn = execute(item);
                note_target(item, drawn, active);
                okay &= drawn;
            }
        }
        scene_span.early += first;
        played = first;
        if (first > span->batch->count) {
            // CPU2 gave the picture up in the middle. Close the target, the next picture starts over.
            ++scene_span.cut;
            first = 0;
            if (*active) {
                const RenderCommand end = {.operation = RENDER_TARGET_END};
                okay &= execute(&end);
                *active = NULL;
            }
        }
    } else if (!command->count && sceKernelWaitSema(scene_span.ready, 1, NULL) < 0) return false;
    const uint64_t recorded = sceKernelGetSystemTimeWide();
    if (atomic_load_explicit(&span->state, memory_order_acquire) != SCENE_SPAN_QUEUED
        || command->world_tick != span->generation || command->world_scene != span->frame) return false;
    const RenderBatch *batch = span->batch;
    if (!command->count && !batch->count) scene_span.given_up = true;
    unsigned split = batch->count, draws = 0;
    if (depth && split) {
        ++scene_depth_offers;
        if (batch->commands[split - 1].operation == RENDER_TARGET_END) --split;
        while (split) {
            const RenderCommand *draw = &batch->commands[split - 1];
            if ((draw->operation != RENDER_DRAW && draw->operation != RENDER_FACE_LIST)
                || draw->state.depth_write) break;
            --split;
            ++draws;
        }
    }
    for (unsigned i = first; i < batch->count; ++i) {
        if (draws && i == split && okay && *active == depth->target) {
            // Every intervening draw leaves depth untouched. Keep their drawing order.
            read_depth_probe(depth);
            *moved = atomic_load_explicit(&depth->depth_frame->status, memory_order_acquire) == 2;
            if (*moved) {
                ++scene_depth_moved;
                scene_depth_draws += draws;
            } else {
                ++scene_depth_errors;
            }
        }
        const RenderCommand *item = &batch->commands[i];
        const bool drawn = execute(item);
        note_target(item, drawn, active);
        okay &= drawn;
    }
    if (played < batch->count) played = batch->count;
    for (; played < span->kept; ++played)
        if (scene_span_resource(&batch->commands[played])) okay &= execute(&batch->commands[played]);
    scene_span.tail_us += sceKernelGetSystemTimeWide() - recorded;
    atomic_fetch_add_explicit(&scene_span.played, 1, memory_order_relaxed);
    atomic_store_explicit(&span->state, SCENE_SPAN_IDLE, memory_order_release);
    return okay;
}

static bool execute(const RenderCommand *c)
{
    switch (c->operation) {
        case RENDER_OPEN: return vita_graphics_open(c->mutable_graphics, c->log);
        case RENDER_SURFACE:
            // While the start films run beside the loading, the game's own pictures are left out.
            return movie_start_covers_game()
                || vita_graphics_present(c->mutable_graphics, c->log, c->pixels, c->width, c->height);
        case RENDER_SYNC: return true;
        case RENDER_TEXTURE_ROOM: *c->texture_out = vita_graphics_texture_room(); return true;
        case RENDER_TARGET_OPEN: return vita_graphics_target_open(c->mutable_target, c->log, c->width, c->height);
        case RENDER_TARGET_CLOSE: vita_graphics_target_close(c->mutable_target); return true;
        case RENDER_TARGET_BEGIN: return vita_graphics_target_begin(c->target, c->width, c->height);
        case RENDER_TARGET_END: return vita_graphics_target_end();
        case RENDER_TARGET_CLEAR: return c->target ? vita_graphics_clear_race_color(c->target, c->first_element)
            : vita_graphics_clear_active_target();
        case RENDER_PRESENT: {
            // 09.93: half a picture on the background color flashed for one frame (red on Mon Gazza).
            if (scene_span.given_up) {
                scene_span.given_up = false;
                ++scene_span.held;
                return true;
            }
            vita_graphics_present_strips(c->side_strips);
            const bool shown = vita_graphics_target_present(c->graphics, c->log, c->target, c->width, c->height);
            if (shown && c->count) gpu_timing_capture_active(c->log, c->world_scene, c->count);
            return shown;
        }
        case RENDER_TEXTURE_CLOSE: {
            uint32_t *slot = texture_slot(c->texture);
            vita_graphics_texture_close(slot ? *slot : c->texture);
            if (slot) *slot = 0;
            return true;
        }
        case RENDER_TEXTURE_UPLOAD: {
            uint32_t *slot = texture_slot(c->texture);
            return vita_graphics_texture_upload(slot ? slot : c->texture_out, c->format, c->pixels, c->width, c->height);
        }
        case RENDER_DRAW: return vita_graphics_draw(c->graphics, &c->state, c->width, c->height,
            c->vertices, c->vertex_count, c->indices, c->count);
        case RENDER_VSYNC: vita_graphics_set_vsync(c->log, c->count != 0); return true;
        case RENDER_CAPTURE: vita_graphics_capture_frame(c->log, c->target, c->width, c->height, c->count); return true;
        case RENDER_MESH_FREE: {
            VitaRetainedMesh copy = c->read_mesh;
            VitaRetainedMesh *slot = mesh_slot(copy.vertices);
            vita_graphics_release_mesh(c->mesh ? c->mesh : slot ? slot : &copy);
            return true;
        }
        case RENDER_MESH_RETAIN: {
            VitaRetainedMesh *slot = c->mesh ? c->mesh : mesh_slot(c->read_mesh.vertices);
            return slot && (c->mesh || !slot->count)
                && vita_graphics_retain_colored_mesh(slot, c->vertices, c->vertex_count, c->indices, c->count, c->mesh_colors);
        }
        case RENDER_MESH_UPDATE: {
            VitaRetainedMesh copy = c->read_mesh;
            VitaRetainedMesh *slot = mesh_slot(copy.vertices);
            if (c->mesh_positions) {
                // As RENDER_MESH_COLOR: an update that no longer fits its mesh is skipped, the figure keeps its last joints.
                (void)vita_graphics_update_mesh_positions(slot ? slot : &copy, c->vertices, c->vertex_count);
                return true;
            }
            return slot ? slot->count && vita_graphics_update_mesh_vertices(slot, c->vertices, c->vertex_count)
                : vita_graphics_update_mesh_vertices(&copy, c->vertices, c->vertex_count);
        }
        case RENDER_MESH_DRAW: {
            const VitaRetainedMesh *slot = mesh_slot(c->read_mesh.vertices);
            return (!slot || slot->count) && vita_graphics_draw_mesh_range(c->graphics, &c->state, c->width, c->height,
                slot ? slot : &c->read_mesh, &c->projection, c->first_element, c->count);
        }
        case RENDER_DEPTH_ENABLE: return vita_graphics_depth_enable(c->graphics, c->mutable_target, c->log, c->width, c->height, c->depth_linear);
        case RENDER_DEPTH_SAMPLE: return vita_graphics_depth_sample(c->target, c->width, c->height,
            c->depth_points, c->depth_values, c->count);
        case RENDER_DEPTH_CLOSE: vita_graphics_depth_close(); return true;
        case RENDER_DEPTH_PREFETCH: read_depth_probe(c); return true;
        case RENDER_STREAM_CLOSE: vita_graphics_stream_close(); return true;
        case RENDER_WORLD_GPU_FINISH: vita_graphics_world_gpu_finish(); return true;
        case RENDER_WORLD_BATCH: return execute_world_batch(c);
        case RENDER_POD_BATCH: return execute_pod_draws(c, c->pixels);
        case RENDER_POD_HIERARCHY: return execute_pod_hierarchy(c);
        case RENDER_FACE_LIST:
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
            return execute_face_list(c);
#else
            return false;
#endif
        case RENDER_SCENE_SPAN: {
            const VitaGraphicsTarget *active = NULL;
            bool moved = false;
            return execute_scene_span(c, NULL, &active, &moved);
        }
        case RENDER_OPERATION_COUNT: return false;
        case RENDER_MESH_COLOR: {
            const VitaRetainedMesh *slot = mesh_slot(c->read_mesh.vertices);
            const VitaRetainedMesh *mesh = slot ? slot : &c->read_mesh;
            if (!mesh->count || c->count != mesh->vertex_count || !mesh->colors) {
                // 09.29/09.30: a colour update that no longer fits its mesh (or meets a mesh without colour stream) is skipped instead of stopping the render
                // thread (09.26-09.28: every later present failed). The line names the mismatch.
                static unsigned logged;
                if (logged++ < 8)
                    fprintf(report, "render_color_skip handle=%08" PRIx32 " slot=%d count=%u vertex_count=%u colors=%u"
                        " color_buffer=%u producer_colors=%u producer_count=%u producer_vertices=%u\n",
                        (uint32_t)c->read_mesh.vertices, slot != NULL, (unsigned)mesh->count, (unsigned)mesh->vertex_count,
                        (unsigned)c->count, (unsigned)mesh->colors, (unsigned)c->read_mesh.colors,
                        (unsigned)c->read_mesh.count, (unsigned)c->read_mesh.vertex_count);
                return true;
            }
            return vita_graphics_update_mesh_colors(mesh, c->pixels, c->count);
        }
    }
    return false;
}

static uint64_t thread_clock(void)
{
    SceKernelThreadInfo info = {.size = sizeof(info)};
    return sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0 ? info.runClocks : 0;
}

static ThreadClock calibrate_clock(void)
{
    const uint64_t initial = thread_clock(), began = sceKernelGetSystemTimeWide();
    while (sceKernelGetSystemTimeWide() - began < 3000) { }
    const uint64_t busy = thread_clock();
    const uint64_t wall = sceKernelGetSystemTimeWide() - began;
    sceKernelDelayThread(3000);
    const uint64_t idle = thread_clock();
    const bool valid = busy > initial && idle >= busy && idle - busy < (busy - initial) / 3;
    return valid ? (ThreadClock){wall, busy - initial, idle - busy, true} : (ThreadClock){.busy_us = wall};
}

static uint64_t measured_cpu(ThreadClock clock, uint64_t initial, uint64_t wall)
{
    const uint64_t now = clock.valid ? thread_clock() : 0;
    if (!now || now < initial || !clock.busy_ticks) return 0;
    const uint64_t active = (now - initial) * clock.busy_us / clock.busy_ticks;
    return active < wall ? active : wall;
}

static uint64_t geometry_tick_overlap(unsigned frame, uint64_t begin, uint64_t end)
{
    if (frame >= frame_capacity) return 0;
    const TickSample *sample = &ticks[frame];
    const unsigned tick_begin = atomic_load_explicit(&sample->began_relative, memory_order_acquire);
    if (!tick_begin) return 0;
    const unsigned tick_end = atomic_load_explicit(&sample->ended_relative, memory_order_acquire);
    const uint64_t first = render_epoch + tick_begin;
    const uint64_t last = tick_end ? render_epoch + tick_end : end;
    if (begin < first) begin = first;
    if (end > last) end = last;
    return end > begin ? end - begin : 0;
}

static unsigned wait_for_present_release(RenderBatch *batch)
{
    if (!batch->await_tick) return 0;
    const uint64_t now = sceKernelGetSystemTimeWide();
    const uint64_t deadline = batch->submitted + PRESENT_WAIT_US;
    unsigned timeout = now < deadline ? (unsigned)(deadline - now) : 0;
    unsigned pattern = 0;
    const int status = timeout ? sceKernelWaitEventFlag(deadline_gate, RELEASE_TICK | RELEASE_ORDER,
        SCE_EVENT_WAITOR, &pattern, &timeout) : SCE_KERNEL_ERROR_WAIT_TIMEOUT;
    batch->released = sceKernelGetSystemTimeWide();
    const unsigned cause = status >= 0 && (pattern & RELEASE_TICK) ? RELEASE_TICK
        : status >= 0 ? RELEASE_ORDER : RELEASE_LIMIT;
    ++deadline_releases[cause];
    return cause;
}

static void notify_present_release(unsigned cause)
{
    if (!deadline_pending) return;
    deadline_pending = false;
    sceKernelSetEventFlag(deadline_gate, cause);
}

static int render_worker(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    owner_info.size = sizeof(owner_info);
    owner_status = sceKernelGetThreadInfo(sceKernelGetThreadId(), &owner_info);
    if (cpu_measurement) render_clock = calibrate_clock();
    unsigned frame_batches = 0, frame_commands = 0, frame_bytes = 0, frame_uploads = 0, frame_releases = 0;
    uint64_t first_batch = 0, frame_work = 0, frame_cpu = 0, opaque_us = 0;
    unsigned opaque_batches = 0, opaque_commands = 0;
    uint64_t world_begin = 0, world_end = 0, world_work = 0, world_cpu = 0;
    unsigned world_packets = 0, world_meshes = 0, world_elements = 0, world_scene = 0, world_tick = 0;
    uint32_t world_hash = UINT32_C(2166136261);
    uint64_t pod_begin = 0, pod_end = 0, hud_begin = 0, hud_end = 0;
    unsigned pod_draws = 0, hud_draws = 0, old_world_draws = 0;
    unsigned frame_upload_bytes = 0, frame_draws = 0, pod_triangles = 0;
    uint64_t geometry_us = 0, geometry_overlap_us = 0, frame_copy_us = 0, present_us = 0, depth_us = 0;
    uint64_t face_pack_us = 0, world_overlap_us = 0, pod_overlap_us = 0, hud_overlap_us = 0;
    unsigned packed_lists = 0, packed_faces = 0, packed_vertices = 0;
    const VitaGraphicsTarget *active_target = NULL;
    while (movie_start_next_batch(ready, active_target != NULL)) {
        if (atomic_load_explicit(&stopping, memory_order_acquire)) break;
        RenderBatch *batch = atomic_load_explicit(&submitted, memory_order_acquire);
        const unsigned release_cause = wait_for_present_release(batch);
        const uint64_t start_cpu = render_clock.valid ? thread_clock() : 0;
        const uint64_t began = sceKernelGetSystemTimeWide();
        batch->started = began;
        worker_failed = false;
        uint64_t presented = 0;
        unsigned scene_depth_command = batch->count;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
        bool list_joined = false, list_valid = false, depth_moved = false;
        uint64_t depth_moved_at = 0;
#endif
        for (unsigned i = 0; i < batch->count; ++i) {
            // Always run a synchronous resource operation so failure cleanup can release it.
            const RenderCommand *command = &batch->commands[i];
            if (i == scene_depth_command) continue;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
            if (batch->list_work && i == batch->depth_prefix) {
                const RenderCommand *early = &batch->commands[batch->depth_command];
                if (active_target == early->target) {
                    const uint64_t start = sceKernelGetSystemTimeWide();
                    read_depth_probe(early);
                    depth_moved_at = sceKernelGetSystemTimeWide();
                    depth_us += depth_moved_at - start;
                    depth_moved = atomic_load_explicit(&early->depth_frame->status, memory_order_acquire) == 2;
                    if (!depth_moved) ++depth_prefix_errors;
                } else ++depth_prefix_errors;
            }
            if (depth_moved && i == batch->depth_command) continue;
#endif
            const bool ordered_world = command->operation == RENDER_POD_BATCH && command->world_scene;
            const bool is_world = command->operation == RENDER_WORLD_BATCH || ordered_world;
            const uint64_t began_world = is_world ? sceKernelGetSystemTimeWide() : 0;
            const uint64_t cpu_world = is_world && render_clock.valid ? thread_clock() : 0;
            const bool is_pod = (command->operation == RENDER_POD_BATCH && !ordered_world)
                || command->operation == RENDER_POD_HIERARCHY;
            const bool is_hud = command->screen_hud
                && (command->operation == RENDER_DRAW || command->operation == RENDER_FACE_LIST);
            if (is_pod && !pod_draws) pod_begin = sceKernelGetSystemTimeWide();
            if (is_hud && !hud_draws) hud_begin = sceKernelGetSystemTimeWide();
            const bool geometry = is_world || is_pod || command->operation == RENDER_SCENE_SPAN
                || command->operation == RENDER_DRAW
                || command->operation == RENDER_MESH_DRAW || command->operation == RENDER_FACE_LIST;
            const bool depth = command->operation == RENDER_DEPTH_PREFETCH || command->operation == RENDER_DEPTH_SAMPLE;
            const bool timing = live_frame && (geometry || depth || command->operation == RENDER_PRESENT);
            const uint64_t command_begin = timing ? sceKernelGetSystemTimeWide() : 0;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
            command_pack_us = 0;
#endif
            bool result;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
            const bool hierarchy = command->operation == RENDER_POD_HIERARCHY;
            if (batch->list_work && (hierarchy || list_applies(batch, command))) {
                if (!list_joined) {
                    list_valid = join_list_work();
                    list_joined = true;
                }
                if (!list_valid) result = execute(command);
                else if (!hierarchy) result = draw_prepacked_list(command, i);
                else if (list_work->pod_command == i) {
                    result = execute_pod_draws(command, list_work->pods.draws);
                    if (result) list_work->time.pod_drawn = command->count;
                } else result = execute_pod_hierarchy(command);
            } else
#endif
            if (command->operation == RENDER_SCENE_SPAN) {
                const RenderCommand *early = NULL;
                unsigned at = i + 1;
                if (scene_depth_prefix && at < batch->count) {
                    if (batch->commands[at].operation == RENDER_TARGET_END) ++at;
                    if (at < batch->count) {
                        const RenderCommand *candidate = &batch->commands[at];
                        if (candidate->operation == RENDER_DEPTH_PREFETCH && candidate->depth_frame->packed
                            && candidate->depth_frame->frame == command->world_scene
                            && candidate->depth_frame->source == candidate->target) early = candidate;
                    }
                }
                bool moved = false;
                result = execute_scene_span(command, early, &active_target, &moved);
                if (moved) scene_depth_command = at;
            } else {
                result = execute(command);
                note_target(command, result, &active_target);
            }
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
            if (command->operation == RENDER_FACE_LIST) {
                ++packed_lists;
                packed_faces += command->first_element;
                packed_vertices += command->vertex_count;
                face_pack_us += command_pack_us;
            }
#endif
            if (timing) {
                const uint64_t command_end = sceKernelGetSystemTimeWide();
                if (geometry) {
                    const uint64_t overlap = geometry_tick_overlap(frames, command_begin, command_end);
                    geometry_us += command_end - command_begin;
                    geometry_overlap_us += overlap;
                    if (is_pod) pod_overlap_us += overlap;
                    else if (is_hud) hud_overlap_us += overlap;
                    else world_overlap_us += overlap;
                } else if (depth) depth_us += command_end - command_begin;
                else present_us += command_end - command_begin;
            }
            if (is_pod && result) {
                pod_end = sceKernelGetSystemTimeWide();
                pod_draws += command->count;
                if (command->operation == RENDER_POD_HIERARCHY) {
                    const RenderPodHierarchy source = pod_hierarchy_input(command);
                    for (unsigned j = 0; j < source.mesh_count; ++j) pod_triangles += source.meshes[j].mesh.count / 3;
                } else {
                    const RenderPodDraw *draws = command->pixels;
                    for (unsigned j = 0; j < command->count; ++j) pod_triangles += draws[j].mesh.count / 3;
                }
            }
            if (result && geometry) frame_draws += is_world || is_pod ? command->count : 1;
            if (is_hud) {
                hud_end = sceKernelGetSystemTimeWide();
                ++hud_draws;
            }
            if ((command->operation == RENDER_DRAW || command->operation == RENDER_FACE_LIST)
                && !is_hud && command->state.depth_test) ++old_world_draws;
            if (is_world) {
                world_end = sceKernelGetSystemTimeWide();
                if (!world_packets++) world_begin = began_world;
                world_work += world_end - began_world;
                world_cpu += measured_cpu(render_clock, cpu_world, world_end - began_world);
                world_scene = command->world_scene;
                world_tick = command->world_tick;
                world_meshes += command->count;
                const VitaWorldDraw *draws = command->pixels;
                unsigned elements = 0;
                const RenderPodDraw *ordered = command->pixels;
                for (unsigned j = 0; j < command->count; ++j) {
                    if (!ordered_world) world_hash = (world_hash ^ draws[j].group) * UINT32_C(16777619);
                    elements += ordered_world ? ordered[j].mesh.count : draws[j].mesh.count;
                }
                if (result) {
                    world_elements += elements;
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
                    race_drive_course_probe_world(command->world_scene, command->count, elements / 3);
#endif
                }
            }
            if (batch->optional_result && i + 1 == batch->count) *batch->optional_result = result;
            else if (!result) {
                // 09.28: name the first command that stops the render thread (every later present fails).
                if (!worker_failed)
                    fprintf(report, "render_failed operation=%d caller=%08" PRIxPTR " count=%u vertices=%u texture=%u\n",
                        (int)command->operation, command->caller, (unsigned)command->count,
                        (unsigned)command->vertex_count, (unsigned)command->texture);
                worker_failed = true;
            }
            if (command->operation == RENDER_PRESENT && command->depth_frame) {
                presented = sceKernelGetSystemTimeWide();
                if (result) read_depth_probe(command);
                else atomic_store_explicit(&command->depth_frame->status, -1, memory_order_release);
            }
        }
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
        if (list_valid) {
            if (depth_moved) {
                list_work->time.moved_depth_draws = batch->depth_command - 1 - batch->depth_prefix;
                list_work->time.moved_depth_us = depth_moved_at;
            }
            note_list_work();
        }
#endif
        const uint64_t ended = sceKernelGetSystemTimeWide();
        batch->completed = ended;
        const uint64_t duration = ended - began;
        const uint64_t cpu_us = measured_cpu(render_clock, start_cpu, duration);
        worker_us += duration;
        if (!frame_batches++) first_batch = began;
        frame_work += duration;
        frame_cpu += cpu_us;
        frame_commands += batch->count;
        frame_bytes += batch->used;
        frame_copy_us += batch->copy_us;
        frame_uploads += batch->uploads;
        frame_upload_bytes += batch->upload_bytes;
        frame_releases += batch->releases;
        if (batch->draw_prefix || batch->opaque_prefix) {
            if (!prefix_began) prefix_began = began;
            prefix_ended = ended;
        }
        if (batch->opaque_prefix) {
            ++opaque_batches;
            opaque_commands += batch->count;
            opaque_us += duration;
        }
        if (batch->present) {
            if (frames < GPU_TIMING_DISPLAY_CAPACITY)
                atomic_store_explicit(&frame_swaps[frames], gpu_timing_input_frame(), memory_order_release);
            if (frames < frame_capacity) {
                samples[frames] = (RenderSample){
                    .submitted = batch->submitted, .released = batch->released, .began = began,
                    .release_cause = release_cause,
                    .presented = presented ? presented : ended, .ended = ended, .cpu_us = cpu_us,
                    .prefix_began = prefix_began, .prefix_ended = prefix_ended,
                    .first_batch = first_batch, .work_us = frame_work, .work_cpu_us = frame_cpu,
                    .commands = frame_commands, .bytes = frame_bytes, .uploads = frame_uploads, .releases = frame_releases,
                    .batches = frame_batches, .opaque_us = opaque_us, .upload_bytes = frame_upload_bytes,
                    .draws = frame_draws, .raster_updates = vita_graphics_render_raster_updates(), .pod_triangles = pod_triangles,
                    .opaque_batches = opaque_batches, .opaque_commands = opaque_commands,
                    .world_begin = world_begin, .world_end = world_end,
                    .world_cpu_us = world_cpu, .world_us = world_work, .world_packets = world_packets,
                    .world_meshes = world_meshes, .world_elements = world_elements,
                    .world_scene = world_scene, .world_tick = world_tick,
                    .world_hash = world_hash,
                    .pod_begin = pod_begin, .pod_end = pod_end, .pod_draws = pod_draws,
                    .hud_begin = hud_begin, .hud_end = hud_end, .hud_draws = hud_draws,
                    .old_world_draws = old_world_draws,
                    .geometry_us = geometry_us, .geometry_overlap_us = geometry_overlap_us,
                    .copy_us = frame_copy_us, .present_us = present_us, .depth_us = depth_us,
                    .face_pack_us = face_pack_us, .packed_lists = packed_lists, .packed_faces = packed_faces,
                    .packed_vertices = packed_vertices,
                    .world_overlap_us = world_overlap_us, .pod_overlap_us = pod_overlap_us,
                    .hud_overlap_us = hud_overlap_us,
                };
            }
            if (frames >= frame_capacity) (void)vita_graphics_render_raster_updates();
            frame_upload_bytes = frame_draws = pod_triangles = 0;
            prefix_began = prefix_ended = opaque_us = 0;
            opaque_batches = opaque_commands = 0;
            frame_batches = frame_commands = frame_bytes = frame_uploads = frame_releases = 0;
            frame_work = frame_cpu = 0;
            world_begin = world_end = world_work = world_cpu = 0;
            world_packets = world_meshes = world_elements = world_scene = world_tick = 0;
            world_hash = UINT32_C(2166136261);
            pod_begin = pod_end = hud_begin = hud_end = 0;
            pod_draws = hud_draws = old_world_draws = 0;
            geometry_us = geometry_overlap_us = frame_copy_us = present_us = depth_us = face_pack_us = 0;
            packed_lists = packed_faces = packed_vertices = 0;
            world_overlap_us = pod_overlap_us = hud_overlap_us = 0;
            ++frames;
        }
        atomic_store_explicit(&batch->finished, true, memory_order_release);
        sceKernelSignalSema(complete, 1);
    }
    return 0;
}

static uint32_t pin_game_thread(FILE *log, SceUID thread, const char *label)
{
    const int affinity_status = sceKernelChangeThreadCpuAffinityMask(thread, 0x20000);
    SceKernelThreadInfo info = {.size = sizeof(info)};
    const int status = sceKernelGetThreadInfo(thread, &info);
    fprintf(log, "%s thread=%d status=%d core=%d affinity=0x%08" PRIx32 " change=%d\n", label,
        thread, status, status < 0 ? -1 : info.currentCpuId, (uint32_t)info.currentCpuAffinityMask, affinity_status);
    return (uint32_t)info.currentCpuAffinityMask;
}

static void free_frame_trace(void)
{
    if (trace_block >= 0) {
        sceKernelFreeMemBlock(trace_block);
        trace_block = -1;
    } else {
        free(ticks);
        free(samples);
    }
    samples = NULL;
    ticks = NULL;
    free(producer_samples);
    producer_samples = NULL;
}

bool render_thread_configure(FILE *log)
{
    static const char marker[] = "ux0:/data/SW_RACER/render-thread.txt";
    const bool game_affinity_trial = sceIoRemove("ux0:/data/SW_RACER/game-cpu1.txt") >= 0;
    FILE *file = fopen(marker, "rb");
    const bool play_profile = !file && (!gog_headless_benchmark || gog_benchmark_play_defaults);
    if (!file && !play_profile) {
        if (game_affinity_trial) pin_game_thread(log, sceKernelGetThreadId(), "game_affinity_trial");
        return true;
    }
    if (file) {
        char option[8];
        const bool valid = fgets(option, sizeof(option), file) && !strcmp(option, "on\n") && fgetc(file) == EOF;
        fclose(file);
        if (sceIoRemove(marker) < 0 || !valid) return false;
    }
    fprintf(log, "render_profile=%s\n", play_profile ? "vita_default" : "explicit");
    const bool extended = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/render-long-trace.txt") >= 0;
    frame_capacity = extended ? GPU_TIMING_DISPLAY_CAPACITY : DEFAULT_FRAME_SAMPLES;
    batches = calloc(2, sizeof(*batches));
    if (extended) {
        const size_t sample_bytes = frame_capacity * sizeof(*samples);
        const size_t bytes = sample_bytes + frame_capacity * sizeof(*ticks);
        void *base = NULL;
        trace_block = sceKernelAllocMemBlock("RacerLongTrace", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
            (bytes + 4095) & ~(size_t)4095, NULL);
        if (trace_block >= 0 && sceKernelGetMemBlockBase(trace_block, &base) >= 0 && base) {
            memset(base, 0, bytes);
            samples = base;
            ticks = (TickSample *)((unsigned char *)base + sample_bytes);
        }
    } else {
        samples = calloc(frame_capacity, sizeof(*samples));
        ticks = calloc(frame_capacity, sizeof(*ticks));
    }
    if (!batches || !samples || !ticks) {
        free_frame_trace();
        free(batches);
        batches = NULL;
        samples = NULL;
        ticks = NULL;
        if (play_profile) fputs("render_profile_fallback=serial_alloc\n", log);
        return play_profile;
    }
    fprintf(log, "render_frame_capacity=%u bytes=%" PRIu32 " dedicated=%u\n", frame_capacity,
        (uint32_t)(frame_capacity * (sizeof(*samples) + sizeof(*ticks))), trace_block >= 0);
    if (gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/render-producer-trace.txt") >= 0) {
        producer_samples = calloc(PRODUCER_TRACE_FRAMES, sizeof(*producer_samples));
        fprintf(log, "render_producer_trace capacity=%u enabled=%u\n", PRODUCER_TRACE_FRAMES, producer_samples != NULL);
    }
    report = log;
    render_epoch = sceKernelGetSystemTimeWide();
    cpu_measurement = sceIoRemove("ux0:/data/SW_RACER/render-cpu-clocks.txt") >= 0;
    if (cpu_measurement) game_clock = calibrate_clock();
    ready = sceKernelCreateSema("RacerRenderReady", 0, 0, 1, NULL);
    complete = sceKernelCreateSema("RacerRenderDone", 0, 0, 1, NULL);
    worker = sceKernelCreateThread("RacerRender", render_worker, 0x10000108, 0x20000, 0, 0x10000, NULL);
    thread_load_note("RacerRender", worker);
    if (ready < 0 || complete < 0 || worker < 0 || sceKernelStartThread(worker, 0, NULL) < 0) {
        if (worker >= 0) sceKernelDeleteThread(worker);
        if (ready >= 0) sceKernelDeleteSema(ready);
        if (complete >= 0) sceKernelDeleteSema(complete);
        worker = -1;
        free_frame_trace();
        free(batches);
        batches = NULL;
        samples = NULL;
        ticks = NULL;
        if (play_profile) fputs("render_profile_fallback=serial_worker\n", log);
        return play_profile;
    }
    batch_textures = (sceIoRemove("ux0:/data/SW_RACER/render-batch-textures.txt") >= 0 || play_profile);
    if (batch_textures) fputs("render_batch_textures=ordered\n", log);
    early_draws = sceIoRemove("ux0:/data/SW_RACER/render-kick.txt") >= 0;
    if (early_draws) fputs("render_kick=draw_prefix\n", log);
    pipeline_meshes = (sceIoRemove("ux0:/data/SW_RACER/render-pipeline.txt") >= 0 || play_profile);
    if (pipeline_meshes) fputs("render_pipeline=ordered_meshes\n", log);
    opaque_handoff = sceIoRemove("ux0:/data/SW_RACER/render-opaque-handoff.txt") >= 0 && pipeline_meshes;
    if (opaque_handoff) fputs("render_opaque_handoff=ordered\n", log);
    pack_depth = sceIoRemove("ux0:/data/SW_RACER/render-pack-depth.txt") >= 0 && pipeline_meshes;
    after_present_depth = sceIoRemove("ux0:/data/SW_RACER/render-depth-after-present.txt") >= 0 && pipeline_meshes;
    if (after_present_depth || pack_depth) {
        fprintf(log, "render_depth_scheduling=%s\n", after_present_depth ? "after_present" : "with_present");
    }
    synchronous_frames = sceIoRemove("ux0:/data/SW_RACER/render-serial.txt") >= 0;
    tick_handoff = (sceIoRemove("ux0:/data/SW_RACER/render-tick-handoff.txt") >= 0 || play_profile) && !synchronous_frames;
    live_frame = (sceIoRemove("ux0:/data/SW_RACER/render-live-frame.txt") >= 0 || play_profile) && pipeline_meshes && !synchronous_frames;
    if (live_frame) {
        pack_depth = true;
        after_present_depth = false;
        fprintf(log, "render_live_frame=%s_scene_and_packed_depth\n", tick_handoff ? "tick" : "immediate");
    }
    scene_depth_prefix = live_frame && gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/render-depth-span-prefix.txt") >= 0;
    worker_face_lists = (sceIoRemove("ux0:/data/SW_RACER/render-face-lists.txt") >= 0 || play_profile) && live_frame;
    if (worker_face_lists) fputs("render_face_lists=opaque_scene\n", log);
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    if (gog_isolated_saves) {
        const bool candidate = sceIoRemove("ux0:/data/SW_RACER/render-list-cpu2.txt") >= 0;
        const bool reference = sceIoRemove("ux0:/data/SW_RACER/render-list-cpu2-reference.txt") >= 0;
        list_depth_prefix = sceIoRemove("ux0:/data/SW_RACER/render-list-depth-prefix.txt") >= 0;
        if (candidate || reference) {
            const bool available = candidate != reference && worker_face_lists && !face_pack_neon_enabled() && start_list_worker();
            list_configured = available;
            list_enabled = available && candidate;
            fprintf(log, "render_list_cpu2=ordered_tail ready=%u enabled=%u\n", available, list_enabled);
            if (available && list_depth_prefix) fputs("render_list_depth_prefix=depth_read_before_nonwriting_suffix\n", log);
        }
    }
#endif
    if (gog_isolated_saves) {
        const bool serial = sceIoRemove("ux0:/data/SW_RACER/render-pod-hierarchy-serial.txt") >= 0;
        const bool parallel = sceIoRemove("ux0:/data/SW_RACER/render-pod-hierarchy-cpu2.txt") >= 0;
        if (serial != parallel && live_frame) {
            if (serial) pod_hierarchy_mode = POD_HIERARCHY_SERIAL;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
            else if (list_work || start_list_worker()) pod_hierarchy_mode = POD_HIERARCHY_CPU2;
#endif
        }
        if (serial || parallel) fprintf(log, "render_pod_hierarchy_mode=%s\n",
            pod_hierarchy_mode == POD_HIERARCHY_CPU2 ? "cpu2" : pod_hierarchy_mode == POD_HIERARCHY_SERIAL
                ? "serial_cpu1" : "reference");
    }
    native_pod_prefix = (sceIoRemove("ux0:/data/SW_RACER/render-pod-prefix.txt") >= 0 || play_profile) && live_frame;
    if (native_pod_prefix) fputs("render_pod_prefix=ordered\n", log);
    depth_first = (sceIoRemove("ux0:/data/SW_RACER/render-depth-first.txt") >= 0 || play_profile) && live_frame && tick_handoff;
    if (depth_first) fputs("render_depth_first=release_only_required_depth_frames_at_flip\n", log);
    if ((sceIoRemove("ux0:/data/SW_RACER/render-present-deadline.txt") >= 0 || play_profile) && live_frame && tick_handoff) {
        deadline_gate = sceKernelCreateEventFlag("RacerPresentDeadline", 0, 0, NULL);
        fprintf(log, "render_present_deadline us=%u enabled=%u\n", PRESENT_WAIT_US, deadline_gate >= 0);
    }
    fprintf(log, "render_frame_scheduling=%s\n", synchronous_frames ? "serial" : tick_handoff ? "tick_handoff" : "immediate");
    producer = sceKernelGetThreadId();
    producer_affinity = pin_game_thread(log, producer, "render_producer");
    thread_load_note("Spielthread", producer);
    fprintf(report, "render_thread=enabled slots=2 max_in_flight=1 bytes=%" PRIu32 "\n", (uint32_t)(2 * sizeof(*batches)));
    return true;
}

bool render_thread_producer(void)
{
    const int delegated = atomic_load_explicit(&serial_producer, memory_order_acquire);
    const int owner = delegated >= 0 ? delegated : producer;
    if (owner < 0) return false;
    const SceUID current = sceKernelGetThreadId();
    // In the detached tail, CPU1 owns the regular queue and Flip. CPU2
    // may only fill its reserved command span for this image.
    return current == owner || (current == producer && race_tick_scene_tail_running());
}

void render_thread_serial_producer(int thread)
{
    atomic_store_explicit(&serial_producer, thread, memory_order_release);
}

bool render_thread_face_lists(void)
{
    return worker_face_lists && driving;
}

bool render_thread_list_worker_available(void)
{
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    return list_configured;
#else
    return false;
#endif
}

bool render_thread_list_worker_enabled(void)
{
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    return list_enabled;
#else
    return false;
#endif
}

void render_thread_list_worker_enable(bool enabled)
{
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    list_enabled = enabled && list_work != NULL;
#else
    (void)enabled;
#endif
}

static bool wait_for_batch(WaitReason reason, unsigned frame)
{
    if (!in_flight) return true;
    notify_present_release(RELEASE_ORDER);
    const uint64_t began = sceKernelGetSystemTimeWide();
    const RenderBatch *batch = atomic_load_explicit(&submitted, memory_order_relaxed);
    int result = sceKernelWaitSema(complete, 1, NULL);
    if (result >= 0 && !atomic_load_explicit(&batch->finished, memory_order_acquire)) result = -1;
    const uint64_t overlap_end = began < batch->completed ? began : batch->completed;
    if (result >= 0 && batch->present && overlap_end > batch->started) overlapped_us += overlap_end - batch->started;
    const uint64_t elapsed = sceKernelGetSystemTimeWide() - began;
    wait_us += elapsed;
    ProducerSample *trace = producer_sample(frame);
    if (trace) trace->waits[producer_phase(frame)] += elapsed;
    ++wait_reasons[driving][reason].count;
    wait_reasons[driving][reason].elapsed += elapsed;
    if (recorded_frames && recorded_frames <= frame_capacity) ticks[recorded_frames - 1].waits += elapsed;
    in_flight = false;
    if (result >= 0 && !owner_reported) {
        owner_reported = true;
        fprintf(report, "render_owner thread=%d status=%d core=%d affinity=0x%08" PRIx32 "\n", worker,
            owner_status, owner_status < 0 ? -1 : owner_info.currentCpuId, (uint32_t)owner_info.currentCpuAffinityMask);
    }
    if (result < 0 || worker_failed) failed = true;
    return !failed;
}

static bool submit_batch(bool sync, bool present)
{
    RenderBatch *batch = &batches[recording];
    const unsigned frame = recorded_frames - (present ? 1 : 0);
    const bool prior_ok = wait_for_batch(WAIT_PREVIOUS, frame);
    if (!batch->count) return prior_ok;
    batch->released = sceKernelGetSystemTimeWide();
    if (batch->await_tick) {
        if (sceKernelClearEventFlag(deadline_gate, 0) < 0) {
            failed = true;
            return false;
        }
        deadline_pending = true;
    } else {
        batch->submitted = present && deferred_present ? deferred_present : batch->released;
    }
    batch->present = present;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    batch->list_faces = list_enabled;
    find_list_depth_prefix(batch);
    batch->list_work = submit_list_work(batch, frame);
#endif
    atomic_store_explicit(&batch->finished, false, memory_order_relaxed);
    ProducerSample *trace = producer_sample(frame);
    if (trace) {
        const uint64_t publish = sceKernelGetSystemTimeWide();
        if (!trace->first_publish) trace->first_publish = publish;
        if (present) trace->final_publish = publish;
        else ++trace->prefixes;
    }
    atomic_store_explicit(&submitted, batch, memory_order_release);
    if (sceKernelSignalSema(ready, 1) < 0) {
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
        if (batch->list_work) (void)join_list_work();
#endif
        failed = true;
        return false;
    }
    in_flight = true;
    recording ^= 1;
    batches[recording].count = 0;
    batches[recording].used = 0;
    batches[recording].uploads = 0;
    batches[recording].upload_bytes = 0;
    batches[recording].releases = 0;
    batches[recording].copy_us = 0;
    batches[recording].optional_result = NULL;
    batches[recording].draw_prefix = false;
    batches[recording].opaque_prefix = false;
    batches[recording].await_tick = false;
    if (sync) return wait_for_batch(present ? WAIT_PRESENT : WAIT_OPERATION, frame);
    return prior_ok;
}

static bool release_present(bool at_tick)
{
    if (!deferred_present) return !failed;
    const bool okay = submit_batch(false, true);
    deferred_present = 0;
    if (at_tick) ++tick_handoffs;
    else ++order_handoffs;
    return okay;
}

static void note_command_copy(RenderBatch *batch, uint64_t began)
{
    if (!began) return;  // stat_clock: only with the marker timer-stats
    const uint64_t elapsed = sceKernelGetSystemTimeWide() - began;
    batch->copy_us += elapsed;
    if (batch == scene_spans[0].batch || batch == scene_spans[1].batch) return;
    copy_us += elapsed;
    ProducerSample *trace = producer_sample(recorded_frames);
    if (trace) trace->copies[producer_phase(recorded_frames)] += elapsed;
}

static void copy_command(RenderBatch *batch, RenderCommand *c, size_t bytes)
{
    const uint64_t began = stat_clock();
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    if (c->operation == RENDER_FACE_LIST) {
        const RenderFaceList *list = c->pixels;
        unsigned char *cursor = batch->data + batch->used;
        c->pixels = cursor;
        for (unsigned i = 0; i < list->face_count; ++i) {
            const FacePack *face = &list->faces[i];
            RenderFaceHeader header = {.count = face->count, .flags = face->flags, .lighting = face->lighting,
                .near_plane = face->near_plane};
            memcpy(header.color_bias, face->color_bias, sizeof(header.color_bias));
            memcpy(header.uv_bias, face->uv_bias, sizeof(header.uv_bias));
            memcpy(cursor, &header, sizeof(header));
            cursor += sizeof(header);
            memcpy(cursor, face->xyz, face->count * sizeof(*face->xyz));
            cursor += face->count * sizeof(*face->xyz);
            memcpy(cursor, face->uv, face->count * sizeof(*face->uv));
            cursor += face->count * sizeof(*face->uv);
            memcpy(cursor, face->rgba, face->count * sizeof(*face->rgba));
            cursor += face->count * sizeof(*face->rgba);
        }
        batch->used += bytes;
        note_command_copy(batch, began);
        return;
    }
#endif
    if (c->operation == RENDER_POD_HIERARCHY) {
        const RenderPodHierarchy *input = c->pixels;
        unsigned char *space = batch->data + batch->used;
        const size_t pose_bytes = input->pose_count * sizeof(*input->poses);
        memcpy(space, input->poses, pose_bytes);
        memcpy(space + pose_bytes, input->meshes, input->mesh_count * sizeof(*input->meshes));
        c->pixels = space;
        batch->used += (bytes + 3) & ~(size_t)3;
        note_command_copy(batch, began);
        return;
    }
    if (c->operation == RENDER_TEXTURE_UPLOAD || c->operation == RENDER_MESH_COLOR
        || c->operation == RENDER_WORLD_BATCH || c->operation == RENDER_POD_BATCH) {
        void *space = batch->data + batch->used;
        memcpy(space, c->pixels, bytes);
        c->pixels = space;
        batch->used += (bytes + 3) & ~(size_t)3;
        if (c->operation == RENDER_TEXTURE_UPLOAD) texture_copy_bytes += bytes;
        else if (c->operation == RENDER_MESH_COLOR) mesh_color_bytes += bytes;
        note_command_copy(batch, began);
        return;
    }
    const unsigned vertices = c->vertex_count * sizeof(*c->vertices);
    const unsigned indices = c->indices ? c->count * sizeof(*c->indices) : 0;
    void *space = batch->data + batch->used;
    memcpy(space, c->vertices, vertices);
    c->vertices = space;
    if (indices) {
        space = batch->data + batch->used + vertices;
        memcpy(space, c->indices, indices);
        c->indices = space;
    }
    batch->used += (vertices + indices + 3) & ~3u;
    note_command_copy(batch, began);
}

static void record_barrier(RenderCommand command, uint64_t elapsed)
{
    ++barriers;
    ++sync_operations[command.operation];
    sync_time[command.operation] += elapsed;
    unsigned site = 0;
    while (site < sync_site_count && (sync_sites[site].operation != command.operation
            || sync_sites[site].caller != command.caller)) ++site;
    if (site == BARRIER_SITES) return;
    if (site == sync_site_count) {
        ++sync_site_count;
        sync_sites[site].operation = command.operation;
        sync_sites[site].caller = command.caller;
    }
    ++sync_sites[site].count;
    sync_sites[site].elapsed += elapsed;
}

static bool scene_span_new(unsigned frame, unsigned generation)
{
    if (!frame || !generation || failed || !render_thread_producer()) return false;
    SceneSpan *span = scene_span.current;
    if (atomic_load_explicit(&span->state, memory_order_acquire) != SCENE_SPAN_IDLE) {
        span = &scene_spans[span == scene_spans];
        if (atomic_load_explicit(&span->state, memory_order_acquire) != SCENE_SPAN_IDLE) {
            ++scene_span.busy;
            return false;
        }
    }
    if (!span->batch) span->batch = calloc(1, sizeof(*span->batch));
    if (!span->batch) {
        ++scene_span.busy;
        return false;
    }
    span->batch->count = span->batch->used = span->kept = 0;
    span->batch->copy_us = 0;
    atomic_store_explicit(&span->published, 0, memory_order_relaxed);
    span->frame = frame;
    span->generation = generation;
    span->producer = -1;
    scene_span.current = span;
    return true;
}

bool render_thread_scene_span_reserve(unsigned frame, unsigned generation)
{
    if (!scene_span_new(frame, generation)) return false;
    SceneSpan *const span = scene_span.current;
    if (scene_span.ready < 0) scene_span.ready = sceKernelCreateSema("RacerSceneSpan", 0, 0, 2, NULL);
    if (scene_span.ready < 0) return false;
    span->prequeued = true;
    atomic_store_explicit(&span->state, SCENE_SPAN_RESERVED, memory_order_release);
    if (!render_thread_run((RenderCommand){.operation = RENDER_SCENE_SPAN, .world_scene = frame,
            .world_tick = generation, .first_element = (unsigned)(span - scene_spans)})) {
        atomic_store_explicit(&span->state, SCENE_SPAN_IDLE, memory_order_release);
        return false;
    }
    ++scene_span.reserved;
    return true;
}

bool render_thread_scene_span_begin(unsigned frame, unsigned generation)
{
    SceneSpan *span = scene_span.current;
    if (atomic_load_explicit(&span->state, memory_order_acquire) == SCENE_SPAN_RESERVED) {
        if (span->frame != frame || span->generation != generation) return false;
    } else {
        if (!scene_span_new(frame, generation)) return false;
        span = scene_span.current;
        span->prequeued = false;
    }
    span->producer = sceKernelGetThreadId();
    atomic_store_explicit(&span->state, SCENE_SPAN_RECORDING, memory_order_release);
    return true;
}

// Drops the drawing of a picture and leaves the buffers and textures made for it. Their data stays where it is.
static void drop_span_drawing(RenderBatch *batch)
{
    unsigned kept = 0;
    for (unsigned i = 0; i < batch->count; ++i)
        if (scene_span_resource(&batch->commands[i])) batch->commands[kept++] = batch->commands[i];
    batch->count = kept;
    if (!kept) batch->used = 0;
}

bool render_thread_scene_span_end(bool publish)
{
    SceneSpan *const span = scene_span.current;
    const unsigned state = atomic_load_explicit(&span->state, memory_order_acquire);
    if (state != SCENE_SPAN_RECORDING && state != SCENE_SPAN_RESERVED) return true;
    RenderBatch *const batch = span->batch;
    // A reserved span may already be playing: count 0 tells the render thread, kept is where its resources end. The other one goes out
    // with this call (09.92, the pictures right after "Restart Race"; until then their new meshes were refused).
    if (!publish && !span->prequeued) drop_span_drawing(batch);
    span->kept = batch->count;
    if (!publish && span->prequeued) batch->count = batch->used = 0;
    if (!span->prequeued && !batch->count) {
        atomic_store_explicit(&span->state, SCENE_SPAN_IDLE, memory_order_release);
        return true;
    }
    const unsigned commands = batch->count, bytes = batch->used;
    atomic_store_explicit(&span->state, SCENE_SPAN_QUEUED, memory_order_release);
    const bool queued = span->prequeued ? sceKernelSignalSema(scene_span.ready, 1) >= 0
        : render_thread_run((RenderCommand){.operation = RENDER_SCENE_SPAN, .world_scene = span->frame,
            .world_tick = span->generation, .count = commands, .first_element = (unsigned)(span - scene_spans)});
    if (!queued) {
        atomic_store_explicit(&span->state, SCENE_SPAN_IDLE, memory_order_release);
        return false;
    }
    ++scene_span.submitted;
    scene_span.commands += commands;
    scene_span.bytes += bytes;
    return true;
}

void render_thread_scene_span_hold(bool hold)
{
    scene_span.hold = hold;
}

// Only while the span is held: nothing of it was played yet.
void render_thread_scene_span_rewind(void)
{
    drop_span_drawing(scene_span.current->batch);
}

bool render_thread_records_scene(void)
{
    const SceneSpan *span = scene_span.current;
    return atomic_load_explicit(&span->state, memory_order_acquire) == SCENE_SPAN_RECORDING
        && sceKernelGetThreadId() == span->producer;
}

static uint32_t digest(uint32_t hash, const void *data, size_t bytes)
{
    const unsigned char *at = data;
    for (size_t i = 0; i + 4 <= bytes; i += 4) {
        uint32_t word;
        memcpy(&word, at + i, sizeof(word));
        hash = (hash ^ word) * 16777619u;
    }
    return hash;
}

// One hash per command, the last one covers the copied vertices, indices and draws.
unsigned render_thread_scene_span_digest(uint32_t *hashes, unsigned limit)
{
    const RenderBatch *batch = scene_span.current->batch;
    unsigned count = 0;
    for (; count < batch->count && count + 1 < limit; ++count) {
        const RenderCommand *c = &batch->commands[count];
        uint32_t hash = digest(2166136261u, &c->operation, sizeof(c->operation));
        hash = digest(hash, &c->read_mesh.vertices, sizeof(c->read_mesh.vertices));
        hash = digest(hash, &c->projection, sizeof(c->projection));
        hash = digest(hash, &c->state, sizeof(c->state));
        hash = digest(hash, &c->texture, sizeof(c->texture));
        const unsigned values[] = {c->width, c->height, c->vertex_count, c->count, c->first_element, c->ordered_scene, c->screen_hud};
        hashes[count] = digest(hash, values, sizeof(values));
    }
    hashes[count++] = digest(2166136261u, batch->data, batch->used);
    return count;
}

bool render_thread_sound_prefix(void)
{
    SceneSpan *const span = scene_span.current;
    if (!live_frame || !driving || !render_thread_producer() || !race_tick_scene_tail_running()
        || deferred_present || !span->prequeued || span->frame != recorded_frames + 1
        || atomic_load_explicit(&span->state, memory_order_acquire) != SCENE_SPAN_QUEUED
        || !span->batch->count) return false;
    if (in_flight && !atomic_load_explicit(&atomic_load_explicit(&submitted, memory_order_relaxed)->finished,
            memory_order_acquire)) return false;
    RenderBatch *batch = &batches[recording];
    if (!batch->count) return false;
    const RenderCommand *tail = &batch->commands[batch->count - 1];
    if (tail->operation != RENDER_SCENE_SPAN || tail->world_scene != span->frame
        || tail->world_tick != span->generation) return false;
    // Debug-key drawing, final depth and Flip still belong to the following
    // original command. The first span can use the GPU during slow audio.
    batch->draw_prefix = true;
    return submit_batch(false, false);
}

static bool scene_span_drawing(RenderOperation operation)
{
    switch (operation) {
        case RENDER_TARGET_BEGIN:
        case RENDER_TARGET_END:
        case RENDER_TARGET_CLEAR:
        case RENDER_DRAW:
        case RENDER_FACE_LIST:
        case RENDER_MESH_DRAW:
        case RENDER_WORLD_BATCH:
        case RENDER_POD_BATCH:
        case RENDER_POD_HIERARCHY:
        // The vertex light of the own pod, new in every picture. Refused until 09.87: the pod kept the light of the last serial
        // picture (Mon Gazza, photos of 13 December).
        case RENDER_MESH_COLOR:
            return true;
        default: return false;
    }
}

// Commands CPU2 was refused, by operation and first caller. Each one is work the picture goes without.
static struct {
    unsigned count;
    uintptr_t caller[3];
} span_refused[RENDER_OPERATION_COUNT];

static unsigned span_resources[RENDER_OPERATION_COUNT];

static void note_refused(const RenderCommand *c)
{
    const unsigned n = span_refused[c->operation].count++;
    for (unsigned i = 0; n < 4096 && i < 3; ++i) {
        if (span_refused[c->operation].caller[i] == c->caller) return;
        if (span_refused[c->operation].caller[i]) continue;
        span_refused[c->operation].caller[i] = c->caller;
        return;
    }
}

bool render_thread_run(RenderCommand c)
{
    if (!c.caller) c.caller = (uintptr_t)__builtin_return_address(0);
    SceneSpan *const recorded = scene_span.current;
    const bool span_writer = atomic_load_explicit(&recorded->state, memory_order_acquire) == SCENE_SPAN_RECORDING
        && sceKernelGetThreadId() == recorded->producer;
    if (race_tick_scene_tail_producer() && !span_writer) return false;
    const bool upload = c.operation == RENDER_TEXTURE_UPLOAD && texture_slot(c.texture);
    const bool release = c.operation == RENDER_TEXTURE_CLOSE && texture_slot(c.texture);
    const bool update = (batch_textures || pipeline_meshes) && c.operation == RENDER_MESH_UPDATE;
    const bool retain = c.operation == RENDER_MESH_RETAIN && !c.mesh;
    const bool drop = c.operation == RENDER_MESH_FREE && !c.mesh;
    const bool fast = c.operation == RENDER_DRAW || c.operation == RENDER_TARGET_BEGIN
        || (live_frame && c.operation == RENDER_TARGET_CLEAR) || c.operation == RENDER_FACE_LIST
        || c.operation == RENDER_TARGET_END || c.operation == RENDER_PRESENT || c.operation == RENDER_MESH_DRAW
        || c.operation == RENDER_DEPTH_PREFETCH || c.operation == RENDER_MESH_COLOR
        || c.operation == RENDER_WORLD_BATCH || c.operation == RENDER_POD_BATCH || c.operation == RENDER_POD_HIERARCHY
        || c.operation == RENDER_SCENE_SPAN || upload || release || update || retain || drop;
    size_t bytes = 0;
    if (c.operation == RENDER_DRAW || update || retain) {
        bytes = (size_t)c.vertex_count * sizeof(*c.vertices) + (c.indices ? (size_t)c.count * sizeof(*c.indices) : 0);
    } else if (c.operation == RENDER_MESH_COLOR) {
        bytes = (size_t)c.count * sizeof(uint32_t);
    } else if (c.operation == RENDER_POD_HIERARCHY) {
        if (!c.count || c.count > RENDER_POD_MESHES || !c.vertex_count || c.vertex_count > RENDER_POD_POSES)
            return false;
        bytes = c.count * sizeof(RenderPodSource) + c.vertex_count * sizeof(RenderPodPose);
    } else if (c.operation == RENDER_WORLD_BATCH || c.operation == RENDER_POD_BATCH) {
        bytes = (size_t)c.count * (c.operation == RENDER_WORLD_BATCH ? sizeof(VitaWorldDraw) : sizeof(RenderPodDraw));
        if (!c.pixels || !c.count || bytes > DATA_PER_BATCH) return false;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    } else if (c.operation == RENDER_FACE_LIST) {
        const RenderFaceList *list = c.pixels;
        c.first_element = list->face_count;
        c.tail_list = list->tail;
        c.alpha_list = list->alpha;
        bytes = (size_t)list->face_count * sizeof(RenderFaceHeader) + (size_t)list->vertex_count * 9 * sizeof(float);
        if (!bytes || bytes > DATA_PER_BATCH || list->vertex_count > RENDER_LIST_VERTICES
            || list->index_count > RENDER_LIST_INDICES || c.vertex_count != list->vertex_count || c.count != list->index_count)
            return false;
#endif
    } else if (upload) {
        bytes = (size_t)c.width * c.height * (c.format == VITA_PIXELS_ARGB8888 ? 4 : 2);
    }
    if (__builtin_expect(span_writer, false)) {
        RenderBatch *span = recorded->batch;
        const bool resource = scene_span_resource(&c);
        if ((resource || scene_span_drawing(c.operation)) && span->count < COMMANDS_PER_BATCH
            && ((bytes + 3) & ~(size_t)3) <= DATA_PER_BATCH - span->used) {
            if (bytes) copy_command(span, &c, bytes);
            span->commands[span->count++] = c;
            span_resources[c.operation] += resource;
            if (!scene_span.hold) atomic_store_explicit(&recorded->published, span->count, memory_order_release);
            return true;
        }
        if (resource || scene_span_drawing(c.operation)) ++scene_span.full;
        else ++scene_span.interrupted;
        if (race_tick_scene_tail_producer()) {
            note_refused(&c);
            return false;
        }
        // A stateful or synchronous command follows the already-captured
        // draw span at the exact original ordering point.
        if (!render_thread_scene_span_end(true)) return false;
    }
    notify_present_release(RELEASE_ORDER);
    if (deferred_present && !release_present(false)) return false;
    RenderBatch *batch = &batches[recording];
    if (batch->count == COMMANDS_PER_BATCH || ((bytes + 3) & ~(size_t)3) > DATA_PER_BATCH - batch->used) {
        ++overflows;
        if (!submit_batch(!batch_textures, false)) return false;
        batch = &batches[recording];
    }
    const bool sync = !fast || bytes > DATA_PER_BATCH;
    if (!sync && bytes) copy_command(batch, &c, bytes);
    if (retain) mesh_copy_bytes += bytes;
    mesh_uploads += retain;
    mesh_releases += drop;
    batch->commands[batch->count++] = c;
    batch->uploads += upload;
    if (upload || retain || update || c.operation == RENDER_MESH_COLOR)
        batch->upload_bytes += bytes;
    batch->releases += release;
    ordered_uploads += upload;
    ordered_releases += release;
    bool optional_result = true;
    if (c.operation == RENDER_DEPTH_ENABLE || c.operation == RENDER_DEPTH_SAMPLE
        || (sync && (c.operation == RENDER_MESH_RETAIN || c.operation == RENDER_MESH_UPDATE))) {
        batch->optional_result = &optional_result;
    }
    if (c.operation == RENDER_DEPTH_PREFETCH && c.depth_frame->packed) frame_packed_depth = true;
    if (c.operation == RENDER_PRESENT) {
        ProducerSample *trace = producer_sample(recorded_frames);
        if (trace) trace->queued = sceKernelGetSystemTimeWide();
        ++recorded_frames;
        prefix_issued = false;
        opaque_queued = 0;
        const bool required_depth = depth_first && driving && frame_packed_depth;
        frame_packed_depth = false;
        if (required_depth) ++depth_first_releases;
        // Hold the diagnostic image until the display worker has captured its active buffer.
        if (c.count) return submit_batch(true, true);
        if (tick_handoff && driving && !required_depth) {
            if (deadline_gate >= 0) {
                // Seal the batch now. CPU0 may release it even if CPU1 stalls before the next tick.
                batch->await_tick = true;
                batch->submitted = sceKernelGetSystemTimeWide();
                return submit_batch(false, true);
            }
            // Hold one immutable frame until the next tick starts or the game
            // needs graphics again, whichever comes first.
            deferred_present = sceKernelGetSystemTimeWide();
            return !failed;
        }
        return submit_batch(synchronous_frames, true);
    }
    if (sync) {
        const uint64_t began = sceKernelGetSystemTimeWide();
        const bool okay = submit_batch(true, false);
        record_barrier(c, sceKernelGetSystemTimeWide() - began);
        return okay && optional_result;
    }
    if (pipeline_meshes && c.operation == RENDER_DEPTH_PREFETCH
        && (!pack_depth || (live_frame && !c.depth_frame->packed))) {
        ++depth_kicks;
        return submit_batch(false, false);
    }
    // The complete native opaque world and pod commands can run while
    // the producer builds the remaining lists. Leave the target and depth open.
    if (native_pod_prefix && driving && !prefix_issued
        && (c.operation == RENDER_POD_BATCH || c.operation == RENDER_POD_HIERARCHY) && !c.ordered_scene
        && (!in_flight || atomic_load_explicit(&atomic_load_explicit(&submitted, memory_order_relaxed)->finished,
            memory_order_acquire))) {
        batch->draw_prefix = true;
        prefix_issued = true;
        ++native_pod_submissions;
        return submit_batch(false, false);
    }
    // The producer has more original lists and HUD to build. Hand off the
    // submitted prefix without sealing the target or changing draw order.
    if (opaque_handoff && driving && opaque_queued < 2
        && (c.operation == RENDER_DRAW || c.operation == RENDER_MESH_DRAW)
        && c.state.depth_test && c.state.depth_write && !c.state.blend
        && (batch->used >= DRAW_PREFIX_BYTES || batch->count >= DRAW_PREFIX_COMMANDS)
        && (!in_flight || atomic_load_explicit(&atomic_load_explicit(&submitted, memory_order_relaxed)->finished,
            memory_order_acquire))) {
        batch->opaque_prefix = true;
        ++opaque_queued;
        return submit_batch(synchronous_frames, false);
    }
    if (early_draws && !prefix_issued && (c.operation == RENDER_DRAW || c.operation == RENDER_MESH_DRAW)
        && (batch->used >= DRAW_PREFIX_BYTES || batch->count >= DRAW_PREFIX_COMMANDS)
        && (!in_flight || atomic_load_explicit(&atomic_load_explicit(&submitted, memory_order_relaxed)->finished,
            memory_order_acquire))) {
        batch->draw_prefix = true;
        prefix_issued = true;
        return submit_batch(false, false);
    }
    return !failed;
}

bool render_thread_depth_after_present(void)
{
    return after_present_depth;
}

bool render_thread_depth_publish(const VitaDepthFrame *depth)
{
    if (!live_frame || !render_thread_producer() || atomic_load_explicit(&depth->status, memory_order_acquire))
        return true;
    // Normally Flip publishes the whole frame. A depth consumer can occur
    // earlier and has to publish the ordered prefix that owns its snapshot.
    const RenderBatch *batch = &batches[recording];
    for (unsigned i = 0; i < batch->count; ++i) {
        const RenderCommand *command = &batch->commands[i];
        if (command->operation == RENDER_DEPTH_PREFETCH && command->depth_frame == depth) {
            ++depth_kicks;
            return deferred_present ? release_present(false) : submit_batch(false, false);
        }
    }
    return true;
}

bool render_thread_depth_pending(void)
{
    if (!pipeline_meshes) return false;
    if (deferred_present && !release_present(false)) return false;
    if (!in_flight) {
        // A probe can require the current target before the next Present.
        if (!pack_depth || !batches[recording].count || !submit_batch(false, false)) return false;
    }
    ++depth_joined;
    return wait_for_batch(WAIT_DEPTH, recorded_frames);
}

bool render_thread_retain_mesh(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count,
    const uint16_t *indices, unsigned elements, bool colors, uintptr_t caller)
{
    RenderCommand command = {.operation = RENDER_MESH_RETAIN, .mesh = mesh, .vertices = vertices,
        .indices = indices, .vertex_count = count, .count = elements, .mesh_colors = colors, .caller = caller};
    const size_t bytes = (size_t)count * sizeof(*vertices) + (size_t)elements * sizeof(*indices);
    if (!pipeline_meshes || !count || !elements || !vertices || !indices || bytes > DATA_PER_BATCH - 3) {
        return render_thread_run(command);
    }
    for (unsigned attempt = 0; attempt < MESH_SLOTS; ++attempt) {
        const unsigned index = (mesh_slot_next + attempt) % MESH_SLOTS;
        if (allocated_meshes[index]) continue;
        command.mesh = NULL;
        command.read_mesh = (VitaRetainedMesh){.vertices = MESH_HANDLE | index, .count = elements, .vertex_count = count};
        if (!render_thread_run(command)) return false;
        *mesh = command.read_mesh;
        allocated_meshes[index] = true;
        mesh_slot_next = (index + 1) % MESH_SLOTS;
        return true;
    }
    return render_thread_run(command);
}

void render_thread_release_mesh(VitaRetainedMesh *mesh, uintptr_t caller)
{
    if (!pipeline_meshes) {
        render_thread_run((RenderCommand){.operation = RENDER_MESH_FREE, .mesh = mesh, .caller = caller});
        return;
    }
    if (!mesh->vertices && !mesh->indices && !mesh->colors) return;
    if (render_thread_run((RenderCommand){.operation = RENDER_MESH_FREE, .read_mesh = *mesh, .caller = caller})) {
        if (mesh_slot(mesh->vertices)) allocated_meshes[mesh->vertices & ~MESH_HANDLE] = false;
        *mesh = (VitaRetainedMesh){0};
    }
}

bool render_thread_upload_texture(uint32_t *texture, VitaPixelFormat format, const void *pixels,
    unsigned width, unsigned height)
{
    if (!batch_textures) {
        return render_thread_run((RenderCommand){.operation = RENDER_TEXTURE_UPLOAD, .texture_out = texture,
            .format = format, .pixels = pixels, .width = width, .height = height});
    }
    if (!width || !height || !pixels) return false;
    if (!*texture) {
        for (unsigned i = 0; i < TEXTURE_SLOTS; ++i) {
            if (!allocated_textures[i]) {
                allocated_textures[i] = true;
                *texture = TEXTURE_HANDLE | i;
                break;
            }
        }
    }
    return *texture && render_thread_run((RenderCommand){.operation = RENDER_TEXTURE_UPLOAD, .texture = *texture,
        .format = format, .pixels = pixels, .width = width, .height = height});
}

void render_thread_close_texture(uint32_t texture)
{
    if (!texture) return;
    if (render_thread_run((RenderCommand){.operation = RENDER_TEXTURE_CLOSE, .texture = texture}) && texture_slot(texture)) {
        allocated_textures[texture & ~TEXTURE_HANDLE] = false;
    }
}

unsigned render_thread_last_frame(void)
{
    return recorded_frames;
}

unsigned render_thread_frame_swap(unsigned frame)
{
    if (!frame || frame > GPU_TIMING_DISPLAY_CAPACITY) return 0;
    return atomic_load_explicit(&frame_swaps[frame - 1], memory_order_acquire);
}

void render_thread_report_jit_frame(FILE *log, unsigned frame, unsigned swap)
{
    if (!frame || frame > frame_capacity || !swap) return;
    const TickSample *scene = &ticks[frame - 1];
    const TickSample *tick = frame > 1 ? &ticks[frame - 2] : NULL;
    const RenderSample *packet = &samples[frame - 1];
    fprintf(log, "jit_frame_pipeline swap=%u render_frame=%u tick_begin=%" PRIu64 " tick_end=%" PRIu64
        " scene_begin=%" PRIu64 " scene_end=%" PRIu64 " scene_us=%" PRIu64 " submitted=%" PRIu64
        " worker_begin=%" PRIu64 " worker_end=%" PRIu64 " next_tick_wait_us=%" PRIu64
        " world_meshes=%u world_triangles=%u world_hash=%08" PRIx32 " pod_draws=%u\n",
        swap, frame, tick ? tick->began : 0, tick ? tick->ended : 0,
        scene->scene_first, scene->scene_last, scene->scene_us, packet->submitted,
        packet->began, packet->ended, scene->waits, packet->world_meshes, packet->world_elements / 3,
        packet->world_hash, packet->pod_draws);
}

void render_thread_note_driving(bool active)
{
    driving = active;
    if (!active) {
        notify_present_release(RELEASE_ORDER);
        if (deferred_present) release_present(false);
    }
}

bool render_thread_trace_scene(void)
{
    return frame_capacity == GPU_TIMING_DISPLAY_CAPACITY && render_thread_producer();
}

void render_thread_scene_work(bool pod, const RenderSceneWork *work)
{
    if (!render_thread_trace_scene() || recorded_frames >= frame_capacity) return;
    TickSample *sample = &ticks[recorded_frames];
    RenderSceneWork *into = pod ? &sample->pod_plan : &sample->world_plan;
    into->groups += work->groups;
    into->faces += work->faces;
    into->meshes += work->meshes;
    into->nodes += work->nodes;
    into->snapshot_bytes += work->snapshot_bytes;
    into->worker_us += work->worker_us;
    into->snapshot_us += work->snapshot_us;
    into->join_us += work->join_us;
    into->overlap_us += work->overlap_us;
}

void render_thread_scene_region(bool enter, unsigned nodes, unsigned meshes)
{
    if (enter) {
        scene_entered = sceKernelGetSystemTimeWide();
    } else if (scene_entered && recorded_frames < frame_capacity) {
        TickSample *scene = &ticks[recorded_frames];
        if (!scene->scene_regions++) scene->scene_first = scene_entered;
        scene->scene_last = sceKernelGetSystemTimeWide();
        scene->scene_us += scene->scene_last - scene_entered;
        scene->legacy_nodes += nodes;
        scene->legacy_meshes += meshes;
        scene_entered = 0;
    }
}

void render_thread_tick_for_frame(bool enter, unsigned picture)
{
    if (producer < 0) return;
    if (enter) {
        if (!tick_number) {
            SceKernelThreadInfo info = {.size = sizeof(info)};
            const int status = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info);
            fprintf(report, "render_tick_owner status=%d core=%d affinity=0x%08" PRIx32 "\n",
                status, status < 0 ? -1 : info.currentCpuId, (uint32_t)info.currentCpuAffinityMask);
        }
        ++tick_number;
        tick_frame = picture;
        if (deferred_present) release_present(true);
    }
    if (!tick_frame || tick_frame > frame_capacity) {
        if (enter) notify_present_release(RELEASE_TICK);
        return;
    }
    TickSample *tick = &ticks[tick_frame - 1];
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (enter) {
        if (!tick->began) {
            tick->began = now;
            tick->number = tick_number;
            atomic_store_explicit(&tick->began_relative, (unsigned)(now - render_epoch), memory_order_release);
            if (game_clock.valid) tick->start_cpu = thread_clock();
        }
        notify_present_release(RELEASE_TICK);
    } else if (tick->began && tick->number == tick_number && !tick->ended) {
        tick->ended = now;
        atomic_store_explicit(&tick->ended_relative, (unsigned)(now - render_epoch), memory_order_release);
        tick->cpu_us = measured_cpu(game_clock, tick->start_cpu, now - tick->began);
    }
}

void render_thread_tick(bool enter)
{
    render_thread_tick_for_frame(enter, enter ? recorded_frames : 0);
}

static void report_producer(FILE *log, unsigned index)
{
    if (!producer_samples || index >= PRODUCER_TRACE_FRAMES) return;
    const ProducerSample *item = &producer_samples[index];
    if (!item->viewport_begin || !item->final_publish) return;
    static const char *const names[] = {"pre", "scene", "post"};
    const RenderSample *sample = &samples[index];
    const unsigned swap = atomic_load_explicit(&frame_swaps[index], memory_order_acquire);
    fprintf(log, "render_producer_frame frame=%u swap=%u viewport_begin=%" PRIu64 " viewport_end=%" PRIu64
        " flip=%" PRIu64 " queued=%" PRIu64 " first_publish=%" PRIu64 " final_publish=%" PRIu64
        " first_worker=%" PRIu64 " final_worker=%" PRIu64 " prefixes=%u\n", index + 1, swap,
        item->viewport_begin, item->viewport_end, item->flip, item->queued, item->first_publish,
        item->final_publish, sample->first_batch, sample->began, item->prefixes);
    if (item->outer_list_at[0] && item->outer_list_at[1] && item->outer_list_at[2]) {
        fprintf(log, "render_outer_lists frame=%u swap=%u tick=%u opaque_enter=%" PRIu64
            " alpha_enter=%" PRIu64 " alpha_return=%" PRIu64 " opaque_faces=%" PRIu32
            " alpha_faces=%" PRIu32 " publish=%" PRIu64 "\n", index + 1, swap,
            ticks[index].number, item->outer_list_at[0], item->outer_list_at[1], item->outer_list_at[2],
            item->outer_list_faces[0], item->outer_list_faces[1], item->final_publish);
    }
    for (unsigned phase = 0; phase < PRODUCER_PHASES; ++phase) {
        fprintf(log, "render_producer_phase frame=%u swap=%u phase=%s bridge_calls=%u bridge_us=%" PRIu64
            " bridge_max_us=%" PRIu64 " bridge_pc=%08" PRIx32 " copy_us=%" PRIu64 " wait_us=%" PRIu64
            " occlusion_us=%" PRIu64 " list_us=%" PRIu64 " sprites_us=%" PRIu64
            " text_us=%" PRIu64 " project_us=%" PRIu64 " sound_us=%" PRIu64
            " outer_list_us=%" PRIu64 " previous_join_us=%" PRIu64 " fill_us=%" PRIu64
            " begin_gpu_us=%" PRIu64 "\n", index + 1, swap, names[phase],
            item->bridge_count[phase], item->bridges[phase], item->max_bridge[phase],
            item->bridge_pc[phase], item->copies[phase], item->waits[phase],
            item->spans[PRODUCER_OCCLUSION][phase], item->spans[PRODUCER_LIST][phase],
            item->spans[PRODUCER_SPRITES][phase], item->spans[PRODUCER_TEXT][phase],
            item->spans[PRODUCER_PROJECT][phase], item->spans[PRODUCER_SOUND][phase],
            item->spans[PRODUCER_OUTER_LIST][phase], item->spans[PRODUCER_SCENE_JOIN][phase],
            item->spans[PRODUCER_FILL][phase], item->spans[PRODUCER_BEGIN_GPU][phase]);
    }
}

bool render_thread_finish_frames(FILE *log)
{
    if (!render_thread_producer()) return true;
    if (deferred_present) release_present(false);
    const bool okay = submit_batch(true, false);
    uint64_t tick_overlap_us = 0;
    unsigned tick_overlap_frames = 0, both_cpu_frames = 0;
    uint64_t both_cpu_us = 0;
    const bool compact = race_report_compact();
    if (cpu_measurement) {
        fprintf(log, "render_cpu_clocks game_valid=%u game_busy_us=%" PRIu32 " game_busy_ticks=%" PRIu64 " game_idle_ticks=%" PRIu64
            " render_valid=%u render_busy_us=%" PRIu32 " render_busy_ticks=%" PRIu64 " render_idle_ticks=%" PRIu64 "\n",
            game_clock.valid, game_clock.busy_us, game_clock.busy_ticks, game_clock.idle_ticks,
            render_clock.valid, render_clock.busy_us, render_clock.busy_ticks, render_clock.idle_ticks);
    }
    unsigned scene_paired = 0, tick_paired = 0;
    for (unsigned i = 0; i < frames && i < frame_capacity; ++i) {
        const RenderSample *s = &samples[i];
        const TickSample *tick = &ticks[i];
        report_producer(log, i);
        if (tick->pod_serial_meshes)
            fprintf(log, "render_pod_hierarchy_serial frame=%u swap=%u meshes=%u cpu1_us=%" PRIu64 "\n",
                i + 1, atomic_load_explicit(&frame_swaps[i], memory_order_acquire),
                tick->pod_serial_meshes, tick->pod_serial_us);
        if (frame_capacity != DEFAULT_FRAME_SAMPLES) {
            const unsigned swap = atomic_load_explicit(&frame_swaps[i], memory_order_acquire);
            const uint64_t previous_tick = i ? ticks[i - 1].ended : 0;
            if (tick->scene_regions) {
                scene_paired += swap != 0;
                fprintf(log, "render_scene_time frame=%u swap=%u scene=%u views=%u tick_done_us=%" PRIu64
                    " scene_begin_us=%" PRIu64 " scene_end_us=%" PRIu64 " cpu1_us=%" PRIu64
                    " submitted_us=%" PRIu64 " cpu0_us=%" PRIu64 " calls=%u copy_bytes=%u uploads=%u"
                    " upload_bytes=%u draws=%u raster_updates=%u pod_triangles=%u legacy_nodes=%u legacy_meshes=%u\n",
                    i + 1, swap, s->world_scene, tick->scene_regions, previous_tick, tick->scene_first,
                    tick->scene_last, tick->scene_us, s->submitted, s->work_us, s->commands, s->bytes, s->uploads,
                    s->upload_bytes, s->draws, s->raster_updates, s->pod_triangles, tick->legacy_nodes, tick->legacy_meshes);
            }
            const RenderSceneWork *world = &tick->world_plan, *pod = &tick->pod_plan;
            if (world->snapshot_bytes || pod->snapshot_bytes) {
                fprintf(log, "render_cpu2_scene frame=%u swap=%u scene=%u track_groups=%u track_faces=%u"
                    " track_meshes=%u track_nodes=%u track_bytes=%u track_snapshot_us=%" PRIu64
                    " track_cpu2_us=%" PRIu64 " track_join_us=%" PRIu64 " track_overlap_us=%" PRIu64
                    " pod_groups=%u pod_faces=%u pod_bytes=%u pod_snapshot_us=%" PRIu64
                    " pod_cpu2_us=%" PRIu64 " pod_join_us=%" PRIu64 " pod_overlap_us=%" PRIu64 "\n",
                    i + 1, swap, s->world_scene, world->groups, world->faces, world->meshes, world->nodes,
                    world->snapshot_bytes, world->snapshot_us, world->worker_us, world->join_us, world->overlap_us,
                    pod->groups, pod->faces, pod->snapshot_bytes, pod->snapshot_us, pod->worker_us,
                    pod->join_us, pod->overlap_us);
            }
            tick_paired += swap && tick->began && tick->ended;
        }
        const uint64_t start = s->began > tick->began ? s->began : tick->began;
        const uint64_t end = s->ended < tick->ended ? s->ended : tick->ended;
        const uint64_t overlap = tick->began && end > start ? end - start : 0;
        tick_overlap_us += overlap;
        tick_overlap_frames += overlap != 0;
        const uint64_t idle = overlap
            ? (s->ended - s->began - s->cpu_us) + (tick->ended - tick->began - tick->cpu_us) : 0;
        const uint64_t both = overlap > idle ? overlap - idle : 0;
        if (compact && s->world_packets)
            fprintf(log, "render_world_done frame=%u scene=%u tick=%u swap=%u meshes=%u triangles=%u work_us=%" PRIu64 "\n",
                i + 1, s->world_scene, s->world_tick, atomic_load_explicit(&frame_swaps[i], memory_order_acquire),
                s->world_meshes, s->world_elements / 3, s->world_us);
        if (!compact && s->world_packets) {
            const uint64_t first = s->world_begin > tick->began ? s->world_begin : tick->began;
            const uint64_t last = s->world_end < tick->ended ? s->world_end : tick->ended;
            const uint64_t work_overlap = s->world_packets == 1 && tick->began && last > first ? last - first : 0;
            fprintf(log, "render_world_batch frame=%u scene=%u tick=%u next_tick=%u meshes=%u"
                " packets=%u triangles=%u bytes=%u group_hash=%08" PRIx32 " work_begin=%" PRIu64 " work_end=%" PRIu64
                " work_us=%" PRIu64 " work_cpu_us=%" PRIu64 " cpu_clock_valid=%u next_tick_begin=%" PRIu64
                " next_tick_end=%" PRIu64 " work_overlap_us=%" PRIu64 " main_wait_us=%" PRIu64 " swap=%u\n",
                i + 1, s->world_scene, s->world_tick, tick->number, s->world_meshes,
                s->world_packets, s->world_elements / 3, s->world_meshes * (unsigned)sizeof(VitaWorldDraw)
                    + s->world_packets * (unsigned)sizeof(VitaWorldProjection),
                s->world_hash, s->world_begin, s->world_end, s->world_us, s->world_cpu_us,
                render_clock.valid, tick->began, tick->ended, work_overlap, tick->waits,
                atomic_load_explicit(&frame_swaps[i], memory_order_acquire));
        }
        if (!compact && (s->pod_draws || s->hud_draws)) {
            const uint64_t pod_first = s->pod_begin > tick->began ? s->pod_begin : tick->began;
            const uint64_t pod_last = s->pod_end < tick->ended ? s->pod_end : tick->ended;
            fprintf(log, "render_scene_parts frame=%u next_tick=%u legacy_world=%u native_world=%u pods=%u hud=%u"
                " pod_begin=%" PRIu64 " pod_end=%" PRIu64 " hud_begin=%" PRIu64 " hud_end=%" PRIu64
                " pod_overlap_us=%" PRIu64 " swap=%u\n",
                i + 1, tick->number, s->old_world_draws, s->world_meshes, s->pod_draws, s->hud_draws,
                s->pod_begin, s->pod_end, s->hud_begin, s->hud_end,
                tick->began && pod_last > pod_first ? pod_last - pod_first : 0,
                atomic_load_explicit(&frame_swaps[i], memory_order_acquire));
        }
        if (live_frame && tick->number && (s->old_world_draws || s->world_meshes || s->pod_draws || s->hud_draws)) {
            fprintf(log, "render_productive frame=%u next_tick=%u swap=%u geometry_us=%" PRIu64
                " geometry_overlap_us=%" PRIu64 " packed_depth_us=%" PRIu64 " present_us=%" PRIu64
                " copy_us=%" PRIu64 " wait_us=%" PRIu64 " withheld_us=%" PRIu64
                " packed_lists=%u packed_faces=%u packed_vertices=%u face_pack_us=%" PRIu64
                " world_overlap_us=%" PRIu64 " pod_overlap_us=%" PRIu64 " hud_overlap_us=%" PRIu64 "\n",
                i + 1, tick->number, atomic_load_explicit(&frame_swaps[i], memory_order_acquire),
                s->geometry_us, s->geometry_overlap_us, s->depth_us, s->present_us,
                s->copy_us, tick->waits, s->released - s->submitted,
                s->packed_lists, s->packed_faces, s->packed_vertices, s->face_pack_us,
                s->world_overlap_us, s->pod_overlap_us, s->hud_overlap_us);
        }
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
        if (list_work) report_list_work(log, i + 1,
            atomic_load_explicit(&frame_swaps[i], memory_order_acquire), tick);
#endif
        both_cpu_us += both;
        both_cpu_frames += both != 0;
        if (compact) {
            fprintf(log, "render_frame=%u submitted_us=%" PRIu64 " released_us=%" PRIu64 " began_us=%" PRIu64
                " presented_us=%" PRIu64 " next_tick_start_us=%" PRIu64 " next_tick_end_us=%" PRIu64
                " release_cause=%u swap=%u\n", i + 1, s->submitted, s->released, s->began, s->presented,
                tick->began, tick->ended, s->release_cause,
                atomic_load_explicit(&frame_swaps[i], memory_order_acquire));
            continue;
        }
        fprintf(log, "render_frame=%u submitted_us=%" PRIu64 " began_us=%" PRIu64 " presented_us=%" PRIu64
            " next_tick_start_us=%" PRIu64 " next_tick_end_us=%" PRIu64 " tick_overlap_us=%" PRIu64
            " submission_wait_us=%" PRIu64 " prefix_began_us=%" PRIu64 " prefix_ended_us=%" PRIu64
            " commands=%u copied=%u uploads=%u releases=%u released_us=%" PRIu64 " next_tick=%u packet_bytes=%u"
            " worker_cpu_us=%" PRIu64 " tick_cpu_us=%" PRIu64 " concurrent_cpu_min_us=%" PRIu64
            " batches=%u first_batch_us=%" PRIu64 " worker_total_us=%" PRIu64 " worker_total_cpu_us=%" PRIu64
            " worker_end_us=%" PRIu64 " opaque_batches=%u opaque_commands=%u opaque_us=%" PRIu64
            " release_cause=%u swap=%u\n",
            i + 1, s->submitted, s->began, s->presented, tick->began, tick->ended, overlap, tick->waits,
            s->prefix_began, s->prefix_ended, s->commands, s->bytes, s->uploads, s->releases,
            s->released, tick->number, s->bytes + s->commands * (unsigned)sizeof(RenderCommand),
            s->cpu_us, tick->cpu_us, both, s->batches, s->first_batch, s->work_us, s->work_cpu_us, s->ended,
            s->opaque_batches, s->opaque_commands, s->opaque_us, s->release_cause,
            atomic_load_explicit(&frame_swaps[i], memory_order_acquire));
    }
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    if (list_depth_prefix) fprintf(log, "render_list_depth_prefix_test offers=%u rejected_suffix=%u rejected_target_or_gpu=%u\n",
        depth_prefix_offers, depth_prefix_rejects, depth_prefix_errors);
#endif
    if (frame_capacity != DEFAULT_FRAME_SAMPLES)
        fprintf(log, "render_trace_totals frame_capacity=%u dropped=%u scene_paired=%u tick_paired=%u\n",
            frame_capacity, frames > frame_capacity ? frames - frame_capacity : 0, scene_paired, tick_paired);
    for (unsigned i = 0; i < RENDER_OPERATION_COUNT; ++i) {
        if (sync_operations[i]) fprintf(log, "render_barrier operation=%u count=%u elapsed_us=%" PRIu64 "\n",
            i, sync_operations[i], sync_time[i]);
    }
    for (unsigned i = 0; i < sync_site_count; ++i) {
        fprintf(log, "render_barrier_site operation=%u caller=%08" PRIx32 " count=%u elapsed_us=%" PRIu64 "\n",
            sync_sites[i].operation, (uint32_t)sync_sites[i].caller, sync_sites[i].count, sync_sites[i].elapsed);
    }
    static const char *const wait_names[WAIT_COUNT] = {"prior_batch", "serial_present", "sync_operation", "depth_probe"};
    for (unsigned race = 0; race < 2; ++race) {
        for (unsigned reason = 0; reason < WAIT_COUNT; ++reason) {
            if (wait_reasons[race][reason].count) {
                fprintf(log, "render_wait stage=%s reason=%s count=%u elapsed_us=%" PRIu64 "\n",
                    race ? "race" : "menu", wait_names[reason], wait_reasons[race][reason].count,
                    wait_reasons[race][reason].elapsed);
            }
        }
    }
    if (pipeline_meshes) {
        fprintf(log, "render_mesh_pipeline uploads=%u releases=%u copied=%" PRIu64 " colors=%" PRIu64 " depth_kicks=%u joins=%u\n",
            mesh_uploads, mesh_releases, mesh_copy_bytes, mesh_color_bytes, depth_kicks, depth_joined);
    }
    fprintf(log, "render_tick_overlap frames=%u elapsed_us=%" PRIu64 " tick_handoffs=%u order_handoffs=%u"
        " depth_first=%u\n", tick_overlap_frames, tick_overlap_us, tick_handoffs, order_handoffs, depth_first_releases);
    if (native_pod_prefix) fprintf(log, "render_pod_prefix_submissions=%u\n", native_pod_submissions);
    if (deadline_gate >= 0)
        fprintf(log, "render_present_releases tick=%u order=%u deadline=%u\n",
            deadline_releases[RELEASE_TICK], deadline_releases[RELEASE_ORDER], deadline_releases[RELEASE_LIMIT]);
    fprintf(log, "render_concurrent_cpu_min frames=%u elapsed_us=%" PRIu64 "\n", both_cpu_frames, both_cpu_us);
    if (scene_spans[0].batch)
        fprintf(log, "render_scene_spans stream=%u early=%u cut=%u tail_us=%" PRIu64 " reserved=%u submitted=%u played=%u commands=%u bytes=%u"
            " full=%u interrupted=%u busy=%u held=%u\n",
            scene_span.stream, scene_span.early, scene_span.cut, scene_span.tail_us / (scene_span.submitted ? scene_span.submitted : 1),
            scene_span.reserved, scene_span.submitted, atomic_load_explicit(&scene_span.played, memory_order_acquire),
            scene_span.commands, scene_span.bytes, scene_span.full, scene_span.interrupted, scene_span.busy, scene_span.held);
    if (scene_spans[0].batch)
        fprintf(log, "render_span_resources meshes=%u mesh_updates=%u mesh_colors=%u mesh_releases=%u textures=%u texture_releases=%u\n",
            span_resources[RENDER_MESH_RETAIN], span_resources[RENDER_MESH_UPDATE], span_resources[RENDER_MESH_COLOR],
            span_resources[RENDER_MESH_FREE],
            span_resources[RENDER_TEXTURE_UPLOAD], span_resources[RENDER_TEXTURE_CLOSE]);
    for (unsigned i = 0; i < RENDER_OPERATION_COUNT; ++i)
        if (span_refused[i].count)
            fprintf(log, "render_span_refused operation=%u count=%u callers=%08" PRIxPTR ",%08" PRIxPTR ",%08" PRIxPTR "\n", i,
                span_refused[i].count, span_refused[i].caller[0], span_refused[i].caller[1], span_refused[i].caller[2]);
    if (scene_depth_prefix)
        fprintf(log, "render_scene_depth_prefix offers=%u moved=%u depth_neutral_draws=%u errors=%u\n",
            scene_depth_offers, scene_depth_moved, scene_depth_draws, scene_depth_errors);
    fprintf(log, "render_resource_batches uploads=%" PRIu64 " releases=%" PRIu64 " texture_bytes=%" PRIu64
        " game_affinity=0x%08" PRIx32 "\n", ordered_uploads, ordered_releases, texture_copy_bytes, producer_affinity);
    fprintf(log, "render_thread_frames recorded=%u rendered=%u barriers=%u overflows=%u copy_us=%" PRIu64
        " game_wait_us=%" PRIu64 " worker_busy_us=%" PRIu64 " game_render_overlap_us=%" PRIu64 " failed=%u\n",
        recorded_frames, frames, barriers, overflows, copy_us, wait_us, worker_us, overlapped_us, !okay);
    return okay && frames == recorded_frames;
}

void render_thread_close(void)
{
    if (!render_thread_producer()) return;
    if (deferred_present) release_present(false);
    submit_batch(true, false);
    atomic_store_explicit(&stopping, true, memory_order_release);
    sceKernelSignalSema(ready, 1);
    sceKernelWaitThreadEnd(worker, NULL, NULL);
    sceKernelDeleteThread(worker);
    sceKernelDeleteSema(complete);
    sceKernelDeleteSema(ready);
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    if (list_work) stop_list_worker();
#endif
    if (deadline_gate >= 0) sceKernelDeleteEventFlag(deadline_gate);
    free_frame_trace();
    if (scene_span.ready >= 0) sceKernelDeleteSema(scene_span.ready);
    for (unsigned i = 0; i < 2; ++i) {
        free(scene_spans[i].batch);
        scene_spans[i].batch = NULL;
    }
    free(batches);
    batches = NULL;
    producer = -1;
}
