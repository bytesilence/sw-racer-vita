#ifndef VITA_GOG_WORLD_RENDERER_H
#define VITA_GOG_WORLD_RENDERER_H

#include "win32_draw.h"

void world_renderer_install(uc_engine *uc, Win32Draw *draw);
void world_renderer_close(void);
void world_renderer_track_unload(void);
void world_renderer_models_loaded(void);
void world_renderer_track_loaded(unsigned load);
void world_renderer_preload_track(unsigned load, uint32_t root);
void world_renderer_tick(bool enter);
void world_renderer_tick_at(bool enter, uint64_t now);
void world_renderer_select_course(unsigned planet, unsigned track, bool minimum_graphics, bool limited_distance);
bool world_renderer_requested(void);
// 09.48 diagnostic (marker scene-diff): the next race scene runs entirely on the original path.
void world_renderer_reference_frame(void);
// Start of a race scene (SCENE_START), before the first world_renderer_requested() of the scene.
void world_renderer_scene_start(void);
bool world_renderer_ordered_list_requested(void);
enum { WORLD_VIEW_RACERS = 20, WORLD_VIEW_POD_ROOTS = 3, WORLD_VIEW_PLAYER_EFFECTS = 8 };
typedef struct {
    uint32_t vehicle, roots[WORLD_VIEW_POD_ROOTS];
    float pose[16];
} WorldViewPod;
typedef struct WorldViewPods {
    WorldViewPod player, opponents[WORLD_VIEW_RACERS];
    uint32_t cockpit, effects[WORLD_VIEW_PLAYER_EFFECTS];
    unsigned opponent_count;
} WorldViewPods;
bool world_renderer_capture_pods(WorldViewPods *pods);
typedef enum {
    WORLD_REPLAY_DEFAULT, WORLD_REPLAY_REFERENCE, WORLD_REPLAY_GPU_FAR_CLIP,
    WORLD_REPLAY_0572, WORLD_REPLAY_CATALOG, WORLD_REPLAY_CATALOG_GXM, WORLD_REPLAY_CATALOG_OCCLUSION,
} WorldTerrainReplay;
enum { WORLD_SCENE_REPLAY_NORMAL = 6, WORLD_SCENE_REPLAY_SUPPRESS_TRACK_DRAW = 7 };
void world_renderer_replay_scene_path(unsigned path);
void world_renderer_replay_legacy_track(bool enabled);
void world_renderer_replay_cpu2(bool enabled);
void world_renderer_replay_cpu2_order(bool early_flush, bool two_sided);
void world_renderer_replay_terrain(WorldTerrainReplay mode);
typedef enum {
    WORLD_POD_EFFECTS_CURRENT, WORLD_POD_EFFECTS_ORIGINAL_PLAYER, WORLD_POD_EFFECTS_0649,
    WORLD_POD_EFFECTS_HIDE_EXHAUST, WORLD_POD_EFFECTS_HIDE_SHADOW, WORLD_POD_EFFECTS_PLAYER_DEPTH,
    WORLD_POD_EFFECTS_ORIGINAL_COCKPIT,
} WorldPodEffectsReplay;
void world_renderer_replay_pod_effects(WorldPodEffectsReplay mode);
void world_renderer_replay_pod_leaf_batch(bool enabled);
bool world_renderer_replay_player_requested(void);
void world_renderer_replay_player(unsigned first, unsigned limit);
typedef enum {
    WORLD_EFFECT, WORLD_TRACK, WORLD_OPPONENT, WORLD_PLAYER, WORLD_CATEGORY_COUNT,
} WorldCategory;
bool world_renderer_placed_requested(void);
bool world_renderer_attribution_requested(void);
bool world_renderer_place(WorldCategory category, uint32_t mesh, uint32_t model);
unsigned world_renderer_place_lit(WorldCategory category, uint32_t mesh, uint32_t model);
void world_renderer_old_mesh(WorldCategory category);
void world_renderer_old_faces(unsigned opaque, unsigned alpha);
void world_renderer_old_draw(void);
void world_renderer_begin(uint32_t viewport, unsigned load, float limit);
void world_renderer_track_clip_ready(uint32_t group);
bool world_renderer_track_root_packets_enabled(void);
bool world_renderer_produce_track_root(uint32_t address);
bool world_renderer_track_root_drained(void);
unsigned world_renderer_stage_subtrees(uint32_t address, unsigned children, unsigned first);
bool world_renderer_prepare_track_records(uint32_t group, unsigned visibility);
bool world_renderer_track_records_pending(void);
bool world_renderer_scene_records(void);
bool world_renderer_attach_track_records(uint32_t group, uint32_t first_record);
bool world_renderer_consume_track_record(uint32_t record);
bool world_renderer_consume_track_siblings(uint32_t parent, uint32_t consumer, uint32_t *record,
    unsigned *index, unsigned *child_count);
