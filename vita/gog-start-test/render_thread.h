#ifndef RACER_RENDER_THREAD_H
#define RACER_RENDER_THREAD_H

#include "vita_graphics.h"
#include "face_pack.h"

typedef enum {
    RENDER_OPEN, RENDER_SURFACE, RENDER_TARGET_OPEN, RENDER_TARGET_CLOSE, RENDER_TARGET_BEGIN,
    RENDER_TARGET_END, RENDER_TARGET_CLEAR, RENDER_PRESENT, RENDER_TEXTURE_CLOSE, RENDER_TEXTURE_UPLOAD, RENDER_DRAW,
    RENDER_CAPTURE, RENDER_VSYNC, RENDER_MESH_FREE, RENDER_MESH_RETAIN, RENDER_MESH_UPDATE, RENDER_MESH_DRAW,
    RENDER_DEPTH_ENABLE, RENDER_DEPTH_SAMPLE, RENDER_DEPTH_CLOSE, RENDER_DEPTH_PREFETCH, RENDER_STREAM_CLOSE, RENDER_MESH_COLOR, RENDER_WORLD_GPU_FINISH, RENDER_WORLD_BATCH, RENDER_POD_BATCH,
    RENDER_FACE_LIST, RENDER_POD_HIERARCHY, RENDER_SCENE_SPAN,
    RENDER_SYNC,  // does nothing; the caller waits until the render thread has come this far
    RENDER_TEXTURE_ROOM,  // 11.91: free memory of vitaGL for textures, to texture_out; the caller waits
    RENDER_OPERATION_COUNT,
} RenderOperation;

typedef struct {
    VitaGraphicsState state;
    VitaRetainedMesh mesh;
    VitaMeshProjection projection;
} RenderPodDraw;

// 512 since 10.20: in the camera flight and right after the start all eleven opponents stand close, with their full models.
enum { RENDER_POD_POSES = 384, RENDER_POD_MESHES = 512 };
typedef struct {
    float local[12];
    unsigned parent;
} RenderPodPose;

typedef struct {
    VitaGraphicsState state;
    VitaRetainedMesh mesh;
    unsigned pose;
} RenderPodSource;

typedef struct {
    const RenderPodPose *poses;
    const RenderPodSource *meshes;
    unsigned pose_count, mesh_count;
    VitaMeshProjection camera;
    unsigned scene, generation;
} RenderPodHierarchy;

bool render_thread_pod_hierarchy_enabled(void);
void render_thread_pod_hierarchy_replay(bool enabled);
bool render_thread_pod_hierarchy(const VitaGraphics *graphics, const RenderPodHierarchy *input);

typedef struct {
    const FacePack *faces;
    unsigned face_count, vertex_count, index_count;
    bool screen_hud, tail, alpha;
} RenderFaceList;

typedef struct {
    RenderOperation operation;
    const VitaGraphics *graphics;
    VitaGraphics *mutable_graphics;
    const VitaGraphicsTarget *target;
    VitaGraphicsTarget *mutable_target;
    VitaRetainedMesh *mesh;
    VitaRetainedMesh read_mesh;
    union {
        VitaMeshProjection projection;
        VitaWorldProjection world_projection;
    };
    const VitaDepthPoint *depth_points;
    uint16_t *depth_values;
    VitaDepthFrame *depth_frame;
    VitaGraphicsState state;
    FILE *log;
    const void *pixels;
    const VitaGraphicsVertex *vertices;
    const uint16_t *indices;
    uint32_t *texture_out;
    uint32_t texture;
    VitaPixelFormat format;
    unsigned width, height, vertex_count, count, first_element;
    unsigned world_scene, world_tick;
    bool ordered_scene;
    bool mesh_colors, mesh_positions, depth_linear, screen_hud, tail_list, alpha_list;
    bool side_strips;  // RENDER_PRESENT: the strips beside the 4:3 picture stay black for this picture
    uintptr_t caller;
} RenderCommand;

bool render_thread_configure(FILE *log);
bool render_thread_producer(void);
void render_thread_serial_producer(int thread);
bool render_thread_face_lists(void);
bool render_thread_list_worker_available(void);
bool render_thread_list_worker_enabled(void);
void render_thread_list_worker_enable(bool enabled);
bool render_thread_upload_texture(uint32_t *texture, VitaPixelFormat format, const void *pixels,
    unsigned width, unsigned height);
void render_thread_close_texture(uint32_t texture);
uint32_t render_thread_texture_name(uint32_t texture);
bool render_thread_run(RenderCommand command);
bool render_thread_scene_span_reserve(unsigned frame, unsigned generation);
bool render_thread_scene_span_begin(unsigned frame, unsigned generation);
bool render_thread_records_scene(void);  // the calling thread is CPU2 in the middle of a picture
bool render_thread_scene_span_end(bool publish);
// Marker scene-parallel-check: record without playing along, hash the commands, start the recording again.
void render_thread_scene_span_hold(bool hold);
unsigned render_thread_scene_span_digest(uint32_t *hashes, unsigned limit);
void render_thread_scene_span_rewind(void);
bool render_thread_sound_prefix(void);
bool render_thread_retain_mesh(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count,
    const uint16_t *indices, unsigned elements, bool colors, uintptr_t caller);
void render_thread_release_mesh(VitaRetainedMesh *mesh, uintptr_t caller);
bool render_thread_depth_after_present(void);
bool render_thread_depth_pending(void);
bool render_thread_depth_publish(const VitaDepthFrame *depth);
void render_thread_note_driving(bool driving);
unsigned render_thread_last_frame(void);
unsigned render_thread_frame_swap(unsigned frame);
void render_thread_report_jit_frame(FILE *log, unsigned frame, unsigned swap);
void render_thread_tick(bool enter);
void render_thread_tick_for_frame(bool enter, unsigned picture);
typedef struct {
    unsigned groups, faces, meshes, nodes, snapshot_bytes;
    uint64_t worker_us, snapshot_us, join_us, overlap_us;
} RenderSceneWork;

void render_thread_scene_work(bool pod, const RenderSceneWork *work);
typedef enum {
    PRODUCER_VIEWPORT, PRODUCER_OCCLUSION, PRODUCER_LIST, PRODUCER_SPRITES,
    PRODUCER_TEXT, PRODUCER_PROJECT, PRODUCER_FLIP, PRODUCER_SOUND, PRODUCER_OUTER_LIST,
    PRODUCER_SCENE_JOIN, PRODUCER_FILL, PRODUCER_BEGIN_GPU, PRODUCER_SPANS
} RenderProducerSpan;

bool render_thread_producer_trace_enabled(void);
unsigned render_thread_producer_sample(void);
uint64_t render_thread_producer_span(unsigned sample, RenderProducerSpan span, uint64_t began);
void render_thread_outer_list_event(unsigned sample, unsigned boundary, uint32_t faces);
void render_thread_producer_bridge(unsigned sample, uint32_t pc, uint64_t elapsed);
bool render_thread_trace_scene(void);
void render_thread_scene_region(bool enter, unsigned nodes, unsigned meshes);
bool render_thread_finish_frames(FILE *log);
void render_thread_close(void);

#endif
