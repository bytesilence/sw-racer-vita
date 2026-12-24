#ifndef VITA_GOG_STATIC_TRACK_H
#define VITA_GOG_STATIC_TRACK_H

#include "clip_geometry.h"
#include "win32_draw.h"
#include "render_thread.h"

enum { STATIC_TRACK_FACES = 32 };

typedef struct {
    uint32_t cache_xyz;
    unsigned count;
    unsigned source_face;
    float xyz[CLIP_INPUT_LIMIT][3];
    float normal[3];
    bool check_side, reverse_side;
} StaticTrackFace;

void static_track_install(Win32Draw *draw);
void static_track_close(void);
void static_track_reset_meshes(void);
void static_track_set_frame(bool measure, bool use_gpu);
typedef enum { RETAINED_RACE, RETAINED_RACER, RETAINED_PLANET } RetainedModelScene;
void static_track_set_model_frame(bool active, RetainedModelScene scene);
void static_track_set_model_diagnostics(bool active);
void static_track_decode_model(uc_engine *uc, uint32_t mesh, bool before_draw);
bool static_track_model_visible(uc_engine *uc);
unsigned static_track_model_faces(uc_engine *uc);
uint64_t static_track_model_setup_start(void);
void static_track_model_setup_end(uint64_t began);
void static_track_model_transform(bool bypassed, bool reused_lighting);
bool static_track_model_lean_requested(void);
void static_track_model_replay_reference(bool ordered_reference);
void static_track_model_audit(unsigned image);
bool static_track_model_enqueue(unsigned after_faces, uint32_t placement);
void static_track_scene_debug_skip_world(bool skip);
bool static_track_scene_pending(void);
bool static_track_reserve_scene_draws(unsigned count);
void static_track_cancel_scene_draws(unsigned count);
bool static_track_enqueue_reserved_scene_draw(const RenderPodDraw *draw, unsigned after_faces, unsigned scene, unsigned tick);
int static_track_scene_worker_list(Win32Device3 *device, const VitaGraphicsState *state, const RenderFaceList *list);
bool static_track_scene_enqueue(const RenderPodDraw *draws, unsigned count, unsigned after_faces,
    unsigned scene, unsigned tick, bool world);
bool static_track_model_opaque(uc_engine *uc);
bool static_track_install_model_hook(uc_engine *uc);
bool static_track_model_end(Win32Device3 *device);
int static_track_model_list(Win32Device3 *device, const VitaGraphicsState *state,
    const VitaGraphicsVertex *vertices, unsigned count, const uint16_t *indices, unsigned elements);
void static_track_report(FILE *log);
typedef enum {
    TRACK_NO_TRANSFORM, TRACK_SECONDARY, TRACK_CACHE_FULL, TRACK_CACHE_BLOCKED, TRACK_INPUT,
    TRACK_FACE_LIMIT, TRACK_ROTATED, TRACK_MIRROR, TRACK_LIGHT, TRACK_KEY_CHANGED, TRACK_CAPTURE,
    TRACK_CPU_FRAME, TRACK_OPAQUE_ORDER, TRACK_QUEUE_FULL, TRACK_TEXTURE, TRACK_CAMERA,
    TRACK_FACE_SIDE, TRACK_FRUSTUM, TRACK_GPU, TRACK_MODEL_DATA, TRACK_DRAW_MODE, TRACK_DECISION_COUNT,
} StaticTrackDecision;

typedef struct {
    StaticTrackDecision decision;
    unsigned faces, triangles;
} StaticTrackResult;

typedef enum { STATIC_TRACK_LEGACY, STATIC_TRACK_POD, STATIC_TRACK_GROUP, STATIC_TRACK_NATIVE_MODEL } StaticTrackPath;

StaticTrackDecision static_track_group_eligibility(uc_engine *uc, uint32_t mesh, uint32_t model, int32_t secondary);
StaticTrackResult static_track_mesh(uc_engine *uc, uint32_t mesh, uint32_t model,
    int32_t secondary, bool opaque_pending, StaticTrackPath path);
const char *static_track_decision_name(StaticTrackDecision decision);
bool static_track_recording(uint32_t mesh);
void static_track_record(uint32_t mesh, const StaticTrackFace *faces, unsigned count);
void static_track_list_begin(void);
void static_track_end_scene(void);
void static_track_list_face(uint32_t cache_xyz, unsigned first, unsigned count);
void static_track_list_ready(unsigned vertices, unsigned indices);
void static_track_observe(const VitaGraphicsState *state, uint32_t texture_object,
    const VitaGraphicsVertex *vertices, unsigned count, const uint16_t *indices, unsigned elements);
bool static_track_flush(Win32Draw *draw, Win32Device3 *device, unsigned width, unsigned height);

#endif