bool world_renderer_plume_texture(uint32_t object);  // the exhaust plume of the own pod: drawn without depth writes (win32_draw.c)
bool world_renderer_plume_depth(void);               // marker plume-depth-old: with them
void world_renderer_note_plume(unsigned opacity, bool before_start);
bool world_renderer_coarse_root(uint32_t address);
bool world_renderer_coarse_pod_root(uint32_t address, uint32_t stack);
// Diagnostic: the next scene draws the own pod on the original path (photo pairs).
void world_renderer_original_player_frame(void);
void world_renderer_original_pods(bool original, bool outside_race);  // for the scenes from now on: only the track is native
bool world_renderer_catalog_ready(unsigned load);  // the track meshes of this load have their buffers
void world_renderer_trace_player_frame(void);
bool world_renderer_draw_traced(void);
// The game emptied its full face cache in the middle of the current scene.
bool world_renderer_drew_early(void);
void world_renderer_trace_draw(const VitaGraphicsState *state, const VitaGraphicsVertex *vertices, unsigned count,
    unsigned elements, bool worker);
bool world_renderer_replaces(uint32_t group, unsigned visibility, bool bounds_enabled);
bool world_renderer_replaces_mesh(uint32_t group, uint32_t mesh, unsigned slot, bool clip_far);
unsigned world_renderer_track_draw_candidate(uint32_t mesh, uint32_t placement, int32_t secondary);
unsigned world_renderer_track_draw_submit(unsigned handle);
void world_renderer_end(void);
void world_renderer_hud_pass(void);
bool world_renderer_hud_pending(void);
bool world_renderer_is_hud(void);
bool world_renderer_before_draw(Win32Device3 *device, bool depth_test, bool depth_write, bool blend, uint32_t texture,
    uint32_t vertex_buffer);
void world_renderer_scene_mesh(uint32_t node, uint32_t mesh);
// 08.94 diagnostic (marker legacy-mesh-trace): counts race meshes on the old path per scene node.
void world_renderer_legacy_mesh(uint32_t node, uint32_t model, uint32_t mesh);
// 09.44 diagnostic (marker scene-counters, race_tick.c): why a track mesh reaches the old rdModel3_DrawMesh.
// Static reasons are recorded while the catalog is built, the others by the scene decisions of the frame.
typedef enum {
    WORLD_OLD_RENDERER_OFF,     // native world renderer not requested for this course and profile
    WORLD_OLD_SCENE_INACTIVE,   // scene not started natively (camera, viewport, pending scene)
    WORLD_OLD_NO_CATALOG,       // no catalog scene in this frame
    WORLD_OLD_UNKNOWN_MESH,     // mesh not seen while the catalog was built
    WORLD_OLD_DYNAMIC_GROUP,    // animated or triggered group, node settings 0x0d
    WORLD_OLD_TRANSFORMED,      // group below a transform or special node (catalog walk)
    WORLD_OLD_CAPACITY,         // catalog, cache or buffer capacity
    WORLD_OLD_MESH_MISSING,     // no converted mesh, material or bounds
    WORLD_OLD_MATERIAL_D1,      // material flags 0xd1: normal light, UV offset, mirrored
    WORLD_OLD_ANIMATED,         // animated material (texture or offset animation, material + 4)
    WORLD_OLD_MESH_FLAGS,       // mesh word 0x3c, upper half set
    WORLD_OLD_MATERIAL_FLAGS,   // other material flags or missing render data
    WORLD_OLD_RENDER_MODE,      // render mode other than 0xc8112038 (alpha, light, reflection)
    WORLD_OLD_TEXTURE_WRAP,     // mirrored or clamped texture wrap (0x22000000)
    WORLD_OLD_TEXTURE_CELS,     // texture with more than one cel
    WORLD_OLD_TEXTURE_ALPHA,    // texture not opaque or not uploaded
    WORLD_OLD_DISPLAY_LIST,     // unsupported or empty display list
    WORLD_OLD_VERTEX_ALPHA,     // display list vertex with alpha below 255
    WORLD_OLD_FACE_ALPHA,       // translucent faces (decoded mesh path)
    WORLD_OLD_GROUP_INCOMPLETE, // group not complete or not unique in the catalog
    WORLD_OLD_NOT_PLANNED,      // the CPU2 plan kept the group original without a recorded reason
    WORLD_OLD_PLAN_STATE,       // plan not ready, or visibility or frustum differ from the live scene
    WORLD_OLD_MESH_STATE,       // plan: mesh not raw, translucent or without valid bounds
    WORLD_OLD_FAR_PLANE,        // beyond or crossing the far plane
    WORLD_OLD_NEAR_PLANE,       // crosses the near plane (original clipped depth path)
    WORLD_OLD_NOT_SELECTED,     // outside the sides selected by the plan
    WORLD_OLD_LIVE_STATE,       // bounds off, transform depth, mirror pass, group changed or drawn twice
    WORLD_OLD_CATALOG_OTHER,    // in the catalog, no recorded reason
    WORLD_OLD_REASON_COUNT
} WorldOldReason;
void world_renderer_count_old_reasons(bool enabled);
WorldOldReason world_renderer_old_reason(uint32_t mesh);
bool world_renderer_old_material(uint32_t mesh, uint32_t *mode, uint32_t *flags, uint32_t *wrap, uint32_t *cels);
const char *world_renderer_old_reason_name(unsigned reason);
// Cumulative time of the native pod walks and the pod vertex light (marker scene-counters).
void world_renderer_scene_counter_times(uint64_t *pod_walk_us, unsigned *pod_walks, uint64_t *pod_light_us);
void world_renderer_pod_node_skipped(uint32_t address, uint32_t stack);
bool world_renderer_partial_mesh(uint32_t mesh);
void world_renderer_watch_partial_near(void);
void world_renderer_preview_probe(uint32_t viewport, uint32_t root);
void world_renderer_preview_begin(uint32_t viewport, uint32_t root);
// 10.50 (point 27): menu screens 3, 4, 5, 7, 8 (16, 17) draw their models as resident meshes; marker menu-models-off.
void world_renderer_menu_models_begin(uint32_t viewport, int32_t screen);
// 10.57: true if this hangar screen's models are drawn as resident meshes (marker menu-models-off: never).
bool world_renderer_menu_models_screen(int32_t screen);
bool world_renderer_preview_partial(void);
void world_renderer_preview_flip_next(void);
unsigned world_renderer_partial_near(float position[3], unsigned *meshes, unsigned *skipped);
void world_renderer_scene_done(void);
void world_renderer_abandon(void);
void world_renderer_forget_registries(void);
// 18. Dezember 2026 (Punkt 61): the own pod's relight jobs of this picture, on the helper thread (core3_helper.c).
void world_renderer_pod_light_help(void);
void world_renderer_pod_light_probe(uint32_t frame);
void world_renderer_draw_end(void);
bool world_renderer_flush(Win32Device3 *device);
bool world_renderer_flush_alpha(Win32Device3 *device);
// 09.53: win32_draw.c drains its queued screen-space draws (near-plane depth, among them the pod shadow) through this
// hook once the native opaque content is on the GPU: all of them in the middle of the scene (all), at its end only
// those that come before a still deferred group of the own pod. Each queued draw keeps its face cache position.
void world_renderer_set_native_done(bool (*hook)(Win32Device3 *device, bool all));
void world_renderer_cache_position(uint32_t vertex_buffer, int32_t *index, uint32_t *generation);
// A deferred group of the own pod still comes after this face cache position.
bool world_renderer_pod_after(int32_t index, uint32_t generation);
// Draws the deferred groups of the own pod that come before this face cache position.
bool world_renderer_pods_before(Win32Device3 *device, int32_t index, uint32_t generation);
// Queued screen-space draws drawn now: at_native after the native content, otherwise at the end of the scene.
bool world_renderer_pod_covers(int32_t index, uint32_t generation);  // the last group of the own pod comes after this place
unsigned world_renderer_describe_model(FILE *log, uint32_t node, uint32_t *textures, unsigned *texture_count, unsigned limit);
bool world_renderer_shadow_suspect(uint32_t vertex_buffer);  // blended scene draw while a group of the own pod is already out
void world_renderer_note_shadow(void);
void world_renderer_note_misplaced(unsigned batches);
void world_renderer_note_hud_queue(unsigned batches, bool at_native);

#endif
