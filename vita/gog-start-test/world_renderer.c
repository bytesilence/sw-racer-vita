#include "worker_samples.h"
#include "thread_load.h"
#include "world_renderer.h"
#include "core3_helper.h"
#include "frame_image.h"
#include "race_report.h"
#include "race_view_serial.h"
#include "stat_clock.h"

#include "clip_geometry.h"
#include "gog_start.h"
#include "face_pack.h"
#include "menu_order.h"
#include "mesh_joint.h"
#include "mesh_transform.h"
#include "race_tick.h"
#include "static_track.h"
#include "render_thread.h"
#include "world_cull.h"
#include "world_root_clip.h"
#include "world_scene_plan.h"

#include <float.h>
#include <inttypes.h>
#include <math.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    CAMERA_REF = 0x00df7f2c, PROJECT_SQUARE = 0x00490310, TRACK_ROOT = 0x00e287ec,
    TRACK_GROUP = 0x3064, BRANCH = 0x5064, SELECTOR = 0x5065, LOD = 0x5066,
    TRANSFORM = 0xd064, PIVOT = 0xd065, COMPUTED = 0xd066,
    POD_ROOT = 0x00e27800, LOD_THRESHOLD = 0x004acc9c, SCENE_LIGHT_MODE = 0x00df7cf0, HANGAR_POD_TABLE = 0x00e2993c,
    MATERIAL_CEL_COUNT = 0x88, MATERIAL_CURRENT_CEL = 0x8c, MATERIAL_TEXTURES = 0x90,
    SYSTEM_TEXTURE_SIZE = 0x94, SYSTEM_TEXTURE_SOURCE = 0x7c,
    MIRROR_MODE = 0x00ecc434, SCENE_FACE_FLAGS = 0x00df7f18, SCENE_DRAW_MODE = 0x0050c530,
    LIVE_LIGHT_MODE = 0x00df7efc, LIVE_LIGHT_FLAGS = 0x00ecc438, MAX_FRAME_COLORS = 32768, MAX_ALPHA_FACES = 512,
    MAX_CHILDREN = 64, MAX_LEVELS = 24, MAX_VISITS = 4096,
    MAX_MESHES = 2048, MAX_POINTS = 512, MAX_ELEMENTS = MAX_POINTS * 3, MAX_GROUPS = 512, MAX_NATIVE_MESHES = 1024,
    // 12.03 (Punkt 92): twice the room, the catalog of Ando Prime Centrum was full (177 meshes went the old way). Every course has one
    // catalog for all views, so two instead of four of them keep the memory as it was.
    WALLS_PER_MESH = 2, MAX_SCENE_WALLS = 24, MAX_CATALOG_VIEWS = 2,
    TRACK_TREE_NODES = 768, TRACK_TREE_EDGES = 2048, TRACK_TREE_LOOKUP = 1024, TRACK_BRANCH_LIMIT = 512,
    TRACK_ANIMATION_COUNT = 0x0050b5ec, TRACK_ANIMATIONS = 0x00e9edc0, TRACK_ANIMATION_CAPACITY = 300,
    ANIMATION_KIND = 0x100, ANIMATION_TARGET = 0x124,
    TRIGGER_COUNT = 0x0050cb54, TRIGGER_DESCRIPTIONS = 0x00e25ac0, TRIGGER_CAPACITY = 200,
    TRIGGER_AFFECTED_NODE = 0x20, TRIGGER_TYPE = 0x24,
    MAX_SUBTREE_NODES = 48, MAX_SUBTREE_GROUPS = 24,
    SCENE_NODE_COUNT = 0x0050c710, SCENE_BOUNDS_ENABLED = 0x004c3b98,
    SCENE_LOD_ENABLED = 0x004c3c04, SCENE_MODEL_MATRIX_DIRTY = 0x004c3c0c,
    SCENE_GROUP_CONTEXT = 0x00e37520, SCENE_VIEWPORT = 0x00e67c04, SCENE_TRANSFORM_DEPTH = 0x0050c6f4,
    SCENE_CLIP_ORIGIN_SHIFT = 0x004c3c08, SCENE_CLIP_CAMERA = 0x00e37580,
    SCENE_CLIP_ORIGIN = 0x0050c6e8, SCENE_CLIP_LOCAL = 0x00e37480, SCENE_CLIP_RING_INDEX = 0x0050c6b8,
    ROOT_CLIP_CHECKS = 4,
};

typedef struct {
    uint32_t type, flags, flags2, flags3, settings, count, children;
} Node;

typedef struct {
    uint32_t mode, lighting, points, texels, colors, light;
    float tint[4];
    uint32_t faces, normals, point_count, texel_count, face_count;
} Mesh;

typedef struct {
    uint32_t number, flags, geometry;
    int32_t lighting;
    uint32_t count, xyz, uv, material, cel;
    float offset[2], color[4], normal[3];
} Face;

typedef struct {
    uint32_t address;
    unsigned first, count;
} WorldGroup;

// Placements of a mesh with reversed faces in one picture, see pod_cull.
typedef struct {
    uint32_t first_tick, tick;
    float at[3];  // the first one of this picture
    bool mirrored, pair;
} PodPlacement;

typedef struct {
    uint32_t source, object;
    uint32_t raw_material[4];
    VitaGraphicsState state;
    VitaRetainedMesh buffer;
    unsigned points, elements;
    WorldSceneBox raw_bounds;
    WorldSceneTriangle walls[WALLS_PER_MESH];
    float wall_area[WALLS_PER_MESH];
    bool rejected, raw, translucent, pod_lit;
    // 11.23 (Punkt 61): lighting mode of the mesh header (+0x44, Mesh.lighting, at most 255) as relight_pod_mesh read it last (pod
    // entries). 11.24: next to pod_lit and lit_tick, which relight_opponents reads for every opponent mesh in every picture.
    bool header_lighting_known;
    uint8_t header_lighting;
    uint8_t old_reason;  // marker scene-counters: why a rejected mesh is not retained
    unsigned lit_tick;
    const char *refusal;  // the decode reason of a rejected mesh
    uint32_t generation; // 09.27: pod model generation the entry was decoded in (pod representations only)
    void *pod_geometry;
    PodPlacement placement;
    // 10.50 (point 27, menu models): the menu scene that used the entry last (retain_frame), whether a menu scene made it
    // (only those are reused, see retain), and the signature of the guest data it was decoded from (menu_stage_mesh).
    uint32_t last_frame, menu_signature;
    bool menu_entry, menu_signed, menu_animated;
    // 10.54: matrix and light of the colours in the buffer after the last relight in a menu scene (relight_pod_mesh skips an
    // unchanged one); any relight outside the menu scenes clears lit_cached.
    bool lit_cached;
    uint32_t lit_light;
    float lit_matrix[12];
    // 10.56: check values of the guest data a menu scene decoded the entry from (menu_origin; 0 outside the menu scenes), the
    // decode's serial number (a twin carries the serial of its base, menu_twin_origin), the menu scene of the decode and how
    // often this slot was decoded again because its data no longer matched (menu_stale).
    uint32_t origin, origin_texture, serial, decoded_frame;
    uint8_t menu_redecodes;
    uint32_t menu_color_inputs;  // 10.59: inputs of 0x432b80 at the signature (menu_mesh_signature)
    // 11.63: the joint points in the buffer (menu_joint_update), as moved by this matrix.
    bool joint_placed;
    float joint_matrix[12];
} ResidentMesh;

static uc_engine *guest;
static Win32Draw *draw;
static FILE *report;
// 11.95: 2048 slots instead of 1024. The meshes of a course (up to 750) and the pods of a race (530 to 710 slots) share the cache. On
// Ando Prime Centrum and Zugga Challenge it ran full: a new mesh was refused after a look at all 1024 slots, in every picture again, and
// a pod with a refused mesh went to the original (Centrum: all eleven, 42.7 ms per picture). An entry now lies at most
// MESH_CACHE_PROBES slots behind its home, so a full cache would cost a short search only. On the heap: a test build has 1 MB of user
// memory left in the second race, the heap 19 MB. cache_slots is a power of two, 0 without memory: then the original draws all of it.
// Marker mesh-cache-small: 1024 slots, searched to the end, as until 11.94.
enum { MESH_CACHE_SMALL = 1024, MESH_CACHE_PROBES = 256 };
static ResidentMesh *cache;
static unsigned cache_slots, cache_probes, cache_shift;
static unsigned cache_refused, cache_farthest;  // since the last release: meshes without a slot, most slots between home and entry
// 11.21 (Punkt 61): advances whenever an existing slot is cleared or taken over (race load, menu slots); see PodMemo.
static uint32_t cache_epoch = 1;
// 10.73: corner lists of the lit pod meshes per cache slot, see light_corner_points.
typedef struct {
    uint32_t source, generation;
    unsigned faces, points, point_count, face_capacity, point_capacity;
    uint32_t *face_xyz, *face_count;
    uint16_t *point;
} LightCorners;
static LightCorners *light_corners;
static unsigned light_corner_builds, light_corner_checks, light_corner_mismatches;
// 12.03 (Punkt 92): track meshes whose texture has holes (render mode c8104979: fences, grids, railings, bridge floors; 8.9 % of all track
// faces) are drawn from the catalog as well. Where a picture was slow, 600 to 950 faces went the old way on CPU2, 14 to 20 us each. The game
// draws them like opaque ones (depth test and depth write, 0x432e3d) and only lets the holes out (alpha test against 0), so the order matters
// for the soft rim of a hole only. They come after the opaque track and the opponents, where the old way has them too.
// Marker world-cutout-old: the old way. c8112078 (opaque, soft edges on the N64) is plain opaque here; marker world-edge-old.
static bool cutout_old, edge_old;
static unsigned cutout_meshes, cutout_faces;  // retained since the last release
static inline bool cutout_state(const VitaGraphicsState *state)
{
    return state->blend && state->depth_write && state->alpha_func == 6;
}
static WorldGroup replaced[MAX_GROUPS];
typedef struct {
    uint32_t group, mesh, original_mesh, material, object;
    VitaGraphicsState state;
    VitaRetainedMesh buffer;
    VitaMeshProjection view;
    WorldSceneBox original_bounds;
    const ResidentMesh *resident;
    unsigned elements, first_color, colors, catalog_index, source_slot, pose;
    unsigned joint;  // 11.63: menu_joints index + 1, 0 none
    bool bypassed, raw, translucent, player, deferred;
    uint8_t menu_group;  // 11.92, see menu_order.h
} NativeMesh;
static NativeMesh native_mesh[MAX_NATIVE_MESHES];

typedef struct {
    WorldGroup span;
    WorldSceneBox bounds, raw_bounds;
    bool complete, unique;
} CatalogGroup;

typedef struct {
    NativeMesh meshes[MAX_NATIVE_MESHES];
    CatalogGroup groups[MAX_GROUPS];
    uint16_t track_groups[TRACK_TREE_NODES];
    unsigned group_count, mesh_count, source_groups, source_meshes;
    uint32_t root, track, exact, any;
    unsigned last_use;
} WorldCatalog;

static WorldCatalog catalogs[MAX_CATALOG_VIEWS], *scene_catalog;
static VitaWorldDraw planned_world[MAX_NATIVE_MESHES], ordered_world[MAX_NATIVE_MESHES];
static RenderPodDraw ordered_scene_packets[MAX_NATIVE_MESHES];
static unsigned catalog_count, catalog_use, catalog_path_count;
static uint32_t catalog_paths[MAX_VISITS], scene_group_bits[MAX_GROUPS / 32];
static bool catalog_early_logged[MAX_CATALOG_VIEWS][MAX_GROUPS];
static bool catalog_building, catalog_scene, catalog_occlusion, catalog_subtrees, catalog_cpu2;
static struct {
    unsigned load;
    uint32_t root;
    uint64_t registry;
} preloaded_track;
static bool early_catalog_build, early_catalog_missing;
static bool catalog_cpu2_clip, forced_general_track, automatic_track_profile, complete_track_only;
static bool general_course_track, partial_track, track_audit, ordered_track_blocks, ordered_scene_list, keep_scene_nodes;
static bool ordered_track_gpu_far;
static bool mixed_ordered_track;
static struct {
    bool blocks, list, nodes, pods, mixed;
} measured_scene_path;
static struct {
    unsigned planet, track;
    bool minimum, limited;
} selected_course;
static bool partial_validated[MAX_GROUPS], partial_adopted[MAX_NATIVE_MESHES];
enum { TRACK_DRAW_SLOTS = 2 * MAX_NATIVE_MESHES, TRACK_DRAW_AMBIGUOUS = 0x8000 };
static uint16_t track_draw_slots[TRACK_DRAW_SLOTS];
static bool track_drawn_groups[MAX_GROUPS];
static unsigned partial_groups, partial_meshes, partial_faces;

enum { POD_PLAN_NODES = 1024, POD_PLAN_MESHES = 256 };
typedef struct {
    Node header;
    uint32_t address;
    uint16_t end, first_mesh, meshes;
} PodRecipe;
typedef struct {
    float matrix[12];
    int16_t choice;
    bool enabled;
} PodNodeState;
typedef struct {
    uint32_t raw, source, material;
    const ResidentMesh *resident;
} PodMeshSource;
typedef struct {
    float placement[12];
    bool complete, consumed;
} PodGroupPacket;

static bool ordered_pod_blocks, pod_request_pending, pod_catalog_building, pod_only_profile;
static unsigned ordered_scene_replay;
enum { TRACK_RECORD_PACKETS = 128, TRACK_LEAF_RECORD_PACKETS = 64, TRACK_RECORD_BYTES = 0x124,
    TRACK_RECORD_WORDS = TRACK_RECORD_BYTES / sizeof(uint32_t) };
static bool track_record_packets, track_root_packets, track_root_cull, track_root_keep_fallbacks;
static bool track_root_selectors, track_root_early_clip, track_root_drain;
static struct {
    WorldCullFrustum predicted;
    unsigned verified;
    bool available, failed;
} root_clip;
static struct {
    uint32_t group;
    unsigned mesh_count, next_count, queued, triangles, original_skipped, declined, first;
    unsigned root_blocks, root_nodes, root_groups, root_records;
    unsigned root_rejected_state, root_rejected_branch, root_rejected_queue;
    struct {
        uint32_t address;
        unsigned slot, triangles;
        RenderPodDraw draw;
    } meshes[TRACK_RECORD_PACKETS];
} track_records;
static struct {
    unsigned frames, blocks, nodes, records, offered, queued, invisible;
    unsigned clip_equal, clip_different, clip_early, drain_runs, drain_records;
    uint64_t triangles;
} root_totals;
static SceUID pod_complete = -1;
static atomic_bool pod_inputs_ready, pod_results_ready;
static struct {
    PodRecipe nodes[POD_PLAN_NODES];
    PodMeshSource meshes[POD_PLAN_MESHES];
    unsigned count, mesh_count, eligible, load, root_count, candidates, material_fallback;
    uint16_t roots[64];
    uint32_t root;
} pod_catalog;
static struct {
    PodNodeState nodes[POD_PLAN_NODES];
    PodGroupPacket groups[POD_PLAN_NODES];
    RenderPodDraw meshes[POD_PLAN_MESHES];
    VitaMeshProjection camera;
    float parent[12];
    unsigned load, tick, cpu, copied, groups_ready, faces_ready, used, faces_used, late;
    uint64_t published, start, end, capture_us, adopt_us, join_us;
} pod_plan;

static void prepare_pod_plan(void);
static void join_pod_plan(void);
static void publish_pod_plan(uint32_t root);
#if RACE_WORKER_SAMPLES
static unsigned pod_scope_own;  // 11.20 (diagnosis): 0 while an opponent is walked, WORKER_POD_OWN for the own pod
#endif
static bool stage_pod_group(uint32_t address);
static bool coarse_track, coarse_track_legacy, coarse_track_empty, coarse_track_replaced;
static bool coarse_pod_scene, coarse_scene_drawn, course_pods, original_pods, early_pod_cull;
// The retained pods are right from behind, where the race camera is. From the front their engines look turned inside out (10.00), so the
// camera flight and the circling camera after the finish get the original pods on the native track.
static bool scene_original_pods;
static unsigned early_pod_attempts, early_pod_rejects, early_pod_meshes, pod_fallbacks;
static uint32_t coarse_view_exact, coarse_view_any;

static bool coarse_pods, empty_pods, pod_root_seen, coarse_player;
static bool hybrid_player, early_world_order, coarse_actor_cull, coarse_hud_pass;
static unsigned coarse_overlay_before, coarse_overlay_after, coarse_order_trigger;
static unsigned coarse_culled_actors, coarse_culled_draws, hybrid_fallbacks;
static uint32_t hybrid_player_stack, player_effect_stack;
static WorldPodEffectsReplay pod_effects_replay;
static bool legacy_player_effects;
static const unsigned player_effect_parts[] = {6, 7, 8, 9, 0x43, 0x44, 0x45, 0x46};
static uint32_t player_effect_nodes[sizeof(player_effect_parts) / sizeof(*player_effect_parts)];
static bool plume_depth_old;  // 11.89, marker plume-depth-old, see note_plumes
_Static_assert(sizeof(player_effect_parts) / sizeof(*player_effect_parts) == WORLD_VIEW_PLAYER_EFFECTS,
    "The view handoff carries the original effect roots");
static unsigned player_effect_entries, skipped_exhaust_branches;
static uint32_t player_effect_mask, player_cockpit_node;
static unsigned player_shadow_skips;
enum { COARSE_POD_LIMIT = WORLD_VIEW_RACERS, COARSE_POD_MESHES = RENDER_POD_MESHES, COARSE_POD_VISITS = 1024,
    POD_MODEL_STACK = 0x00e375c0, POD_SCORES_REF = 0x00e28960, LOCAL_SCORE_REF = 0x00e2899c,
    POD_SCORE_STRIDE = 0x88, POD_SCORE_FLAGS = 8, POD_SCORE_MODEL = 0x84,
    POD_MODEL_PARTS = 0x344, POD_MODEL_LOD = 0x348, POD_MODEL_SELECTOR = 0x34c };
typedef struct {
    uint32_t nodes[3];
    bool adopted;
} CoarsePodActor;
static CoarsePodActor coarse_actors[COARSE_POD_LIMIT];
static uint32_t player_coarse_nodes[3];
static unsigned coarse_actor_count, coarse_actor_adopted, coarse_actor_attempted;
static unsigned coarse_pod_count, coarse_pod_missing, coarse_pod_flat;
static unsigned coarse_player_count, coarse_player_missing, coarse_player_flat;
// Detail levels inside pod models: index 0 opponents, 1 player.
static bool pod_lod_first;
static unsigned pod_lod_nodes[2], pod_lod_changed[2], pod_lod_hidden[2], pod_lod_highest[2];
static float pod_lod_threshold[2];
// Mirrored pod parts (negative determinant): the visible faces have the opposite screen winding.
static bool pod_mirror_off;
// Diagnostic photo pairs: the next scene draws the own pod (and since 08.96 the opponents) on the original path.
static bool original_player_request, original_player_frame;
// Opponent pods in parts (08.99, default; marker world-pods-partial-off restores the whole-pod fallback): when meshes
// of an opponent pod cannot be converted, the converted meshes stay native, the original still traverses the pod and
// rdModel3_DrawMesh skips the meshes kept native (world_renderer_partial_mesh), so that only the rejected meshes stay
// on the original path. Before, the whole pod fell back, and the number of such pods depends on the random Free Play
// field (08.95: 0.5-4.4 per frame, up to 30 more original meshes and 8 ms per frame on Boonta). All parts of an
// opponent pod sit in one mesh group below the pod root (08.97 trace, Boonta), so the split works per mesh; the
// per-node split of 08.96 never adopted anything.
enum { PARTIAL_NATIVE_MESHES = 512 };
static bool partial_pods = true, partial_collect, partial_native_overflow;
static bool pod_facing_trace, pods_outside_race;  // see trace_pod_facing
static bool pod_reversed_off;  // marker pod-reversed-off: engine shells as until 10.13
static uint32_t partial_pod_stack;
static uint32_t partial_native[PARTIAL_NATIVE_MESHES];
static unsigned partial_native_count;
static unsigned partial_pod_roots, partial_pod_attempts, partial_pod_meshes, partial_pod_skipped, partial_pod_double;
// Point 30 (default since 10.96, marker pod-player-parts-off): the own pod in parts as well. With model detail 3 the fine cockpit's body and its two
// side groups each hold one translucent mesh (windscreen, three decals; face flag 2, refused as face_alpha). Each refusal
// sent its whole group back to the original, 22 meshes and about 590 points per frame on the old path (10.28: +7.5 to
// +8.5 ms scene and +2 ms lists on CPU2). Here the converted meshes of such a branch stay native, the original goes on
// into the branch and draws only the refused meshes (rdModel3_DrawMesh skips the others, world_renderer_partial_mesh).
static bool player_parts;
static uint32_t player_parts_stack;
static unsigned player_parts_roots, player_parts_meshes, player_parts_nested, player_parts_native_nodes;
// 10.47: nodes of the last own-pod walk in parts whose whole subtree went native. Inside such a branch the original skips
// them (world_renderer_coarse_pod_root returns true) and walks only the nodes with a refused mesh or an effect below them.
// 10.32 let the original walk every node of the branch (about 150 per picture with model detail 3 and about 100 with
// detail 1, +2 to +3 ms on CPU2). Open addressing, cleared per walk by a new generation.
enum { PARTS_NATIVE_SLOTS = 2048, PARTS_NATIVE_FILL = PARTS_NATIVE_SLOTS * 3 / 4 };
static uint32_t parts_native_node[PARTS_NATIVE_SLOTS], parts_native_stamp[PARTS_NATIVE_SLOTS];
static uint32_t parts_native_generation;
static unsigned parts_native_fill;
static bool parts_native_collect;
// 17. Dezember (Punkt 30, seen by the user): the own pod's tree begins with the shadows of its parts (62 to 64, refused: translucent,
// on the near plane). Drawn in parts from the root, all native meshes took the cache position of the first shadow and the shadows
// came out on top of the pod. A branch with a refused node before its first native mesh is therefore not drawn in parts; its
// children are asked instead, each with its own position. Marker pod-parts-root: as until 10.90.
static bool parts_from_root, parts_leading_refusal;
static unsigned parts_walk_first, parts_descents, parts_descents_cached;
// 18. Dezember: the walk that finds the leading refusal costs as much as drawing the branch (10.91: +4.6 instead of +2.9 ms on
// Boonta Training, about 7 such branches per picture). The decision is kept per node for DESCENT_TICKS pictures of the same race.
enum { DESCENT_SLOTS = 64, DESCENT_TICKS = 64 };
static struct { uint32_t node, tick, load; } parts_descent_cache[DESCENT_SLOTS];

static unsigned parts_native_slot(uint32_t address)
{
    return ((address >> 2) * 2654435761u) >> (32 - 11);
}

static void parts_native_begin(void)
{
    if (++parts_native_generation == 0) {
        memset(parts_native_stamp, 0, sizeof(parts_native_stamp));
        parts_native_generation = 1;
    }
    parts_native_fill = 0;
}

static void parts_native_note(uint32_t address)
{
    if (parts_native_fill >= PARTS_NATIVE_FILL) return;  // not noted: the original walks it, DrawMesh skips its meshes
    for (unsigned slot = parts_native_slot(address);; slot = (slot + 1) & (PARTS_NATIVE_SLOTS - 1)) {
        if (parts_native_stamp[slot] != parts_native_generation) {
            parts_native_stamp[slot] = parts_native_generation;
            parts_native_node[slot] = address;
            ++parts_native_fill;
            return;
        }
        if (parts_native_node[slot] == address) return;
    }
}

static bool parts_native_has(uint32_t address)
{
    if (!parts_native_generation) return false;
    for (unsigned slot = parts_native_slot(address);; slot = (slot + 1) & (PARTS_NATIVE_SLOTS - 1)) {
        if (parts_native_stamp[slot] != parts_native_generation) return false;
        if (parts_native_node[slot] == address) return true;
    }
}
// 08.97 diagnostic (marker pod-partial-trace): for three race frames from tick 300 on, what makes an opponent pod fall
// back (missing nodes and meshes of the failed walk) and which of its child nodes reach world_renderer_coarse_pod_root.
// Kept in memory and written at the end of the race.
// 09.00 diagnostic (marker pod-close-photos in race_drive.c): the nearest opponent pod drawn in parts whose origin lies in
// the middle of the picture, in camera coordinates (x right, y depth, z up), for photo pairs of close pods.
static bool partial_near_watch;
// 10.50 (point 27; since 10.58 only with marker menu-models, before default with marker menu-models-off): the models of the menu screens with rooms, figures, pods and
// parts (3, 4, 5, 7, 8; 16 and 17 with menu-all-screens) as resident meshes with the transform on the GPU, as the vehicle
// selection's preview pod (09.36). The first rdModel_AddNodeToScene of the scene walks the whole tree once (walk_coarse_pod, all
// node types of the pod walk); a node whose subtree is native in full is skipped by the original, a node with a part that stays
// with the original (translucent, animated, effect part of the displayed pod, node settings, unknown node type) is traversed by
// the original, and rdModel3_DrawMesh skips its native meshes (partial_native). Light: lighting mode 3 (figures, pods, parts)
// relit per picture as the preview pod, modes 0 and 1 (rooms) with their vertex colours as the track. The native meshes go out
// at the end of the scene, before the lists the viewport draws after it (world_renderer_end).
enum { MENU_REASON_TRANSLUCENT, MENU_REASON_TEXTURE, MENU_REASON_DECODE, MENU_REASON_CAPACITY, MENU_REASON_COLORLESS,
    MENU_REASON_POD_UNLIT, MENU_REASON_ANIMATED, MENU_REASON_LIGHTING, MENU_REASON_RELIGHT, MENU_REASON_NODE_TYPE,
    MENU_REASON_EFFECT, MENU_REASON_SETTINGS, MENU_REASON_LIMIT, MENU_REASON_STALE, MENU_REASON_SHARED, MENU_REASON_JOINT,
    MENU_REASON_COUNT };
static const char *const menu_reason_names[MENU_REASON_COUNT] = {"translucent", "texture", "decode", "capacity", "colorless",
    "pod_unlit", "animated", "lighting", "relight", "node_type", "effect", "settings", "limit", "stale", "shared", "joint"};
enum { MENU_WHOLE_SLOTS = 4096, MENU_GROUP_CHILDREN = 256, MENU_VISITS = 4096, MENU_REUSE_FRAMES = 8, MENU_FULL_PROBES = 48 };
static bool menu_models_on, menu_models_scene, menu_walk, menu_walk_in_pod, menu_static_decoding;
// 11.29 (Punkt 44/19; default since 11.32, marker menu-models-racer-off): the vehicle selection (screen 9) as a menu-models scene: room, figure and the other
// models of the screen natively as on 3–8, the displayed pod by the same walk (its effect parts and lighting mode 1 parts stay with
// the original as in the preview, 09.07/09.14); instead of the preview path (world_renderer_preview_begin) on that screen.
static bool menu_models_racer;
// 11.39 (Punkt 27/44): three more parts of the menu scenes natively, each with a marker for the way until 11.38.
// Marker menu-room-original: a node that comes while a material assignment is pending (0x50c0cc, set by the text of the picture before)
// stays with the original, see menu_models_node; that was the room of every screen (35 meshes on Buy Parts).
// Marker menu-light-set-original: nodes with a light set of their own (setting 4) stay with the original, see walk_coarse_pod_node.
// Marker menu-models-splash-off: the way into the vehicle selection (screen 18) without menu models.
static bool menu_room_original, menu_light_set_original, menu_models_splash;
// 11.63 (Punkt 62): meshes that belong to two parts of a figure (mesh_joint.h): the neck of the dewback in the hangar, Anakin's waist,
// the limbs of most pilots. Until 11.62 all their points followed one part: gaps and bent faces. menu_places: the matrix of each mesh
// group the walk has passed in this scene, by its address; the other part of a joint always comes first in the tree (297 such meshes in
// 26 models of the game, all with a group). menu_joint_refused: the original draws a joint of this root, so it has to visit all groups
// of the root itself: it takes the matrix from the other group (+34). Marker menu-joints-off: as until 11.62.
enum { MENU_PLACES = 1024, MENU_JOINTS = 256 };
static bool menu_joints_on = true, menu_joint_refused;
static struct {
    uint32_t node, scene;
    float matrix[12];
} menu_places[MENU_PLACES];
static struct {
    unsigned points;
    float relative[12];
} menu_joints[MENU_JOINTS];
static unsigned menu_joint_count;
// 11.39: rdCache_Flush (0x48dce0) opens the D3D scene only when the original's face list is not empty, and the native meshes of a menu
// scene go out with its first draw. Until 11.38 the room was always in that list. menu_faces_after: the last picture of this screen
// visit had faces after its scene (text, panels). Without them the first mesh group stays with the original (menu_models_node).
// menu_draw_due: a menu scene has ended, its first draw has not come yet (menu_first_draw). menu_unopened: scenes left to the original
// after a picture whose native meshes never got a draw.
enum { MENU_UNOPENED_SCENES = 64 };
static bool menu_faces_after, menu_draw_due;
static uint32_t menu_end_faces, menu_end_flushed;
static unsigned menu_unopened;
// 11.92 (point 83): the native meshes of a menu scene around the ground shadows of the original (menu_order.h). From 10.50 on all of
// them went out ahead of the original's draws, so the shadow of the displayed pod lay on the pod (0.75 of its brightness) wherever the
// camera saw both at one place. menu_order_live: a menu scene with shadows is being drawn; menu_order_most: its last group with native
// meshes. Marker menu-order-off: as until 11.91.
static bool menu_order_on = true, menu_order_live;
static unsigned menu_order_most;
// 11.30 (Punkt 44): marker menu-walk-timing: the walk's parts per scene (menu_models_timing; each part costs ≈ 1.8 µs per clock read);
// marker menu-signature-fnv: the menu signature with the serial FNV hash of 10.56 instead of the NEON lanes (same use: a signature is
// only ever compared with one of the same function).
static bool menu_walk_timing, menu_signature_fnv;
// 11.93 (point 84): the signature reads all points and colours of a mesh, ≈ 15 µs each, ≈ 5 of the 12 ms of the walk on the upgrades.
// In a calm picture it is due for every eighth mesh only, in turn by the cache slot. All meshes are checked for MENU_CHECK_PICTURES
// pictures after anything that can bring other data: a new visit of the screen, a break, another pod, a mesh decoded anew (so also
// after a load, which gives all of them a new generation), a change found (menu_check_soon). A mesh at once: its first use, a gap in its
// use, another state (menu_mesh_state). The check values of menu_origin stay in every picture. Marker menu-check-every-picture: all
// meshes in every picture, as until 11.92.
enum { MENU_CHECK_PICTURES = 8, MENU_CHECK_BREAK_US = 250000, MENU_CHECK_LINES = 8 };
static bool menu_check_rare = true;
static unsigned menu_check_left;  // pictures that still check all meshes
static bool menu_check_break;  // this one is the first after a break
static uint32_t menu_check_state[MAX_MESHES], menu_check_frame[MAX_MESHES];  // per cache slot: state and scene of the last check
static uint32_t menu_check_pod;
// 11.31 (Punkt 44/27): the vertex light of the menu models and of the vehicle selection's preview pod on the helper thread (core 3),
// as the own pod's in the race since 11.14 (pod_light_queue); every 64th scene synchronous, the colours are taken and uploaded when
// the native meshes go out (flush_coarse_pods). Marker menu-light-sync: synchronous as until 11.30.
static bool menu_light_helper = true;
static int32_t menu_models_screen = -1;
static uint32_t menu_walk_stack, menu_pod_root, menu_tick, retain_frame, menu_whole_generation;
// 10.54: light of the current menu scene (relight cache), cache full in this scene (short probes), a race entry reused in the menu
// (the next race load releases everything, world_renderer_track_unload).
static uint32_t menu_light_hash;
static bool menu_cache_full, menu_reused_race;
// 10.56: a cache entry was found by its address only. The menus load new models into memory that other meshes used before, and the
// game converts meshes at their first draw into memory of earlier conversions, also within one pod generation; textures take the
// lowest free texture object. menu_stage_mesh and the twins of relight_pod_mesh pass the check values of the current guest data
// (retain_expect, retain_expect_texture; 0: no check, the race); a found entry decoded from other data is decoded again in its slot
// (menu_stale). retain_decoded: the last retain() decoded; retain_previous_frame: the menu scene that used the found entry before.
enum { MENU_REDECODE_LIMIT = 3, MENU_STALE_LINES = 16 };
enum { MENU_STALE_GEOMETRY, MENU_STALE_TEXTURE, MENU_STALE_CONTENT, MENU_STALE_TWIN, MENU_STALE_KINDS };
static const char *const menu_stale_names[MENU_STALE_KINDS] = {"geometry", "texture", "content", "twin"};
static uint32_t retain_expect, retain_expect_texture, retain_previous_frame, decode_serial;
static bool retain_decoded;
// 10.59: meshes with a placement the original draws in this menu scene (refused by the walk, or below a node the walk leaves to the
// original; tag = scene), and meshes found both native and with the original (tag = pod generation + 1), see menu_drop_shared.
// Marker menu-models-trace: one scene of each screen visit (the 30th) node by node, mesh by mesh and draw by draw in the protocol.
enum { MENU_ORIGINAL_SLOTS = 2048, MENU_SHARED_SLOTS = 512, MENU_COLLECT_VISITS = 1024, MENU_SHARED_LINES = 16,
    MENU_TRACE_SCENE = 30 };
static uint32_t menu_original[MENU_ORIGINAL_SLOTS], menu_original_tag[MENU_ORIGINAL_SLOTS], menu_original_scene;
static uint32_t menu_shared[MENU_SHARED_SLOTS], menu_shared_tag[MENU_SHARED_SLOTS];
static unsigned menu_original_added, menu_collect_visits;
static bool menu_trace_on, menu_trace_frame;
static uint32_t menu_whole[MENU_WHOLE_SLOTS], menu_whole_tag[MENU_WHOLE_SLOTS];
static unsigned menu_reason_walk[MENU_REASON_COUNT];   // reasons of the walk in progress
static uint64_t menu_scene_started;
static struct {
    unsigned scenes, rejected, walks, whole_roots, native, original_draws, skipped_draws, skipped_nodes, dropped, reused;
    unsigned reasons[MENU_REASON_COUNT], refused_lines, node_lines;
    unsigned intervals, flush_errors, abandoned, relight_cached, relight_done, reused_race;
    unsigned stale[MENU_STALE_KINDS], stale_busy, stale_limit, stale_lines;  // 10.56, see menu_stale
    unsigned shared_dropped, shared_unskipped, shared_noted, shared_lines, settings_walked;  // 10.59, see menu_drop_shared
    uint64_t frame_us, scene_us, walk_us, light_us, last_begin;
    uint64_t sig_us, retain_us, stage_us, flush_us;  // 11.30, marker menu-walk-timing (menu_models_timing)
    unsigned stage_calls, sig_words, relight_queued;  // relight_queued: 11.31, on the helper
    unsigned pending_nodes, light_sets_walked, kept_nodes;  // 11.39, see menu_models_node and walk_coarse_pod_node
    unsigned wide_nodes;  // 11.41, see menu_models_node
    unsigned joints, joint_uploads;  // 11.63, see menu_places
    unsigned order_groups, order_end, order_full, shadows, shadow_after_pod;  // 11.92, see menu_order_live
    unsigned checks, check_skips, check_all, check_late, check_late_most, check_late_lines;  // 11.93, see menu_check_content
    const char *reject_reason;
} menu_stats;
// 09.04 diagnostic (marker preview-trace): what a native preview pod in the vehicle selection needs (point 10).
static bool preview_trace;
static unsigned preview_trace_scene, preview_trace_done;
static uint32_t preview_trace_root;
// Point 10 (09.06, default since 09.36, marker preview-native-off disables it): the vehicle selection's preview pod on the fast pod path with the own pod's
// vertex light. What does not convert stays with the original, as for opponent pods drawn in parts (08.99).
static bool preview_native, preview_scene, preview_root_done, preview_partial, preview_original;
static uint32_t preview_root;
static unsigned preview_ticks;
static bool preview_lod_trace;           // one native walk with preview-trace: LOD choices
static unsigned preview_visit_lines;      // the original's rdModel3_DrawHNode calls inside the preview pod
static unsigned preview_effect_parts;     // effect roots found in the header table (09.07)
static bool preview_flip_request, preview_flip;  // 09.08 diagnostic: culling reversed for one photo
static bool preview_early_flush, preview_pending; // 09.09: native preview pod ahead of the original's remaining parts
static unsigned preview_draw_lines;                // 09.09 diagnostic: draw order of one traced preview frame
static unsigned preview_state_lines;
static struct {
    unsigned scenes, rejected, whole, partial, fallback, original, meshes, missing, reloads, dropped;
    uint64_t us;
} preview_stats;
// 09.26/09.27: set when the guest opens out_modelblock.bin (win32_files.c). A newly selected pod lands in memory the
// previous pod used, the address-keyed cache would still return the old pod's meshes (09.25: six of seven pods drawn
// with racer 0's parts). The next preview starts a new pod generation: pod meshes are looked up and decoded again
// under it, old entries stay unused until the next release_meshes (track load). Releasing them in the menu (09.26)
// stopped the screen swap two pods later.
static atomic_bool preview_models_changed;
static unsigned pod_colorless_meshes;
static unsigned preview_fail_reload = UINT32_MAX;  // 09.34: reload count of the last preview_relight_fail lines
static bool preview_cache_used;
static uint32_t pod_generation;

void world_renderer_models_loaded(void)
{
    atomic_store(&preview_models_changed, true);
}
static float partial_near[3] = {0.0f, FLT_MAX, 0.0f};
static bool partial_trace, partial_walk_traced;
static char partial_trace_text[65536];
static size_t partial_trace_used;
static unsigned partial_trace_frames, partial_trace_tick, partial_trace_dropped;
static unsigned pod_mirrored_meshes[2];
// Diagnostic: own pod matrices of the fast walk and of the original traversal in the same frame.
static bool pod_matrix_trace;
static uint32_t pod_trace_stack;
static unsigned pod_trace_lines, pod_trace_frames, pod_trace_tick = UINT32_MAX;
static FILE *pod_trace_file;
// Diagnostic (marker pod-branch-trace): own pod branches in photo frames and the draw order around the
// native flush, in their own file (uma0:/Transfer/SW_RACER/pod-branches.txt).
enum { POD_BRANCH_PARTS = 0x47, POD_BRANCH_EARLY_LINES = 24 };
static bool pod_branch_trace, pod_branch_request, pod_branch_frame, pod_branch_walking;
static FILE *pod_branch_file;
static unsigned pod_branch_frames, pod_branch_lines, pod_branch_early_lines, pod_branch_draws;
static uint32_t pod_branch_parts[POD_BRANCH_PARTS];
// Native content is drawn before the first depth-tested draw after the scene (marker pod-flush-depth-test),
// otherwise before the first depth-writing one.
static bool flush_on_depth_test;
// 09.49 (point 20): native opaque content (track packets, pods) goes to the GPU at the face cache position where the
// original would have inserted its first native group, not before the first depth-tested original draw. Boonta's sky
// dome (first cache batch, depth test without depth write, depth up to ≈ 500 units) otherwise covered every native
// group farther away, at „Voll“ the far mesas, rock needles and walls. Marker world-order-early: the order until 09.48.
static bool native_order_early;
// 09.51 trial, default since 09.55 (point 11, user decision 12 December): general courses draw track meshes that cross
// the camera near plane natively; the world packets project homogeneously (modes 2/3), so the GPU clips them at the
// near plane. Until 09.54 such a mesh sent its whole group to the old path (Ando ≈ 430 of 614 old track faces per
// frame at „Voll“). Marker world-near-original: the old path; the trial marker world-near-gpu is only consumed.
static bool near_gpu;
// 09.56 (point 11): general courses submit the CPU2 track plan at the first track group of a scene. Catalog groups
// reached before the worker published it went to the old path (reason plan_state; Mon Gazza ≈ 164 of 174 old track
// faces per frame, 09.55). Such a group now waits for the plan (worker ≈ 0.3 ms). Marker world-plan-nowait: old path.
static bool plan_nowait;
static unsigned cpu2_plan_joins;
// 09.57 (point 11): Boonta Training used its own older mixed path; it has no partial groups, so an incomplete group or
// a group with one unselected mesh went to the old path (≈ 225 old track faces per frame, general path 88). Boonta now
// uses the same general path as every other course. Marker world-boonta-mixed: the old special path.
static bool boonta_mixed;
// 09.54: large display lists (see decode_raw); marker world-raw-small keeps the old 512-point limit.
enum { RAW_POINT_LIMIT = 4096, RAW_ELEMENT_LIMIT = RAW_POINT_LIMIT * 3, RAW_LIST_LOG_LIMIT = 16 };
static bool raw_small;
static unsigned raw_large_meshes, raw_large_failed, raw_list_logged;
// 09.53 (own-pod shadow): the original draws the pod shadow as a near-plane sprite (depth 0, depth test, blended) in
// face cache order before the pod, which covers it. While the native content is pending, win32_draw.c queues such
// screen-space draws so that they blend over the native world; until 09.52 the queue went out only at the end of the
// scene, after the deferred pod groups, and the shadow lay on the pod. Since 09.49 the native content comes later in
// the frame, so the queue started more often. Now the queue goes out right after the native opaque content, each
// draw after the pod groups that come before it in the face cache (at the end of the scene only the draws ahead of a
// pod group; the rest, the HUD, stays last).
// Marker world-hud-queue-end: the queue at the end of the scene as until 09.52.
static bool hud_queue_end;
static bool (*native_done_hook)(Win32Device3 *device, bool all);
static unsigned hud_queue_native_frames, hud_queue_native_batches, hud_queue_end_frames, hud_queue_end_batches,
    hud_queue_after_pod;
static unsigned misplaced_sprites;  // sprites of the face cache drawn after a pod group that covers them (the shadow), 10.00
static uint32_t native_order_node = UINT32_MAX, native_order_position, native_order_generation;
static bool native_order_placed;
static unsigned native_order_holds;
static void note_native_order(void);
static bool single_parts_off, single_glow_off, single_fixed_off;  // markers, see place_single
static bool single_dust_native;  // marker single-dust-native: the ground dust as from 12.11 to 12.21, see single_texture
static uint32_t pod_root_stack;  // stack of the game at the pod root, 0: before it
static bool pod_root_left;       // the walk is behind the pods
static uint32_t computed_stack;  // stack of the game at the node 0xd066 the walk is below, 0: none
static void reset_single_parts(void);
static void begin_single_parts(void);
static bool flush_sky(Win32Device3 *device);
// Pod meshes take the game's vertex light intensities (aLightIntensities) as the original faces do; the
// marker pod-colors-white keeps the earlier static vertex colors and the white unlit path.
static bool decoding_pod_light, pod_colors_white;
// The original recomputes the vertex light of lighting-mode-3 meshes in every frame (rdModel3_DrawMesh 0x48f210 ->
// rdLight_CalcVertexIntensities 0x490550). For the fast own pod the same is done here from the camera's lights; the
// marker pod-light-once keeps the light values taken when the mesh was decoded (08.66-08.70).
static bool pod_light_once, pod_light_probe;
// Marker pod-light-probe: lighting mode 3 meshes the original draws, recomputed with pod_light_intensities() and
// compared with the original's own result (mesh + 0x58) at the face loop (0x48f5f1).
static struct {
    unsigned probes, failed, fail_points, fail_map, fail_calc, vertices, off_vertices, cached_off;
    double sum;
    float cached_worst;
    float worst, worst_mine[4], worst_original[4];
    uint32_t worst_mesh, worst_vertex, worst_tick;
} light_probe;
static unsigned preview_light_lines;  // 09.10: pod-light-probe meshes of one vehicle selection scene
// 09.13 diagnostic: transform matrices as the native walk read them, compared when the original visits the node.
enum { PREVIEW_MATRICES = 160 };
static struct { uint32_t node; float m[12]; } preview_matrices[PREVIEW_MATRICES];
static unsigned preview_matrix_count, preview_matrix_lines, preview_mesh_lines;
static bool preview_mesh_trace;
static struct {
    unsigned frames, meshes, vertices, twins, shared, failed, where[4];
    uint64_t us, upload_us;
} pod_relight;
static unsigned order_active_draws, order_active_blend, order_early_draws, order_early_test, order_early_blend;
static unsigned order_flush_reason;
// The scene traversal (rdModel_AddNodeToScene) queues meshes as nodes of one scene model (0x50c6b0); afterwards
// the game draws these nodes in order into its face cache (rdCache, 0x5330c0), which it draws in insertion order.
// The own pod's ground shadow lies on the near plane and is covered by the pod parts inserted after it. Fast own-pod
// meshes are therefore drawn where the original would have inserted them: the group remembers the next scene node
// at staging, takes the cache position when that node is drawn (rdModel3_DrawMesh), and is drawn before the first
// cache batch holding a face from there on (marker pod-order-early: with the other native content, as up to 08.67).
enum {
    CACHE_FLUSHED = 0x00deb0e8, CACHE_FACES = 0x006930c8, CACHE_XYZ_USED = 0x00deb0f0, CACHE_XYZ_REF = 0x005430c4,
    CACHE_XYZ_POOL = 0x009630d0, CACHE_XYZ_LIMIT = 0x14000, GOG_CACHE_VERTICES = 0x00b6b0e8, PLAYER_ORDER_GROUPS = 32, GLOW_GROUPS = 16,
    SCENE_INSTANCE = 0x0050c6b0, SCENE_MODEL_NODES = 0x74, SCENE_NODES = 0x78, SCENE_NODE_BYTES = 0x124,
    SCENE_NODE_LIMIT = 6000,
};
enum { PLAYER_ORDER_CACHE = 1, PLAYER_ORDER_FLUSHED = 2, PLAYER_ORDER_END = 3, PLAYER_ORDER_AHEAD = 4 };
typedef struct {
    unsigned first, count;
    uint32_t node, position, generation;
    bool glow;  // 12.11: single parts of place_single, no pod
} PlayerOrderGroup;
static bool player_cache_order;
static PlayerOrderGroup player_order[PLAYER_ORDER_GROUPS];
static void pod_light_reset(void);  // 18. Dezember (Punkt 61), see pod_light_queue
static bool pod_light_async = true;  // marker pod-light-sync clears it
static bool pod_light_camera;  // marker pod-light-camera: the own pod's light as until 12.18, see pod_light_from_table
static bool opponent_light_own;  // marker opponent-light-own: the opponents in the own pod's light as until 12.20, see read_usual_light
// 11.21 (Punkt 61): marker pod-stage-old clears pod_stage_memo (PodMemo), pod-walk-timing times the pod walks and the opponents' light
// on CPU2 (≈ 45 clock calls per picture). 11.22: marker opponent-light-helper sets opponent_light_async (relight_opponents; 11.21 had it
// on: no gain, the vertex light is ≈ 40 µs of its ≈ 0.33 ms per picture).
static bool pod_stage_memo = true, opponent_light_async, pod_walk_timing;
enum { POD_MEMO_CHECK = 16 };  // 11.21: the check picture of PodMemo and of the remembered lighting mode, (tick & 63) == this
// 11.23 (Punkt 61): marker pod-light-mode-old clears pod_light_mode_cache (relight_pod_mesh reads every header again).
static bool pod_light_mode_cache = true;
static bool pod_transform_always;  // 11.26: marker pod-transform-always, see walk_coarse_pod_node
static unsigned pod_transforms_skipped;
static struct {
    unsigned skips, checks, mismatches;
} pod_light_mode_stats;
static unsigned player_order_count, player_order_next, player_order_placed, player_order_original_draws;
static unsigned player_pod_groups_out, glow_groups;  // groups of the own pod that are out, groups of single parts, in this picture
static unsigned player_order_frames, player_order_reasons[5];
// The game inserts the own cockpit last, after the energy beam (parts 6/7), on all 23 pods. The beam writes no depth: from the front
// the cockpit painted over it. The rest of the pod's opaque groups therefore goes out ahead of the first translucent batch after the
// first group; the ground shadow comes before that group. Marker pod-beam-original: the game's order.
static bool pod_beam_original;
// Marker outside-sky-late: native content ahead of the sky in the camera flight, the countdown and after the finish (10.03 to 10.26).
static bool outside_sky_late;
static uint32_t coarse_player_root;
static NativeMesh coarse_pod_meshes[COARSE_POD_MESHES];
static RenderPodDraw render_pods[COARSE_POD_MESHES];
static RenderPodPose render_pod_poses[RENDER_POD_POSES];
static RenderPodSource render_pod_sources[RENDER_POD_MESHES];
static unsigned render_pod_pose_count;
static bool render_pod_scope;


enum { POD_LEAF_BATCHES = 256, POD_LEAF_GEOMETRY_BUDGET = 768 * 1024 };
typedef struct {
    uint32_t address, child_list, object;
    unsigned count, flat;
    ResidentMesh *sources[MAX_CHILDREN];
    VitaGraphicsState state;
    VitaRetainedMesh buffer;
    PodPlacement placement;
} PodLeafBatch;

static PodLeafBatch pod_leaf_batches[POD_LEAF_BATCHES];
static bool pod_leaf_batch_enabled, pod_leaf_collect, capture_pod_geometry;
static bool capture_joint_geometry;  // 11.63: the decode keeps the vertices of a mesh with joint points (menu_joint_update)
static unsigned pod_leaf_geometry_bytes, pod_leaf_resident_bytes;
static unsigned pod_leaf_candidates, pod_leaf_supported, pod_leaf_combined;
static unsigned pod_leaf_groups, pod_leaf_removed, pod_leaf_triangles, pod_leaf_cached_meshes;
static uint64_t pod_leaf_build_us;

typedef struct {
    uint32_t address;
    Node header;
    unsigned first_child, references;
    WorldSceneBox bounds;
    bool dynamic, bounds_valid;
} TrackTreeNode;

static TrackTreeNode track_tree[TRACK_TREE_NODES];
static uint16_t track_tree_children[TRACK_TREE_EDGES], track_tree_lookup[TRACK_TREE_LOOKUP];
static unsigned track_tree_nodes, track_tree_edges, track_root_id, track_trigger_count;
static bool track_triggers_valid;
static uint32_t animated_materials[TRACK_ANIMATION_CAPACITY];
static unsigned animated_material_count, track_animation_count;
static bool track_animations_valid;

typedef struct {
    uint32_t flags;
    int16_t choice;
    bool valid;
} TrackNodeInput;

typedef enum { TRACK_NODE_ORIGINAL, TRACK_NODE_INACTIVE, TRACK_NODE_PACKET, TRACK_NODE_CULLED } TrackNodePlan;

typedef struct {
    uint16_t first, end, active;
} TrackBlock;

static uint32_t track_tree_root, scene_viewport;
static unsigned subtree_attempted, subtree_used, subtree_nodes, subtree_groups, subtree_hidden, subtree_meshes;
static uint64_t subtree_us;
static unsigned subtree_detail_count;
static const NativeMesh *scene_wall_mesh[MAX_SCENE_WALLS];
static unsigned scene_wall_index[MAX_SCENE_WALLS];
static unsigned scene_wall_count, scene_occluded, occlusion_samples;
static enum { CATALOG_OFF, CATALOG_SERIAL, CATALOG_WORKER, CATALOG_GXM } catalog_mode;
static unsigned catalog_tick, catalog_scene_id;
static uint64_t catalog_tick_start, catalog_tick_end;
static struct {
    WorldSceneCamera camera, raster, near_clip;
    WorldCullFrustum original_frustum;
    VitaMeshProjection projection;
    VitaWorldProjection packet_projection;
    const WorldCatalog *catalog;
    WorldSceneCoverage coverage[MAX_GROUPS];
    bool mesh_inside_depth[MAX_NATIVE_MESHES], mesh_outside_raster[MAX_NATIVE_MESHES];
    TrackNodeInput track_nodes[TRACK_TREE_NODES];
    uint8_t track_plan[TRACK_TREE_NODES];
    TrackBlock blocks[TRACK_TREE_NODES];
    uint16_t preorder[MAX_VISITS];
    unsigned block_nodes;
    bool complete_groups[MAX_GROUPS], partial_groups[MAX_GROUPS], selected_meshes[MAX_NATIVE_MESHES];
    uint8_t original_visibility[MAX_GROUPS];
    // Marker scene-counters: why the plan left a catalog group or mesh to the original (WorldOldReason + 1, 0: none).
    uint8_t old_group_reason[MAX_GROUPS], old_mesh_reason[MAX_NATIVE_MESHES];
    unsigned track_root_id, copied_nodes, planned_groups, planned_faces, visited_nodes, near_fallbacks, far_crossing;
    uint32_t exact, any;
    uint64_t snapshot_us, producer_end;
    bool cpu2_track, inline_plan, predicted_clip;

    unsigned scene_id, tick, processor, load;
    uint64_t submitted, start, end, wait;
    bool direct_gxm;
} scene_plan;
static SceUID plan_request = -1, plan_complete = -1, plan_worker = -1;
static atomic_bool plan_stop, plan_inputs_ready, plan_results_ready;
static bool plan_pending, plan_requested;
static unsigned scene_adopted, scene_scheduled_meshes, scene_missing;
static unsigned cpu2_groups, cpu2_faces, cpu2_not_ready, cpu2_frustum_mismatch, cpu2_filtered_meshes;
static uint64_t cpu2_select_us;
static unsigned track_lookup(uint32_t address);
static int select_lod(uint32_t address, unsigned count, bool transformed);

static uint32_t scene_group_hash;
static unsigned scene_groups;
static uint64_t scene_first_join;

typedef struct {
    float depth;
    unsigned packet, first, elements, order;
} AlphaFace;
static AlphaFace alpha_faces[MAX_ALPHA_FACES];
static unsigned alpha_count;
static bool opaque_submitted;
static unsigned native_mesh_count, color_count;
static uint32_t scene_colors[MAX_FRAME_COLORS];
static unsigned replaced_count, loaded_race, frames;
static unsigned placed_categories, far_clip_legacy_meshes;
// 08.94/08.95 diagnostic (marker legacy-mesh-trace), see world_renderer_legacy_mesh. Counted per mesh object; name and
// header of a mesh are read when it is first counted, while the race scene is loaded.
enum { LEGACY_MESH_SLOTS = 2048 };
typedef struct {
    uint32_t mesh, placement, count, first_slot;
    char name[33];
    uint32_t words[4], vertex_count, face_count;
} LegacyMesh;
static bool legacy_mesh_trace;
static unsigned legacy_mesh_load, legacy_mesh_distinct, legacy_mesh_overflow, legacy_mesh_scenes;
static uint64_t legacy_mesh_total;
static LegacyMesh legacy_mesh_table[LEGACY_MESH_SLOTS];
static void report_legacy_meshes(void);
// 09.44 diagnostic (marker scene-counters, read in race_tick.c): reasons for track meshes on the old path. The catalog
// build records a static reason per converted mesh (the rdModel3_DrawMesh argument); the scene decisions of a frame
// record reasons per group and mesh (game thread) and the CPU2 plan per catalog group and mesh (worker, published with
// the plan's other results). Everything here runs only with the marker.
enum { OLD_MESH_SLOTS = 2048, OLD_SCENE_SLOTS = 1024, OLD_CAPABLE = WORLD_OLD_REASON_COUNT };
typedef struct {
    uint32_t mesh, group, raw;
    uint16_t index;  // catalog mesh index when the mesh is in the catalog
    uint8_t reason;  // WorldOldReason, OLD_CAPABLE: in the catalog
} OldMeshReason;
typedef struct {
    uint32_t key, scene;  // group node address, or converted mesh address | 1
    uint8_t reason;
} OldSceneReason;
static bool old_reasons;
static OldMeshReason old_mesh_reasons[OLD_MESH_SLOTS];
static OldSceneReason old_scene_reasons[OLD_SCENE_SLOTS];
static unsigned old_scene_id = 1;
static uint8_t retain_reason;  // why the last retain() or decode_raw() did not return a mesh
static uint64_t counter_pod_walk_us;
static unsigned counter_pod_walks;
static const char *const old_reason_names[WORLD_OLD_REASON_COUNT] = {
    [WORLD_OLD_RENDERER_OFF] = "renderer_off", [WORLD_OLD_SCENE_INACTIVE] = "scene_inactive",
    [WORLD_OLD_NO_CATALOG] = "no_catalog", [WORLD_OLD_UNKNOWN_MESH] = "unknown_mesh",
    [WORLD_OLD_DYNAMIC_GROUP] = "dynamic_group", [WORLD_OLD_TRANSFORMED] = "transformed",
    [WORLD_OLD_CAPACITY] = "capacity", [WORLD_OLD_MESH_MISSING] = "mesh_missing",
    [WORLD_OLD_MATERIAL_D1] = "material_d1", [WORLD_OLD_ANIMATED] = "animated_material",
    [WORLD_OLD_MESH_FLAGS] = "mesh_flags", [WORLD_OLD_MATERIAL_FLAGS] = "material_flags",
    [WORLD_OLD_RENDER_MODE] = "render_mode", [WORLD_OLD_TEXTURE_WRAP] = "texture_wrap",
    [WORLD_OLD_TEXTURE_CELS] = "texture_cels", [WORLD_OLD_TEXTURE_ALPHA] = "texture_alpha",
    [WORLD_OLD_DISPLAY_LIST] = "display_list", [WORLD_OLD_VERTEX_ALPHA] = "vertex_alpha",
    [WORLD_OLD_FACE_ALPHA] = "face_alpha", [WORLD_OLD_GROUP_INCOMPLETE] = "group_incomplete",
    [WORLD_OLD_NOT_PLANNED] = "not_planned", [WORLD_OLD_PLAN_STATE] = "plan_state",
    [WORLD_OLD_MESH_STATE] = "mesh_state", [WORLD_OLD_FAR_PLANE] = "far_plane",
    [WORLD_OLD_NEAR_PLANE] = "near_plane", [WORLD_OLD_NOT_SELECTED] = "not_selected",
    [WORLD_OLD_LIVE_STATE] = "live_state", [WORLD_OLD_CATALOG_OTHER] = "catalog_other",
};
static WorldTerrainReplay terrain_replay;
static bool coarse_track_replay_legacy, replay_cpu2_early_flush, replay_cpu2_two_sided;

static uint32_t word(uint32_t address);

static bool ordered_opaque_pass(void)
{
    if (!ordered_track_blocks) return true;
    return !word(MIRROR_MODE) && !word(SCENE_DRAW_MODE) && !(word(SCENE_FACE_FLAGS) & 0x602);
}

static bool plan_track_blocks(void)
{
    return ordered_track_blocks || world_renderer_track_root_packets_enabled();
}

static bool original_coarse_track(void)
{
    return coarse_track && !coarse_track_legacy && !coarse_track_replay_legacy && terrain_replay == WORLD_REPLAY_DEFAULT;
}
static bool terrain_requested, default_boonta, course_default, measure_placements, live_colors, sorted_alpha;
static bool replay_player_requested;
static unsigned replay_player_first, replay_player_limit, replay_player_attempts;
static const char *const category_names[WORLD_CATEGORY_COUNT] = {"effects", "track", "opponents", "player"};
static struct {
    unsigned old, entered, validated, rejected_inputs, rejected_material, rejected_capacity;
    uint64_t preparation_us;
} category_totals[WORLD_CATEGORY_COUNT];
static unsigned old_opaque_faces, old_alpha_faces, old_draws, measured_scenes;
static size_t resident_bytes;
static bool requested, raw_requested, whole_groups, flip_winding, force_two_sided, active;
static unsigned logged_rejects, logged_scene_rejects, raw_compared, raw_matching, raw_reversed, raw_unmatched;
static VitaMeshProjection camera;
static VitaGraphicsState scene_fog;  // fog of the current scene (read_scene_fog); fog_end 0: none
static bool popin_watch;
static ClipFrustum frustum;
static void report_frame(void);
static struct {
    unsigned visits, candidates, adopted, culled, fallback, missing, unsupported, capacity, transform, lod, draws;
    unsigned old_groups, bypassed_groups, bypassed_meshes, fallback_meshes;
    unsigned track_nodes, pod_nodes, other_nodes, old_pods, old_effects;
    unsigned raw_draws, alpha_draws, submitted_groups, submit_errors;
    unsigned old_opaque_faces, old_alpha_faces;
    size_t state_bytes, queued_bytes;
    uint64_t started, camera_us, traversal_us, preparation_us, submission_us;
} frame;

static const void *mapped(uint32_t address, size_t bytes)
{
    return address ? race_tick_mapped_read(address, bytes) : NULL;
}

// 09.35: mapped() serves a range only from one mapped region. A guest array may run past a region end (09.34: pod 4's
// vertex colours at 0x6263ffe0 cross 0x62640000, its light failed every frame); such an array is copied page by page
// into spare, from any thread. Returns the guest data in place where possible.
static const void *mapped_span(uint32_t address, size_t bytes, void *spare)
{
    const void *data = mapped(address, bytes);
    if (data || !address) return data;
    uint8_t *out = spare;
    for (size_t done = 0; done < bytes;) {
        const uint32_t at = address + (uint32_t)done;
        const size_t page = 0x1000 - (at & 0xfff), part = bytes - done < page ? bytes - done : page;
        const void *piece = mapped(at, part);
        if (!piece) return NULL;
        memcpy(out + done, piece, part);
        done += part;
    }
    return spare;
}

static bool read_world(uint32_t address, void *output, size_t bytes)
{
    if (!address) return false;
    const void *data = mapped_span(address, bytes, output);
    if (data == output) return true;
    if (!data) return !race_tick_scene_tail_producer() && uc_mem_read(guest, address, output, bytes) == UC_ERR_OK;
    memcpy(output, data, bytes);
    return true;
}

static uint32_t word(uint32_t address)
{
    uint32_t value = 0;
    read_world(address, &value, sizeof(value));
    return value;
}

static OldMeshReason *old_mesh_entry(uint32_t mesh, bool insert)
{
    unsigned slot = ((mesh >> 2) * UINT32_C(2654435761)) >> 21;
    for (unsigned probe = 0; probe < OLD_MESH_SLOTS; ++probe, slot = (slot + 1) & (OLD_MESH_SLOTS - 1)) {
        OldMeshReason *entry = &old_mesh_reasons[slot];
        if (entry->mesh == mesh) return entry;
        if (entry->mesh) continue;
        if (!insert) return NULL;
        entry->mesh = mesh;
        return entry;
    }
    return NULL;
}

// Static reason of a raw track mesh, keyed by its converted mesh. Later catalog builds overwrite earlier ones.
static void note_old_mesh(uint32_t raw, uint32_t group, unsigned reason, unsigned index)
{
    const uint32_t converted = raw ? word(raw + 0x30) : 0;
    OldMeshReason *entry = converted ? old_mesh_entry(converted, true) : NULL;
    if (!entry) return;
    entry->group = group;
    entry->raw = raw;
    entry->reason = (uint8_t)reason;
    entry->index = (uint16_t)index;
}

static void note_old_group_meshes(uint32_t group, const Node *node, unsigned reason)
{
    const uint32_t *meshes = node->count <= MAX_POINTS ? mapped(node->children, node->count * sizeof(*meshes)) : NULL;
    for (unsigned i = 0; meshes && i < node->count; ++i) note_old_mesh(meshes[i], group, reason, 0);
}

static OldSceneReason *old_scene_entry(uint32_t key, bool insert)
{
    // Entries of earlier scenes count as free: the table is not cleared between scenes.
    unsigned slot = ((key >> 2) * UINT32_C(2654435761)) >> 22;
    for (unsigned probe = 0; probe < OLD_SCENE_SLOTS; ++probe, slot = (slot + 1) & (OLD_SCENE_SLOTS - 1)) {
        OldSceneReason *entry = &old_scene_reasons[slot];
        if (entry->scene == old_scene_id && entry->key == key) return entry;
        if (entry->scene == old_scene_id) continue;
        if (!insert) return NULL;
        *entry = (OldSceneReason){.key = key, .scene = old_scene_id};
        return entry;
    }
    return NULL;
}

// Reason of this scene for a group (key: node address) or a mesh (key: converted mesh | 1). The first one stays.
static void note_old_scene(uint32_t key, unsigned reason)
{
    OldSceneReason *entry = old_scene_entry(key, true);
    if (entry && !entry->reason) entry->reason = (uint8_t)(reason + 1);
}

#if VITA_GOG_WORLD_CULL
static bool old_group(uint32_t group, unsigned reason)
{
    if (old_reasons) note_old_scene(group, reason);
    return false;
}

static bool old_raw_mesh(uint32_t raw, unsigned reason)
{
    if (old_reasons) note_old_scene(word(raw + 0x30) | 1, reason);
    return false;
}
#endif

static bool raw_reject(unsigned reason)
{
    retain_reason = (uint8_t)reason;
    return false;
}

static bool track_root_branch_type(uint32_t type)
{
    return type == BRANCH || (track_root_selectors && type == SELECTOR);
}

// Marker scene-counters (worker): the first reason why the plan leaves a catalog group or one of its meshes original.
static TrackNodePlan plan_old_group(unsigned group, unsigned reason)
{
    if (old_reasons && group && !scene_plan.old_group_reason[group - 1])
        scene_plan.old_group_reason[group - 1] = (uint8_t)(reason + 1);
    return TRACK_NODE_ORIGINAL;
}

static void plan_old_mesh(unsigned index, unsigned reason)
{
    if (old_reasons && !scene_plan.old_mesh_reason[index]) scene_plan.old_mesh_reason[index] = (uint8_t)(reason + 1);
}

static TrackNodePlan plan_track_node(unsigned id, unsigned depth)
{
    const bool root_packets = world_renderer_track_root_packets_enabled();
    if (!id) return root_packets ? TRACK_NODE_INACTIVE : TRACK_NODE_ORIGINAL;
    if (depth == MAX_LEVELS || scene_plan.visited_nodes >= MAX_VISITS) return TRACK_NODE_ORIGINAL;
    ++scene_plan.visited_nodes;
    const unsigned node = id - 1;
    const TrackNodeInput *input = &scene_plan.track_nodes[node];
    const Node *header = &track_tree[node].header;
    TrackBlock *block = &scene_plan.blocks[node];
    if (plan_track_blocks()) {
        *block = (TrackBlock){.first = scene_plan.block_nodes};
        scene_plan.preorder[scene_plan.block_nodes++] = id;
        block->end = scene_plan.block_nodes;
    }
    const WorldCatalog *catalog = scene_plan.catalog;
    const unsigned old_index = old_reasons && header->type == TRACK_GROUP ? catalog->track_groups[node] : 0;
    if (!input->valid || track_tree[node].dynamic
        || (plan_track_blocks() && track_tree[node].references != 1))
        return plan_old_group(old_index, !input->valid ? WORLD_OLD_LIVE_STATE
            : track_tree[node].dynamic ? WORLD_OLD_DYNAMIC_GROUP : WORLD_OLD_GROUP_INCOMPLETE);
    if ((input->flags & scene_plan.exact) != scene_plan.exact || !(input->flags & scene_plan.any)) {
        scene_plan.track_plan[node] = TRACK_NODE_INACTIVE;
        return TRACK_NODE_INACTIVE;
    }
    if (header->type == TRACK_GROUP) {
        const TrackTreeNode *entry = &track_tree[node];
        if (root_packets && track_root_cull && general_course_track && entry->bounds_valid
            && !world_cull_group_visibility(&scene_plan.original_frustum, (const float (*)[3])&entry->bounds, true)) {
            // This original group exits at 0x44ca6d before material and mesh
            // setup. It requires valid bounds, even if it has no resident mesh.
            block->active = 1;
            scene_plan.track_plan[node] = TRACK_NODE_CULLED;
            return TRACK_NODE_CULLED;
        }
        const unsigned group = catalog->track_groups[node];
        if (!group || scene_plan.complete_groups[group - 1] || scene_plan.partial_groups[group - 1]) return TRACK_NODE_ORIGINAL;
        const CatalogGroup *candidate = &catalog->groups[group - 1];
        const WorldGroup *span = &candidate->span;
        if (!candidate->unique || !span->count || (!candidate->complete && !partial_track))
            return plan_old_group(group, WORLD_OLD_GROUP_INCOMPLETE);
        bool unresolved = !candidate->complete;
        unsigned faces = 0, selected = 0;
        unsigned visibility = 2;
        if (general_course_track) {
            const float (*box)[3] = (const float (*)[3])&candidate->bounds;
            if (!world_scene_box_valid(&candidate->bounds)) return plan_old_group(group, WORLD_OLD_MESH_STATE);
            // A shortened far plane alone does not prove that the original
            // group exits before updating its material and queue state.
            if (world_cull_box_beyond(&scene_plan.original_frustum, box, scene_plan.camera.far_plane))
                return plan_old_group(group, WORLD_OLD_FAR_PLANE);
            visibility = world_cull_group_visibility(&scene_plan.original_frustum, box, true);
            if (!visibility) {
                if (!root_packets || !track_root_cull) return plan_old_group(group, WORLD_OLD_NOT_SELECTED);
                block->active = 1;
                scene_plan.track_plan[node] = TRACK_NODE_CULLED;
                return TRACK_NODE_CULLED;
            }
        }
        for (unsigned i = span->first; i < span->first + span->count; ++i) {
            const NativeMesh *mesh = &catalog->meshes[i];
            if (!mesh->raw || !mesh->state.depth_test || !mesh->state.depth_write
                || (mesh->state.blend && !cutout_state(&mesh->state))
                || (catalog_cpu2_clip ? !world_scene_box_valid(&mesh->resident->raw_bounds)
                    : !world_scene_depth_inside(&scene_plan.camera, &mesh->resident->raw_bounds))) {
                plan_old_mesh(i, WORLD_OLD_MESH_STATE);
                return plan_old_group(group, WORLD_OLD_MESH_STATE);
            }
            if (general_course_track) {
                if (!world_scene_box_valid(&mesh->original_bounds)) {
                    plan_old_mesh(i, WORLD_OLD_MESH_STATE);
                    return plan_old_group(group, WORLD_OLD_MESH_STATE);
                }
                const float (*box)[3] = (const float (*)[3])&mesh->original_bounds;
                const bool beyond = world_cull_box_beyond(&scene_plan.original_frustum, box, scene_plan.camera.far_plane);
                scene_plan.selected_meshes[i] = !(beyond
                    || (visibility == 1 && !world_cull_group_visibility(&scene_plan.original_frustum, box, false)));
                if (!scene_plan.selected_meshes[i]) {
                    plan_old_mesh(i, beyond ? WORLD_OLD_FAR_PLANE : WORLD_OLD_NOT_SELECTED);
                    continue;
                }
                if (mixed_ordered_track && world_cull_group_crosses_far(&scene_plan.original_frustum, box)) {
                    ++scene_plan.far_crossing;
                    if (!ordered_track_gpu_far) {
                        plan_old_mesh(i, WORLD_OLD_FAR_PLANE);
                        scene_plan.selected_meshes[i] = false;
                        unresolved = true;
                        continue;
                    }
                }
                // Keep near-plane intersections on the original clipped depth path.
                if (!near_gpu && !world_scene_depth_inside(&scene_plan.near_clip, &mesh->resident->raw_bounds)) {
                    ++scene_plan.near_fallbacks;
                    plan_old_mesh(i, WORLD_OLD_NEAR_PLANE);
                    if (!partial_track) return plan_old_group(group, WORLD_OLD_NEAR_PLANE);
                    scene_plan.selected_meshes[i] = false;
                    unresolved = true;
                    continue;
                }
                planned_world[i] = (VitaWorldDraw){.mesh = mesh->buffer, .state = mesh->state, .group = mesh->group};
            }
            ++selected;
            faces += mesh->elements / 3;
        }
        if (!selected) return plan_old_group(group, WORLD_OLD_NOT_SELECTED);
        scene_plan.original_visibility[group - 1] = visibility;
        ++scene_plan.planned_groups;
        scene_plan.planned_faces += faces;
        if (unresolved) {
            // Traverse the original group so the normal per-mesh culler, clipper and
            // draw calls still own the unhandled children. Use only its safe siblings.
            scene_plan.partial_groups[group - 1] = true;
            return TRACK_NODE_ORIGINAL;
        }
        scene_plan.complete_groups[group - 1] = true;
        if (plan_track_blocks()) block->active = 1;
        scene_plan.track_plan[node] = TRACK_NODE_PACKET;
        return TRACK_NODE_PACKET;
    }
    const unsigned edge = track_tree[node].first_child;
    if (edge == UINT32_MAX || input->choice < -1) return TRACK_NODE_ORIGINAL;
    const bool specific_child = input->choice >= 0;
    const unsigned first = specific_child ? (unsigned)input->choice : 0;
    const unsigned end = specific_child ? first + 1 : header->count;
    if (end > header->count) return TRACK_NODE_ORIGINAL;
    bool complete = true, drawable = false;
    unsigned active_nodes = 1;
    for (unsigned i = first; i < end; ++i) {
        const unsigned child_id = track_tree_children[edge + i];
        const TrackNodePlan child = plan_track_node(child_id, depth + 1);
        if (plan_track_blocks() && (child == TRACK_NODE_PACKET || child == TRACK_NODE_CULLED))
            active_nodes += scene_plan.blocks[child_id - 1].active;
        complete &= child != TRACK_NODE_ORIGINAL;
        drawable |= child == TRACK_NODE_PACKET;
    }
    const bool native_branch = header->type == BRANCH || (root_packets && track_root_branch_type(header->type));
    const TrackNodePlan result = complete && (drawable || (root_packets && native_branch))
        ? drawable ? TRACK_NODE_PACKET : TRACK_NODE_CULLED : TRACK_NODE_ORIGINAL;
    if (plan_track_blocks() && result != TRACK_NODE_ORIGINAL && native_branch) {
        block->active = active_nodes;
        block->end = scene_plan.block_nodes;
    }
    scene_plan.track_plan[node] = result;
    return result;
}

static void prepare_scene_plan(void)
{
    WORKER_SCOPE(WORKER_IN_PLAN);
    scene_plan.start = diagnostic_clock();
    SceKernelThreadInfo info = {.size = sizeof(info)};
    scene_plan.processor = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0
        ? (unsigned)info.currentCpuId : UINT32_MAX;
    const VitaMeshProjection *view = &scene_plan.projection;
    const float *m = view->matrix;
    scene_plan.packet_projection = (VitaWorldProjection){
        .rows = {m[0], m[3], m[6], m[9], m[1], m[4], m[7], m[10], m[2], m[5], m[8], m[11]},
        .focal = view->focal, .center = {view->center[0], view->center[1]}, .near_plane = view->near_plane,
        .far_plane = scene_plan.cpu2_track && catalog_cpu2_clip && scene_plan.camera.far_plane != FLT_MAX
            ? scene_plan.camera.far_plane : 0.0f,
        .direct_gxm = scene_plan.direct_gxm,
        .reciprocal_depth = ordered_track_blocks && !scene_plan.direct_gxm,
    };
    const WorldCatalog *catalog = scene_plan.catalog;
    if (!scene_plan.cpu2_track) {
        for (unsigned i = 0; i < catalog->group_count; ++i) {
            const CatalogGroup *group = &catalog->groups[i];
            scene_plan.coverage[i] = group->unique && group->complete
                ? world_scene_coverage(&scene_plan.camera, &group->bounds) : WORLD_SCENE_FALLBACK;
        }
    }
    for (unsigned i = 0; i < catalog->mesh_count && !general_course_track; ++i) {
        const NativeMesh *source = &catalog->meshes[i];
        planned_world[i] = (VitaWorldDraw){.mesh = source->buffer, .state = source->state, .group = source->group};
        if (catalog_subtrees) {
            scene_plan.mesh_inside_depth[i] = source->raw
                && world_scene_depth_inside(&scene_plan.camera, &source->resident->raw_bounds);
            scene_plan.mesh_outside_raster[i] = source->raw
                && world_scene_outside_raster(&scene_plan.raster, &source->resident->raw_bounds);
        }
    }
    if (scene_plan.cpu2_track) {
        memset(scene_plan.track_plan, TRACK_NODE_ORIGINAL, scene_plan.copied_nodes * sizeof(scene_plan.track_plan[0]));
        memset(scene_plan.complete_groups, 0, sizeof(scene_plan.complete_groups));
        memset(scene_plan.partial_groups, 0, sizeof(scene_plan.partial_groups));
        memset(scene_plan.selected_meshes, 0, sizeof(scene_plan.selected_meshes));
        if (old_reasons) {
            memset(scene_plan.old_group_reason, 0, sizeof(scene_plan.old_group_reason));
            memset(scene_plan.old_mesh_reason, 0, sizeof(scene_plan.old_mesh_reason));
        }
        scene_plan.planned_groups = scene_plan.planned_faces = scene_plan.visited_nodes = 0;
        scene_plan.near_fallbacks = scene_plan.far_crossing = 0;
        if (plan_track_blocks()) {
            scene_plan.block_nodes = 0;
            memset(scene_plan.blocks, 0, scene_plan.copied_nodes * sizeof(scene_plan.blocks[0]));
        }
        plan_track_node(scene_plan.track_root_id, 0);
    }
    scene_plan.end = diagnostic_clock();
}

static int scene_plan_thread(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    while (sceKernelWaitSema(plan_request, 1, NULL) >= 0) {
        if (atomic_load_explicit(&plan_stop, memory_order_acquire)) break;
        if (atomic_exchange_explicit(&plan_inputs_ready, false, memory_order_acquire)) {
            prepare_scene_plan();
            atomic_store_explicit(&plan_results_ready, true, memory_order_release);
            sceKernelSignalSema(plan_complete, 1);
        }
        if (atomic_exchange_explicit(&pod_inputs_ready, false, memory_order_acquire)) {
            prepare_pod_plan();
            atomic_store_explicit(&pod_results_ready, true, memory_order_release);
            sceKernelSignalSema(pod_complete, 1);
        }
    }
    return 0;
}

static void start_scene_worker(void)
{
    plan_request = sceKernelCreateSema("RacerSceneRequest", 0, 0, 2, NULL);
    plan_complete = sceKernelCreateSema("RacerSceneComplete", 0, 0, 1, NULL);
    if (ordered_pod_blocks) pod_complete = sceKernelCreateSema("RacerPodComplete", 0, 0, 1, NULL);
    if (plan_request >= 0 && plan_complete >= 0) {
        plan_worker = sceKernelCreateThread("RacerScene", scene_plan_thread, 0x10000102, 0x8000, 0,
            0x40000, NULL);
        thread_load_note("RacerScene", plan_worker);
        if (plan_worker >= 0 && sceKernelStartThread(plan_worker, 0, NULL) < 0) {
            sceKernelDeleteThread(plan_worker);
            plan_worker = -1;
        }
    }
    if (plan_worker < 0) fputs("world_catalog_worker=serial_fallback\n", report);
}

static void join_scene_plan(void)
{
    if (!plan_pending) return;
    const uint64_t began = diagnostic_clock();
    if (sceKernelPollSema(plan_complete, 1) < 0) sceKernelWaitSema(plan_complete, 1, NULL);
    (void)atomic_load_explicit(&plan_results_ready, memory_order_acquire);
    scene_plan.wait += diagnostic_clock() - began;
    plan_pending = false;
}

static void stop_scene_worker(void)
{
    join_scene_plan();
    if (plan_worker >= 0) {
        atomic_store_explicit(&plan_stop, true, memory_order_release);
        sceKernelSignalSema(plan_request, 1);
        sceKernelWaitThreadEnd(plan_worker, NULL, NULL);
        sceKernelDeleteThread(plan_worker);
    }
    if (pod_complete >= 0) sceKernelDeleteSema(pod_complete);
    if (plan_complete >= 0) sceKernelDeleteSema(plan_complete);
    if (plan_request >= 0) sceKernelDeleteSema(plan_request);
}

void world_renderer_tick(bool enter)
{
    world_renderer_tick_at(enter, sceKernelGetSystemTimeWide());
}

void world_renderer_tick_at(bool enter, uint64_t now)
{
    if (catalog_mode == CATALOG_OFF) return;
    if (enter) {
        ++catalog_tick;
        catalog_tick_start = now;
        catalog_tick_end = 0;
    } else {
        catalog_tick_end = now;
    }
}

static void mesh_cache_open(void)
{
    const bool small = sceIoRemove("ux0:/data/SW_RACER/mesh-cache-small.txt") >= 0;
    cutout_old = sceIoRemove("ux0:/data/SW_RACER/world-cutout-old.txt") >= 0;
    edge_old = sceIoRemove("ux0:/data/SW_RACER/world-edge-old.txt") >= 0;
    fprintf(report, "world_cutout=%s world_edge=%s\n", cutout_old ? "old" : "native", edge_old ? "old" : "native");
    cache_slots = small ? MESH_CACHE_SMALL : MAX_MESHES;
    cache = calloc(cache_slots, sizeof(*cache));
    light_corners = calloc(cache_slots, sizeof(*light_corners));
    if (!cache || !light_corners) cache_slots = 0;
    cache_probes = small || !cache_slots ? cache_slots : MESH_CACHE_PROBES;
    cache_shift = small ? 22 : 21;
    fprintf(report, "world_mesh_cache slots=%u probes=%u bytes=%u\n", cache_slots, cache_probes,
        cache_slots * (unsigned)(sizeof(*cache) + sizeof(*light_corners)));
}

void world_renderer_install(uc_engine *uc, Win32Draw *renderer)
{
    guest = uc;
    draw = renderer;
    report = renderer->log;
    mesh_cache_open();
    const bool reference = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-renderer-reference.txt") >= 0;
    legacy_mesh_trace = sceIoRemove("ux0:/data/SW_RACER/legacy-mesh-trace.txt") >= 0;
    if (legacy_mesh_trace) fputs("legacy_mesh_trace=enabled\n", report);
    if (gog_isolated_saves) {
        if (sceIoRemove("ux0:/data/SW_RACER/world-scene-serial.txt") >= 0) catalog_mode = CATALOG_SERIAL;
        if (sceIoRemove("ux0:/data/SW_RACER/world-scene-worker.txt") >= 0) catalog_mode = CATALOG_WORKER;
        if (sceIoRemove("ux0:/data/SW_RACER/world-scene-gxm.txt") >= 0) catalog_mode = CATALOG_GXM;
        catalog_occlusion = sceIoRemove("ux0:/data/SW_RACER/world-scene-occlusion.txt") >= 0;
        catalog_subtrees = sceIoRemove("ux0:/data/SW_RACER/world-scene-subtrees.txt") >= 0;
        catalog_cpu2 = sceIoRemove("ux0:/data/SW_RACER/world-track-cpu2.txt") >= 0;
        catalog_cpu2_clip = sceIoRemove("ux0:/data/SW_RACER/world-track-cpu2-clip.txt") >= 0;
        catalog_cpu2 |= catalog_cpu2_clip;
        if (catalog_cpu2) catalog_mode = CATALOG_WORKER;
        coarse_track = sceIoRemove("ux0:/data/SW_RACER/world-track-coarse.txt") >= 0;
        coarse_track_legacy = coarse_track
            && sceIoRemove("ux0:/data/SW_RACER/world-track-coarse-legacy.txt") >= 0;
        coarse_track_empty = coarse_track
            && sceIoRemove("ux0:/data/SW_RACER/world-track-coarse-empty.txt") >= 0;
        coarse_pods = sceIoRemove("ux0:/data/SW_RACER/world-pods-coarse.txt") >= 0;
        coarse_player = sceIoRemove("ux0:/data/SW_RACER/world-player-coarse.txt") >= 0;
        hybrid_player = sceIoRemove("ux0:/data/SW_RACER/world-player-hybrid.txt") >= 0;
        legacy_player_effects = sceIoRemove("ux0:/data/SW_RACER/world-player-effects-0649.txt") >= 0;
        early_world_order = sceIoRemove("ux0:/data/SW_RACER/world-player-order.txt") >= 0 || hybrid_player;
        coarse_actor_cull = sceIoRemove("ux0:/data/SW_RACER/world-pod-cull.txt") >= 0;
        early_pod_cull = sceIoRemove("ux0:/data/SW_RACER/world-pod-early-cull.txt") >= 0;
        original_pods = sceIoRemove("ux0:/data/SW_RACER/world-pods-original.txt") >= 0;
        empty_pods = sceIoRemove("ux0:/data/SW_RACER/world-pods-coarse-empty.txt") >= 0;
        pod_leaf_batch_enabled = sceIoRemove("ux0:/data/SW_RACER/world-pod-leaf-batch.txt") >= 0;
        pod_leaf_collect = pod_leaf_batch_enabled;
        if (pod_leaf_batch_enabled) fputs("world_pod_leaf_batch=opaque_opponents\n", report);
        replay_player_requested = sceIoRemove("ux0:/data/SW_RACER/world-scene-pod-audit.txt") >= 0;
    }
    requested = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-renderer.txt") >= 0;
    raw_requested = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-renderer-raw.txt") >= 0;
    whole_groups = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-renderer-groups.txt") >= 0;
    flip_winding = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-renderer-winding.txt") >= 0;
    force_two_sided = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-renderer-two-sided.txt") >= 0;
    raw_requested |= whole_groups || flip_winding || force_two_sided;
    const char *const flags[WORLD_CATEGORY_COUNT] = {
        [WORLD_EFFECT] = "ux0:/data/SW_RACER/world-renderer-effects.txt",
        [WORLD_OPPONENT] = "ux0:/data/SW_RACER/world-renderer-opponents.txt",
        [WORLD_PLAYER] = "ux0:/data/SW_RACER/world-renderer-player.txt",
    };
    if (gog_isolated_saves) {
        for (unsigned category = 0; category < WORLD_CATEGORY_COUNT; ++category) {
            if (flags[category] && sceIoRemove(flags[category]) >= 0) placed_categories |= 1u << category;
        }
    }
    live_colors = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-renderer-live-colors.txt") >= 0;
    popin_watch = sceIoRemove("ux0:/data/SW_RACER/popin-watch.txt") >= 0;
    if (popin_watch) fputs("world_popin_watch=on\n", report);
    sorted_alpha = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-renderer-sorted-alpha.txt") >= 0;
    if (reference) {
        placed_categories = 0;
        whole_groups = flip_winding = force_two_sided = raw_requested = requested = false;
    }
    default_boonta = !reference && !requested && !raw_requested && !placed_categories;
    const bool play_defaults = !gog_headless_benchmark || gog_benchmark_play_defaults;
    if (default_boonta && play_defaults) {
        if (catalog_mode == CATALOG_OFF) coarse_track = true;
        coarse_pods = hybrid_player = early_world_order = true;
    }
    const bool reference_track = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-track-0661.txt") >= 0;
    const bool general_requested = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-track-general.txt") >= 0;
    track_audit = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-track-audit.txt") >= 0;
    ordered_track_blocks = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-scene-blocks.txt") >= 0;
    if (ordered_track_blocks) fputs("world_scene_blocks=ordered_cpu2\n", report);
    ordered_pod_blocks = ordered_track_blocks && sceIoRemove("ux0:/data/SW_RACER/world-scene-pods.txt") >= 0;
    if (ordered_pod_blocks) fputs("world_scene_pods=ordered_cpu2\n", report);
    pod_only_profile = ordered_pod_blocks && sceIoRemove("ux0:/data/SW_RACER/world-scene-pods-only.txt") >= 0;
    if (pod_only_profile) {
        ordered_scene_replay = 4;
        fputs("world_scene_profile=pod_only\n", report);
    }
    ordered_scene_list = ordered_track_blocks && sceIoRemove("ux0:/data/SW_RACER/world-scene-ordered-list.txt") >= 0;
    track_record_packets = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/world-track-record-packets.txt") >= 0;
    if (track_record_packets) fputs("world_track_record_packets=ordered_consumer\n", report);
    track_root_packets = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/world-track-root-packets.txt") >= 0;
    if (track_root_packets) fputs("world_track_root_packets=ordered_branches\n", report);
    track_root_cull = track_root_packets && sceIoRemove("ux0:/data/SW_RACER/world-track-root-invisible.txt") >= 0;
    track_root_selectors = track_root_packets && sceIoRemove("ux0:/data/SW_RACER/world-track-root-selectors.txt") >= 0;
    track_root_early_clip = track_root_packets && sceIoRemove("ux0:/data/SW_RACER/world-track-root-early-clip.txt") >= 0;
    track_root_keep_fallbacks = track_root_packets && sceIoRemove("ux0:/data/SW_RACER/world-track-root-leaf-fallback.txt") >= 0;
    track_root_drain = track_root_packets && sceIoRemove("ux0:/data/SW_RACER/world-track-root-drain.txt") >= 0;
    // Diagnostic (pod shadow): marker content selects a WorldPodEffectsReplay value for the live race.
    FILE *effects_mode = gog_isolated_saves ? fopen("ux0:/data/SW_RACER/pod-effects-mode.txt", "rb") : NULL;
    if (effects_mode) {
        const int mode = fgetc(effects_mode) - '0';
        fclose(effects_mode);
        sceIoRemove("ux0:/data/SW_RACER/pod-effects-mode.txt");
        if (mode > WORLD_POD_EFFECTS_CURRENT && mode <= WORLD_POD_EFFECTS_ORIGINAL_COCKPIT) {
            pod_effects_replay = (WorldPodEffectsReplay)mode;
            fprintf(report, "world_pod_effects_mode=%d\n", mode);
        }
    }
    // Diagnostic: the earlier fast pod path always drew the first detail level.
    pod_lod_first = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-lod-first.txt") >= 0;
    fprintf(report, "world_pod_lod=%s\n", pod_lod_first ? "first" : "original");
    pod_matrix_trace = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-matrix-trace.txt") >= 0;
    // Diagnostic: the earlier fast pod path kept the stored winding for mirrored parts.
    pod_mirror_off = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-mirror-off.txt") >= 0;
    fprintf(report, "world_pod_mirror=%s\n", pod_mirror_off ? "stored" : "determinant");
    if (pod_matrix_trace) fputs("world_pod_matrix_trace=1\n", report);
    pod_branch_trace = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-branch-trace.txt") >= 0;
    plume_depth_old = sceIoRemove("ux0:/data/SW_RACER/plume-depth-old.txt") >= 0;
    fprintf(report, "plume_depth_write=%s\n", plume_depth_old ? "on" : "off");
    if (pod_branch_trace) fputs("world_pod_branch_trace=1\n", report);
    // Native opaque content goes ahead of the first depth-tested original draw after the scene, so that
    // translucent original draws without depth writes (pod effects, shadows) stay on top of it.
    flush_on_depth_test = !(gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-flush-depth-write.txt") >= 0);
    partial_pods = sceIoRemove("ux0:/data/SW_RACER/world-pods-partial-off.txt") < 0;
    partial_trace = sceIoRemove("ux0:/data/SW_RACER/pod-partial-trace.txt") >= 0;
    sceIoRemove("ux0:/data/SW_RACER/pod-player-parts.txt");  // opt-in marker until 10.95
    player_parts = sceIoRemove("ux0:/data/SW_RACER/pod-player-parts-off.txt") < 0;
    pod_facing_trace = sceIoRemove("ux0:/data/SW_RACER/pod-facing-trace.txt") >= 0;
    pod_reversed_off = sceIoRemove("ux0:/data/SW_RACER/pod-reversed-off.txt") >= 0;
    fprintf(report, "world_pod_reversed=%s\n", pod_reversed_off ? "off" : "pairs");
    single_parts_off = sceIoRemove("ux0:/data/SW_RACER/single-parts-off.txt") >= 0;
    single_glow_off = sceIoRemove("ux0:/data/SW_RACER/single-glow-off.txt") >= 0;
    single_fixed_off = sceIoRemove("ux0:/data/SW_RACER/single-fixed-off.txt") >= 0;
    single_dust_native = sceIoRemove("ux0:/data/SW_RACER/single-dust-native.txt") >= 0;
    fprintf(report, "world_single_parts=%s glow=%s fixed=%s ground_dust=%s\n", single_parts_off ? "off" : "on", single_glow_off ? "off" : "on",
        single_fixed_off ? "off" : "on", single_dust_native ? "native" : "game");
    pod_beam_original = sceIoRemove("ux0:/data/SW_RACER/pod-beam-original.txt") >= 0;
    outside_sky_late = sceIoRemove("ux0:/data/SW_RACER/outside-sky-late.txt") >= 0;
    fprintf(report, "world_pod_beam=%s world_outside_sky=%s\n", pod_beam_original ? "original" : "after_pod",
        outside_sky_late ? "late" : "original");
    preview_trace = sceIoRemove("ux0:/data/SW_RACER/preview-trace.txt") >= 0;
    // Default since 09.36 (user decision 11 December 2026); marker preview-native-off keeps the original preview.
    // The former opt-in marker is still consumed so that an old file does not stay on the card.
    sceIoRemove("ux0:/data/SW_RACER/preview-native.txt");
    preview_native = sceIoRemove("ux0:/data/SW_RACER/preview-native-off.txt") < 0;
    fprintf(report, "world_preview_native=%s\n", preview_native ? "on" : "off");
    // 10.58: menu models only with marker menu-models until the first Upgrades picture is right (point 27: right engine missing,
    // 10.50 to 10.56). 11.25 (19. Dezember): the fix of 10.59 is in (Upgrades right, Upgrades 7 → 11 fps), but in the Junkyard and in
    // the menu after it the native walk draws large parts (a green engine, a red part) the original does not show; so still only with
    // marker menu-models. 11.26: Junkyard with menu models as without (the green engine and the red part are background graphics of
    // the junkyard, also on 10.28 and 10.54 without menu models; the user compared the parts' display models on the PC).
    // 11.32: default (decision of the user, 19 December 2026: "Ja standard bitte"), the vehicle selection (screen 9, 11.29 marker
    // menu-models-racer) included. Marker menu-models-off: all screens as until 11.31; menu-models-racer-off: only screen 9 on the
    // preview way. The former opt-in markers are still consumed so that an old file changes nothing.
    sceIoRemove("ux0:/data/SW_RACER/menu-models.txt");
    sceIoRemove("ux0:/data/SW_RACER/menu-models-racer.txt");
    menu_models_on = sceIoRemove("ux0:/data/SW_RACER/menu-models-off.txt") < 0;
    const bool racer_off = sceIoRemove("ux0:/data/SW_RACER/menu-models-racer-off.txt") >= 0;
    menu_trace_on = sceIoRemove("ux0:/data/SW_RACER/menu-models-trace.txt") >= 0;
    if (menu_trace_on) fputs("world_menu_models_trace=on\n", report);
    menu_joints_on = sceIoRemove("ux0:/data/SW_RACER/menu-joints-off.txt") < 0;
    fprintf(report, "world_menu_models=%s\nworld_menu_joints=%s\n", menu_models_on ? "on" : "off", menu_joints_on ? "on" : "off");
    menu_models_racer = menu_models_on && !racer_off;
    fprintf(report, "world_menu_models_racer=%s\n", menu_models_racer ? "on" : "off");
    menu_order_on = sceIoRemove("ux0:/data/SW_RACER/menu-order-off.txt") < 0;
    fprintf(report, "world_menu_order=%s\n", menu_order_on ? "original" : "native_first");
    menu_room_original = sceIoRemove("ux0:/data/SW_RACER/menu-room-original.txt") >= 0;
    menu_light_set_original = sceIoRemove("ux0:/data/SW_RACER/menu-light-set-original.txt") >= 0;
    const bool splash_off = sceIoRemove("ux0:/data/SW_RACER/menu-models-splash-off.txt") >= 0;
    menu_models_splash = menu_models_on && !splash_off;
    fprintf(report, "world_menu_room=%s world_menu_light_set=%s world_menu_models_splash=%s\n",
        menu_room_original ? "original" : "native", menu_light_set_original ? "original" : "native",
        menu_models_splash ? "on" : "off");
    menu_walk_timing = sceIoRemove("ux0:/data/SW_RACER/menu-walk-timing.txt") >= 0;
    menu_light_helper = sceIoRemove("ux0:/data/SW_RACER/menu-light-sync.txt") < 0;
    fprintf(report, "world_menu_light=%s\n", menu_light_helper ? "helper" : "sync");
    menu_signature_fnv = sceIoRemove("ux0:/data/SW_RACER/menu-signature-fnv.txt") >= 0;
    fprintf(report, "world_menu_signature=%s menu_walk_timing=%u\n", menu_signature_fnv ? "fnv" : "lanes", menu_walk_timing);
    menu_check_rare = sceIoRemove("ux0:/data/SW_RACER/menu-check-every-picture.txt") < 0;
    fprintf(report, "world_menu_check=%s\n", menu_check_rare ? "in_turn" : "every_picture");
    preview_early_flush = sceIoRemove("ux0:/data/SW_RACER/preview-early-flush.txt") >= 0;
    fprintf(report, "world_preview_early_flush=%s\n", preview_early_flush ? "on" : "off");
    if (preview_trace) fputs("world_preview_trace=1\n", report);
    if (partial_trace) fputs("world_pod_partial_trace=1\n", report);
    fprintf(report, "world_pods_partial=%s\n", partial_pods ? "on" : "off");
    parts_from_root = sceIoRemove("ux0:/data/SW_RACER/pod-parts-root.txt") >= 0;
    fprintf(report, "world_player_parts=%s from=%s\n", player_parts && partial_pods ? "on" : "off",
        parts_from_root ? "root" : "first_native");
    fprintf(report, "world_native_flush=%s\n", flush_on_depth_test ? "depth_test" : "depth_write");
    native_order_early = sceIoRemove("ux0:/data/SW_RACER/world-order-early.txt") >= 0;
    fprintf(report, "world_native_order=%s\n", native_order_early ? "first_depth_test" : "cache_position");
    sceIoRemove("ux0:/data/SW_RACER/world-near-gpu.txt");
    near_gpu = sceIoRemove("ux0:/data/SW_RACER/world-near-original.txt") < 0;
    fprintf(report, "world_near_plane=%s\n", near_gpu ? "gpu_clip" : "original_path");
    plan_nowait = sceIoRemove("ux0:/data/SW_RACER/world-plan-nowait.txt") >= 0;
    boonta_mixed = sceIoRemove("ux0:/data/SW_RACER/world-boonta-mixed.txt") >= 0;
    fprintf(report, "world_boonta_path=%s\n", boonta_mixed ? "mixed" : "general");
    fprintf(report, "world_plan_wait=%s\n", plan_nowait ? "old_path" : "catalog_group");
    hud_queue_end = sceIoRemove("ux0:/data/SW_RACER/world-hud-queue-end.txt") >= 0;
    raw_small = sceIoRemove("ux0:/data/SW_RACER/world-raw-small.txt") >= 0;
    fprintf(report, "world_raw_limit=%u\n", raw_small ? (unsigned)MAX_POINTS : (unsigned)RAW_POINT_LIMIT);
    fprintf(report, "world_hud_queue=%s\n", hud_queue_end ? "scene_end" : "after_native");
    pod_colors_white = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-colors-white.txt") >= 0;
    fprintf(report, "world_pod_colors=%s\n", pod_colors_white ? "white" : "light");
    pod_light_once = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-light-once.txt") >= 0;
    fprintf(report, "world_pod_light=%s\n", pod_light_once ? "once" : "frame");
    pod_light_camera = sceIoRemove("ux0:/data/SW_RACER/pod-light-camera.txt") >= 0;
    fprintf(report, "pod_light_source=%s\n", pod_light_camera ? "camera" : "table");
    opponent_light_own = sceIoRemove("ux0:/data/SW_RACER/opponent-light-own.txt") >= 0;
    fprintf(report, "opponent_light_source=%s\n", opponent_light_own ? "own_pod" : "usual");
    pod_light_async = sceIoRemove("ux0:/data/SW_RACER/pod-light-sync.txt") < 0;
    fprintf(report, "world_pod_light_async=%s\n", pod_light_async ? "helper" : "sync");
    pod_stage_memo = sceIoRemove("ux0:/data/SW_RACER/pod-stage-old.txt") < 0;
    opponent_light_async = sceIoRemove("ux0:/data/SW_RACER/opponent-light-helper.txt") >= 0;
    pod_walk_timing = sceIoRemove("ux0:/data/SW_RACER/pod-walk-timing.txt") >= 0;
    pod_light_mode_cache = sceIoRemove("ux0:/data/SW_RACER/pod-light-mode-old.txt") < 0;
    pod_transform_always = sceIoRemove("ux0:/data/SW_RACER/pod-transform-always.txt") >= 0;
    fprintf(report, "world_pod_transform=%s\n", pod_transform_always ? "always" : "as_original");
    fprintf(report, "world_pod_light_mode=%s\n", pod_light_mode_cache ? "remembered" : "read");
    fprintf(report, "world_pod_stage=%s opponent_light=%s pod_walk_timing=%u\n", pod_stage_memo ? "memo" : "old",
        opponent_light_async ? "helper" : "sync", pod_walk_timing);
    {
        // 10.73: cost of one sceKernelGetSystemTimeWide; many places on CPU2 time themselves per call or per mesh.
        const uint64_t began = sceKernelGetSystemTimeWide();
        uint64_t sink = 0;
        for (unsigned i = 0; i < 1000; ++i) sink += sceKernelGetSystemTimeWide();
        const uint64_t ended = sceKernelGetSystemTimeWide();
        fprintf(report, "timer_cost calls=1000 us=%" PRIu64 " sink=%u\n", ended - began, (unsigned)(sink & 1));
    }
    pod_light_probe =gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-light-probe.txt") >= 0;
    if (pod_light_probe) fputs("world_pod_light_probe=1\n", report);
    player_cache_order = !(gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/pod-order-early.txt") >= 0);
    fprintf(report, "world_pod_order=%s\n", player_cache_order ? "cache" : "early");
#if VITA_GOG_RACE_FLOW
    race_tick_set_track_record_dispatch(track_record_packets || track_root_packets);
#endif
    if (ordered_scene_list) fputs("world_scene_output=original_opaque_order\n", report);
    keep_scene_nodes = ordered_scene_list && sceIoRemove("ux0:/data/SW_RACER/world-scene-keep-nodes.txt") >= 0;
    if (keep_scene_nodes) fputs("world_scene_nodes=original_scene_model\n", report);
    mixed_ordered_track = keep_scene_nodes && sceIoRemove("ux0:/data/SW_RACER/world-scene-mixed-subtrees.txt") >= 0;
    if (mixed_ordered_track) fputs("world_scene_track=complete_subtrees_and_partial_ordered_meshes\n", report);
    ordered_track_gpu_far = mixed_ordered_track && sceIoRemove("ux0:/data/SW_RACER/world-scene-gpu-far.txt") >= 0;
    if (ordered_track_gpu_far) fputs("world_scene_far=reciprocal_gpu_clip\n", report);
    measured_scene_path.blocks = ordered_track_blocks;
    measured_scene_path.list = ordered_scene_list;
    measured_scene_path.nodes = keep_scene_nodes;
    measured_scene_path.pods = ordered_pod_blocks;
    measured_scene_path.mixed = mixed_ordered_track;
    complete_track_only = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-track-complete-only.txt") >= 0;
    const bool track_profile = default_boonta && !catalog_occlusion && !catalog_subtrees && !coarse_track_legacy
        && !coarse_track_empty && catalog_mode != CATALOG_SERIAL && catalog_mode != CATALOG_GXM;
    forced_general_track = track_profile && general_requested && !reference_track;
    const bool measure_default = gog_headless_benchmark && sceIoRemove("ux0:/data/SW_RACER/world-track-auto.txt") >= 0;
    automatic_track_profile = track_profile && (play_defaults || measure_default) && !reference_track;
    if (measure_default) fputs("world_track_test=normal_selection\n", report);
    if (track_profile && (ordered_track_blocks || track_root_packets || forced_general_track || automatic_track_profile
            || !gog_headless_benchmark)) {
        catalog_mode = CATALOG_WORKER;
        catalog_cpu2 = catalog_cpu2_clip = coarse_track = true;
    }
    if (!default_boonta) catalog_mode = CATALOG_OFF;
    catalog_cpu2 &= default_boonta && coarse_track && !coarse_track_legacy && !coarse_track_empty;
    if (catalog_cpu2) fprintf(report, "world_track_cpu2=ordered_opaque_groups geometry_clip=%s\n",
        catalog_cpu2_clip ? "gpu" : "original_boundary");
    coarse_track_legacy |= coarse_track_empty;
    if (default_boonta && coarse_track && catalog_mode == CATALOG_OFF) catalog_mode = CATALOG_WORKER;
    if (coarse_track) fprintf(report, "world_coarse_track=%s\n",
        coarse_track_empty ? "empty" : coarse_track_legacy ? "legacy_diagnostic" : "original");
    if (coarse_pods || empty_pods) fprintf(report, "world_coarse_pods_mode=%s\n",
        empty_pods ? "empty" : hybrid_player ? "hybrid_player" : coarse_player ? "player_and_opponents" : "opponents");
    if (early_world_order) fputs("world_coarse_order_mode=late_world_then_hud_sprites\n", report);
    if (hybrid_player) fprintf(report, "world_player_effects=%s\n", legacy_player_effects ? "0649" : "original_branches");
    if (coarse_actor_cull) fputs("world_coarse_cull_mode=opponent_frustum\n", report);
    static const char *const catalog_names[] = {"reference_0572", "serial", "worker", "gxm"};
    fprintf(report, "world_catalog_mode=%s\n", catalog_names[catalog_mode]);
    fprintf(report, "world_track_selection=%s\n", forced_general_track
        ? complete_track_only ? "loaded_static_groups" : "loaded_static_groups_and_meshes" : "verified_course_profile");
    if (catalog_subtrees) fputs("world_subtree_mode=ordered_track\n", report);
    if (catalog_mode == CATALOG_WORKER || catalog_mode == CATALOG_GXM) start_scene_worker();
    fprintf(report, "world_renderer_mode=%s winding=%s\n", whole_groups ? "native_groups"
        : raw_requested ? "native_raw" : requested || placed_categories ? "native" : default_boonta ? "boonta_course_default" : "reference",
        force_two_sided ? "both" : flip_winding ? "reversed" : "asset");
    terrain_requested = requested || raw_requested;
    measure_placements = (gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/world-attribution.txt") >= 0)
        || replay_player_requested;
    requested |= raw_requested || placed_categories;
    if (placed_categories) fprintf(report, "world_placed_categories=0x%x live_colors=%u sorted_alpha=%u\n",
        placed_categories, live_colors, sorted_alpha);
}

void world_renderer_select_course(unsigned planet, unsigned track, bool minimum_graphics, bool limited_distance)
{
    if (!default_boonta) return;
    selected_course.planet = planet;
    selected_course.track = track;
    selected_course.minimum = minimum_graphics;
    selected_course.limited = limited_distance;
    const bool supported_profile = minimum_graphics && limited_distance;
    const bool known = (supported_profile || ordered_track_blocks) && planet != UINT32_MAX && track != UINT32_MAX;
    // Every loaded course in the normal profile uses the same model-driven eligibility checks; until 09.56 Boonta
    // Training kept its own measured renderer (marker world-boonta-mixed).
    const bool boonta_training = planet == 0 && track == 0;
    const bool preferred_general = automatic_track_profile && (!boonta_training || !boonta_mixed);
    general_course_track = known && (ordered_track_blocks || forced_general_track || preferred_general
        || (supported_profile && track_root_packets && !boonta_training));
    partial_track = general_course_track && !complete_track_only && (!ordered_track_blocks || mixed_ordered_track);
    course_default = known && !general_course_track && boonta_training;
    course_pods = supported_profile && planet != UINT32_MAX && track != UINT32_MAX && coarse_pods && !original_pods;
    fprintf(report, "world_renderer_course planet=%u track=%u mode=%s pods=%s early_pod_cull=%u\n",
        planet, track, general_course_track ? "static_cpu2" : course_default ? "boonta_mixed" : "reference",
        course_pods ? "retained" : "original", early_pod_cull);
}

// 09.48 diagnostic (marker scene-diff): one scene on the original path for a same-run comparison.
static bool reference_request, reference_scene;

void world_renderer_reference_frame(void)
{
    reference_request = true;
}

void world_renderer_scene_start(void)
{
    reference_scene = reference_request;
    reference_request = false;
}

// 18. Dezember diagnostic (Punkt 55, marker dust-test in race_drive.c): what a model node holds (the ground dust cloud, model 313):
// per mesh the header, the first face and its material and texture (tSystemTexture +0x7c source surface, +0x80 cached Direct3D
// texture). The cached textures go back to the caller; win32_draw.c then logs the draw states that use them.
static unsigned describe_node(FILE *log, uint32_t node, unsigned depth, uint32_t *textures, unsigned *texture_count,
    unsigned limit)
{
    Node header;
    if (!node || depth > 6 || !read_world(node, &header, sizeof(header))) return 0;
    if (log) fprintf(log, "dust_model_node depth=%u node=%08" PRIx32 " type=%04" PRIx32 " flags=%08" PRIx32 " count=%u children=%08"
        PRIx32 "\n", depth, node, header.type, header.flags, header.count, header.children);
    unsigned meshes = 0;
    for (unsigned i = 0; i < header.count && i < 16 && header.children; ++i) {
        const uint32_t child = word(header.children + 4 * i);
        if (!child) continue;
        if (header.type == TRACK_GROUP) {
            // 10.97: a child of a mesh group is the raw model mesh: material at +0, the converted mesh (rdModel3, header at
            // +0x44) at +0x30, made at its first draw. 10.94 to 10.96 read the header at the raw mesh and found nothing.
            const uint32_t material = word(child), converted = word(child + 0x30);
            const uint32_t desc = material ? word(material + 8) : 0, render = material ? word(material + 12) : 0;
            const uint32_t texture = desc ? word(desc + 0x38) : 0;
            const uint32_t system = texture ? word(texture + MATERIAL_TEXTURES) : 0;
            const uint32_t object = system ? word(system + SYSTEM_TEXTURE_SOURCE) : 0;
            Mesh mesh = {0};
            Face face = {0};
            if (converted && read_world(converted + 0x44, &mesh, sizeof(mesh)) && mesh.faces)
                (void)read_world(mesh.faces, &face, sizeof(face));
            if (log) fprintf(log, "dust_model_mesh node=%08" PRIx32 " mesh=%08" PRIx32 " material=%08" PRIx32 " material_flags=%08" PRIx32
                " render_mode=%08" PRIx32 "/%08" PRIx32 " texture=%08" PRIx32 " cels=%u system=%08" PRIx32 " object=%08" PRIx32
                " cached=%08" PRIx32 " converted=%08" PRIx32 " mode=%u lighting=%u faces=%u points=%u face_flags=%08" PRIx32 " face_material=%08" PRIx32
                " face_color=%.3f,%.3f,%.3f,%.3f\n", node, child, material, material ? word(material) : 0,
                render ? word(render + 0x18) : 0, render ? word(render + 0x1c) : 0, texture,
                texture ? word(texture + MATERIAL_CEL_COUNT) : 0, system, object, system ? word(system + 0x80) : 0, converted,
                mesh.mode, mesh.lighting,
                mesh.face_count, mesh.point_count, face.flags, face.material, (double)face.color[0], (double)face.color[1],
                (double)face.color[2], (double)face.color[3]);
            ++meshes;
            // The converted faces may name another material (cels): its texture object is watched as well. The draws bind the
            // copy in video memory (+0x80, 10.98 found no draw with the source object +0x7c).
            const uint32_t face_system = face.material ? word(face.material + MATERIAL_TEXTURES) : 0;
            const uint32_t found[4] = {object, system ? word(system + 0x80) : 0,
                face_system ? word(face_system + SYSTEM_TEXTURE_SOURCE) : 0, face_system ? word(face_system + 0x80) : 0};
            for (unsigned f = 0; f < 4; ++f) {
                bool known = !found[f];
                for (unsigned k = 0; k < *texture_count; ++k) known |= textures[k] == found[f];
                if (!known && *texture_count < limit) textures[(*texture_count)++] = found[f];
            }
        } else {
            meshes += describe_node(log, child, depth + 1, textures, texture_count, limit);
        }
    }
    return meshes;
}

unsigned world_renderer_describe_model(FILE *log, uint32_t node, uint32_t *textures, unsigned *texture_count, unsigned limit)
{
    *texture_count = 0;
    return describe_node(log, node, 0, textures, texture_count, limit);
}

bool world_renderer_requested(void)
{
    return !reference_scene && ordered_scene_replay != 1 && terrain_replay != WORLD_REPLAY_REFERENCE && (requested || course_default || general_course_track || course_pods);
}

bool world_renderer_ordered_list_requested(void)
{
    return ordered_scene_list;
}

void world_renderer_replay_scene_path(unsigned path)
{
    const bool normal = path == WORLD_SCENE_REPLAY_NORMAL;
    if (normal != (ordered_scene_replay == WORLD_SCENE_REPLAY_NORMAL)) {
        // The normal and experimental paths accept different catalog entries.
        // Recreate their catalog from the restored race generation in the replay.
        world_renderer_track_unload();
        ordered_track_blocks = !normal && measured_scene_path.blocks;
        ordered_scene_list = !normal && measured_scene_path.list;
        keep_scene_nodes = !normal && measured_scene_path.nodes;
        ordered_pod_blocks = !normal && measured_scene_path.pods;
        mixed_ordered_track = !normal && measured_scene_path.mixed;
        world_renderer_select_course(selected_course.planet, selected_course.track,
            selected_course.minimum, selected_course.limited);
    }
    ordered_scene_replay = path ? path : pod_only_profile ? 4 : 0;
    static_track_scene_debug_skip_world(path == 5 || path == WORLD_SCENE_REPLAY_SUPPRESS_TRACK_DRAW);
}

void world_renderer_replay_legacy_track(bool enabled)
{
    coarse_track_replay_legacy = enabled;
}

void world_renderer_replay_cpu2(bool enabled)
{
    catalog_cpu2 = enabled && catalog_mode == CATALOG_WORKER && coarse_track && !coarse_track_legacy;
}

void world_renderer_replay_cpu2_order(bool early_flush, bool two_sided)
{
    replay_cpu2_early_flush = early_flush;
    replay_cpu2_two_sided = two_sided;
}

void world_renderer_replay_terrain(WorldTerrainReplay mode)
{
    terrain_replay = mode;
}

void world_renderer_replay_pod_effects(WorldPodEffectsReplay mode)
{
    pod_effects_replay = mode;
}

void world_renderer_replay_pod_leaf_batch(bool enabled)
{
    pod_leaf_collect = true;
    pod_leaf_batch_enabled = enabled;
}

bool world_renderer_replay_player_requested(void)
{
    return replay_player_requested;
}

void world_renderer_replay_player(unsigned first, unsigned limit)
{
    if (!replay_player_requested) return;
    if (replay_player_limit) {
        fprintf(report, "world_player_audit_range first=%u limit=%u attempts=%u\n",
            replay_player_first, replay_player_limit, replay_player_attempts);
    }
    replay_player_first = first;
    replay_player_limit = limit;
    replay_player_attempts = 0;
}

bool world_renderer_placed_requested(void)
{
    return placed_categories != 0 || measure_placements;
}

bool world_renderer_attribution_requested(void)
{
    return measure_placements;
}

static void release_meshes(void)
{
    join_scene_plan();
    join_pod_plan();
    reset_single_parts();
    pod_catalog.eligible = pod_catalog.count = pod_catalog.mesh_count = pod_catalog.root = 0;
    pod_plan.published = 0;
    scene_catalog = NULL;
    catalog_count = catalog_use = 0;
    preloaded_track.load = 0;
    track_tree_root = 0;
    root_clip.available = root_clip.failed = false;
    root_clip.verified = 0;
    track_trigger_count = 0;
    track_triggers_valid = false;
    track_root_id = 0;
    track_triggers_valid = track_animations_valid = false;
    track_animation_count = UINT32_MAX;
    animated_material_count = 0;
    track_tree_nodes = track_tree_edges = 0;
    memset(track_tree_lookup, 0, sizeof(track_tree_lookup));
    memset(catalog_early_logged, 0, sizeof(catalog_early_logged));
    if (resident_bytes) vita_graphics_world_gpu_finish();
    for (unsigned i = 0; i < POD_LEAF_BATCHES; ++i) {
        if (pod_leaf_batches[i].buffer.count) vita_graphics_release_mesh(&pod_leaf_batches[i].buffer);
    }
    memset(pod_leaf_batches, 0, sizeof(pod_leaf_batches));
    pod_leaf_geometry_bytes = pod_leaf_resident_bytes = 0;
    unsigned used = 0;
    for (unsigned i = 0; i < cache_slots; ++i) {
        used += cache[i].source != 0;
        if (cache[i].buffer.count) vita_graphics_release_mesh(&cache[i].buffer);
        free(cache[i].pod_geometry);
        light_corners[i].source = 0;
    }
    if (used) fprintf(report, "world_mesh_cache_release load=%u used=%u slots=%u refused=%u farthest=%u\n", loaded_race, used, cache_slots,
        cache_refused, cache_farthest);
    if (cache_slots) memset(cache, 0, cache_slots * sizeof(*cache));
    cache_refused = cache_farthest = 0;
    cutout_meshes = cutout_faces = 0;
    ++cache_epoch;
    resident_bytes = 0;
    if (old_reasons) memset(old_mesh_reasons, 0, sizeof(old_mesh_reasons));
}

void world_renderer_track_unload(void)
{
    if (!loaded_race && preview_cache_used && !preloaded_track.load) {
        // 09.32: the vehicle selection leaves one set of pod meshes per pod generation in the cache; without a loaded
        // race nothing released them, the race then ran out of cache slots (09.30/09.31: capacity=1628, lap 1 in 1987
        // instead of ≈ 3360 frames) and the selection after the race fell back to the original.
        fprintf(report, "world_preview_retire generation=%u resident_bytes=%" PRIu64 "\n", pod_generation,
            (uint64_t)resident_bytes);
        release_meshes();
        preview_cache_used = false;
        native_mesh_count = coarse_pod_count = alpha_count = 0;
        return;
    }
    // 10.54: the menu took slots of the last race (retain): its catalogues point to buffers that are gone, so the next load always
    // starts from an empty cache.
    if (((!ordered_track_blocks && !track_root_packets && !forced_general_track && !automatic_track_profile) || !loaded_race)
        && !menu_reused_race) return;
    menu_reused_race = false;
    fprintf(report, "world_static_retire load=%u resident_bytes=%" PRIu64 " pending=%u\n",
        loaded_race, (uint64_t)resident_bytes, plan_pending);
    release_meshes();
    loaded_race = 0;
    frames = 0;
    active = catalog_scene = plan_requested = false;
    native_mesh_count = coarse_pod_count = alpha_count = 0;
}

void world_renderer_close(void)
{
    if (raw_requested || loaded_race) {
        fprintf(report, "world_native_asset_verify meshes=%u same_order=%u reversed_order=%u unmatched=%u\n",
            raw_compared, raw_matching, raw_reversed, raw_unmatched);
    }
    if (requested || measured_scenes) {
        fprintf(report, "world_old_totals scenes=%u opaque_faces=%u alpha_faces=%u draws=%u\n",
            measured_scenes, old_opaque_faces, old_alpha_faces, old_draws);
        for (unsigned i = 0; i < WORLD_CATEGORY_COUNT; ++i) {
            fprintf(report, "world_category type=%s old_mesh=%u candidates=%u native=%u validity=%u material=%u capacity=%u prep_us=%" PRIu64 "\n",
                category_names[i], category_totals[i].old, category_totals[i].entered, category_totals[i].validated,
                category_totals[i].rejected_inputs, category_totals[i].rejected_material,
                category_totals[i].rejected_capacity, category_totals[i].preparation_us);
        }
    }
    if (pod_leaf_collect)
        fprintf(report, "world_pod_leaf_catalog tried=%u retained=%u merged=%u ram_bytes=%u gpu_bytes=%u build_us=%" PRIu64 "\n",
            pod_leaf_candidates, pod_leaf_supported, pod_leaf_combined, pod_leaf_geometry_bytes, pod_leaf_resident_bytes,
            pod_leaf_build_us);
    if (track_root_packets)
        fprintf(report, "world_track_root_totals frames=%u blocks=%u skipped_nodes=%u appended_records=%u"
            " offered=%u queued=%u triangles=%" PRIu64 " invisible=%u\n", root_totals.frames, root_totals.blocks,
            root_totals.nodes, root_totals.records, root_totals.offered, root_totals.queued, root_totals.triangles,
            root_totals.invisible);
    if (track_root_drain)
        fprintf(report, "world_track_root_drain runs=%u records=%u\n",
            root_totals.drain_runs, root_totals.drain_records);
    if (track_root_early_clip)
        fprintf(report, "world_track_root_clip equal=%u different=%u committed=%u\n",
            root_totals.clip_equal, root_totals.clip_different, root_totals.clip_early);
    if (catalog_mode != CATALOG_OFF) vita_graphics_world_gpu_report(report);
    if (far_clip_legacy_meshes) fprintf(report, "world_far_clip_legacy_meshes=%u\n", far_clip_legacy_meshes);
    report_legacy_meshes();
    if (partial_trace) {
        fwrite(partial_trace_text, 1, partial_trace_used, report);
        fprintf(report, "partial_trace_summary frames=%u bytes=%u dropped=%u\n", partial_trace_frames,
            (unsigned)partial_trace_used, partial_trace_dropped);
        partial_trace_used = 0;
        partial_trace_frames = partial_trace_dropped = 0;
        partial_trace_tick = 0;
    }
    release_meshes();
    stop_scene_worker();
}

static void remember_pod_geometry(ResidentMesh *resident, const VitaGraphicsVertex *vertices, unsigned points,
    const uint16_t *indices, unsigned elements)
{
    if ((!capture_pod_geometry && !capture_joint_geometry) || resident->translucent) return;
    const unsigned vertex_bytes = points * sizeof(*vertices);
    const unsigned index_bytes = elements * sizeof(*indices);
    const unsigned bytes = vertex_bytes + index_bytes;
    if (!capture_joint_geometry && bytes > POD_LEAF_GEOMETRY_BUDGET - pod_leaf_geometry_bytes) return;
    uint8_t *copy = malloc(bytes);
    if (!copy) return;
    memcpy(copy, vertices, vertex_bytes);
    memcpy(copy + vertex_bytes, indices, index_bytes);
    resident->pod_geometry = copy;
    if (!capture_joint_geometry) pod_leaf_geometry_bytes += bytes;
}

enum { FACE_NO_DEPTH_WRITE = 0x20 };
static bool decoding_single;  // see place_single

static const char *decode(ResidentMesh *resident, uint32_t source, const Mesh *mesh, bool live)
{
    if (!mesh->mode || !(mesh->tint[3] >= 0.0f && mesh->tint[3] <= 1.0f)
        || !mesh->face_count || mesh->face_count > MAX_POINTS || mesh->point_count > MAX_POINTS
        || mesh->texel_count > MAX_POINTS) return "mesh_header";
    // 10.13: where an array happens to cross the end of a memory region differs from race to race. Such a mesh was refused for the
    // whole race ("vertex_streams"), an own pod part took its whole group (8 of 38 meshes) with it.
    static Face spare_faces[MAX_POINTS];
    static float spare_points[MAX_POINTS][3], spare_uv[MAX_POINTS][2], spare_colors[MAX_POINTS][4];
    const Face *faces = mapped_span(mesh->faces, mesh->face_count * sizeof(*faces), spare_faces);
    const float (*point)[3] = mapped_span(mesh->points, mesh->point_count * sizeof(*point), spare_points);
    const float (*uv)[2] = mapped_span(mesh->texels, mesh->texel_count * sizeof(*uv), spare_uv);
    // Pods: the original face colors come from the vertex light intensities (rdModel3_DrawMesh, 0x48f210).
    const bool pod_light = decoding_pod_light && !live;
    const float (*color)[4] = mapped_span(pod_light ? mesh->light : mesh->colors, mesh->point_count * sizeof(*color), spare_colors);
    if (!faces || !point || !uv || (!live && !color)) return "vertex_streams";

    int32_t scene_light = (int32_t)word(SCENE_LIGHT_MODE);
    if (pod_light && (int32_t)mesh->lighting < scene_light) scene_light = (int32_t)mesh->lighting;
    float ambient[4] = {0};
    if (pod_light && (word(LIVE_LIGHT_FLAGS) & 2) && !read_world(word(CAMERA_REF) + 0x5c, ambient, sizeof(ambient)))
        return "ambient";
    const Face *first = faces;
    const bool translucent = mesh->tint[3] != 1.0f || (first->flags & 2u);
    if (translucent && !decoding_single && (!live || !sorted_alpha)) return "face_alpha";
    const uint32_t allowed_flags = (translucent ? 0x91f : 0x91d) | (decoding_single ? FACE_NO_DEPTH_WRITE : 0);
    uint32_t texture_object = 0;
    if (first->material) {
        const uint32_t textures = word(first->material + MATERIAL_TEXTURES);
        const unsigned cels = word(first->material + MATERIAL_CEL_COUNT);
        const unsigned cel = first->cel == UINT32_MAX ? word(first->material + MATERIAL_CURRENT_CEL) : first->cel;
        if (!textures || cel >= cels || cel > 127) return "invalid_cel";
        texture_object = word(textures + cel * SYSTEM_TEXTURE_SIZE + SYSTEM_TEXTURE_SOURCE);
        if (!texture_object) return "texture_address";
    }

    VitaGraphicsVertex vertices[MAX_POINTS];
    uint16_t indices[MAX_ELEMENTS];
    unsigned vertex_count = 0, element_count = 0;
    for (unsigned i = 0; i < mesh->face_count; ++i) {
        const Face *face = &faces[i];
        // Only retain face types with the same opaque state across the mesh.
        const int32_t lighting = face->lighting < scene_light ? face->lighting : scene_light;
        if ((!live && (lighting < 0 || lighting > (pod_light ? 3 : 1) || lighting == 2)) || face->geometry != 4 || (face->flags & ~allowed_flags)
            || face->material != first->material || face->cel != first->cel || face->flags != first->flags
            || face->count < 3 || face->count > CLIP_INPUT_LIMIT || face->count > MAX_POINTS - vertex_count)
            return "face_state";
        uint32_t spare_positions[CLIP_INPUT_LIMIT], spare_texels[CLIP_INPUT_LIMIT];
        const uint32_t *positions = mapped_span(face->xyz, face->count * sizeof(*positions), spare_positions);
        const uint32_t *texels = mapped_span(face->uv, face->count * sizeof(*texels), spare_texels);
        if (!positions || !texels) return "index_streams";
        // As snapshot_colors: one alpha for the whole face without lighting.
        const bool fixed_alpha = translucent && !live;
        float face_alpha = 0.0f;
        if (fixed_alpha && !lighting && positions[0] < mesh->point_count) face_alpha = color[positions[0]][3];
        for (unsigned j = 0; j < face->count; ++j) {
            const unsigned a = positions[j], b = texels[j];
            if (a >= mesh->point_count || b >= mesh->texel_count) return "index_range";
            const float *p = point[a], *t = uv[b], *c = color ? color[a] : NULL;
            if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]) || !isfinite(t[0]) || !isfinite(t[1])
                || (!live && lighting && (!isfinite(c[0]) || !isfinite(c[1]) || !isfinite(c[2])
                    || c[0] < 0.0f || c[1] < 0.0f || c[2] < 0.0f))) return "vertex_value";
            float bias[4] = {0};
            if (pod_light) {
                for (unsigned k = 0; k < 4; ++k) bias[k] = face->color[k] + ambient[k];
                if (lighting == 3 && !(isfinite(bias[0]) && isfinite(bias[1]) && isfinite(bias[2])))
                    return "vertex_value";
            }
            vertices[vertex_count + j] = (VitaGraphicsVertex){.x = p[0], .y = p[1], .z = p[2],
                .reciprocal_w = -1, .u = live ? t[0] : t[0] + face->offset[0],
                .v = live ? t[1] : t[1] + face->offset[1],
                .diffuse = live ? UINT32_MAX : pack_opaque_face_color(c, bias, lighting)};
            if (fixed_alpha) {
                double alpha = lighting ? c[3] : face_alpha;
                if (mesh->tint[3] != 1.0f) alpha = alpha * mesh->tint[3] * 0.5;
                if (!(alpha >= 0.0 && alpha <= 64.0)) return "vertex_value";
                vertices[vertex_count + j].diffuse = pack_translucent_face_color(c, bias, lighting, alpha);
            }
        }
        unsigned current = 0, left = 1, right = face->count - 1;
        for (unsigned j = 0; j < face->count - 2; ++j) {
            indices[element_count++] = vertex_count + current;
            indices[element_count++] = vertex_count + left;
            indices[element_count++] = vertex_count + right;
            current = j & 1 ? right-- : left++;
        }
        vertex_count += face->count;
    }
    const unsigned cull = first->flags & 1 ? 1 : first->flags & 0x800 ? 3 : 2;
    VitaGraphicsState state = {.depth_test = true, .depth_write = true, .depth_func = 4, .cull = cull,
        .texture_blend = 4, .address_u = first->flags & 4 ? 3 : 1, .address_v = first->flags & 8 ? 3 : 1,
        .min_filter = first->flags & 16 ? 1 : 2, .mag_filter = first->flags & 16 ? 1 : 2};
    if (!win32_draw_world_texture(draw, texture_object, &state.texture)) return "texture_upload";
    if (!translucent && !win32_draw_retained_opaque(draw, texture_object)) {
        // Single parts are drawn in the game's order (12.08 the sky, 12.13 all of them), so any alpha can blend as it does there.
        if (!decoding_single) return "texture_alpha";
        state.blend = true;
        state.src_blend = 5;
        state.dst_blend = 6;
        state.alpha_func = 6;  // not equal 0
    }
    if (first->flags & FACE_NO_DEPTH_WRITE) state.depth_write = false;
    if (translucent) {
        // Without the flag the game writes the depth of a translucent face too.
        state.depth_write = decoding_single && !(first->flags & FACE_NO_DEPTH_WRITE);
        if (decoding_single) state.alpha_func = 6;  // not equal 0, as all its blended draws
        state.blend = true;
        state.src_blend = 5;
        state.dst_blend = 6;
    }
    if (!vita_graphics_retain_colored_mesh(&resident->buffer, vertices, vertex_count, indices, element_count, live))
        return "buffer_upload";
    resident->source = source;
    resident->pod_lit = pod_light;
    resident->lit_tick = 0;
    resident->placement = (PodPlacement){0};
    resident->object = texture_object;
    resident->state = state;
    resident->points = vertex_count;
    resident->elements = element_count;
    resident->translucent = translucent;
    remember_pod_geometry(resident, vertices, vertex_count, indices, element_count);
    if (coarse_actor_cull || early_pod_cull) {
        for (unsigned i = 0; i < vertex_count; ++i) {
            const float position[] = {vertices[i].x, vertices[i].y, vertices[i].z};
            for (unsigned axis = 0; axis < 3; ++axis) {
                if (!i || position[axis] < resident->raw_bounds.lower[axis])
                    resident->raw_bounds.lower[axis] = position[axis];
                if (!i || position[axis] > resident->raw_bounds.upper[axis])
                    resident->raw_bounds.upper[axis] = position[axis];
            }
        }
    }
    resident_bytes += vertex_count * sizeof(*vertices) + element_count * sizeof(*indices);
    return NULL;
}

static int16_t model_short(const uint8_t bytes[2])
{
    return (int16_t)((uint32_t)bytes[0] * 256 + bytes[1]);
}

static bool raw_material_state(uint32_t material, VitaGraphicsState *state, uint32_t *object, float uv_scale[2])
{
    const uint32_t flags = word(material);
    const uint32_t desc = word(material + 8);
    const uint32_t render = word(material + 12);
    if ((flags & ~UINT32_C(0x0e)) || !desc || !render) return raw_reject(WORLD_OLD_MATERIAL_FLAGS);
    const uint32_t mode = word(render + 0x18) | word(render + 0x1c);
    // Supported pod materials use the same opaque blend and depth mode with
    // the N64 framebuffer-read bit. Leave lighting, reflection and alpha
    // variants on the original path.
    const bool track = general_course_track && catalog_building && !pod_catalog_building;
    const bool cutout = (mode == UINT32_C(0xc8104979) || mode == UINT32_C(0xc8104978)) && track && !cutout_old;
    const bool edge = mode == UINT32_C(0xc8112078) && (pod_catalog_building || (track && !edge_old));
    if (mode != UINT32_C(0xc8112038) && !cutout && !edge) return raw_reject(WORLD_OLD_RENDER_MODE);

    const uint32_t spec = word(desc + 0x1c);
    const uint32_t wrap = spec ? word(spec) : 0;
    if (wrap & UINT32_C(0x22000000)) return raw_reject(WORLD_OLD_TEXTURE_WRAP);
    uv_scale[0] = 1.0f / (wrap & UINT32_C(0x10000000) ? 8192.0f : 4096.0f);
    uv_scale[1] = 1.0f / (wrap & UINT32_C(0x01000000) ? 8192.0f : 4096.0f);
    const uint32_t texture = word(desc + 0x38);
    if (!texture || word(texture + MATERIAL_CEL_COUNT) != 1)
        return raw_reject(texture ? WORLD_OLD_TEXTURE_CELS : WORLD_OLD_MATERIAL_FLAGS);
    const uint32_t system = word(texture + MATERIAL_TEXTURES);
    if (!system || !(*object = word(system + SYSTEM_TEXTURE_SOURCE))) return raw_reject(WORLD_OLD_MATERIAL_FLAGS);

    *state = (VitaGraphicsState){
        .depth_test = true, .depth_write = true, .depth_func = 4,
        .cull = flags & 8 ? 2 : 1, .texture_blend = 4,
        .address_u = 1, .address_v = 1, .min_filter = 2, .mag_filter = 2,
    };
    if (!win32_draw_world_texture(draw, *object, &state->texture)) {
        early_catalog_missing |= early_catalog_build;
        return raw_reject(WORLD_OLD_TEXTURE_ALPHA);
    }
    if (win32_draw_retained_opaque(draw, *object)) return true;
    if (!cutout || !win32_draw_retained_cutout(draw, *object)) return raw_reject(WORLD_OLD_TEXTURE_ALPHA);
    state->blend = true;
    state->src_blend = 5;
    state->dst_blend = 6;
    state->alpha_func = 6;  // not equal 0
    return true;
}

// The original decides by the converted faces, and they do not always follow the material: a mesh behind a two-sided one in its group is
// two-sided as well (0x44cc3f, the flags add up until its first conversion).
static bool cutout_face_state(uint32_t converted, VitaGraphicsState *state)
{
    enum { TWO_SIDED = 1, CLAMP_U = 4, CLAMP_V = 8, POINT = 0x10, FOG = 0x100, TURNED = 0x800,
        KNOWN = TWO_SIDED | CLAMP_U | CLAMP_V | POINT | FOG | TURNED };
    Mesh header;
    Face face;
    if (!read_world(converted + 0x44, &header, sizeof(header)) || !header.face_count || !header.faces
        || !read_world(header.faces, &face, sizeof(face)) || (face.flags & ~(unsigned)KNOWN) || header.tint[3] != 1.0f) return false;
    state->cull = face.flags & TWO_SIDED ? 1 : face.flags & TURNED ? 3 : 2;
    state->address_u = face.flags & CLAMP_U ? 3 : 1;
    state->address_v = face.flags & CLAMP_V ? 3 : 1;
    state->min_filter = state->mag_filter = face.flags & POINT ? 1 : 2;
    return true;
}

static bool raw_indices(const uint8_t command[8], unsigned corners, const uint16_t slots[32],
    uint16_t *indices, unsigned limit, unsigned *count)
{
    static const unsigned offsets[] = {1, 2, 3, 5, 6, 7};
    if (*count + corners > limit) return false;
    for (unsigned i = 0; i < corners; ++i) {
        const unsigned encoded = command[offsets[i]];
        if ((encoded & 1) || encoded >= 64 || slots[encoded / 2] == UINT16_MAX) return false;
        indices[(*count)++] = slots[encoded / 2];
    }
    return true;
}

static void compare_local_triangles(uint32_t converted, const VitaGraphicsVertex *vertices,
    const uint16_t *indices, unsigned elements)
{
    Mesh header;
    if (!read_world(converted + 0x44, &header, sizeof(header)) || header.mode != 4
        || !header.point_count || header.point_count > MAX_POINTS || header.face_count * 3 != elements) return;
    const float (*points)[3] = mapped(header.points, header.point_count * sizeof(*points));
    const Face *faces = mapped(header.faces, header.face_count * sizeof(*faces));
    if (!points || !faces) return;

    bool matching = true, reversed = true;
    for (unsigned i = 0; i < header.face_count && (matching || reversed); ++i) {
        if (faces[i].count != 3) return;
        const uint32_t *xyz = mapped(faces[i].xyz, 3 * sizeof(*xyz));
        if (!xyz || xyz[0] >= header.point_count || xyz[1] >= header.point_count || xyz[2] >= header.point_count)
            return;
        for (unsigned j = 0; j < 3; ++j) {
            const VitaGraphicsVertex *v = &vertices[indices[3*i+j]];
            const unsigned k = j == 0 ? 0 : 3 - j;
            matching &= !memcmp(points[xyz[j]], v, 3 * sizeof(float));
            reversed &= !memcmp(points[xyz[k]], v, 3 * sizeof(float));
        }
    }
    ++raw_compared;
    raw_matching += matching;
    raw_reversed += !matching && reversed;
    raw_unmatched += !(matching || reversed);
}

static void record_raw_geometry(ResidentMesh *mesh, const VitaGraphicsVertex *vertices, unsigned points,
    const uint16_t *indices, unsigned elements)
{
    for (unsigned i = 0; i < points; ++i) {
        const float position[3] = {vertices[i].x, vertices[i].y, vertices[i].z};
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (!i || position[axis] < mesh->raw_bounds.lower[axis]) mesh->raw_bounds.lower[axis] = position[axis];
            if (!i || position[axis] > mesh->raw_bounds.upper[axis]) mesh->raw_bounds.upper[axis] = position[axis];
        }
    }
    if (!catalog_occlusion || cutout_state(&mesh->state)) return;  // nothing hides behind a fence
    for (unsigned i = 0; i < elements; i += 3) {
        WorldSceneTriangle wall;
        for (unsigned corner = 0; corner < 3; ++corner) {
            const VitaGraphicsVertex *v = &vertices[indices[i + corner]];
            wall.vertex[corner][0] = v->x;
            wall.vertex[corner][1] = v->y;
            wall.vertex[corner][2] = v->z;
        }
        // Prefer wide vertical rock or masonry faces to the track surface.
        const float (*v)[3] = wall.vertex;
        const float ax = v[1][0] - v[0][0], ay = v[1][1] - v[0][1], az = v[1][2] - v[0][2];
        const float bx = v[2][0] - v[0][0], by = v[2][1] - v[0][1], bz = v[2][2] - v[0][2];
        const float area = fabsf(ay * bz - az * by) + fabsf(az * bx - ax * bz);
        if (area < 2048.0f || area <= 2.0f * fabsf(ax * by - ay * bx)) continue;
        for (unsigned slot = 0; slot < WALLS_PER_MESH; ++slot) {
            if (area <= mesh->wall_area[slot]) continue;
            for (unsigned j = WALLS_PER_MESH - 1; j > slot; --j) {
                mesh->walls[j] = mesh->walls[j - 1];
                mesh->wall_area[j] = mesh->wall_area[j - 1];
            }
            mesh->wall_area[slot] = area;
            mesh->walls[slot] = wall;
            break;
        }
    }
}

// 09.54: Display lists of large track meshes did not fit the decode buffers (512 points, 1536 indices) and sent the whole
// mesh to the old path (reason display_list; Ando: one mesh with 606 faces, ≈ 133 old faces per frame on average).
// Such a mesh now decodes a second time into heap buffers for RAW_POINT_LIMIT points. The GPU upload of a static mesh
// is synchronous, so the buffers are free again afterwards. Marker world-raw-small: the old limit.
typedef struct {
    VitaGraphicsVertex *vertices;
    uint16_t *indices;
    unsigned point_limit, element_limit;
    bool too_large;  // a limit of these buffers rejected the list, not its content
    unsigned vertex_count, element_count, commands;
    uint8_t failed_command;
} RawBuffers;

static bool raw_too_large(RawBuffers *buffers)
{
    buffers->too_large = true;
    return raw_reject(WORLD_OLD_DISPLAY_LIST);
}

static bool decode_raw_into(ResidentMesh *mesh, uint32_t address, uint32_t source, uint32_t material,
    RawBuffers *buffers)
{
    VitaGraphicsState state;
    uint32_t texture;
    float uv_scale[2];
    if (!source) return raw_reject(WORLD_OLD_MESH_MISSING);
    if (word(address + 0x3c) >> 16) return raw_reject(WORLD_OLD_MESH_FLAGS);
    if (!raw_material_state(material, &state, &texture, uv_scale)) return false;
    uint8_t tag[3];
    if (!read_world(source, tag, sizeof(tag))) return raw_reject(WORLD_OLD_MESH_MISSING);
    const bool converted = !memcmp(tag, "aes", sizeof(tag));
    const bool cutout = cutout_state(&state);
    if (cutout && (!converted || !cutout_face_state(source, &state))) return raw_reject(WORLD_OLD_FACE_ALPHA);
    const uint32_t list = converted ? word(source + 10) : source;
    if (!list || list > UINT32_MAX - buffers->element_limit * 8) return raw_reject(WORLD_OLD_DISPLAY_LIST);

    VitaGraphicsVertex *const vertices = buffers->vertices;
    uint16_t *const indices = buffers->indices;
    uint16_t slots[32];
    memset(slots, 0xff, sizeof(slots));
    unsigned vertex_count = 0, element_count = 0;
    for (unsigned i = 0; i < buffers->element_limit; ++i) {
        uint8_t command[8];
        buffers->commands = i;
        buffers->vertex_count = vertex_count;
        buffers->element_count = element_count;
        if (!read_world(list + i * sizeof(command), command, sizeof(command))) return raw_reject(WORLD_OLD_DISPLAY_LIST);
        buffers->failed_command = command[0];
        switch (command[0]) {
            case 0x01: {
                const unsigned count = ((unsigned)model_short(command + 1) >> 4) & 255u;
                const unsigned end = command[3] >> 1;
                if (!count || end < count || end > 32) return raw_reject(WORLD_OLD_DISPLAY_LIST);
                if (vertex_count + count > buffers->point_limit) return raw_too_large(buffers);
                uint32_t input;
                memcpy(&input, command + 4, sizeof(input));
                uint8_t points[32][16];
                if (!read_world(input, points, count * sizeof(points[0]))) return raw_reject(WORLD_OLD_DISPLAY_LIST);
                for (unsigned j = 0; j < count; ++j) {
                    const uint8_t *v = points[j];
                    if (v[15] != 255) return raw_reject(WORLD_OLD_VERTEX_ALPHA);
                    slots[end - count + j] = vertex_count;
                    vertices[vertex_count++] = (VitaGraphicsVertex){
                        .x = model_short(v), .y = model_short(v + 2), .z = model_short(v + 4),
                        .reciprocal_w = -1.0f, .u = model_short(v + 8) * uv_scale[0], .v = model_short(v + 10) * uv_scale[1],
                        .diffuse = UINT32_C(0xff000000) | (uint32_t)v[12] << 16 | (uint32_t)v[13] << 8 | v[14],
                    };
                }
                break;
            }
            case 0x03:
                break;
            case 0x05:
            case 0x06:
                if (element_count + (command[0] == 0x05 ? 3u : 6u) > buffers->element_limit)
                    return raw_too_large(buffers);
                if (!raw_indices(command, command[0] == 0x05 ? 3 : 6, slots, indices, buffers->element_limit,
                        &element_count))
                    return raw_reject(WORLD_OLD_DISPLAY_LIST);
                break;
            case 0xdf:
                if (converted && element_count) compare_local_triangles(source, vertices, indices, element_count);
                if (force_two_sided || course_default) state.cull = 1;
                else if (flip_winding && state.cull > 1) state.cull = state.cull == 2 ? 3 : 2;
                if (!element_count) return raw_reject(WORLD_OLD_DISPLAY_LIST);
                if (cutout) {
                    ++cutout_meshes;
                    cutout_faces += element_count / 3;
                }
                const bool retained = catalog_building
                    ? vita_graphics_retain_static_mesh(&mesh->buffer, vertices, vertex_count, indices, element_count)
                    : vita_graphics_retain_mesh(&mesh->buffer, vertices, vertex_count, indices, element_count);
                if (!retained) return raw_reject(WORLD_OLD_CAPACITY);
                mesh->source = address;
                if (general_course_track || ordered_pod_blocks)
                    read_world(material, mesh->raw_material, sizeof(mesh->raw_material));
                mesh->object = texture;
                mesh->state = state;
                mesh->points = vertex_count;
                mesh->elements = element_count;
                mesh->raw = true;
                remember_pod_geometry(mesh, vertices, vertex_count, indices, element_count);
                record_raw_geometry(mesh, vertices, vertex_count, indices, element_count);
                resident_bytes += vertex_count * sizeof(*vertices) + element_count * sizeof(*indices);
                return true;
            default:
                return raw_reject(WORLD_OLD_DISPLAY_LIST);
        }
    }
    return raw_too_large(buffers);
}

static bool decode_raw(ResidentMesh *mesh, uint32_t address, uint32_t source, uint32_t material)
{
    VitaGraphicsVertex vertices[MAX_POINTS];
    uint16_t indices[MAX_ELEMENTS];
    RawBuffers small = {.vertices = vertices, .indices = indices, .point_limit = MAX_POINTS, .element_limit = MAX_ELEMENTS};
    if (decode_raw_into(mesh, address, source, material, &small)) return true;
    RawBuffers large = {.point_limit = RAW_POINT_LIMIT, .element_limit = RAW_ELEMENT_LIMIT};
    bool decoded = false;
    if (small.too_large && !raw_small) {
        large.vertices = malloc(RAW_POINT_LIMIT * sizeof(*large.vertices));
        large.indices = malloc(RAW_ELEMENT_LIMIT * sizeof(*large.indices));
        decoded = large.vertices && large.indices && decode_raw_into(mesh, address, source, material, &large);
        free(large.vertices);
        free(large.indices);
        if (decoded) ++raw_large_meshes;
        else {
            // Not again on every visit of the group.
            ++raw_large_failed;
            mesh->old_reason = retain_reason;
            mesh->source = address;
            mesh->rejected = true;
        }
    }
    if (report && raw_list_logged < RAW_LIST_LOG_LIMIT && (small.too_large || retain_reason == WORLD_OLD_DISPLAY_LIST)) {
        ++raw_list_logged;
        fprintf(report, "world_raw_list mesh=%08" PRIx32 " too_large=%u command=%02x commands=%u vertices=%u"
            " elements=%u large=%u large_vertices=%u large_elements=%u large_reason=%u\n", address, small.too_large,
            small.failed_command, small.commands, small.vertex_count, small.element_count, decoded,
            decoded ? mesh->points : large.vertex_count, decoded ? mesh->elements : large.element_count,
            decoded ? 0u : (unsigned)retain_reason);
    }
    return decoded;
}

static unsigned mesh_cache_slot(uint32_t address)
{
    const uint32_t key = address ^ (address >> 16);
    return (key * UINT32_C(2654435761)) >> cache_shift;
}

static const char *retain_refusal;  // why the last retain() failed (decode's reason)

// 10.50: a slot of a menu scene's entry that no menu scene has used for MENU_REUSE_FRAMES scenes takes a new mesh (menu walk
// only). The menu reloads its models on each change of screen (new pod generation, the old entries are never found again);
// without this the cache filled up after a few changes. The buffers go back through the render thread in command order, far
// behind their last draw; release_meshes (GPU wait and all buffers) stays reserved for the race (09.26: in the menu the flip
// failed afterwards).
static void clear_menu_slot(ResidentMesh *mesh)
{
    if (mesh->buffer.count) vita_graphics_release_mesh(&mesh->buffer);
    free(mesh->pod_geometry);
    light_corners[mesh - cache].source = 0;
    const uint64_t bytes = (uint64_t)mesh->points * sizeof(VitaGraphicsVertex) + (uint64_t)mesh->elements * sizeof(uint16_t);
    resident_bytes = resident_bytes > bytes ? resident_bytes - bytes : 0;
    memset(mesh, 0, sizeof(*mesh));
    ++cache_epoch;
}

static void reuse_menu_slot(ResidentMesh *mesh)
{
    clear_menu_slot(mesh);
    ++menu_stats.reused;
}

static ResidentMesh *retain_decode(ResidentMesh *mesh, uint32_t address, uint32_t source, uint32_t material, bool live)
{
    retain_reason = WORLD_OLD_CATALOG_OTHER;
    if (general_course_track && material)
        return decode_raw(mesh, address, source, material) ? mesh : NULL;
    if (!menu_static_decoding && (raw_requested || course_default) && decode_raw(mesh, address, source, material)) return mesh;
    uint8_t tag[3];
    if (!read_world(source, tag, sizeof(tag)) || memcmp(tag, "aes", sizeof(tag))) {
        retain_refusal = "unconverted";  // 10.50: the original converts it at its first draw
        return NULL;
    }
    Mesh stored;
    const Mesh *local = mapped_span(source + 0x44, sizeof(*local), &stored);
    if (!local && read_world(source + 0x44, &stored, sizeof(stored))) local = &stored;
    const char *reason = local ? decode(mesh, source, local, live) : "mesh_unmapped";
    retain_refusal = reason;
    if (reason) {
        if (local && logged_rejects++ < 32) {
            const Face *first = mapped(local->faces, sizeof(Face));
            const uint32_t material = first ? first->material : 0;
            const uint32_t system = material ? word(material + MATERIAL_TEXTURES) : 0;
            fprintf(report, "world_native_reject reason=%s model=%08" PRIx32 " mode=%u light=%u points=%u uv=%u faces=%u"
                " first_flags=%08" PRIx32 " first_geometry=%u first_light=%" PRId32
                " first_corners=%u first_material=%08" PRIx32 " alpha=%.3f first_cel=%" PRIu32
                " material_cels=%" PRIu32 " texture=%08" PRIx32 "\n",
                reason, source, local->mode, local->lighting, local->point_count, local->texel_count, local->face_count,
                first ? first->flags : 0, first ? first->geometry : 0, first ? first->lighting : 0,
                first ? first->count : 0, material, (double)local->tint[3], first ? first->cel : 0,
                material ? word(material + MATERIAL_CEL_COUNT) : 0, system ? word(system + SYSTEM_TEXTURE_SOURCE) : 0);
        }
        if (!strcmp(reason, "texture_upload") || !strcmp(reason, "buffer_upload")) return NULL;
        // Marker scene-counters: translucent faces name the class; otherwise the raw path's reason stays.
        if (!strcmp(reason, "face_alpha")) retain_reason = WORLD_OLD_FACE_ALPHA;
        mesh->old_reason = retain_reason;
        mesh->refusal = reason;
        mesh->source = address;
        mesh->rejected = true;
        return NULL;
    }
    mesh->source = address;
    return mesh;
}

// A slot taken over must not become empty again: entries behind it in the probe order would not be found any more.
// Key 1 never occurs (pod keys carry a mesh address), the next menu walk may take the slot again.
static void keep_menu_slot(ResidentMesh *mesh)
{
    ++cache_epoch;
    mesh->source = 1;
    mesh->generation = UINT32_MAX;
    mesh->menu_entry = true;
    mesh->rejected = true;
    mesh->last_frame = retain_frame - MENU_REUSE_FRAMES;
}

// 10.56: check values and serial of a new decode, also of a rejected one (a later check finds it stale just the same).
static void note_decode(ResidentMesh *mesh)
{
    mesh->origin = retain_expect;
    mesh->origin_texture = retain_expect_texture;
    if (!++decode_serial) ++decode_serial;
    mesh->serial = decode_serial;
    mesh->decoded_frame = retain_frame;
    retain_decoded = true;
}

// 10.56: a twin (second placement of a lit mesh, relight_pod_mesh) belongs to the decode of its base entry.
static uint32_t menu_twin_origin(const ResidentMesh *base)
{
    return ((base->origin ^ base->serial) * UINT32_C(2654435761)) | 1;
}

// 10.56: decodes the current guest data into the slot of a stale menu entry; the key, its place in the probe order and the number
// of such decodes stay. The old buffers go back through the render thread in command order as in reuse_menu_slot, behind the
// draws of earlier scenes; menu_stale makes sure that no draw of this scene uses them.
static ResidentMesh *menu_redecode(ResidentMesh *slot, uint32_t address, uint32_t source, uint32_t material, bool live)
{
    const uint32_t generation = slot->generation;
    const uint8_t redecodes = slot->menu_redecodes < UINT8_MAX ? slot->menu_redecodes + 1 : UINT8_MAX;
    if (!slot->menu_entry) {
        // An entry of the last race (its catalogues name it): the next race load releases everything, as in retain.
        menu_reused_race = true;
        ++menu_stats.reused_race;
    }
    clear_menu_slot(slot);
    slot->generation = generation;
    slot->last_frame = retain_frame;
    slot->menu_entry = true;
    slot->menu_redecodes = redecodes;
    ResidentMesh *const result = retain_decode(slot, address, source, material, live);
    note_decode(slot);
    if (!slot->source) keep_menu_slot(slot);
    return result;
}

// 10.56: a found menu entry whose check values differ from the current guest data is never drawn as it is. It is decoded again in
// its slot, unless a draw of this scene already uses the slot (busy: this placement stays with the original) or the slot was
// decoded again too often (limit: data that change all the time stay with the original, as menu_animated does for the signature).
static ResidentMesh *menu_stale(ResidentMesh *slot, unsigned kind, uint32_t address, uint32_t source, uint32_t material, bool live)
{
    const bool busy = retain_previous_frame == retain_frame;
    const bool limit = !busy && slot->menu_redecodes >= MENU_REDECODE_LIMIT;
    if (report && menu_stats.stale_lines < MENU_STALE_LINES) {
        // The first ones of each screen visit: what the entry held and what the guest has now at its address.
        ++menu_stats.stale_lines;
        Mesh header = {0};
        (void)read_world(source + 0x44, &header, sizeof(header));
        fprintf(report, "menu_models_stale screen=%" PRId32 " key=%08" PRIx32 " kind=%s age=%u rejected=%u old_vertices=%u"
            " old_object=%08" PRIx32 " old_texture=%08" PRIx32 " new_texture=%08" PRIx32 " new_points=%u new_faces=%u"
            " redecodes=%u busy=%u\n", menu_models_screen, address, menu_stale_names[kind], retain_frame - slot->decoded_frame,
            slot->rejected, slot->points, slot->object, slot->origin_texture, retain_expect_texture, header.point_count,
            header.face_count, slot->menu_redecodes, busy);
    }
    retain_decoded = false;
    if (busy || limit) {
        ++*(busy ? &menu_stats.stale_busy : &menu_stats.stale_limit);
        retain_reason = WORLD_OLD_CATALOG_OTHER;
        retain_refusal = "stale";
        return NULL;
    }
    ++menu_stats.stale[kind];
    return menu_redecode(slot, address, source, material, live);
}

// 11.21 (Punkt 61): how far retain() searches for the pod meshes of a walk (retain_coarse_pod): slots looked at per lookup.
// 11.22: retain_rejected: the last retain() returned NULL for a slot marked rejected (found or just decoded so); such a refusal stays
// until the slot is cleared (cache_epoch), others (unconverted, capacity, upload, stale) may pass later.
static bool pod_probe_counting, retain_rejected;
static struct {
    uint64_t lookups, probes;
    unsigned most;
} pod_probes;

static void note_pod_probes(unsigned probes)
{
    if (!pod_probe_counting) return;
    ++pod_probes.lookups;
    pod_probes.probes += probes;
    if (probes > pod_probes.most) pod_probes.most = probes;
}

static ResidentMesh *retain(uint32_t address, uint32_t source, uint32_t material, bool live)
{
    // The low bits distinguish different retained representations of the same mesh. Pod representations (low bits
    // 1-3: decoded, flat, twin) belong to the current pod generation (09.27/09.28). 10.50: in the menu walk all of them
    // (the menu reloads rooms and figures, a new model may come to the address of an old one).
    const uint32_t generation = (address & 3) || menu_walk ? pod_generation : 0;
    const unsigned first = mesh_cache_slot(address);
    ResidentMesh *mesh = NULL, *reusable = NULL;
    retain_decoded = retain_rejected = false;
    // 10.54: once the cache was full in this menu scene, a miss looks at the first slots only (10.50: 1024 probes for each of up
    // to 290 meshes per picture after a race). The race searches as far as an entry can lie (11.95).
    const unsigned probes = menu_walk && menu_cache_full && cache_probes > MENU_FULL_PROBES ? MENU_FULL_PROBES : cache_probes;
    unsigned i;
    for (i = 0; i < probes; ++i) {
        ResidentMesh *slot = &cache[(first + i) & (cache_slots - 1)];
        if (slot->source == address && slot->generation == generation) {
            note_pod_probes(i + 1);
            // 10.56: every use in a menu scene counts, also that of a twin (relight_pod_mesh, outside the walk). 10.54 counted the
            // walk only: a twin in use every picture became reusable after 8 scenes, and a later walk of the same scene could
            // release the buffer a staged draw of this scene still named.
            retain_previous_frame = slot->last_frame;
            if (menu_models_scene) slot->last_frame = retain_frame;
            if (retain_expect && (slot->origin != retain_expect || slot->origin_texture != retain_expect_texture)) {
                const unsigned kind = (address & 3) == 3 ? MENU_STALE_TWIN
                    : slot->origin != retain_expect ? MENU_STALE_GEOMETRY : MENU_STALE_TEXTURE;
                return menu_stale(slot, kind, address, source, material, live);
            }
            retain_reason = slot->old_reason;
            retain_refusal = slot->refusal;
            retain_rejected = slot->rejected;
            return slot->rejected ? NULL : slot;
        }
        if (!slot->source) {
            mesh = slot;
            break;
        }
        // 10.54: after a race its track and pods fill the cache until the next race load (10.50: 1024/1024 in the menus after
        // the race, every new menu mesh fell back). In a menu walk the race is over; its entries count as menu scenes do.
        // 10.59: also for the twins of a menu scene (relight_pod_mesh): every use in a menu scene renews last_frame (10.56), so a
        // slot this scene uses is never taken. After a race the full cache refused every twin (shared=20 failed=20).
        if (menu_models_scene && !reusable && retain_frame - slot->last_frame >= MENU_REUSE_FRAMES) reusable = slot;
    }
    note_pod_probes(i < probes ? i + 1 : probes);
    // A reusable slot on the way goes before the empty one at its end, so that the menu does not fill the cache.
    if (reusable) {
        if (!reusable->menu_entry) {
            menu_reused_race = true;
            ++menu_stats.reused_race;
        }
        reuse_menu_slot(reusable);
        mesh = reusable;
    }
    if (!mesh) {
        ++frame.capacity;
        ++cache_refused;
        retain_reason = WORLD_OLD_CAPACITY;
        retain_refusal = "capacity";
        if (menu_walk) menu_cache_full = true;
        return NULL;
    }
    mesh->generation = generation;
    mesh->last_frame = retain_frame;
    mesh->menu_entry = menu_walk || preview_scene;
    ResidentMesh *const result = retain_decode(mesh, address, source, material, live);
    note_decode(mesh);
    const unsigned away = ((unsigned)(mesh - cache) - first) & (cache_slots - 1);
    if (mesh->source && away > cache_farthest) cache_farthest = away;
    if (reusable && !mesh->source) keep_menu_slot(mesh);
    retain_rejected = !result && mesh->source == address && mesh->rejected;
    return result;
}

static bool static_material(uint32_t material)
{
    if (!track_animations_valid || word(material + 4)) return false;
    for (unsigned i = 0; i < animated_material_count; ++i) {
        if (animated_materials[i] == material) return false;
    }
    return true;
}

static void use_group(uint32_t address, const Node *node, const uint32_t *meshes,
    const VitaMeshProjection *view)
{
    ++frame.candidates;
    float spare_box[6];
    const float *box = mapped_span(address + 0x1c, 6 * sizeof(*box), spare_box);
    if (!box || (!catalog_building && replaced_count == MAX_GROUPS) || !node->count) {
        ++frame.fallback;
        return;
    }

    for (unsigned axis = 0; axis < 3; ++axis) {
        if (!isfinite(box[axis]) || !isfinite(box[axis + 3]) || box[axis] > box[axis + 3]) {
            ++frame.fallback;
            return;
        }
    }
    if (!whole_groups && !catalog_building) {
        float maximum_depth = -INFINITY;
        for (unsigned corner = 0; corner < 8; ++corner) {
            const float x = box[corner & 1 ? 3 : 0], y = box[corner & 2 ? 4 : 1], z = box[corner & 4 ? 5 : 2];
            const float *m = view->matrix;
            maximum_depth = fmaxf(maximum_depth, m[1] * x + m[4] * y + m[7] * z + m[10]);
        }
        if (!isfinite(maximum_depth) || maximum_depth <= frustum.near_y) {
            ++frame.fallback;
            return;
        }
    }
    const unsigned before = native_mesh_count;
    bool all_raw = true;
    for (unsigned i = 0; i < node->count; ++i) {
        const uint32_t raw = meshes[i];
        const uint32_t converted = raw ? word(raw + 0x30) : 0;
        const uint32_t material = raw ? word(raw) : 0;
        if (!converted || !material) {
            ++frame.missing;
            ++frame.fallback_meshes;
            continue;
        }
        // The vertex streams still need the original normal-based lighting,
        // animated texture offsets, and mirrored winding for these materials.
        ResidentMesh *mesh = (word(material) & 0xd1u) || (general_course_track && !static_material(material))
            ? NULL : retain(raw, converted, material, false);
        if (!mesh || native_mesh_count == MAX_NATIVE_MESHES
            || !win32_draw_world_texture(draw, mesh->object, &mesh->state.texture)) {
            ++frame.unsupported;
            ++frame.fallback_meshes;
            if (old_reasons && catalog_building) {
                note_old_mesh(raw, address, (word(material) & 0xd1u) ? WORLD_OLD_MATERIAL_D1
                    : general_course_track && !static_material(material) ? WORLD_OLD_ANIMATED
                    : !mesh ? retain_reason : native_mesh_count == MAX_NATIVE_MESHES ? WORLD_OLD_CAPACITY
                    : WORLD_OLD_TEXTURE_ALPHA, 0);
            }
            continue;
        }
        const unsigned packet = native_mesh_count++;
        native_mesh[packet].group = address;
        native_mesh[packet].mesh = raw;
        native_mesh[packet].original_mesh = converted;
        native_mesh[packet].material = material;
        native_mesh[packet].source_slot = i;
        native_mesh[packet].object = mesh->object;
        native_mesh[packet].state = mesh->state;
        native_mesh[packet].buffer = mesh->buffer;
        native_mesh[packet].resident = mesh;
        native_mesh[packet].view = *view;
        if (general_course_track && !read_world(raw + 8, &native_mesh[packet].original_bounds,
                sizeof(native_mesh[packet].original_bounds))) {
            --native_mesh_count;
            ++frame.unsupported;
            if (old_reasons && catalog_building) note_old_mesh(raw, address, WORLD_OLD_MESH_MISSING, 0);
            continue;
        }
        if (old_reasons && catalog_building) note_old_mesh(raw, address, OLD_CAPABLE, packet);
        native_mesh[packet].elements = mesh->elements;
        native_mesh[packet].colors = 0;
        native_mesh[packet].translucent = false;
        native_mesh[packet].bypassed = false;
        native_mesh[packet].raw = mesh->raw;
        all_raw &= mesh->raw;
    }
    const unsigned adopted = native_mesh_count - before;
    if (adopted) ++frame.adopted;
    if (adopted != node->count) {
        ++frame.fallback;
    } else if (!catalog_building && whole_groups && all_raw) {
        replaced[replaced_count++] = (WorldGroup){address, before, adopted};
    }
    if (catalog_building && adopted && scene_catalog->group_count < MAX_GROUPS) {
        for (unsigned i = 0; i < scene_catalog->group_count; ++i) {
            if (scene_catalog->groups[i].span.address == address) {
                // Multiple paths to one node leave the original path authoritative.
                scene_catalog->groups[i].complete = false;
                native_mesh_count = before;
                return;
            }
        }
        CatalogGroup *group = &scene_catalog->groups[scene_catalog->group_count++];
        *group = (CatalogGroup){.span = {address, before, adopted}, .complete = adopted == node->count && all_raw};
        memcpy(group->bounds.lower, box, sizeof(group->bounds.lower));
        memcpy(group->bounds.upper, box + 3, sizeof(group->bounds.upper));
        if (catalog_occlusion && group->complete) {
            group->raw_bounds = native_mesh[before].resident->raw_bounds;
            for (unsigned i = before + 1; i < native_mesh_count; ++i) {
                const WorldSceneBox *bounds = &native_mesh[i].resident->raw_bounds;
                for (unsigned axis = 0; axis < 3; ++axis) {
                    group->raw_bounds.lower[axis] = fminf(group->raw_bounds.lower[axis], bounds->lower[axis]);
                    group->raw_bounds.upper[axis] = fmaxf(group->raw_bounds.upper[axis], bounds->upper[axis]);
                }
            }
        }
    }
}

typedef enum { WALK_OTHER, WALK_TRACK, WALK_PODS } WorldBranch;

static int select_lod(uint32_t address, unsigned count, bool transformed)
{
    if (!count || count > 8) return -1;
    if (!transformed) return 0;
    const float *limits = mapped(address + sizeof(Node), 8 * sizeof(*limits));
    const float *threshold = mapped(LOD_THRESHOLD, sizeof(*threshold));
    if (!limits || !threshold || *threshold < limits[0]) return -1;
    unsigned i = 1;
    while (i < 8 && limits[i] != -1.0f && limits[i] < *threshold) ++i;
    return i <= count ? (int)i - 1 : -1;
}

static void walk(uint32_t address, unsigned level, uint32_t exact, uint32_t any, const VitaMeshProjection *view,
    uint32_t track, WorldBranch category, bool transformed, bool special)
{
    if (!address || level == MAX_LEVELS || frame.visits == MAX_VISITS) return;
    Node stored;
    const Node *node = mapped(address, sizeof(*node));
    ++frame.visits;
    frame.state_bytes += sizeof(*node);
    if (!node && read_world(address, &stored, sizeof(stored))) node = &stored;
    if (!node || (node->flags & exact) != exact || !(node->flags & any) || node->count > MAX_CHILDREN) return;
    if (address == track) category = WALK_TRACK;
    if (address == POD_ROOT) category = WALK_PODS;
    frame.track_nodes += category == WALK_TRACK;
    frame.pod_nodes += category == WALK_PODS;
    frame.other_nodes += category == WALK_OTHER;
    special |= (node->settings & 5) != 0;
    uint32_t edges[MAX_CHILDREN];
    const size_t edge_bytes = node->count * sizeof(edges[0]);
    const uint32_t *children = mapped(node->children, edge_bytes);
    if (!children && read_world(node->children, edges, edge_bytes)) children = edges;
    if (!children) return;
    frame.state_bytes += node->count * sizeof(*children);
    if (node->type == TRACK_GROUP) {
        if (catalog_building && catalog_path_count < MAX_VISITS) catalog_paths[catalog_path_count++] = address;
        if (catalog_building && category == WALK_TRACK) {
            ++scene_catalog->source_groups;
            scene_catalog->source_meshes += node->count;
        }
        if (category == WALK_TRACK && (special || transformed) && old_reasons && catalog_building)
            note_old_group_meshes(address, node, WORLD_OLD_TRANSFORMED);
        if (category == WALK_TRACK && !special && !transformed) use_group(address, node, children, view);
        else if (category == WALK_PODS) ++frame.old_pods;
        else ++frame.old_effects;
        return;
    }
    VitaMeshProjection placed;
    int choice = -1;
    switch (node->type) {
        case BRANCH:
            break;
        case SELECTOR:
            choice = (int32_t)word(address + sizeof(*node));
            break;
        case LOD:
            ++frame.lod;
            choice = select_lod(address, node->count, transformed);
            if (choice < 0) return;
            break;
        case TRANSFORM:
        case PIVOT: {
            float matrix[12];
            if (!read_world(address + sizeof(*node), matrix, sizeof(matrix))) return;
            frame.state_bytes += sizeof(matrix);
            if (node->type == PIVOT && (node->flags3 & 0x10)) {
                float pivot[3];
                if (!read_world(address + sizeof(*node) + sizeof(matrix), pivot, sizeof(pivot))) return;
                for (unsigned axis = 0; axis < 3; ++axis) {
                    matrix[9 + axis] += pivot[axis]
                        - (matrix[axis] * pivot[0] + matrix[3 + axis] * pivot[1] + matrix[6 + axis] * pivot[2]);
                }
                frame.state_bytes += 3 * sizeof(*pivot);
            }
            placed = *view;
            mesh_transform_matrix(placed.matrix, view->matrix, matrix);
            view = &placed;
            transformed = true;
            break;
        }
        default:
            ++frame.transform;
            return;
    }
    if (choice == -1) {
        for (unsigned i = 0; i < node->count; ++i) {
            walk(children[i], level + 1, exact, any, view, track, category, transformed, special);
        }
    } else if (choice >= 0 && (unsigned)choice < node->count) {
        walk(children[choice], level + 1, exact, any, view, track, category, transformed, special);
    }
}

static void build_static_track_catalog(void)
{
    unsigned dynamic = 0, incomplete = 0, capacity_groups = 0, capacity_meshes = 0;
    for (unsigned i = 0; i < track_tree_nodes; ++i) {
        const TrackTreeNode *entry = &track_tree[i];
        const Node *node = &entry->header;
        if (node->type != TRACK_GROUP) continue;
        ++scene_catalog->source_groups;
        scene_catalog->source_meshes += node->count;
        if (entry->dynamic || (node->settings & 0x0d)) {
            ++dynamic;
            if (old_reasons) note_old_group_meshes(entry->address, node, WORLD_OLD_DYNAMIC_GROUP);
            continue;
        }
        uint32_t spare_meshes[MAX_CHILDREN];
        const uint32_t *meshes = node->count > MAX_CHILDREN ? mapped(node->children, node->count * sizeof(*meshes))
            : mapped_span(node->children, node->count * sizeof(*meshes), spare_meshes);
        const unsigned before = native_mesh_count, groups = scene_catalog->group_count;
        if (node->count > MAX_NATIVE_MESHES - before || groups == MAX_GROUPS) {
            ++capacity_groups;
            capacity_meshes += node->count;
            if (old_reasons) note_old_group_meshes(entry->address, node, WORLD_OLD_CAPACITY);
            continue;
        }
        if (meshes && node->count) use_group(entry->address, node, meshes, &camera);
        if (scene_catalog->group_count == groups || !scene_catalog->groups[groups].complete) {
            ++incomplete;
            if (scene_catalog->group_count == groups || !partial_track) {
                native_mesh_count = before;
                scene_catalog->group_count = groups;
                continue;
            }
        }
        scene_catalog->groups[groups].unique = true;
        scene_catalog->track_groups[i] = groups + 1;
    }
    fprintf(report, "world_static_catalog load=%u source_groups=%u prepared_groups=%u dynamic=%u incomplete=%u"
        " source_meshes=%u retained_meshes=%u capacity_groups=%u capacity_meshes=%u"
        " catalog_ram=%" PRIu32 " resident_bytes=%" PRIu64 " raw_large=%u raw_large_failed=%u cutout_meshes=%u cutout_faces=%u\n", loaded_race,
        scene_catalog->source_groups, scene_catalog->group_count, dynamic, incomplete, scene_catalog->source_meshes,
        native_mesh_count, capacity_groups, capacity_meshes, (uint32_t)sizeof(*scene_catalog), (uint64_t)resident_bytes,
        raw_large_meshes, raw_large_failed, cutout_meshes, cutout_faces);
}

static void submit_scene_plan(void);

static bool predict_root_clip(WorldCullFrustum *frustum)
{
    const float (*camera_rows)[4] = mapped(SCENE_CLIP_CAMERA, 16 * sizeof(float));
    const float *origin = mapped(SCENE_CLIP_ORIGIN, 3 * sizeof(float));
    const uint32_t *shift = mapped(SCENE_CLIP_ORIGIN_SHIFT, sizeof(*shift));
    WorldRootClipFrustum predicted;
    _Static_assert(sizeof(predicted) == sizeof(*frustum), "GOG local clip matrix");
    if (!camera_rows || !origin || !shift || !world_root_clip_predict(camera_rows, origin, *shift != 0, &predicted))
        return false;
    memcpy(frustum, &predicted, sizeof(*frustum));
    return true;
}

// Point 22 diagnostic (marker popin-watch, 09.59): the game shows only the track sections named by the camera's section mask
// (swrObjcMan +0x2ac, set every frame from the pod's place on the course). Every track group that enters or leaves the scene
// tree (mask, selector or LOD choice, not the view pyramid) while it lies in the picture is a pop-in; its view depth and size
// against the fog end show whether the original hides it.
static uint8_t popin_shown[TRACK_TREE_NODES];
static unsigned popin_load, popin_lines;
static uint32_t popin_mask;

static void mark_shown_groups(unsigned id, unsigned depth, uint8_t *shown)
{
    if (!id || depth == MAX_LEVELS) return;
    const unsigned node = id - 1;
    const Node *live = mapped(track_tree[node].address, sizeof(*live));
    if (!live || (live->flags & scene_plan.exact) != scene_plan.exact || !(live->flags & scene_plan.any)) return;
    const Node *header = &track_tree[node].header;
    if (header->type == TRACK_GROUP) {
        shown[node] = 1;
        return;
    }
    const unsigned edge = track_tree[node].first_child;
    if (edge == UINT32_MAX) return;
    const TrackNodeInput *input = &scene_plan.track_nodes[node];
    const int choice = input->valid ? input->choice : -1;
    if (choice < -1 || choice >= (int)header->count) return;
    const unsigned first = choice >= 0 ? (unsigned)choice : 0, end = choice >= 0 ? first + 1 : header->count;
    for (unsigned i = first; i < end; ++i) mark_shown_groups(track_tree_children[edge + i], depth + 1, shown);
}

// View depth of the nearest corner in front of the camera; false if the box lies outside the picture.
static bool box_in_picture(const WorldSceneBox *box, float *nearest, float *pixels)
{
    const float *m = camera.matrix;
    const WorldSceneCamera *view = &scene_plan.raster;
    bool side[4] = {true, true, true, true}, front = false;
    float diagonal = 0.0f;
    *nearest = INFINITY;
    for (unsigned corner = 0; corner < 8; ++corner) {
        const float p[] = {corner & 1 ? box->upper[0] : box->lower[0], corner & 2 ? box->upper[1] : box->lower[1],
            corner & 4 ? box->upper[2] : box->lower[2]};
        const float x = m[0]*p[0] + m[3]*p[1] + m[6]*p[2] + m[9];
        const float y = m[1]*p[0] + m[4]*p[1] + m[7]*p[2] + m[10];
        const float z = m[2]*p[0] + m[5]*p[1] + m[8]*p[2] + m[11];
        front |= y > view->near_plane;
        side[0] &= x < y * view->min_x;
        side[1] &= x > y * view->max_x;
        side[2] &= z < y * view->min_z;
        side[3] &= z > y * view->max_z;
        *nearest = fminf(*nearest, y);
    }
    if (!front || side[0] || side[1] || side[2] || side[3]) return false;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float length = box->upper[axis] - box->lower[axis];
        diagonal += length * length;
    }
    *nearest = fmaxf(*nearest, 0.0f);
    *pixels = sqrtf(diagonal) / fmaxf(*nearest, 1.0f) * camera.focal;
    return true;
}

static void watch_popins(void)
{
    static uint8_t shown[TRACK_TREE_NODES];
    memset(shown, 0, sizeof(shown));
    mark_shown_groups(track_root_id, 0, shown);
    if (popin_load == loaded_race) {
        unsigned count[2] = {0}, hidden[2] = {0};
        float nearest[2] = {INFINITY, INFINITY}, size[2] = {0};
        uint32_t group[2] = {0};
        for (unsigned i = 0; i < track_tree_nodes; ++i) {
            if (shown[i] == popin_shown[i]) continue;
            const unsigned gone = !shown[i];
            float depth, pixels;
            if (!track_tree[i].bounds_valid || !box_in_picture(&track_tree[i].bounds, &depth, &pixels)) {
                ++hidden[gone];
                continue;
            }
            ++count[gone];
            if (depth < nearest[gone]) {
                nearest[gone] = depth;
                size[gone] = pixels;
                group[gone] = track_tree[i].address;
            }
        }
        if ((count[0] || count[1] || popin_mask != scene_plan.any) && popin_lines < 2000) {
            ++popin_lines;
            fprintf(report, "world_popin load=%u tick=%u mask=%08" PRIx32 " before=%08" PRIx32 " in=%u in_depth=%.0f"
                " in_pixels=%.0f in_group=%08" PRIx32 " in_outside=%u out=%u out_depth=%.0f out_pixels=%.0f out_group=%08"
                PRIx32 " out_outside=%u fog_end=%.0f\n", loaded_race, catalog_tick, scene_plan.any, popin_mask, count[0],
                count[0] ? (double)nearest[0] : 0.0, (double)size[0], group[0], hidden[0], count[1],
                count[1] ? (double)nearest[1] : 0.0, (double)size[1], group[1], hidden[1], (double)scene_fog.fog_end);
        }
    }
    popin_load = loaded_race;
    popin_mask = scene_plan.any;
    memcpy(popin_shown, shown, sizeof(popin_shown));
}

static void start_catalog_scene(uint32_t root, uint32_t track, uint32_t exact, uint32_t any, uint32_t camera_address)
{
    unsigned view = 0;
    while (view < catalog_count) {
        const WorldCatalog *candidate = &catalogs[view];
        if (candidate->track == track && (general_course_track
                || (candidate->root == root && candidate->exact == exact && candidate->any == any)))
            break;
        ++view;
    }
    const bool rebuild = view == catalog_count;
    join_scene_plan();
    if (rebuild && view == MAX_CATALOG_VIEWS) {
        view = 0;
        for (unsigned i = 1; i < catalog_count; ++i) {
            if (catalogs[i].last_use < catalogs[view].last_use) view = i;
        }
        // Only the table is recycled. Frame packets carry copied handles and
        // the resident geometry stays alive until the level is released.
        fprintf(report, "world_catalog_evict load=%u tick=%u view=%u any=%08" PRIx32
            " next_any=%08" PRIx32 "\n", loaded_race, catalog_tick, view, catalogs[view].any, any);
        memset(catalog_early_logged[view], 0, sizeof(catalog_early_logged[view]));
    } else if (rebuild) {
        ++catalog_count;
    }
    scene_catalog = &catalogs[view];
    scene_catalog->last_use = ++catalog_use;
    if (rebuild) {
        scene_catalog->root = root;
        scene_catalog->track = track;
        scene_catalog->exact = exact;
        scene_catalog->any = any;
        scene_catalog->group_count = scene_catalog->mesh_count = 0;
        scene_catalog->source_groups = scene_catalog->source_meshes = 0;
        catalog_path_count = 0;
        memset(scene_catalog->track_groups, 0, sizeof(scene_catalog->track_groups));
        catalog_building = true;
        if (general_course_track) build_static_track_catalog();
        else walk(root, 0, exact, any, &camera, track, WALK_OTHER, false, false);
        catalog_building = false;
        for (unsigned i = 0; !general_course_track && i < scene_catalog->group_count; ++i) {
            CatalogGroup *group = &scene_catalog->groups[i];
            if (catalog_cpu2) {
                const unsigned node = track_tree_lookup[track_lookup(group->span.address)];
                if (node) scene_catalog->track_groups[node - 1] = i + 1;
            }
            unsigned uses = 0;
            for (unsigned path = 0; path < catalog_path_count; ++path)
                uses += catalog_paths[path] == group->span.address;
            group->unique = uses == 1 && frame.visits < MAX_VISITS;
            fprintf(report, "world_catalog_group load=%u view=%u index=%u address=%08" PRIx32
                " meshes=%u complete=%u unique=%u\n", loaded_race, view, i, group->span.address,
                group->span.count, group->complete, group->unique);
        }
        scene_catalog->mesh_count = native_mesh_count;
        memcpy(scene_catalog->meshes, native_mesh, native_mesh_count * sizeof(*native_mesh));
        for (unsigned i = 0; i < native_mesh_count; ++i) scene_catalog->meshes[i].catalog_index = i;
        native_mesh_count = 0;
        fprintf(report, "world_catalog_load load=%u tick=%u view=%u track=%08" PRIx32 " root=%08" PRIx32
            " exact=%08" PRIx32 " any=%08" PRIx32 " camera=%08" PRIx32
            " groups=%u meshes=%u resident_bytes=%" PRIu64 "\n",
            loaded_race, catalog_tick, view, track, root, exact, any, camera_address,
            scene_catalog->group_count, scene_catalog->mesh_count, (uint64_t)resident_bytes);
    }
    if (!scene_catalog->group_count) return;

    scene_plan.camera = (WorldSceneCamera){
        .near_plane = camera.near_plane, .far_plane = camera.far_plane,
        .min_x = frustum.min_x, .max_x = frustum.max_x, .min_z = frustum.min_z, .max_z = frustum.max_z,
    };
    memcpy(scene_plan.camera.matrix, camera.matrix, sizeof(camera.matrix));
    if (!world_scene_camera_valid(&scene_plan.camera)) return;
    scene_plan.raster = scene_plan.camera;
    scene_plan.near_clip = scene_plan.camera;
    scene_plan.near_clip.far_plane = INFINITY;
    // The legacy frustum bounds are not a substitute for the actual 640x480
    // projection. Leave two pixels on every edge in addition to the 3D margin.
    // In widescreen the visible game screen extends by the wide margin on each side.
    const float wide = vita_graphics_wide_margin();
    scene_plan.raster.min_x = (-2.0f - wide - camera.center[0]) / camera.focal;
    scene_plan.raster.max_x = (642.0f + wide - camera.center[0]) / camera.focal;
    scene_plan.raster.min_z = (camera.center[1] - 482.0f) / camera.focal;
    scene_plan.raster.max_z = (camera.center[1] + 2.0f) / camera.focal;
    scene_plan.projection = camera;
    scene_plan.projection.far_plane = 0.0f;
    scene_plan.direct_gxm = terrain_replay == WORLD_REPLAY_CATALOG_GXM
        || (terrain_replay == WORLD_REPLAY_DEFAULT && catalog_mode == CATALOG_GXM);
    scene_plan.catalog = scene_catalog;
    scene_plan.exact = exact;
    scene_plan.any = any;
    scene_plan.producer_end = 0;
    scene_plan.scene_id = ++catalog_scene_id;
    scene_plan.tick = catalog_tick;
    scene_plan.load = loaded_race;
    scene_plan.wait = 0;
    scene_plan.cpu2_track = catalog_cpu2 && track_root_id && track_tree_root == track && track_triggers_valid;
    if (scene_plan.cpu2_track) {
        const uint64_t began = diagnostic_clock();
        const bool lod_enabled = word(SCENE_LOD_ENABLED) != 0;
        scene_plan.track_root_id = track_root_id;
        scene_plan.copied_nodes = track_tree_nodes;
        for (unsigned i = 0; i < track_tree_nodes; ++i) {
            const TrackTreeNode *entry = &track_tree[i];
            const Node *live = mapped(entry->address, sizeof(*live));
            TrackNodeInput *input = &scene_plan.track_nodes[i];
            *input = (TrackNodeInput){.choice = -1};
            if (!live || (live->settings & 0x0d) || live->type != entry->header.type
                || live->count != entry->header.count || live->children != entry->header.children) continue;
            input->valid = true;
            input->flags = live->flags;
            if (live->type == SELECTOR) {
                const int32_t choice = (int32_t)word(entry->address + sizeof(*live));
                input->choice = choice >= -1 && choice < (int32_t)live->count ? choice : -2;
            } else if (live->type == LOD) {
                const int choice = select_lod(entry->address, live->count, lod_enabled);
                input->choice = choice >= 0 ? choice : -2;
            }
        }
        scene_plan.snapshot_us = diagnostic_clock() - began;
        if (popin_watch) watch_popins();
    }
    scene_adopted = scene_scheduled_meshes = scene_missing = scene_groups = 0;
    scene_occluded = scene_wall_count = 0;
    scene_first_join = 0;
    scene_group_hash = UINT32_C(2166136261);
    memset(scene_group_bits, 0, sizeof(scene_group_bits));
    if (keep_scene_nodes) {
        memset(track_draw_slots, 0, sizeof(track_draw_slots));
        memset(track_drawn_groups, 0, sizeof(track_drawn_groups));
    }
    if (partial_track) {
        memset(partial_validated, 0, sizeof(partial_validated));
        memset(partial_adopted, 0, sizeof(partial_adopted));
        partial_groups = partial_meshes = partial_faces = 0;
    }
    catalog_scene = true;
    scene_plan.predicted_clip = false;
    root_clip.available = track_root_early_clip && world_renderer_track_root_packets_enabled()
        && scene_plan.cpu2_track && !root_clip.failed && predict_root_clip(&root_clip.predicted);
    if (root_clip.available && root_clip.verified >= ROOT_CLIP_CHECKS) {
        scene_plan.original_frustum = root_clip.predicted;
        scene_plan.predicted_clip = true;
        submit_scene_plan();
    } else if (!general_course_track) submit_scene_plan();
}

static void submit_scene_plan(void)
{
    scene_plan.submitted = diagnostic_clock();
    plan_requested = true;
    scene_plan.inline_plan = race_view_serial_active() || race_tick_scene_worker_context();
    atomic_store_explicit(&plan_results_ready, false, memory_order_relaxed);
    if (scene_plan.inline_plan) {
        // The entire view already runs on the catalog worker's core.
        prepare_scene_plan();
        atomic_store_explicit(&plan_results_ready, true, memory_order_release);
        return;
    }
    atomic_store_explicit(&plan_inputs_ready, true, memory_order_release);
    if (plan_worker >= 0 && sceKernelSignalSema(plan_request, 1) >= 0) plan_pending = true;
    else prepare_scene_plan();
}

// The guest builds the local culling matrix lazily before the first track group test.
void world_renderer_track_clip_ready(uint32_t group)
{
    if (!general_course_track || !active || !catalog_scene || (plan_requested && !scene_plan.predicted_clip)
        || !scene_plan.cpu2_track || word(SCENE_TRANSFORM_DEPTH)) return;
    if (track_tree_root != scene_catalog->track) return;
    const unsigned id = track_tree_lookup[track_lookup(group)];
    WorldCullFrustum actual;
    if (!id || track_tree[id - 1].address != group || track_tree[id - 1].header.type != TRACK_GROUP
        || !world_cull_snapshot(guest, &actual)) return;
    if (root_clip.available) {
        const bool same = !memcmp(&actual, &root_clip.predicted, sizeof(actual));
        if (same) {
            ++root_totals.clip_equal;
            if (root_clip.verified < ROOT_CLIP_CHECKS) ++root_clip.verified;
        } else {
            ++root_totals.clip_different;
            root_clip.failed = true;
        }
        root_clip.available = false;
        if (scene_plan.predicted_clip && same) return;
    } else if (plan_requested) return;
    // Retire a speculative selection before changing its immutable matrix.
    join_scene_plan();
    scene_plan.predicted_clip = false;
    scene_plan.original_frustum = actual;
    submit_scene_plan();
}

static unsigned find_catalog_group(uint32_t address)
{
    for (unsigned i = 0; i < scene_catalog->group_count; ++i) {
        if (scene_catalog->groups[i].unique && scene_catalog->groups[i].span.address == address) return i;
    }
    return scene_catalog->group_count;
}

static bool catalog_mesh_matches(const NativeMesh *source)
{
    if (word(source->mesh) != source->material || word(source->mesh + 0x30) != source->original_mesh)
        return false;
    if (!general_course_track) return !(word(source->material) & 0xd1u);
    const uint32_t *live = mapped(source->material, sizeof(source->resident->raw_material));
    return live && !memcmp(live, source->resident->raw_material, sizeof(source->resident->raw_material));
}

static bool bind_catalog_texture(const NativeMesh *source, NativeMesh *target)
{
    // The material binding can be refreshed between frames. Resolve it on the context's producer.
    *target = *source;
    target->view = scene_plan.projection;
    target->bypassed = true;
    if (general_course_track && win32_draw_retained_texture(draw, target->object, target->state.texture))
        return true;
    return win32_draw_world_texture(draw, target->object, &target->state.texture)
        && (!general_course_track || win32_draw_retained_opaque(draw, target->object)
            || (cutout_state(&target->state) && win32_draw_retained_cutout(draw, target->object)));
}

static bool copy_catalog_mesh(const NativeMesh *source, NativeMesh *target)
{
    return catalog_mesh_matches(source) && bind_catalog_texture(source, target);
}

static void note_catalog_group(uint32_t address, unsigned index)
{
    if (track_audit && (catalog_tick == 8 || catalog_tick == 16 || catalog_tick == 72)) {
        const WorldGroup *span = &scene_catalog->groups[index].span;
        unsigned count = 0, faces = 0;
        for (unsigned i = span->first; i < span->first + span->count; ++i) {
            if (general_course_track && (scene_plan.partial_groups[index] && !keep_scene_nodes
                    ? !partial_adopted[i] : !scene_plan.selected_meshes[i])) continue;
            ++count;
            faces += scene_catalog->meshes[i].elements / 3;
        }
        fprintf(report, "world_track_group tick=%u group=%08" PRIx32 " selected=%u triangles=%u partial=%u\n",
            catalog_tick, address, count, faces, general_course_track && scene_plan.partial_groups[index]);
    }
    scene_group_bits[index / 32] |= UINT32_C(1) << (index % 32);
    ++scene_groups;
    scene_group_hash = (scene_group_hash ^ address) * UINT32_C(16777619);
}

static unsigned track_lookup(uint32_t address)
{
    unsigned slot = ((address >> 2) ^ (address >> 11)) % TRACK_TREE_LOOKUP;
    while (track_tree_lookup[slot] && track_tree[track_tree_lookup[slot] - 1].address != address)
        slot = (slot + 1) % TRACK_TREE_LOOKUP;
    return slot;
}

static unsigned cache_track_node(uint32_t address, unsigned depth)
{
    if (!address || depth == MAX_LEVELS) return 0;
    const unsigned slot = track_lookup(address);
    if (track_tree_lookup[slot]) {
        ++track_tree[track_tree_lookup[slot] - 1].references;
        return track_tree_lookup[slot];
    }
    if (track_tree_nodes == TRACK_TREE_NODES) return 0;
    Node node;
    if (!read_world(address, &node, sizeof(node))) return 0;
    const unsigned limit = general_course_track && node.type != TRACK_GROUP ? TRACK_BRANCH_LIMIT : MAX_CHILDREN;
    if (node.count > limit) return 0;
    const unsigned index = track_tree_nodes++;
    track_tree_lookup[slot] = index + 1;
    TrackTreeNode *entry = &track_tree[index];
    *entry = (TrackTreeNode){.address = address, .header = node, .first_child = UINT32_MAX, .references = 1};
    if (track_root_cull && node.type == TRACK_GROUP && address <= UINT32_MAX - sizeof(node)
        && read_world(address + sizeof(node), &entry->bounds, sizeof(entry->bounds))) {
        entry->bounds_valid = world_scene_box_valid(&entry->bounds);
    }
    if (node.type != BRANCH && node.type != SELECTOR && node.type != LOD) return index + 1;
    if (!node.count || node.count > TRACK_TREE_EDGES - track_tree_edges) return index + 1;
    const uint32_t *children = mapped(node.children, node.count * sizeof(*children));
    if (!children) return index + 1;
    entry->first_child = track_tree_edges;
    track_tree_edges += node.count;
    for (unsigned i = 0; i < node.count; ++i)
        track_tree_children[entry->first_child + i] = cache_track_node(children[i], depth + 1);
    return index + 1;
}

static void mark_dynamic_track_nodes(unsigned id)
{
    if (!id) return;
    TrackTreeNode *entry = &track_tree[id - 1];
    if (entry->dynamic) return;
    entry->dynamic = true;
    if (entry->first_child == UINT32_MAX) return;
    for (unsigned i = 0; i < entry->header.count; ++i)
        mark_dynamic_track_nodes(track_tree_children[entry->first_child + i]);
}

static bool protect_track_triggers(unsigned count)
{
    // The guest may stop registering descriptions when its table is full.
    // A missing or clipped table cannot prove a branch is static.
    if (count >= TRIGGER_CAPACITY || (!count && !general_course_track)) return false;
    if (!count) {
        fprintf(report, "world_cpu2_trigger_table load=%u descriptions=0 track_targets=0 rock_targets=0\n", loaded_race);
        return true;
    }
    const uint32_t *descriptions = mapped(TRIGGER_DESCRIPTIONS, count * sizeof(*descriptions));
    if (!descriptions) return false;
    unsigned guarded = 0, rocks = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t target;
        uint16_t type;
        const uint32_t description = descriptions[i];
        if (!description || description > UINT32_MAX - TRIGGER_TYPE - sizeof(type)
            || !read_world(description + TRIGGER_AFFECTED_NODE, &target, sizeof(target))
            || !read_world(description + TRIGGER_TYPE, &type, sizeof(type))) return false;
        if (!target) continue;
        const unsigned id = track_tree_lookup[track_lookup(target)];
        if (!id) continue;
        mark_dynamic_track_nodes(id);
        ++guarded;
        rocks += type == 202;
        fprintf(report, "world_cpu2_trigger_target load=%u type=%u node=%08" PRIx32 "\n", loaded_race, type, target);
    }
    fprintf(report, "world_cpu2_trigger_table load=%u descriptions=%u track_targets=%u rock_targets=%u\n",
        loaded_race, count, guarded, rocks);
    return true;
}

static bool protect_track_animations(unsigned count)
{
    animated_material_count = 0;
    if (count > TRACK_ANIMATION_CAPACITY) return false;
    if (!count) return true;
    const uint32_t *animations = mapped(TRACK_ANIMATIONS, count * sizeof(*animations));
    if (!animations) return false;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t type, target;
        if (!animations[i]) continue;
        if (animations[i] > UINT32_MAX - ANIMATION_TARGET - sizeof(target)
            || !read_world(animations[i] + ANIMATION_KIND, &type, sizeof(type))
            || !read_world(animations[i] + ANIMATION_TARGET, &target, sizeof(target))) return false;
        type &= 15;
        if (target && (type == 2 || type == 11 || type == 12)) animated_materials[animated_material_count++] = target;
    }
    fprintf(report, "world_static_animations load=%u total=%u texture_targets=%u\n",
        loaded_race, count, animated_material_count);
    return true;
}

static bool prepare_track_tree(uint32_t track, unsigned load)
{
    if (!track_tree_root) {
        track_tree_root = track;
        track_root_id = cache_track_node(track, 0);
        if (general_course_track) {
            for (unsigned i = 0; i < track_tree_nodes; ++i) {
                if (track_tree[i].references > 1 || (track_tree[i].header.settings & 0x0d))
                    mark_dynamic_track_nodes(i + 1);
            }
        }
        track_trigger_count = track_animation_count = UINT32_MAX;
        fprintf(report, "world_subtree_load load=%u root=%08" PRIx32 " nodes=%u child_links=%u\n",
            load, track, track_tree_nodes, track_tree_edges);
    }
    if (!catalog_cpu2) return true;
    const unsigned count = word(TRIGGER_COUNT);
    const unsigned animations = general_course_track ? word(TRACK_ANIMATION_COUNT) : UINT32_MAX;
    if (count != track_trigger_count || animations != track_animation_count) {
        join_scene_plan();
        if (count != track_trigger_count) {
            track_trigger_count = count;
            track_triggers_valid = protect_track_triggers(count);
            if (!track_triggers_valid) fprintf(report, "world_cpu2_trigger_fallback descriptions=%u\n", count);
        }
        if (general_course_track) {
            track_animation_count = animations;
            track_animations_valid = protect_track_animations(animations);
            catalog_count = catalog_use = 0;
            scene_catalog = NULL;
        }
    }
    return track_triggers_valid && (!general_course_track || track_animations_valid);
}

// The guest registries may get additional entries between model load and the
// first drivable frame. Only publish an early catalog with the same inputs.
static bool track_registry_signature(uint64_t *signature)
{
    const unsigned triggers = word(TRIGGER_COUNT), animations = word(TRACK_ANIMATION_COUNT);
    if (triggers > TRIGGER_CAPACITY || animations > TRACK_ANIMATION_CAPACITY) return false;
    const uint32_t *trigger = triggers ? mapped(TRIGGER_DESCRIPTIONS, triggers * sizeof(*trigger)) : NULL;
    const uint32_t *animation = animations ? mapped(TRACK_ANIMATIONS, animations * sizeof(*animation)) : NULL;
    if ((triggers && !trigger) || (animations && !animation)) return false;
    uint64_t hash = (uint64_t)triggers << 32 | animations;
    for (unsigned i = 0; i < triggers; ++i) {
        if (!trigger[i] || trigger[i] > UINT32_MAX - TRIGGER_TYPE - sizeof(uint16_t)) return false;
        uint32_t target;
        uint16_t type;
        if (!read_world(trigger[i] + TRIGGER_AFFECTED_NODE, &target, sizeof(target))
            || !read_world(trigger[i] + TRIGGER_TYPE, &type, sizeof(type))) return false;
        hash = (hash ^ ((uint64_t)target << 16 | type)) * UINT64_C(1099511628211);
    }
    for (unsigned i = 0; i < animations; ++i) {
        uint32_t kind = 0, target = 0;
        if (animation[i] && (animation[i] > UINT32_MAX - ANIMATION_TARGET - sizeof(target)
                || !read_world(animation[i] + ANIMATION_KIND, &kind, sizeof(kind))
                || !read_world(animation[i] + ANIMATION_TARGET, &target, sizeof(target)))) return false;
        kind &= 15;
        if (target && (kind == 2 || kind == 11 || kind == 12))
            hash = (hash ^ ((uint64_t)target << 32 | kind)) * UINT64_C(1099511628211);
    }
    *signature = hash;
    return true;
}

static bool static_catalog_idle(void)
{
    return ordered_scene_replay != 4 && general_course_track && catalog_cpu2 && !catalog_count
        && !native_mesh_count && !coarse_pod_count && !active && !plan_pending;
}

static bool prepare_static_catalog(unsigned load, uint32_t track, bool early)
{
    const uint64_t started = sceKernelGetSystemTimeWide();
    if (loaded_race != load) {
        if (loaded_race) release_meshes();
        loaded_race = load;
        frames = 0;
    }
    if (!prepare_track_tree(track, load)) return false;

    const uint64_t tree_done = sceKernelGetSystemTimeWide();
    scene_catalog = &catalogs[0];
    memset(scene_catalog, 0, sizeof(*scene_catalog));
    scene_catalog->track = track;
    early_catalog_build = early;
    early_catalog_missing = false;
    catalog_building = true;
    build_static_track_catalog();
    catalog_building = early_catalog_build = false;
    scene_catalog->mesh_count = native_mesh_count;
    memcpy(scene_catalog->meshes, native_mesh, native_mesh_count * sizeof(*native_mesh));
    for (unsigned i = 0; i < native_mesh_count; ++i) scene_catalog->meshes[i].catalog_index = i;
    native_mesh_count = 0;
    const bool ready = scene_catalog->group_count && !early_catalog_missing;
    const uint64_t finished = sceKernelGetSystemTimeWide();
    fprintf(report, "world_static_preload load=%u root=%08" PRIx32 " groups=%u meshes=%u us=%" PRIu64
        " tree_us=%" PRIu64 " total_us=%" PRIu64 " begin_us=%" PRIu64 " done_us=%" PRIu64
        " stage=%s ready=%u\n", load, track, scene_catalog->group_count, scene_catalog->mesh_count,
        finished - tree_done, tree_done - started, finished - started, started, finished,
        early ? "load" : "active", ready);
    return ready;
}

void world_renderer_preload_track(unsigned load, uint32_t root)
{
    if (!static_catalog_idle() || preloaded_track.load || root != word(TRACK_ROOT)) return;
    uint64_t registry;
    if (!root || !track_registry_signature(&registry)) return;
    if (prepare_static_catalog(load, root, true)) {
        preloaded_track.load = load;
        preloaded_track.root = root;
        preloaded_track.registry = registry;
        scene_catalog = NULL;
    } else {
        release_meshes();
        fprintf(report, "world_static_early_fallback load=%u reason=resources\n", load);
    }
}

void world_renderer_track_loaded(unsigned load)
{
    if (!static_catalog_idle()) return;
    const uint32_t track = word(TRACK_ROOT);
    if (!track) return;
    if (preloaded_track.load) {
        const uint64_t started = sceKernelGetSystemTimeWide();
        uint64_t registry;
        if (preloaded_track.load == load && loaded_race == load && preloaded_track.root == track
            && track_registry_signature(&registry) && registry == preloaded_track.registry) {
            preloaded_track.load = 0;
            scene_catalog = &catalogs[0];
            catalog_count = 1;
            fprintf(report, "world_static_early_ready load=%u root=%08" PRIx32 " groups=%u meshes=%u verify_us=%" PRIu64 "\n",
                load, track, scene_catalog->group_count, scene_catalog->mesh_count, sceKernelGetSystemTimeWide() - started);
            return;
        }
        release_meshes();
        fprintf(report, "world_static_early_fallback load=%u reason=generation_or_registry\n", load);
    }
    catalog_count = prepare_static_catalog(load, track, false);
}

void world_renderer_begin(uint32_t viewport, unsigned load, float limit)
{
    WORKER_SCOPE(WORKER_IN_WORLD_BEGIN);
    WORKER_CONTEXT(WORKER_CONTEXT_NONE);
    if (menu_models_scene) {
        // 10.50: a menu scene that never reached its end; its native meshes must not hold up the race (previous_scene_pending).
        menu_models_scene = preview_scene = active = false;
        menu_walk_stack = 0;
        coarse_pod_count = 0;
        partial_native_count = 0;
        preview_partial = false;
    }
    menu_order_live = false;
    if (!world_renderer_requested() || !load || !viewport) return;
    if (native_mesh_count || coarse_pod_count) {
        fputs("world_native_error=previous_scene_pending\n", report);
        native_mesh_count = coarse_pod_count = 0;
        requested = course_default = general_course_track = course_pods = default_boonta = false;
        return;
    }
    replaced_count = color_count = alpha_count = 0;
    catalog_scene = plan_requested = coarse_track_replaced = false;
    pod_root_seen = coarse_pod_scene = coarse_scene_drawn = false;
    coarse_actor_count = coarse_actor_adopted = coarse_actor_attempted = 0;
    early_pod_attempts = early_pod_rejects = early_pod_meshes = pod_fallbacks = 0;
    coarse_pod_count = coarse_pod_missing = coarse_pod_flat = 0;
    pod_leaf_groups = pod_leaf_removed = pod_leaf_triangles = pod_leaf_cached_meshes = 0;
    coarse_player_count = coarse_player_missing = coarse_player_flat = 0;
    memset(pod_lod_nodes, 0, sizeof(pod_lod_nodes));
    memset(pod_lod_changed, 0, sizeof(pod_lod_changed));
    memset(pod_lod_hidden, 0, sizeof(pod_lod_hidden));
    memset(pod_lod_highest, 0, sizeof(pod_lod_highest));
    memset(pod_mirrored_meshes, 0, sizeof(pod_mirrored_meshes));
    original_player_frame = original_player_request;
    original_player_request = false;
    if (pod_branch_trace && !pod_branch_file) {
        pod_branch_file = fopen("uma0:/Transfer/SW_RACER/pod-branches.txt", "w");
        if (!pod_branch_file) pod_branch_file = fopen("ux0:/data/SW_RACER/pod-branches.txt", "w");
        fprintf(report, "world_pod_branch_file=%s\n", pod_branch_file ? "open" : "failed");
        if (!pod_branch_file) pod_branch_trace = false;
    }
    // 10.17: also in single pictures of the start animation.
    static unsigned outside_frames;
    outside_frames = pods_outside_race ? outside_frames + 1 : 0;
    pod_branch_frame = (pod_branch_request || (pod_branch_trace && (outside_frames >= 30 && outside_frames <= 200 && outside_frames % 10 == 0))) && pod_branch_file;
    pod_branch_request = false;
    pod_branch_early_lines = pod_branch_draws = 0;
    order_active_draws = order_active_blend = order_early_draws = order_early_test = order_early_blend = 0;
    order_flush_reason = 0;
    player_order_reasons[0] += player_order_count - player_order_next;
    pod_light_reset();
    player_order_count = player_order_next = player_order_placed = player_order_original_draws = 0;
    player_pod_groups_out = glow_groups = 0;
    native_order_node = UINT32_MAX;
    native_order_placed = false;
    coarse_overlay_before = coarse_overlay_after = coarse_order_trigger = 0;
    coarse_hud_pass = menu_draw_due = false;
    coarse_culled_actors = coarse_culled_draws = hybrid_fallbacks = 0;
    hybrid_player_stack = player_effect_stack = partial_pod_stack = player_parts_stack = 0;
    player_parts_roots = player_parts_meshes = player_parts_nested = player_parts_native_nodes = 0;
    partial_pod_roots = partial_pod_attempts = partial_pod_meshes = partial_pod_skipped = partial_pod_double = 0;
    partial_native_count = 0;
    partial_near[0] = partial_near[2] = 0.0f;
    partial_near[1] = FLT_MAX;
    partial_collect = partial_native_overflow = false;
    player_effect_entries = player_effect_mask = skipped_exhaust_branches = player_shadow_skips = 0;
    coarse_player_root = 0;
    opaque_submitted = false;
    pod_root_stack = computed_stack = 0;
    pod_root_left = false;
    begin_single_parts();
    render_pod_scope = render_thread_pod_hierarchy_enabled() && !ordered_pod_blocks
        && !pod_leaf_batch_enabled && !coarse_actor_cull && !early_pod_cull
        && pod_effects_replay != WORLD_POD_EFFECTS_PLAYER_DEPTH;
    render_pod_pose_count = 0;
    pod_plan.published = pod_plan.join_us = pod_plan.adopt_us = 0;
    pod_plan.used = pod_plan.faces_used = pod_plan.late = 0;
    // The first independent pass handles original opaque track data.
    // Everything outside that subtree retains its original ordering and path.
    const uint32_t track = word(TRACK_ROOT);
    const uint32_t root = word(viewport + 0x168);
    const uint32_t current = word(CAMERA_REF);
    const uint32_t canvas = current ? word(current + 4) : 0;
    const uint32_t clip = current ? word(current + 0x48) : 0;
    const uint32_t project = current ? word(current + 0x50) : 0;
    const uint64_t started = diagnostic_clock();
    const bool matrix_ready = current && read_world(current + 8, camera.matrix, sizeof(camera.matrix));
    const bool center_ready = canvas && read_world(canvas + 8, camera.center, sizeof(camera.center));
    const bool clip_ready = read_world(clip, &frustum, sizeof(frustum));
    if (!root || !matrix_ready || !center_ready || !clip_ready || project != PROJECT_SQUARE) {
        if (logged_scene_rejects++ < 12) {
            fprintf(report, "world_native_scene_reject viewport=%08" PRIx32 " root=%08" PRIx32
                " camera=%08" PRIx32 " canvas=%08" PRIx32 " clip=%08" PRIx32 " project=%08" PRIx32
                " camera_ready=%u canvas_ready=%u clip_ready=%u\n",
                viewport, root, current, canvas, clip, project, matrix_ready, center_ready, clip_ready);
        }
        return;
    }
    if (!frames && loaded_race != load) {
        fprintf(report, "world_native_root root=%08" PRIx32 " track=%08" PRIx32
            " pod_root=%08" PRIx32 " exact=%08" PRIx32 " any=%08" PRIx32 "\n",
            root, track, (uint32_t)POD_ROOT, word(viewport + 0x158), word(viewport + 0x15c));
    }
    const uint64_t copied = diagnostic_clock();
    if (loaded_race != load) {
        if (loaded_race) release_meshes();
        loaded_race = load;
        frames = 0;
    }

    active = true;
    if (old_reasons) ++old_scene_id;
    scene_viewport = viewport;
    subtree_attempted = subtree_used = subtree_nodes = subtree_groups = subtree_hidden = subtree_meshes = 0;
    subtree_us = 0;
    cpu2_groups = cpu2_faces = cpu2_not_ready = cpu2_frustum_mismatch = cpu2_filtered_meshes = cpu2_plan_joins = 0;
    cpu2_select_us = 0;
    memset(&frame, 0, sizeof(frame));
    frame.started = started;
    frame.camera_us = copied - started;
    const uint32_t focal = word(current + 0x3c);
    memcpy(&camera.focal, &focal, sizeof(focal));
    camera.near_plane = frustum.near_y;
    camera.world_clip = true;
    camera.far_plane = isfinite(limit) ? limit : 0;
    // 09.47: at „Voll“ (no Vita limit) the native paths use the game's own far plane, or none, like the reference path.
    if ((ordered_track_blocks || !isfinite(limit)) && !camera.far_plane)
        camera.far_plane = frustum.far_enabled ? frustum.far_y : FLT_MAX;
    frame.state_bytes = sizeof(camera) + sizeof(frustum);
    if ((terrain_requested || course_default || general_course_track || course_pods) && isfinite(camera.focal)
        && camera.focal > 0 && frustum.near_y > 0) {
        const uint32_t exact = word(viewport + 0x158), any = word(viewport + 0x15c);
        const bool use_catalog = terrain_replay == WORLD_REPLAY_DEFAULT || terrain_replay == WORLD_REPLAY_CATALOG
            || terrain_replay == WORLD_REPLAY_CATALOG_GXM || terrain_replay == WORLD_REPLAY_CATALOG_OCCLUSION;
        coarse_pod_scene = !scene_original_pods && (course_pods || (original_coarse_track() && course_default && !original_pods))
            && track && camera.far_plane > camera.near_plane;
        coarse_view_exact = exact;
        coarse_view_any = any;
        if ((!original_coarse_track() || catalog_cpu2) && catalog_mode != CATALOG_OFF
            && (course_default || general_course_track) && use_catalog && track) {
            if (general_course_track && track_tree_root && track_tree_root != track) release_meshes();
            if (!preloaded_track.load && ((!catalog_subtrees && !catalog_cpu2) || prepare_track_tree(track, load))
                && ordered_scene_replay != 4) start_catalog_scene(root, track, exact, any, current);
        }
        if (!catalog_scene && (terrain_requested || course_default) && !original_coarse_track())
            walk(root, 0, exact, any, &camera, track, WALK_OTHER, false, false);
        if (catalog_scene && (coarse_track_legacy || coarse_track_replay_legacy)) {
            coarse_view_exact = exact;
            coarse_view_any = any;
        }
    }
    frame.traversal_us = diagnostic_clock() - copied;
}

static bool check_scene_occlusion(void)
{
    return catalog_occlusion
        && (terrain_replay == WORLD_REPLAY_DEFAULT || terrain_replay == WORLD_REPLAY_CATALOG_OCCLUSION);
}

static bool catalog_group_hidden(const CatalogGroup *group)
{
    if (!check_scene_occlusion()) return false;
    for (unsigned i = 0; i < scene_wall_count; ++i) {
        const NativeMesh *mesh = scene_wall_mesh[i];
        if (mesh->group == group->span.address) continue;
        const WorldSceneTriangle *wall = &mesh->resident->walls[scene_wall_index[i]];
        if (!world_scene_hidden(&scene_plan.camera, &group->raw_bounds, wall)) continue;
        if (occlusion_samples++ < 32) {
            const float *view = scene_plan.camera.matrix;
            fprintf(report, "world_catalog_occlusion scene=%u tick=%u hidden=%08" PRIx32
                " wall=%08" PRIx32 " mesh=%08" PRIx32 " material=%08" PRIx32
                " triangle=%u camera_translation=%.3f,%.3f,%.3f\n",
                scene_plan.scene_id, scene_plan.tick, group->span.address, mesh->group, mesh->mesh,
                mesh->material, scene_wall_index[i], (double)view[9], (double)view[10], (double)view[11]);
        }
        ++scene_occluded;
        return true;
    }
    return false;
}

static void record_scene_wall(const NativeMesh *mesh)
{
    if (!check_scene_occlusion() || !mesh->raw || mesh->state.cull != 1
        || !mesh->state.depth_test || !mesh->state.depth_write || !win32_draw_retained_opaque(draw, mesh->object)) return;
    for (unsigned wall = 0; wall < WALLS_PER_MESH; ++wall) {
        if (!mesh->resident->wall_area[wall] || scene_wall_count == MAX_SCENE_WALLS) break;
        scene_wall_mesh[scene_wall_count] = mesh;
        scene_wall_index[scene_wall_count++] = wall;
    }
}

#if VITA_GOG_WORLD_CULL
static bool cpu2_ready(void)
{
    if (!plan_requested || !scene_plan.cpu2_track || !atomic_load_explicit(&plan_results_ready, memory_order_acquire)) {
        ++cpu2_not_ready;
        return false;
    }
    return scene_plan.processor == 2 && scene_plan.load == loaded_race
        && scene_plan.catalog == scene_catalog && scene_plan.tick == catalog_tick;
}

static unsigned cpu2_group_index(uint32_t address)
{
    const unsigned node = track_tree_lookup[track_lookup(address)];
    const unsigned group = node ? scene_catalog->track_groups[node - 1] : 0;
    return group ? group - 1 : scene_catalog->group_count;
}

static bool cpu2_branch_ready(const TrackTreeNode *branch, unsigned first, unsigned children)
{
    for (unsigned i = first; i < children; ++i) {
        const unsigned id = track_tree_children[branch->first_child + i];
        const TrackNodePlan plan = id ? scene_plan.track_plan[id - 1] : TRACK_NODE_ORIGINAL;
        if (plan != TRACK_NODE_INACTIVE) return plan == TRACK_NODE_PACKET;
    }
    return false;
}

static bool cpu2_valid_group(unsigned index, const Node *live, bool allow_partial)
{
    if (index >= scene_catalog->group_count || !live
        || (scene_group_bits[index / 32] & (UINT32_C(1) << (index % 32))) || live->type != TRACK_GROUP || (live->settings & 0x0d)) return false;
    const CatalogGroup *group = &scene_catalog->groups[index];
    if (scene_plan.complete_groups[index]) {
        if (live->count != group->span.count) return false;
    } else {
        const unsigned id = track_tree_lookup[track_lookup(group->span.address)];
        if (!allow_partial || !scene_plan.partial_groups[index] || !id) return false;
        const Node *original = &track_tree[id - 1].header;
        if (live->count != original->count || live->children != original->children) return false;
    }
    const uint32_t *meshes = mapped(live->children, live->count * sizeof(*meshes));
    const WorldSceneBox *bounds = mapped(group->span.address + sizeof(*live), sizeof(*bounds));
    if (!meshes || !bounds || memcmp(bounds, &group->bounds, sizeof(*bounds)))
        return false;
    for (unsigned i = 0; i < group->span.count; ++i) {
        const NativeMesh *mesh = &scene_catalog->meshes[group->span.first + i];
        const unsigned slot = allow_partial ? mesh->source_slot : i;
        if (allow_partial && !scene_plan.selected_meshes[mesh->catalog_index]) continue;
        if (slot >= live->count || meshes[slot] != mesh->mesh || !catalog_mesh_matches(mesh)) return false;
        if (general_course_track) {
            const WorldSceneBox *mesh_bounds = mapped(mesh->mesh + 8, sizeof(*mesh_bounds));
            if (!mesh_bounds || memcmp(mesh_bounds, &mesh->original_bounds, sizeof(*mesh_bounds))) return false;
        }
    }
    return true;
}

static bool cpu2_meshes_selected(const WorldGroup *span, const WorldCullFrustum *cull, bool check_sides)
{
    // A group can use the GPU clipper only when the legacy bounds and masks
    // select the same complete mesh sequence. Any uncertain member falls back.
    for (unsigned i = 0; i < span->count; ++i) {
        const NativeMesh *mesh = &scene_catalog->meshes[span->first + i];
        const WorldSceneBox *bounds = mapped(mesh->mesh + 8, sizeof(*bounds));
        if (!bounds || !world_scene_box_valid(bounds)) return false;
        const float (*box)[3] = (const float (*)[3])bounds;
        if ((check_sides && !world_cull_group_visibility(cull, box, false))
            || (catalog_cpu2_clip ? world_cull_group_beyond_far(cull, box) : world_cull_group_crosses_far(cull, box))) return false;
    }
    return true;
}

// Marker scene-counters: the first check of cpu2_valid_group() or cpu2_meshes_selected() that failed.
static unsigned cpu2_group_old_reason(unsigned index, const Node *live, bool allow_partial)
{
    if (index >= scene_catalog->group_count) return WORLD_OLD_CATALOG_OTHER;
    if (!live || (scene_group_bits[index / 32] & (UINT32_C(1) << (index % 32))) || live->type != TRACK_GROUP)
        return WORLD_OLD_LIVE_STATE;
    if (live->settings & 0x0d) return WORLD_OLD_DYNAMIC_GROUP;
    if (scene_plan.complete_groups[index]) return WORLD_OLD_LIVE_STATE;
    if (!scene_plan.partial_groups[index]) return WORLD_OLD_NOT_PLANNED;
    return allow_partial ? WORLD_OLD_LIVE_STATE : WORLD_OLD_GROUP_INCOMPLETE;
}

static unsigned cpu2_selection_old_reason(const WorldGroup *span, const WorldCullFrustum *cull, bool check_sides)
{
    for (unsigned i = 0; i < span->count; ++i) {
        const NativeMesh *mesh = &scene_catalog->meshes[span->first + i];
        const WorldSceneBox *bounds = mapped(mesh->mesh + 8, sizeof(*bounds));
        if (!bounds || !world_scene_box_valid(bounds)) return WORLD_OLD_MESH_STATE;
        const float (*box)[3] = (const float (*)[3])bounds;
        if (check_sides && !world_cull_group_visibility(cull, box, false)) return WORLD_OLD_NOT_SELECTED;
        if (catalog_cpu2_clip ? world_cull_group_beyond_far(cull, box) : world_cull_group_crosses_far(cull, box))
            return WORLD_OLD_FAR_PLANE;
    }
    return WORLD_OLD_CATALOG_OTHER;
}

static void cpu2_count_faces(unsigned first, unsigned count)
{
    for (unsigned i = first; i < first + count; ++i) cpu2_faces += native_mesh[i].elements / 3;
}

bool world_renderer_prepare_track_records(uint32_t address, unsigned visibility)
{
    WORKER_SCOPE(WORKER_IN_RECORDS);
    if (!track_record_packets || track_root_packets || !general_course_track || !active || !catalog_scene || !visibility
        || visibility > 2 || !word(SCENE_BOUNDS_ENABLED) || word(SCENE_TRANSFORM_DEPTH)
        || word(MIRROR_MODE) || word(SCENE_DRAW_MODE) || (word(SCENE_FACE_FLAGS) & 0x602)
        || !cpu2_ready() || track_records.next_count || ordered_scene_replay) return false;
    const unsigned index = cpu2_group_index(address);
    if (index >= scene_catalog->group_count || !scene_plan.complete_groups[index]
        || scene_plan.original_visibility[index] != visibility) return false;
    const WorldGroup *group = &scene_catalog->groups[index].span;
    WorldCullFrustum frustum;
    if (!cpu2_valid_group(index, mapped(address, sizeof(Node)), false)
        || !world_cull_snapshot(guest, &frustum)
        || memcmp(&frustum, &scene_plan.original_frustum, sizeof(frustum))) return false;
    unsigned count = 0;
    const unsigned first = track_records.mesh_count;
    for (unsigned slot = 0; slot < group->count; ++slot) {
        const unsigned key = group->first + slot;
        if (!scene_plan.selected_meshes[key]) continue;
        const NativeMesh *source = &scene_catalog->meshes[key];
        NativeMesh mesh;
        const uint16_t *attachment = mapped(source->mesh + 0x3e, sizeof(*attachment));
        if (first + count == TRACK_LEAF_RECORD_PACKETS || !attachment || *attachment
            || !world_scene_depth_inside(&scene_plan.camera, &source->resident->raw_bounds)
            || !bind_catalog_texture(source, &mesh)) {
            ++track_records.declined;
            return false;
        }
        track_records.meshes[first + count].slot = slot;
        track_records.meshes[first + count].triangles = mesh.elements / 3;
        track_records.meshes[first + count].draw = (RenderPodDraw){mesh.state, mesh.buffer, mesh.view};
        ++count;
    }
    if (!count || !static_track_reserve_scene_draws(count)) return false;
    track_records.group = address;
    track_records.next_count = count;
    return true;
}

bool world_renderer_attach_track_records(uint32_t group, uint32_t first_record)
{
    if (!track_records.next_count || track_records.group != group) return false;
    const unsigned first = track_records.mesh_count, count = track_records.next_count;
    if (!first_record || word(0x0050c0cc) || (word(0x00e996dc) & 0x2000)) goto cancel;
    for (unsigned i = first; i < first + count; ++i) {
        const uint32_t record = first_record + track_records.meshes[i].slot * TRACK_RECORD_WORDS * sizeof(uint32_t);
        const uint32_t *words = mapped(record, TRACK_RECORD_WORDS * sizeof(uint32_t));
        if (!words || words[0x88 / sizeof(uint32_t)] != UINT32_MAX || words[0x90 / sizeof(uint32_t)]) goto cancel;
        track_records.meshes[i].address = record;
    }
    track_records.mesh_count += count;
    track_records.next_count = 0;
    const unsigned index = cpu2_group_index(group);
    note_catalog_group(group, index);
    ++cpu2_groups;
    track_records.original_skipped += scene_catalog->groups[index].span.count;
    return true;
cancel:
    static_track_cancel_scene_draws(count);
    track_records.next_count = 0;
    ++track_records.declined;
    return false;
}

// Experiments that need the dispatcher at every node of the scene tree (race_tick.c worker_direct_allowed).
bool world_renderer_scene_records(void)
{
    return track_record_packets || track_root_packets || keep_scene_nodes;
}

bool world_renderer_track_records_pending(void)
{
    return track_records.next_count || track_records.mesh_count != track_records.first;
}

bool world_renderer_consume_track_record(uint32_t record)
{
    const unsigned first = track_records.first;
    if (first == track_records.mesh_count) return true;
    for (unsigned i = first; i < track_records.mesh_count; ++i) {
        if (track_records.meshes[i].address != record) continue;
        if (track_root_packets && i != first) return false;
        if (!static_track_enqueue_reserved_scene_draw(&track_records.meshes[i].draw,
                word(0x006930c8), scene_plan.scene_id, catalog_tick)) return false;
        track_records.meshes[i].address = 0;
        while (track_records.first < track_records.mesh_count && !track_records.meshes[track_records.first].address)
            ++track_records.first;
        ++track_records.queued;
        ++frame.bypassed_meshes;
        ++scene_scheduled_meshes;
        cpu2_faces += track_records.meshes[i].triangles;
        track_records.triangles += track_records.meshes[i].triangles;
        return true;
    }
    return true;
}

bool world_renderer_consume_track_siblings(uint32_t parent, uint32_t consumer, uint32_t *record,
    unsigned *index, unsigned *child_count)
{
    enum {
        CONSUMER_GLOBAL = 0x00df7ef8, CONSUMER_MASK = 0x24,
        MESH = 0x88 / 4, CHILDREN = 0x90 / 4, NEXT = 0x98 / 4
    };
    if (!track_root_drain || track_records.first == track_records.mesh_count
        || track_records.meshes[track_records.first].address != *record) return true;
    const uint32_t *owner = mapped(consumer, CONSUMER_MASK + sizeof(*owner));
    const uint32_t *root = mapped(parent, (CHILDREN + 1) * sizeof(*root));
    if (!owner || !root || word(CONSUMER_GLOBAL) != consumer || owner[CONSUMER_MASK / 4]
        || *index >= root[CHILDREN]) return true;

    // The original consumer only tests these two fields for a placeholder.
    // Stop at the first unpublished record and let the old loop handle it.
    const unsigned start = *index, count = root[CHILDREN];
    while (*index < count && track_records.first < track_records.mesh_count
        && track_records.meshes[track_records.first].address == *record) {
        const uint32_t *leaf = mapped(*record, (NEXT + 1) * sizeof(*leaf));
        if (!leaf || leaf[MESH] != UINT32_MAX || leaf[CHILDREN]) break;
        const uint32_t next = leaf[NEXT];
        if (!world_renderer_consume_track_record(*record)) return false;
        *record = next;
        ++*index;
    }
    if (*index > start) {
        *child_count = count;
        ++root_totals.drain_runs;
        root_totals.drain_records += *index - start;
    }
    return true;
}

bool world_renderer_track_root_drained(void)
{
    if (!track_root_packets || !track_records.root_blocks || track_records.mesh_count == track_records.queued)
        return true;
    fprintf(report, "world_track_root_error=unconsumed load=%u tick=%u scene=%u expected=%u queued=%u\n",
        loaded_race, catalog_tick, scene_plan.scene_id, track_records.mesh_count, track_records.queued);
    return false;
}

static bool queue_ordered_scene(const NativeMesh *meshes, unsigned count, bool world)
{
    for (unsigned i = 0; i < count; ++i) {
        VitaMeshProjection projection = meshes[i].view;
        projection.world_clip = world && ordered_track_gpu_far;
        projection.reciprocal_depth = projection.world_clip;
        if (projection.world_clip) {
            projection.far_plane = scene_plan.camera.far_plane;
            projection.uv_bias[0] = projection.uv_bias[1] = 0.0f;
        }
        ordered_scene_packets[i] = (RenderPodDraw){meshes[i].state, meshes[i].buffer, projection};
    }
    const bool queued = static_track_scene_enqueue(ordered_scene_packets, count, word(0x006930c8),
        catalog_scene ? scene_plan.scene_id : 0, catalog_tick, world);
    if (queued && world && ordered_track_gpu_far && catalog_tick <= 4) {
        const VitaMeshProjection *projection = &ordered_scene_packets[0].projection;
        fprintf(report, "world_scene_far_packet tick=%u scene=%u meshes=%u limit=%.3f near=%.3f reciprocal=%u\n",
            catalog_tick, scene_plan.scene_id, count, (double)projection->far_plane, (double)projection->near_plane,
            (unsigned)projection->reciprocal_depth);
    }
    return queued;
}

static uint16_t *track_draw_slot(uint32_t mesh)
{
    unsigned slot = ((mesh >> 2) ^ (mesh >> 13)) % TRACK_DRAW_SLOTS;
    while (track_draw_slots[slot]) {
        const unsigned handle = track_draw_slots[slot] & ~TRACK_DRAW_AMBIGUOUS;
        if (scene_catalog->meshes[handle - 1].original_mesh == mesh) break;
        slot = (slot + 1) % TRACK_DRAW_SLOTS;
    }
    return &track_draw_slots[slot];
}

static void register_track_draws(const WorldGroup *span)
{
    for (unsigned i = span->first; i < span->first + span->count; ++i) {
        if (!scene_plan.selected_meshes[i]) continue;
        uint16_t *slot = track_draw_slot(scene_catalog->meshes[i].original_mesh);
        if (*slot) *slot |= TRACK_DRAW_AMBIGUOUS;
        else *slot = i + 1;
    }
}

// The two pointers into the matrix ring behind a mesh group (node + 0x34). A plan may still be dropped, so it only makes sure they can be
// written. 11.86: in a race picture of CPU2 without opening their page (frame_image.h); then words is NULL.
typedef struct {
    uint32_t *words, address;
} GroupPointers;

static bool plan_group_pointers(uint32_t group, bool queue, GroupPointers *out)
{
    const uint32_t address = group + 0x34;
    *out = (GroupPointers){NULL, address};
    if (frame_image_early && frame_image_page(address) >= 0 && frame_image_page(address + 4) >= 0)
        return mapped(address, 2 * sizeof(uint32_t)) != NULL;
    // Test ownership before mapped_write, which records a bridge on a rejected private write (track_queue_write).
    if (queue && race_tick_scene_tail_producer() && !race_tick_scene_scratch_at(address, 2 * sizeof(uint32_t))) return false;
    return (out->words = race_tick_mapped_write(address, 2 * sizeof(uint32_t))) != NULL;
}

static void store_group_pointers(const GroupPointers *group, uint32_t model, uint32_t clip)
{
    if (group->words) {
        group->words[0] = model;
        group->words[1] = clip;
        return;
    }
    const uint32_t value[2] = {model, clip};
    const unsigned left = frame_image_store_early(group->address, model, clip);
    for (unsigned i = 0; i < 2; ++i) {
        if (!(left & 1u << i)) continue;
        uint32_t *const word = race_tick_mapped_write(group->address + 4 * i, sizeof(*word));  // covered by the image: never NULL
        if (word) *word = value[i];
    }
}

typedef struct {
    WorldCullFrustum cull;
    GroupPointers group_state[MAX_SUBTREE_GROUPS];
    uint16_t group_index[MAX_SUBTREE_GROUPS], mesh[MAX_NATIVE_MESHES];
    unsigned visited, groups, hidden, meshes, filtered;
    bool lod_enabled, depth_ready;
} TrackSubtree;

static bool stage_track_group(const TrackTreeNode *entry, TrackSubtree *trial)
{
    if (trial->groups == MAX_SUBTREE_GROUPS) return false;
    GroupPointers output;
    const bool writable = plan_group_pointers(entry->address, false, &output);
    const WorldSceneBox *bounds = mapped(entry->address + sizeof(Node), sizeof(*bounds));
    if (!writable || !bounds || !world_scene_box_valid(bounds)) return false;
    const float (*box)[3] = (const float (*)[3])bounds;
    const unsigned index = catalog_cpu2 ? cpu2_group_index(entry->address) : find_catalog_group(entry->address);
    if (index == scene_catalog->group_count) return false;
    const unsigned visibility = general_course_track ? scene_plan.original_visibility[index]
        : world_cull_group_beyond_far(&trial->cull, box) ? 0 : world_cull_group_visibility(&trial->cull, box, true);
    trial->group_state[trial->groups++] = output;
    const CatalogGroup *group = &scene_catalog->groups[index];
    if (!group->complete) return false;
    if (catalog_cpu2) {
        if (!visibility || !cpu2_valid_group(index, mapped(entry->address, sizeof(Node)), false)
            || (!catalog_cpu2_clip && !world_scene_depth_inside(&scene_plan.camera, bounds))
            || group->span.count > MAX_NATIVE_MESHES - native_mesh_count - trial->meshes
            || (!general_course_track && (visibility == 1 || catalog_cpu2_clip)
                && !cpu2_meshes_selected(&group->span, &trial->cull, visibility == 1))) return false;
        for (unsigned i = 0; i + 1 < trial->groups; ++i) {
            if (trial->group_index[i] == index) return false;
        }
        trial->group_index[trial->groups - 1] = index;
        for (unsigned i = group->span.first; i < group->span.first + group->span.count; ++i) {
            if (!general_course_track || scene_plan.selected_meshes[i]) trial->mesh[trial->meshes++] = i;
            else ++trial->filtered;
        }
        return true;
    }
    unsigned added = 0;
    for (unsigned i = 0; i < group->span.count; ++i) {
        const unsigned mesh = group->span.first + i;
        const NativeMesh *source = &scene_catalog->meshes[mesh];
        const WorldSceneBox *legacy = mapped(source->mesh + 8, sizeof(*legacy));
        if (!legacy || !world_scene_box_valid(legacy)) return false;
        const float (*legacy_box)[3] = (const float (*)[3])legacy;
        if (!catalog_mesh_matches(source)) return false;
        if (!visibility || world_cull_group_beyond_far(&trial->cull, legacy_box)
            || (visibility != 2 && !world_cull_group_visibility(&trial->cull, legacy_box, false))) {
            const bool outside = trial->depth_ready ? scene_plan.mesh_outside_raster[mesh]
                : world_scene_outside_raster(&scene_plan.raster, &source->resident->raw_bounds);
            if (outside) continue;
            if (subtree_detail_count < 24) {
                ++subtree_detail_count;
                fprintf(report, "world_subtree_visibility_fallback load=%u tick=%u group=%08" PRIx32
                    " mesh=%08" PRIx32 " group_visibility=%u\n", loaded_race, catalog_tick,
                    entry->address, source->mesh, visibility);
            }
            return false;
        }
        // Preserve the shared 05.72 near/far fallback. The GPU already clips
        // the sides for retained meshes submitted through the old branch.
        const bool depth_inside = trial->depth_ready ? scene_plan.mesh_inside_depth[mesh]
            : world_scene_depth_inside(&scene_plan.camera, &source->resident->raw_bounds);
        if (!depth_inside || world_cull_group_crosses_far(&trial->cull, legacy_box)
            || trial->meshes == MAX_NATIVE_MESHES - native_mesh_count) return false;
        trial->mesh[trial->meshes++] = mesh;
        ++added;
    }
    trial->hidden += !added;
    return true;
}

static bool stage_ordered_block(unsigned id, uint32_t address, TrackSubtree *trial)
{
    if (!address) return true;
    if (!id || track_tree[id - 1].address != address) return false;
    const TrackNodePlan plan = scene_plan.track_plan[id - 1];
    const TrackBlock *block = &scene_plan.blocks[id - 1];
    if (plan == TRACK_NODE_ORIGINAL || track_tree[id - 1].references != 1 || block->first >= block->end
        || block->end > scene_plan.block_nodes || block->active > MAX_SUBTREE_NODES - trial->visited)
        return false;
    for (unsigned i = block->first; i < block->end; ++i) {
        const unsigned key = scene_plan.preorder[i] - 1;
        const TrackTreeNode *entry = &track_tree[key];
        const Node *live = mapped(entry->address, sizeof(*live));
        const TrackNodeInput *input = &scene_plan.track_nodes[key];
        if (!live || !input->valid || entry->dynamic || entry->references != 1 || live->flags != input->flags || (live->settings & 0x0d)
            || live->type != entry->header.type || live->count != entry->header.count
            || live->children != entry->header.children) return false;
        if (scene_plan.track_plan[key] == TRACK_NODE_INACTIVE) continue;
        if (live->type == TRACK_GROUP) {
            if (!stage_track_group(entry, trial)) return false;
        } else if (live->type == BRANCH) {
            const uint32_t *children = mapped(live->children, live->count * sizeof(*children));
            if (!children || entry->first_child == UINT32_MAX) return false;
            for (unsigned j = 0; j < live->count; ++j) {
                const unsigned expected = track_tree_children[entry->first_child + j];
                if (children[j] != (expected ? track_tree[expected - 1].address : 0)) return false;
            }
        } else return false;
    }
    trial->visited += block->active;
    return true;
}

static bool stage_track_tree(unsigned id, uint32_t address, unsigned depth, TrackSubtree *trial)
{
    if (!address) return true;
    if (!id || depth == MAX_LEVELS || trial->visited == MAX_SUBTREE_NODES) return false;
    const TrackTreeNode *entry = &track_tree[id - 1];
    const Node *live = mapped(address, sizeof(*live));
    if (!live || entry->address != address || (catalog_cpu2 && entry->dynamic)) return false;
    if (depth && ((live->flags & scene_plan.exact) != scene_plan.exact || !(live->flags & scene_plan.any)))
        return true;
    if ((live->settings & 0x0d) || live->type != entry->header.type
        || live->count != entry->header.count || live->children != entry->header.children) return false;
    trial->visited += depth != 0;
    if (live->type == TRACK_GROUP) return stage_track_group(entry, trial);
    if (entry->first_child == UINT32_MAX) return false;
    const uint32_t *children = mapped(live->children, live->count * sizeof(*children));
    if (!children) return false;
    const uint16_t *indices = track_tree_children + entry->first_child;
    const unsigned next = depth + 1;
    int choice = -1;
    if (live->type == SELECTOR) {
        choice = (int32_t)word(address + sizeof(Node));
    } else if (live->type == LOD) {
        choice = select_lod(address, live->count, trial->lod_enabled);
        if (choice < 0) return true;
    }
    if (choice == -1) {
        for (unsigned i = 0; i < live->count; ++i) {
            if (!stage_track_tree(indices[i], children[i], next, trial)) return false;
        }
        return true;
    }
    return choice < 0 || (unsigned)choice >= live->count
        || stage_track_tree(indices[choice], children[choice], next, trial);
}

enum {
    TRACK_QUEUE_MODEL = 0x0050c6b0, TRACK_QUEUE_CONSUMER = 0x0050c6b4,
    TRACK_QUEUE_LAYOUT = 0x1abbc0 / TRACK_RECORD_BYTES,
    TRACK_QUEUE_CULL_MATRIX = 0x00e375c0, TRACK_QUEUE_CULL_READY = 0x0050c6f8,
    TRACK_QUEUE_TEXTURE = 0x00e996a4, TRACK_DEFAULT_TEXTURE = 0x004d6c60,
    RECORD_ORDINAL = 0x80 / 4, RECORD_ENABLED = 0x84 / 4, RECORD_MESH = 0x88 / 4,
    RECORD_ROOT = 0x8c / 4, RECORD_CHILDREN = 0x90 / 4, RECORD_FIRST = 0x94 / 4,
    RECORD_NEXT = 0x98 / 4, RECORD_MATRIX = 0xc0 / 4, RECORD_EXTRA = 0xf0 / 4,
};

typedef struct {
    GroupPointers output;
    unsigned index;
    bool original_cull;
} TrackRootGroup;

typedef struct {
    TrackRootGroup groups[MAX_GROUPS];
    unsigned group_count, nodes, records, draws;
    uint32_t last_texture;
} TrackRootTrial;

static void *track_queue_write(uint32_t address, size_t bytes)
{
    // Test ownership before mapped_write, which records a bridge on a
    // rejected private write. The original code still owns a declined branch.
    if (race_tick_scene_tail_producer() && !race_tick_scene_scratch_at(address, bytes)) return NULL;
    return race_tick_mapped_write(address, bytes);
}

static bool track_root_ready(void)
{
    if (!active || !catalog_scene || !general_course_track || !scene_plan.cpu2_track
        || track_tree_root != scene_catalog->track || ordered_scene_replay || track_records.next_count)
        return false;
    const uint32_t *viewport = mapped(scene_viewport + 0x158, 2 * sizeof(*viewport));
    WorldCullFrustum frustum;
    if (!viewport || viewport[0] != scene_plan.exact || viewport[1] != scene_plan.any
        || word(SCENE_VIEWPORT) != scene_viewport || !word(SCENE_BOUNDS_ENABLED) || word(SCENE_TRANSFORM_DEPTH)
        || !word(SCENE_LOD_ENABLED) || word(0x0050c6d0)
        || word(0x0050c70c) || word(SCENE_DRAW_MODE) || (word(SCENE_FACE_FLAGS) & 0x602)
        || word(0x0050c0cc) || (word(0x00e996dc) & 0x6010)
        || world_cull_view_limit() != scene_plan.camera.far_plane) {
        ++track_records.root_rejected_state;
        return false;
    }
    if (word(SCENE_MODEL_MATRIX_DIRTY)) {
        return scene_plan.predicted_clip && cpu2_ready() && predict_root_clip(&frustum)
            && !memcmp(&frustum, &scene_plan.original_frustum, sizeof(frustum));
    }
    if (!world_cull_snapshot(guest, &frustum)) return false;
    if (!plan_requested) {
        scene_plan.original_frustum = frustum;
        submit_scene_plan();
    }
    return cpu2_ready() && !memcmp(&frustum, &scene_plan.original_frustum, sizeof(frustum));
}

typedef struct {
    WorldRootClipRing ring;
    void *model, *frustum, *local_clip;
    uint32_t *context, *index, *dirty, *ready;
} TrackRootClipWrite;

static bool stage_root_clip(TrackRootClipWrite *output)
{
    if (!word(SCENE_MODEL_MATRIX_DIRTY)) return true;
    const float (*identity)[3] = mapped(TRACK_QUEUE_CULL_MATRIX, 12 * sizeof(float));
    const uint32_t *ring = mapped(SCENE_CLIP_RING_INDEX, sizeof(*ring));
    if (!scene_plan.predicted_clip || !race_tick_scene_nearest() || !identity || !ring || word(TRACK_QUEUE_CULL_READY)
        || !world_root_clip_ring(identity, *ring, &output->ring)) return false;
    output->model = track_queue_write(output->ring.model_address, sizeof(output->ring.model));
    output->frustum = track_queue_write(output->ring.frustum_address, sizeof(scene_plan.original_frustum));
    output->local_clip = track_queue_write(SCENE_CLIP_LOCAL, sizeof(scene_plan.original_frustum));
    output->context = track_queue_write(SCENE_GROUP_CONTEXT, 4 * sizeof(*output->context));
    output->index = track_queue_write(SCENE_CLIP_RING_INDEX, sizeof(*output->index));
    output->dirty = track_queue_write(SCENE_MODEL_MATRIX_DIRTY, sizeof(*output->dirty));
    output->ready = track_queue_write(TRACK_QUEUE_CULL_READY, sizeof(*output->ready));
    return output->model && output->frustum && output->local_clip && output->context
        && output->index && output->dirty && output->ready;
}

static void publish_root_clip(const TrackRootClipWrite *output)
{
    if (!output->model) return;
    memcpy(output->model, output->ring.model, sizeof(output->ring.model));
    memcpy(output->frustum, &scene_plan.original_frustum, sizeof(scene_plan.original_frustum));
    memcpy(output->local_clip, &scene_plan.original_frustum, sizeof(scene_plan.original_frustum));
    output->context[3] = output->ring.model_address;
    output->context[0] = output->ring.frustum_address;
    *output->index = output->ring.ring_index;
    *output->dirty = 0;
    *output->ready = 1;
    ++root_totals.clip_early;
}

static uint32_t track_record_material(const NativeMesh *source)
{
    const uint32_t descriptor = word(source->material + 8);
    const uint32_t texture = descriptor ? word(descriptor + 0x38) : 0;
    const uint32_t system = texture ? word(texture + MATERIAL_TEXTURES) : 0;
    const char *tag = mapped(source->original_mesh, 3);
    const uint8_t *color = mapped(source->original_mesh + 0x88, sizeof(*color));
    if (!tag || memcmp(tag, "aes", 3) || !color || *color || !system
        || (!word(descriptor + 0x1c) && word(TRACK_DEFAULT_TEXTURE) != texture)
        || word(system + SYSTEM_TEXTURE_SOURCE) != source->object
        || !win32_draw_retained_texture(draw, source->object, source->state.texture)
        || !win32_draw_retained_opaque(draw, source->object)) return 0;
    const Mesh *converted = mapped(source->original_mesh + 0x44, sizeof(*converted));
    if (!converted || !converted->face_count || converted->face_count > MAX_ELEMENTS) return 0;
    const Face *faces = mapped(converted->faces, converted->face_count * sizeof(*faces));
    if (!faces) return 0;
    // The converted mesh may still be read by the guest. The skipped
    // 0x432580 stores must already have the value the original would write.
    for (unsigned i = 0; i < converted->face_count; ++i) {
        if (faces[i].material != texture) return 0;
    }
    return texture;
}

static bool stage_root_group(const TrackTreeNode *entry, bool culled, TrackRootTrial *trial)
{
    const unsigned index = cpu2_group_index(entry->address);
    if (trial->group_count == MAX_GROUPS) return false;
    const CatalogGroup *group = index < scene_catalog->group_count ? &scene_catalog->groups[index] : NULL;
    GroupPointers output;
    if (!plan_group_pointers(entry->address, true, &output)) return false;
    if (culled) {
        const WorldSceneBox *bounds = mapped(entry->address + sizeof(Node), sizeof(*bounds));
        const WorldSceneBox *expected = entry->bounds_valid ? &entry->bounds : group ? &group->bounds : NULL;
        if (!bounds || !expected || memcmp(bounds, expected, sizeof(*bounds))) return false;
        const float (*box)[3] = (const float (*)[3])bounds;
        const bool original_cull = track_root_cull && !world_cull_group_visibility(&scene_plan.original_frustum, box, true);
        if (!original_cull) return false;
        trial->groups[trial->group_count++] = (TrackRootGroup){output, MAX_GROUPS, true};
        return true;
    }
    if (!group || !scene_plan.complete_groups[index] || !cpu2_valid_group(index, mapped(entry->address, sizeof(Node)), false)) return false;
    const WorldGroup *span = &group->span;
    for (unsigned slot = 0; slot < span->count; ++slot) {
        const unsigned key = span->first + slot;
        if (!scene_plan.selected_meshes[key]) continue;
        const NativeMesh *source = &scene_catalog->meshes[key];
        if (trial->draws == TRACK_RECORD_PACKETS - track_records.mesh_count
            || !world_scene_depth_inside(&scene_plan.camera, &source->resident->raw_bounds)) return false;
        const uint32_t texture = track_record_material(source);
        if (!texture) return false;
        trial->last_texture = texture;
        const unsigned draw_index = track_records.mesh_count + trial->draws++;
        track_records.meshes[draw_index].slot = trial->records + slot;
        track_records.meshes[draw_index].triangles = source->elements / 3;
        track_records.meshes[draw_index].draw = (RenderPodDraw){source->state, source->buffer, scene_plan.projection};
    }
    trial->records += span->count;
    trial->groups[trial->group_count++] = (TrackRootGroup){.output = output, .index = index};
    return true;
}

static bool stage_root_block(unsigned id, uint32_t address, TrackRootTrial *trial)
{
    if (!address) return !id;
    if (!id || track_tree[id - 1].address != address) return false;
    const TrackNodePlan plan = scene_plan.track_plan[id - 1];
    const TrackBlock *block = &scene_plan.blocks[id - 1];
    if (plan == TRACK_NODE_ORIGINAL || block->first >= block->end || block->end > scene_plan.block_nodes) return false;
    for (unsigned i = block->first; i < block->end; ++i) {
        const unsigned key = scene_plan.preorder[i] - 1;
        const TrackTreeNode *entry = &track_tree[key];
        const Node *live = mapped(entry->address, sizeof(*live));
        const TrackNodeInput *input = &scene_plan.track_nodes[key];
        if (!live || !input->valid || live->flags != input->flags || (live->settings & 0x0d)
            || live->type != entry->header.type || live->count != entry->header.count
            || live->children != entry->header.children || entry->dynamic || entry->references != 1) return false;
        if (scene_plan.track_plan[key] == TRACK_NODE_INACTIVE) continue;
        if (live->type == TRACK_GROUP) {
            if (!stage_root_group(entry, scene_plan.track_plan[key] == TRACK_NODE_CULLED, trial)) return false;
        } else if (track_root_branch_type(live->type)) {
            const uint32_t *children = mapped(live->children, live->count * sizeof(*children));
            if (!children || entry->first_child == UINT32_MAX) return false;
            unsigned first = 0, end = live->count;
            if (live->type == SELECTOR) {
                // 0x44d920 traverses all children for -1 and only the
                // indicated edge for a nonnegative selection.
                const int32_t *selection = mapped(entry->address + sizeof(*live), sizeof(*selection));
                if (!selection || *selection != input->choice || *selection < -1
                    || *selection >= (int32_t)live->count) return false;
                if (*selection >= 0) {
                    first = (unsigned)*selection;
                    end = first + 1;
                }
            }
            for (unsigned j = first; j < end; ++j) {
                const unsigned child = track_tree_children[entry->first_child + j];
                if (children[j] != (child ? track_tree[child - 1].address : 0)) return false;
            }
        } else return false;
    }
    trial->nodes += block->active;
    return true;
}

static bool publish_root_cull(const TrackRootTrial *trial)
{
    if (!track_root_cull || trial->records || !trial->group_count || !trial->nodes) return false;
    for (unsigned i = 0; i < trial->group_count; ++i)
        if (!trial->groups[i].original_cull) return false;
    const uint32_t *context = mapped(SCENE_GROUP_CONTEXT, 4 * sizeof(*context));
    uint32_t *node_count = track_queue_write(SCENE_NODE_COUNT, sizeof(*node_count));
    TrackRootClipWrite clip = {0};
    if (!context || !node_count || *node_count > 11 || !stage_root_clip(&clip)) return false;
    publish_root_clip(&clip);
    // The original group updates these fields before its culling return.
    // A branch made up entirely of those returns never reaches the queue or material update.
    for (unsigned i = 0; i < trial->group_count; ++i) store_group_pointers(&trial->groups[i].output, context[3], context[0]);
    *node_count = (*node_count + trial->nodes) % 12;
    ++root_totals.invisible;
    ++track_records.root_blocks;
    track_records.root_nodes += trial->nodes;
    track_records.root_groups += trial->group_count;
    frame.bypassed_groups += trial->group_count;
    return true;
}

static bool publish_root_records(const TrackRootTrial *trial)
{
    if (!trial->draws) return publish_root_cull(trial);
    const uint32_t instance = word(TRACK_QUEUE_MODEL), consumer = word(TRACK_QUEUE_CONSUMER);
    if (!instance || !consumer || word(consumer) != 1 || word(consumer + 4) != instance
        || word(consumer + 0x24) || word(consumer + 0x38) == 2 || !word(0x00ecc430)) return false;
    const uint32_t base = word(instance + 0x78), used = word(instance + 0x74);
    if (!base || base > UINT32_MAX - TRACK_QUEUE_LAYOUT * TRACK_RECORD_BYTES
        || !used || used > TRACK_QUEUE_LAYOUT || trial->records > TRACK_QUEUE_LAYOUT - used) return false;
    const uint32_t first = base + used * TRACK_RECORD_BYTES;
    uint32_t *count = track_queue_write(instance + 0x74, sizeof(*count));
    uint32_t *root_children = track_queue_write(base + RECORD_CHILDREN * 4, sizeof(*root_children));
    const unsigned link_slot = (used == 1 ? RECORD_FIRST : RECORD_NEXT);
    uint32_t *tail = track_queue_write(first - TRACK_RECORD_BYTES + link_slot * 4, sizeof(*tail));
    uint32_t *records = track_queue_write(first, trial->records * TRACK_RECORD_BYTES);
    uint32_t *node_count = track_queue_write(SCENE_NODE_COUNT, sizeof(*node_count));
    uint32_t *matrix_ready = track_queue_write(TRACK_QUEUE_CULL_READY, sizeof(*matrix_ready));
    uint32_t *texture = track_queue_write(TRACK_QUEUE_TEXTURE, sizeof(*texture));
    const uint32_t *matrix = mapped(TRACK_QUEUE_CULL_MATRIX, 12 * sizeof(*matrix));
    const uint32_t *attributes = mapped(0x004c3c18, 2 * sizeof(*attributes));
    const uint32_t *group_context = mapped(SCENE_GROUP_CONTEXT, 4 * sizeof(*group_context));
    TrackRootClipWrite clip = {0};
    if (!count || !root_children || !tail || !records || !node_count || !matrix_ready || !texture || !matrix || !attributes
        || !group_context || *count != used || *node_count > 11
        || (used != 1 && (*root_children != used - 1 || *tail)) || !stage_root_clip(&clip)
        || !static_track_reserve_scene_draws(trial->draws)) return false;
    publish_root_clip(&clip);

    // 0x44ca9e..0x44cbe1 appends a flat sibling chain even for meshes later
    // culled by the leaf loop. Preserve those ordinals for the original drain.
    for (unsigned i = 0; i < trial->records; ++i) {
        uint32_t *record = records + i * TRACK_RECORD_WORDS;
        record[0] = attributes[0];
        record[1] = attributes[1];
        record[RECORD_ORDINAL] = used + i;
        record[RECORD_ENABLED] = 1;
        record[RECORD_MESH] = UINT32_MAX;
        record[RECORD_ROOT] = base;
        record[RECORD_CHILDREN] = record[RECORD_FIRST] = 0;
        record[RECORD_NEXT] = i + 1 == trial->records ? 0 : first + (i + 1) * TRACK_RECORD_BYTES;
        memcpy(record + RECORD_MATRIX, matrix, 12 * sizeof(*matrix));
        record[RECORD_EXTRA] = 0;
    }
    for (unsigned i = track_records.mesh_count; i < track_records.mesh_count + trial->draws; ++i)
        track_records.meshes[i].address = first + track_records.meshes[i].slot * TRACK_RECORD_BYTES;
    for (unsigned i = 0; i < trial->group_count; ++i) {
        const TrackRootGroup *group = &trial->groups[i];
        store_group_pointers(&group->output, group_context[3], group_context[0]);
        if (group->index != MAX_GROUPS) {
            note_catalog_group(scene_catalog->groups[group->index].span.address, group->index);
            ++cpu2_groups;
        }
    }
    *node_count = (*node_count + trial->nodes) % 12;
    *matrix_ready = 0;
    // The unchanged sprite producers may use the last guest texture.
    *texture = trial->last_texture;
    *tail = first;
    *root_children = used + trial->records - 1;
    *count = used + trial->records;
    track_records.mesh_count += trial->draws;
    track_records.original_skipped += trial->records;
    ++track_records.root_blocks;
    track_records.root_nodes += trial->nodes;
    track_records.root_groups += trial->group_count;
    track_records.root_records += trial->records;
    frame.bypassed_groups += trial->group_count;
    return true;
}

static unsigned produce_root_children(uint32_t address, unsigned count, unsigned first)
{
    const unsigned id = address ? track_tree_lookup[track_lookup(address)] : 0;
    if (!id || first >= count || !track_root_ready()) return first;
    const TrackTreeNode *branch = &track_tree[id - 1];
    const Node *live = mapped(address, sizeof(*live));
    if (!live || branch->first_child == UINT32_MAX || live->type != BRANCH || (live->settings & 0x0d)
        || live->count != count || count != branch->header.count || live->children != branch->header.children
        || branch->dynamic || branch->references != 1) return first;
    const uint32_t *children = mapped(live->children, count * sizeof(*children));
    if (!children) return first;
    TrackRootTrial trial;
    trial.group_count = trial.nodes = trial.records = trial.draws = 0;
    trial.last_texture = 0;
    unsigned next = first;
    for (; next < count; ++next) {
        const unsigned groups = trial.group_count, draws = trial.draws, records = trial.records;
        const uint32_t texture = trial.last_texture;
        if (stage_root_block(track_tree_children[branch->first_child + next], children[next], &trial)) continue;
        trial.group_count = groups;
        trial.draws = draws;
        trial.records = records;
        trial.last_texture = texture;
        ++track_records.root_rejected_branch;
        break;
    }
    if (next != first && (trial.draws || track_root_cull) && publish_root_records(&trial)) return next;
    if (trial.draws) ++track_records.root_rejected_queue;
    return first;
}
#endif

bool world_renderer_produce_track_root(uint32_t address)
{
    WORKER_SCOPE(WORKER_IN_ROOT);
#if VITA_GOG_WORLD_CULL
    if (!track_root_packets || !active || !catalog_scene || !address) return false;
    const unsigned id = track_tree_lookup[track_lookup(address)];
    if (!id || !track_root_ready()) return false;
    TrackRootTrial trial;
    trial.group_count = trial.nodes = trial.records = trial.draws = 0;
    trial.last_texture = 0;
    if (stage_root_block(id, address, &trial) && (trial.draws || track_root_cull)) {
        if (publish_root_records(&trial)) return true;
        ++track_records.root_rejected_queue;
    }
#else
    (void)address;
#endif
    return false;
}

unsigned world_renderer_stage_subtrees(uint32_t address, unsigned children, unsigned first)
{
    WORKER_SCOPE(WORKER_IN_SUBTREE);
#if VITA_GOG_WORLD_CULL
    if (world_renderer_track_root_packets_enabled()) return produce_root_children(address, children, first);
    // The record-packet arm needs the original queue position for each
    // compatible leaf. The ordinary early subtree path owns every other run.
    if (track_record_packets || (keep_scene_nodes && !mixed_ordered_track) || ordered_scene_replay == 4
        || (!catalog_subtrees && !catalog_cpu2) || !catalog_scene || !active || !address
        || first >= children || children > (general_course_track ? TRACK_BRANCH_LIMIT : MAX_CHILDREN)
        || check_scene_occlusion() || !ordered_opaque_pass()
        || track_tree_root != scene_catalog->track) return first;
    const unsigned id = track_tree_lookup[track_lookup(address)];
    if (!id) return first;
    if (catalog_cpu2 && !cpu2_ready()) return first;
    const TrackTreeNode *branch = &track_tree[id - 1];
    if (branch->first_child == UINT32_MAX || children != branch->header.count
        || (catalog_cpu2 && !cpu2_branch_ready(branch, first, children))) return first;
    const Node *live = mapped(address, sizeof(*live));
    if (!live || live->type != BRANCH || (live->settings & 0x0d)
        || live->count != children || live->children != branch->header.children) return first;
    const uint32_t *live_children = mapped(live->children, live->count * sizeof(*live_children));
    if (!live_children) return first;
    const uint64_t started = diagnostic_clock();
    ++subtree_attempted;
    const uint32_t *viewport = mapped(scene_viewport + 0x158, 2 * sizeof(*viewport));
    uint32_t *node_count = race_tick_mapped_write(SCENE_NODE_COUNT, sizeof(*node_count));
    const uint32_t *group_context = mapped(SCENE_GROUP_CONTEXT, 4 * sizeof(*group_context));
    TrackSubtree trial = {.lod_enabled = word(SCENE_LOD_ENABLED) != 0,
        .depth_ready = !plan_pending || atomic_load_explicit(&plan_results_ready, memory_order_acquire)};
    if (!viewport || viewport[0] != scene_plan.exact || viewport[1] != scene_plan.any
        || word(SCENE_VIEWPORT) != scene_viewport || !word(SCENE_BOUNDS_ENABLED) || word(SCENE_TRANSFORM_DEPTH)
        || (trial.lod_enabled && word(SCENE_MODEL_MATRIX_DIRTY))
        || !node_count || *node_count > 11 || !group_context || !world_cull_snapshot(guest, &trial.cull)) {
        subtree_us += diagnostic_clock() - started;
        return first;
    }
    if (general_course_track && memcmp(&trial.cull, &scene_plan.original_frustum, sizeof(trial.cull))) {
        ++cpu2_frustum_mismatch;
        return first;
    }
    // Continue the original branch at its first unresolved child. A later
    // child return can offer the next contiguous section in the same order.
    unsigned next = first;
    for (; next < children; ++next) {
        const unsigned visited = trial.visited, groups = trial.groups, hidden = trial.hidden, meshes = trial.meshes;
        const unsigned filtered = trial.filtered;
        const unsigned child = track_tree_children[branch->first_child + next];
        const bool ready = ordered_track_blocks ? stage_ordered_block(child, live_children[next], &trial)
            : stage_track_tree(child, live_children[next], 1, &trial);
        if (!ready) {
            trial.visited = visited;
            trial.groups = groups;
            trial.hidden = hidden;
            trial.meshes = meshes;
            trial.filtered = filtered;
            break;
        }
    }
    if (trial.groups < (catalog_cpu2 ? 1u : 2u)) {
        subtree_us += diagnostic_clock() - started;
        return first;
    }
    for (unsigned i = 0; i < trial.meshes; ++i) {
        const NativeMesh *source = &scene_catalog->meshes[trial.mesh[i]];
        if (!bind_catalog_texture(source, &native_mesh[native_mesh_count + i])) {
            subtree_us += diagnostic_clock() - started;
            return first;
        }
    }
    if (ordered_scene_list && !queue_ordered_scene(&native_mesh[native_mesh_count], trial.meshes, true)) {
        subtree_us += diagnostic_clock() - started;
        return first;
    }
    // DRAW_NODE already accounted for the parent. Its every-twelfth-node
    // callback is a bare return. The group prologue still exports these words.
    *node_count = (*node_count + trial.visited) % 12;
    for (unsigned i = 0; i < trial.groups; ++i) store_group_pointers(&trial.group_state[i], group_context[3], group_context[0]);
    if (catalog_cpu2) {
        for (unsigned i = 0; i < trial.groups; ++i) {
            const unsigned index = trial.group_index[i];
            note_catalog_group(scene_catalog->groups[index].span.address, index);
            world_cull_trace_event("subtree_group", scene_catalog->groups[index].span.address, index, address);
        }
        cpu2_groups += trial.groups;
        cpu2_filtered_meshes += trial.filtered;
        cpu2_count_faces(native_mesh_count, trial.meshes);
    } else {
        for (unsigned i = 0; i < trial.meshes; ++i) {
            const NativeMesh *source = &scene_catalog->meshes[trial.mesh[i]];
            const unsigned index = find_catalog_group(source->group);
            note_catalog_group(source->group, index);
        }
    }
    if (!ordered_scene_list) native_mesh_count += trial.meshes;
    scene_scheduled_meshes += trial.meshes;
    frame.bypassed_meshes += trial.meshes;
    frame.bypassed_groups += trial.groups;
    ++subtree_used;
    note_native_order();
    subtree_nodes += trial.visited;
    subtree_groups += trial.groups;
    subtree_hidden += trial.hidden;
    subtree_meshes += trial.meshes;
    subtree_us += diagnostic_clock() - started;
    if (subtree_detail_count++ < 24) {
        fprintf(report, "world_subtree_adopt load=%u tick=%u root=%08" PRIx32
            " first=%u next=%u children=%u nodes=%u groups=%u hidden=%u meshes=%u\n",
            loaded_race, catalog_tick, address, first, next, children, trial.visited, trial.groups, trial.hidden, trial.meshes);
    }
    return next;
#else
    (void)address;
    (void)children;
    return first;
#endif
}

bool world_renderer_track_root_packets_enabled(void)
{
    return track_root_packets && general_course_track && !ordered_scene_replay;
}

bool world_renderer_coarse_root(uint32_t address)
{
    WORKER_SCOPE(WORKER_IN_COARSE);
    if ((!coarse_track_legacy && !coarse_track_replay_legacy) || !active || !catalog_scene || coarse_track_replaced || native_mesh_count
        || address != scene_catalog->track || word(SCENE_VIEWPORT) != scene_viewport
        || word(SCENE_TRANSFORM_DEPTH) || !scene_catalog->mesh_count) return false;

    // This diagnostic adopts the whole static Boonta branch at its entry.
    // The remaining world hierarchy, including both classes of pods, stays
    // on its original path. Unsupported track materials are absent here.
    const WorldSceneBox legacy_bounds = {0};
    unsigned outside = 0, texture_failure = 0, submitted_groups = 0;
    if (!coarse_track_empty) {
        for (unsigned g = 0; g < scene_catalog->group_count; ++g) {
            const CatalogGroup *group = &scene_catalog->groups[g];
            const unsigned before = native_mesh_count;
            for (unsigned m = 0; m < group->span.count; ++m) {
                const NativeMesh *source = &scene_catalog->meshes[group->span.first + m];
                // Reproduce 06.11 only in the isolated comparison.
                const WorldSceneBox *bounds = catalog_occlusion || catalog_subtrees
                    ? &source->resident->raw_bounds : &legacy_bounds;
                if (source->raw && world_scene_outside_raster(&scene_plan.raster, bounds)) {
                    ++outside;
                    continue;
                }
                if (!copy_catalog_mesh(source, &native_mesh[native_mesh_count])) {
                    ++texture_failure;
                    continue;
                }
                ++native_mesh_count;
            }
            if (native_mesh_count != before) {
                ++submitted_groups;
                note_catalog_group(group->span.address, g);
            }
        }
        if (!native_mesh_count) return false;
    }
    coarse_track_replaced = true;
    scene_scheduled_meshes = native_mesh_count;
    frame.bypassed_groups += scene_catalog->source_groups;
    frame.bypassed_meshes += scene_catalog->source_meshes;
    frame.submitted_groups += submitted_groups;
    fprintf(report, "world_coarse_root load=%u tick=%u root=%08" PRIx32 " source_groups=%u source_meshes=%u"
        " retained_groups=%u retained_meshes=%u submitted_groups=%u submitted_meshes=%u"
        " outside=%u unsupported=%u texture_failures=%u empty=%u\n",
        loaded_race, catalog_tick, address, scene_catalog->source_groups, scene_catalog->source_meshes,
        scene_catalog->group_count, scene_catalog->mesh_count, submitted_groups, native_mesh_count, outside,
        scene_catalog->source_meshes - scene_catalog->mesh_count, texture_failure, coarse_track_empty);
    return true;
}

static void coarse_pod_nodes(uint32_t pod, uint32_t nodes[3])
{
    const uint32_t parts = word(pod + POD_MODEL_PARTS);
    nodes[0] = parts ? word(parts) : 0;
    nodes[1] = word(pod + POD_MODEL_LOD);
    nodes[2] = word(pod + POD_MODEL_SELECTOR);
}

enum { VEHICLE_POSE = 0x20 };

static bool capture_pod(uint32_t vehicle, WorldViewPod *pod)
{
    pod->vehicle = vehicle;
    coarse_pod_nodes(vehicle, pod->roots);
    return read_world(vehicle + VEHICLE_POSE, pod->pose, sizeof(pod->pose));
}

bool world_renderer_capture_pods(WorldViewPods *pods)
{
    const uint32_t scores = word(POD_SCORES_REF), player = word(LOCAL_SCORE_REF);
    const uint32_t vehicle = player ? word(player + POD_SCORE_MODEL) : 0;
    if (!vehicle || !scores || !capture_pod(vehicle, &pods->player)) return false;
    const uint32_t parts = word(vehicle + POD_MODEL_PARTS);
    pods->cockpit = parts ? word(parts + 5 * sizeof(uint32_t)) : 0;
    if (parts && hybrid_player && !legacy_player_effects && pod_effects_replay != WORLD_POD_EFFECTS_0649) {
        for (unsigned i = 0; i < WORLD_VIEW_PLAYER_EFFECTS; ++i)
            pods->effects[i] = word(parts + player_effect_parts[i] * sizeof(uint32_t));
    }
    for (unsigned i = 0; i < WORLD_VIEW_RACERS; ++i) {
        const uint32_t slot = scores + i * POD_SCORE_STRIDE;
        const uint32_t opponent = word(slot + POD_SCORE_MODEL);
        if ((!pods_outside_race && !(word(slot + POD_SCORE_FLAGS) & 3)) || !opponent || opponent == vehicle) continue;
        if (!capture_pod(opponent, &pods->opponents[pods->opponent_count])) return false;
        ++pods->opponent_count;
    }
    return true;
}

static bool view_pod_matches(const WorldViewPod *pod)
{
    const void *live = mapped(pod->vehicle + VEHICLE_POSE, sizeof(pod->pose));
    return live && !memcmp(live, pod->pose, sizeof(pod->pose));
}

static bool view_pods_match(const WorldViewPods *pods)
{
    if (!view_pod_matches(&pods->player)) return false;
    for (unsigned i = 0; i < pods->opponent_count; ++i) {
        if (!view_pod_matches(&pods->opponents[i])) return false;
    }
    return true;
}

// 11.89 (Punkt 77): the exhaust plumes of the own pod (parts 0x43 and 0x44) never write depth. Their N64 render mode (0x001041d8) tests it
// only, as that of the ground dust; the PC version writes it. The plume is too faint to be seen at low speed (opacity 4.8 times the speed,
// at least 1 of 255), and the parts of the cockpit are drawn after it: where the camera looked through a plume a wedge of the pod was
// missing. Without depth writes the pod goes first (flush_player_order, PLAYER_ORDER_AHEAD). Marker plume-depth-old: as until 11.88.
enum { PLUME_LEFT = 4 };  // its place in player_effect_parts, the right one follows
static struct {
    uint32_t node[2], system[2];  // system texture of the first mesh below each part
    unsigned load, tick;
} plume;

static uint32_t plume_system_texture(uint32_t node, unsigned depth)
{
    Node header;
    if (!node || depth > 8 || !read_world(node, &header, sizeof(header)) || !header.children) return 0;  // all 23 pods: 4
    for (unsigned i = 0; i < header.count && i < 8; ++i) {
        const uint32_t child = word(header.children + 4 * i);
        if (!child) continue;
        uint32_t system = 0;
        if (header.type == TRACK_GROUP) {
            const uint32_t material = word(child), description = material ? word(material + 8) : 0;
            const uint32_t texture = description ? word(description + 0x38) : 0;
            system = texture ? word(texture + MATERIAL_TEXTURES) : 0;
        } else {
            system = plume_system_texture(child, depth + 1);
        }
        if (system) return system;
    }
    return 0;
}

static void note_plumes(void)
{
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t node = player_effect_nodes[PLUME_LEFT + i];
        if (plume.load == loaded_race && plume.node[i] == node && plume.system[0]) continue;
        plume.node[i] = node;
        plume.system[i] = plume_system_texture(node, 0);
    }
    if (plume.system[1] == plume.system[0]) plume.system[1] = 0;  // both sides of all pods share one: one read per draw is enough
    plume.load = loaded_race;
    plume.tick = catalog_tick;  // the menus count their own ticks
}

// Is this Direct3D texture the one of a plume, in the picture that is being drawn?
bool world_renderer_plume_texture(uint32_t object)
{
    if (!object || plume.tick != catalog_tick || plume.load != loaded_race) return false;
    for (unsigned i = 0; i < 2; ++i)
        if (plume.system[i] && word(plume.system[i] + 0x80) == object) return true;
    return false;
}

bool world_renderer_plume_depth(void) { return plume_depth_old; }

// Highest opacity of a plume before the start and in the race: 1 is a pod that stands still.
void world_renderer_note_plume(unsigned opacity, bool before_start)
{
    static unsigned draws, highest;
    static bool before;
    if (before_start != before) {
        if (draws)
            fprintf(report, "plume_draws load=%u when=%s draws=%u highest_opacity=%u\n", loaded_race,
                before ? "before_start" : "race", draws, highest);
        draws = highest = 0;
        before = before_start;
    }
    ++draws;
    if (opacity > highest) highest = opacity;
}

static void read_coarse_racers(void)
{
    const WorldViewPods *early = race_tick_scene_world_pods(loaded_race);
    const WorldViewPods *snapshot = early ? early : coarse_actor_count ? NULL : race_view_serial_pods(loaded_race);
    if (snapshot && (early || view_pods_match(snapshot))) {
        memcpy(player_coarse_nodes, snapshot->player.roots, sizeof(player_coarse_nodes));
        memcpy(player_effect_nodes, snapshot->effects, sizeof(player_effect_nodes));
        player_cockpit_node = snapshot->cockpit;
        for (unsigned i = 0; i < snapshot->opponent_count; ++i) {
            coarse_actors[i].adopted = false;
            memcpy(coarse_actors[i].nodes, snapshot->opponents[i].roots, sizeof(coarse_actors[i].nodes));
        }
        coarse_actor_count = snapshot->opponent_count;
        if (!early) race_view_serial_pods_used();
        return;
    }
    memset(player_coarse_nodes, 0, sizeof(player_coarse_nodes));
    memset(player_effect_nodes, 0, sizeof(player_effect_nodes));
    const uint32_t scores = word(POD_SCORES_REF), player = word(LOCAL_SCORE_REF);
    if (!scores || !player) return;
    const uint32_t player_pod = word(player + POD_SCORE_MODEL);
    if (!player_pod) return;
    coarse_pod_nodes(player_pod, player_coarse_nodes);
    const uint32_t parts = word(player_pod + POD_MODEL_PARTS);
    player_cockpit_node = parts ? word(parts + 5 * sizeof(uint32_t)) : 0;
    if (parts && hybrid_player && !legacy_player_effects && pod_effects_replay != WORLD_POD_EFFECTS_0649) {
        for (unsigned i = 0; i < sizeof(player_effect_nodes) / sizeof(*player_effect_nodes); ++i)
            player_effect_nodes[i] = word(parts + player_effect_parts[i] * sizeof(uint32_t));
    }
    for (unsigned i = 0; i < COARSE_POD_LIMIT; ++i) {
        const uint32_t slot = scores + i * POD_SCORE_STRIDE;
        const uint32_t vehicle = word(slot + POD_SCORE_MODEL);
        // 10.19: in the camera flight and the countdown the racers are not marked as racing yet. Their original pods filled the face
        // cache there: the game drew early, in the middle of the scene, and the native track painted over the player's beam.
        if ((!pods_outside_race && !(word(slot + POD_SCORE_FLAGS) & 3)) || !vehicle || vehicle == player_pod) continue;
        CoarsePodActor *actor = &coarse_actors[coarse_actor_count++];
        actor->adopted = false;
        coarse_pod_nodes(vehicle, actor->nodes);
    }
}

static bool retain_coarse_rejected;  // 11.22: retain_coarse_pod gave NULL because both representations are rejected slots

static ResidentMesh *retain_coarse_pod(uint32_t source, bool *flat)
{
    *flat = false;
    decoding_pod_light = !pod_colors_white;
    pod_probe_counting = true;
    ResidentMesh *mesh = source ? retain(source | 1, source, 0, false) : NULL;
    decoding_pod_light = false;
    bool rejected = false;
    if (!mesh && source) {
        rejected = retain_rejected;
        mesh = retain(source | 2, source, 0, true);
        rejected = rejected && retain_rejected;
        *flat = true;
    }
    pod_probe_counting = false;
    retain_coarse_rejected = !mesh && rejected;
    return mesh;
}

static unsigned coarse_pod_capacity(void)
{
    const unsigned used = coarse_pod_count + pod_leaf_removed;
    return used < COARSE_POD_MESHES ? COARSE_POD_MESHES - used : 0;
}

static bool matrix_mirrors(const float m[12])
{
    const float det = m[0] * (m[4] * m[8] - m[5] * m[7]) + m[1] * (m[5] * m[6] - m[3] * m[8])
        + m[2] * (m[3] * m[7] - m[4] * m[6]);
    return det < 0.0f;
}

// 09.12: rdroid_g_curRenderOptions2 (0x50c530) = 1 in the vehicle selection: the original's face selection (as
// mesh_face_batch.c select_face) then draws reversed faces (0x800, cull 3 here) from both sides.
static bool pod_reversed_two_sided;
// 09.14: lighting mode 1 meshes of the vehicle selection (cables, exhaust cones, glow discs) stay with the original.
static bool preview_unlit_original;
static unsigned preview_unlit_meshes;

// 10.16: both engines are one mesh with reversed faces (0x800), often one of them mirrored. The original counts the placements of a
// mesh in a scene (+0x86) and turns its face selection round from the second on (select_face: orientation > 1), so the outer shell
// shows. The fast path drew the inside (start animation from the front; hardly visible from behind in the race). A reversed mesh with
// a single placement stays reversed. Until the second picture of a mesh the pair is assumed.
static VitaGraphicsState pod_cull(VitaGraphicsState state, bool mirrored, PodPlacement *placement, const float matrix[12])
{
    if (pod_reversed_two_sided && state.cull == 3) {
        state.cull = 1;
        return state;
    }
    if (state.cull == 3 && !pod_reversed_off) {
        // 10.21: a pair is the same mesh at two places. The walk of the own pod meets one placement several times.
        // 12.06 (Punkt 97): or once mirrored and once not. Both engines of Neva Kee have their origin in the middle of the pod.
        const uint32_t tick = catalog_tick + 1;
        if (!placement->first_tick) placement->first_tick = tick;
        if (placement->tick != tick) {
            placement->tick = tick;
            placement->mirrored = mirrored;
            memcpy(placement->at, matrix + 9, sizeof(placement->at));
        } else if (placement->mirrored != mirrored || fabsf(placement->at[0] - matrix[9]) + fabsf(placement->at[1] - matrix[10])
                + fabsf(placement->at[2] - matrix[11]) > 0.01f) {
            placement->pair = true;
        }
        if (placement->pair || placement->first_tick == tick) state.cull = 2;
    }
    // Cull 2 and 3 are the two windings; 1 draws both sides.
    if (mirrored && !pod_mirror_off && state.cull > 1) state.cull ^= 1;
    return state;
}

static int pod_branch_part(uint32_t address)
{
    for (unsigned i = 0; address && i < POD_BRANCH_PARTS; ++i) {
        if (pod_branch_parts[i] == address) return (int)i;
    }
    return -1;
}

static void trace_branch_node(const char *kind, uint32_t address, unsigned depth, const char *result, int value)
{
    const Node *node = mapped(address, sizeof(*node));
    ++pod_branch_lines;
    fprintf(pod_branch_file, "%s d=%u node=%08" PRIx32 " part=%d type=%04" PRIx32 " flags=%08" PRIx32 " count=%u"
        " settings=%08" PRIx32 " %s=%d\n", kind, depth, address, pod_branch_part(address), node ? node->type : 0,
        node ? node->flags : 0, node ? node->count : 0, node ? node->settings : 0, result, value);
}

// 17. Dezember (Punkt 30): own-pod meshes seen by the trace; in photo frames the meshes the original then draws itself are
// logged too (world_renderer_legacy_mesh), with the texture cache state (+0x80 cached texture, +0x88 frameNum), to find
// why the 96NN frame shows wrong textures on the fine pod only with pod-player-parts.
enum { BRANCH_MESH_SET = 512 };
static uint32_t branch_mesh_set[BRANCH_MESH_SET];
static unsigned branch_mesh_set_count;
static const char *branch_mesh_path = "walk";

static bool branch_mesh_known(uint32_t mesh)
{
    for (unsigned i = 0; i < branch_mesh_set_count; ++i) if (branch_mesh_set[i] == mesh) return true;
    return false;
}

// Mesh header, first face, material and the retained state of one own-pod mesh.
static void trace_branch_mesh(uint32_t raw, uint32_t source, const ResidentMesh *resident, bool flat)
{
    if (source && branch_mesh_set_count < BRANCH_MESH_SET && !branch_mesh_known(source))
        branch_mesh_set[branch_mesh_set_count++] = source;
    Mesh header = {0};
    Face face = {0};
    const bool have_header = source && read_world(source + 0x44, &header, sizeof(header));
    const bool have_face = have_header && header.faces && read_world(header.faces, &face, sizeof(face));
    float vertex_color[4] = {0}, vertex_light[4] = {0};
    if (have_header && header.colors) (void)read_world(header.colors, vertex_color, sizeof(vertex_color));
    if (have_header && header.light) (void)read_world(header.light, vertex_light, sizeof(vertex_light));
    const uint32_t textures = have_face && face.material ? word(face.material + MATERIAL_TEXTURES) : 0;
    ++pod_branch_lines;
    fprintf(pod_branch_file, "mesh path=%s system=%08" PRIx32 " cached=%08" PRIx32 " tex_frame=%u", branch_mesh_path,
        textures, textures ? word(textures + 0x80) : 0, textures ? word(textures + 0x88) : 0);
    fprintf(pod_branch_file, " raw=%08" PRIx32 " source=%08" PRIx32 " kept=%s mode=%u lighting=%u light=%08" PRIx32
        " tint=%.3f,%.3f,%.3f,%.3f faces=%u points=%u colors=%08" PRIx32 " color0=%.3f,%.3f,%.3f,%.3f"
        " light0=%.3f,%.3f,%.3f"
        " face_flags=%08" PRIx32 " face_light=%" PRId32 " material=%08" PRIx32 " material_flags=%08" PRIx32
        " cel=%" PRId32 " cels=%u texture=%08" PRIx32 " face_color=%.3f,%.3f,%.3f,%.3f"
        " translucent=%u cull=%u blend=%u object=%08" PRIx32 "\n",
        raw, source, !resident ? "none" : flat ? "flat" : "live", header.mode, header.lighting, header.light,
        (double)header.tint[0], (double)header.tint[1], (double)header.tint[2], (double)header.tint[3],
        header.face_count, header.point_count, header.colors, (double)vertex_color[0], (double)vertex_color[1],
        (double)vertex_color[2], (double)vertex_color[3], (double)vertex_light[0], (double)vertex_light[1],
        (double)vertex_light[2], face.flags, face.lighting, face.material,
        face.material ? word(face.material + 4) : 0, (int32_t)face.cel,
        face.material ? word(face.material + MATERIAL_CEL_COUNT) : 0,
        textures ? word(textures + SYSTEM_TEXTURE_SOURCE) : 0, (double)face.color[0], (double)face.color[1],
        (double)face.color[2], (double)face.color[3], resident ? resident->translucent : 0,
        resident ? resident->state.cull : 0, resident ? resident->state.blend : 0, resident ? resident->object : 0);
}

enum {
    LIGHT_CANDIDATES = 0x00deb4e8, LIGHT_CANDIDATE_COUNT = 0x00df7f08, CAMERA_LIGHT_COUNT = 0x6c, CAMERA_LIGHTS = 0x70,
    CAMERA_LIGHT_VECTORS = 0x270, CAMERA_LIGHT_FALLOFF = 0x870, CAMERA_LIGHT_AMBIENT = 0x5c, MESH_RADIUS = 0x80,
    POD_LIGHTS = 16,
    // The light of a pod: a node with setting 4 names a slot, the slots are rows of 16 bytes (0x409510 rdCamera_SetLights).
    NODE_LIGHT_SETTING = 0x10, SETTING_LIGHT = 4, LIGHT_NODE_SET = 0x50c704, LIGHT_NUMBER = 0x50c708, LIGHT_LAMPS = 0x4c3c10,
    LIGHT_OFF = 0x50c530, LIGHT_DRAWN = 0xdf7f1c, LIGHT_SLOTS = 13, LIGHT_AMBIENTS = 0x4b4688,
};
static const uint32_t light_directions[2] = {0x4b4348, 0x4b44e8}, light_colors[2] = {0x4b4418, 0x4b45b8};

typedef struct {
    uint32_t type;
    float color[3], range;
} PodLight;

static bool read_pod_light(uint32_t address, uint32_t *index, PodLight *light)
{
    uint32_t words[11];
    if (!read_world(address, words, sizeof(words))) return false;
    *index = words[0];
    light->type = words[1];
    memcpy(light->color, &words[6], sizeof(light->color));
    memcpy(&light->range, &words[10], sizeof(light->range));
    return true;
}

// One fast own-pod mesh: vertex light as rdModel3_DrawMesh (0x48f210) and rdLight_CalcVertexIntensities (0x490550)
// compute it, then the face colors as decode() packs them. The model-space light vectors come from the camera-space
// mesh matrix (orthogonal axes, inverse = transpose over squared axis length, as 0x492680). 1 relit, 0 not needed.
// The camera's lights in camera space, read once per frame: candidates in the original's selection order
// (0xdeb4e8, count 0xdf7f08) and the lights the intensity loop uses (camera + 0x70, count camera + 0x6c).
static struct {
    unsigned tick, candidates, count;
    bool valid;
    uint32_t candidate_type[POD_LIGHTS];
    float candidate[POD_LIGHTS][3], candidate_range[POD_LIGHTS];
    PodLight lights[POD_LIGHTS];
    float ambient[3], bias_ambient[4], falloff;
} pod_light_frame = {.tick = UINT32_MAX};

// 12.19 (Punkt 97): the light of the own pod from the table of the game. The game puts it into the camera when it draws the first mesh of a
// pod itself (0x48f23b), and takes the usual light back with the next other one. Read from the camera (until 12.18), it was only right as
// long as such a mesh came before the group: with Anakin's cockpit always, with other pods no longer since the engine flames are native
// (12.09), and for their last parts not before either. They shone in dark tunnels. All pods take the slot set last, as in the game.
static unsigned pod_light_lit_tick = UINT32_MAX;  // picture in which the own pod was below a node with a light
static struct {
    unsigned pictures, drawn, differs;  // from the table; the camera had a pod's light; and another one than the table
} pod_light_table;

static void note_pod_light(uint32_t node)
{
    if ((word(LIGHT_NODE_SET) || (word(node + NODE_LIGHT_SETTING) & SETTING_LIGHT)) && !word(LIGHT_OFF)) pod_light_lit_tick = catalog_tick;
}

// Puts one slot of the table into pod_light_frame. False: nothing changed. *same: the frame had this light already.
static bool pod_light_from_slot(uint32_t cam, const float *c, uint32_t slot, unsigned lamps, bool *same)
{
    float ambient[4], direction[2][3], color[2][3];
    PodLight lamp[2];
    if (slot >= LIGHT_SLOTS || pod_light_frame.count < lamps || !read_world(LIGHT_AMBIENTS + 16 * slot, ambient, sizeof(ambient))) return false;
    for (unsigned i = 0; i < lamps; ++i) {
        uint32_t index;
        if (!read_pod_light(word(cam + CAMERA_LIGHTS + 4 * i), &index, &lamp[i]) || index != i
            || !read_world(light_directions[i] + 16 * slot, direction[i], sizeof(direction[i]))
            || !read_world(light_colors[i] + 16 * slot, color[i], sizeof(color[i]))) return false;
    }
    *same = !memcmp(pod_light_frame.ambient, ambient, sizeof(pod_light_frame.ambient)) && pod_light_frame.candidates == lamps;
    memcpy(pod_light_frame.ambient, ambient, sizeof(pod_light_frame.ambient));
    if (word(LIVE_LIGHT_FLAGS) & 2) memcpy(pod_light_frame.bias_ambient, ambient, sizeof(ambient));
    pod_light_frame.candidates = lamps;
    for (unsigned i = 0; i < lamps; ++i) {
        const float *const world = direction[i];
        float d[3];
        for (unsigned k = 0; k < 3; ++k)
            d[k] = world[0] * c[k] + world[1] * c[3 + k] + world[2] * c[6 + k] + (lamp[i].type == 1 ? c[9 + k] : 0.0f);
        *same = *same && !memcmp(pod_light_frame.candidate[i], d, sizeof(d))
            && !memcmp(pod_light_frame.lights[i].color, color[i], sizeof(color[i]));
        memcpy(pod_light_frame.candidate[i], d, sizeof(d));
        pod_light_frame.candidate_type[i] = lamp[i].type;
        pod_light_frame.candidate_range[i] = lamp[i].range;
        memcpy(pod_light_frame.lights[i].color, color[i], sizeof(color[i]));
    }
    return true;
}

static void pod_light_from_table(uint32_t cam, const float *c)
{
    bool same;
    const bool drawn = word(LIGHT_DRAWN) & 0xff;
    if (!pod_light_from_slot(cam, c, word(LIGHT_NUMBER), (int32_t)word(LIGHT_LAMPS) > 1 ? 2 : 1, &same)) return;
    ++pod_light_table.pictures;
    pod_light_table.drawn += drawn;
    pod_light_table.differs += drawn && !same;
}

static bool read_pod_light_frame(void)
{
    if (pod_light_frame.tick == catalog_tick) return pod_light_frame.valid;
    pod_light_frame.tick = catalog_tick;
    pod_light_frame.valid = false;
    const uint32_t cam = word(CAMERA_REF);
    const float *c = camera.matrix;
    float ambient[4] = {0};
    if (!cam || !read_world(cam + CAMERA_LIGHT_FALLOFF, &pod_light_frame.falloff, sizeof(pod_light_frame.falloff))
        || !read_world(cam + CAMERA_LIGHT_AMBIENT, ambient, sizeof(ambient))) return false;
    memcpy(pod_light_frame.ambient, ambient, sizeof(pod_light_frame.ambient));
    memset(pod_light_frame.bias_ambient, 0, sizeof(pod_light_frame.bias_ambient));
    if (word(LIVE_LIGHT_FLAGS) & 2) memcpy(pod_light_frame.bias_ambient, ambient, sizeof(ambient));
    const unsigned candidates = word(LIGHT_CANDIDATE_COUNT);
    if (candidates > POD_LIGHTS) return false;
    for (unsigned k = 0; k < candidates; ++k) {
        uint32_t index;
        PodLight light;
        float world[3];
        if (!read_pod_light(word(LIGHT_CANDIDATES + k * 4), &index, &light) || index > 127
            || !read_world(cam + CAMERA_LIGHT_VECTORS + index * 12, world, sizeof(world))) return false;
        float *d = pod_light_frame.candidate[k];
        for (unsigned i = 0; i < 3; ++i)
            d[i] = world[0] * c[i] + world[1] * c[3 + i] + world[2] * c[6 + i] + (light.type == 1 ? c[9 + i] : 0.0f);
        pod_light_frame.candidate_type[k] = light.type;
        pod_light_frame.candidate_range[k] = light.range;
    }
    const unsigned count = word(cam + CAMERA_LIGHT_COUNT);
    if (count > POD_LIGHTS) return false;
    for (unsigned j = 0; j < count; ++j) {
        uint32_t index;
        if (!read_pod_light(word(cam + CAMERA_LIGHTS + j * 4), &index, &pod_light_frame.lights[j])) return false;
    }
    pod_light_frame.candidates = candidates;
    pod_light_frame.count = count;
    if (pod_light_lit_tick == catalog_tick && !pod_light_camera && !preview_scene && !menu_models_scene) pod_light_from_table(cam, c);
    pod_light_frame.valid = true;
    return true;
}

// 12.21 (Punkt 99): the light of the opponents, slot 0 with one lamp. Only the own pod gets a light node (0x465bd3 asks for its mark 0x20),
// so the game draws all others in the usual light of the scene (0x48f255). Leaves pod_light_frame as it is.
static typeof(pod_light_frame) usual_light = {.tick = UINT32_MAX};
static unsigned usual_light_pictures, usual_light_failed;

static bool read_usual_light(void)
{
    if (usual_light.tick == catalog_tick) return usual_light.valid;
    const typeof(pod_light_frame) kept = pod_light_frame;
    const typeof(pod_light_table) counted = pod_light_table;
    bool same;
    pod_light_frame.tick = UINT32_MAX;
    const bool valid = read_pod_light_frame() && pod_light_from_slot(word(CAMERA_REF), camera.matrix, 0, 1, &same);
    usual_light = pod_light_frame;
    usual_light.tick = catalog_tick;
    usual_light.valid = valid;
    pod_light_frame = kept;
    pod_light_table = counted;
    ++usual_light_pictures;
    usual_light_failed += !valid;
    return valid;
}

// Vertex light of one lighting mode 3 mesh as rdLight_CalcVertexIntensities (0x490550) computes it inside
// rdModel3_DrawMesh (0x48f210). v is the camera-space mesh matrix; the model-space light vectors use its inverse
// (orthogonal axes, inverse = transpose over squared axis length, as 0x492680 on the world matrix).
// 18. Dezember (Punkt 61): split so that the helper thread can compute the points (pod_light_points) from what CPU2 prepared
// (pod_light_locals and the arrays). The synchronous path calls the same functions.
static bool pod_light_locals(uint32_t mesh, const float *v, float (*local)[3])
{
    float radius = 0.0f;
    if (!read_world(mesh + MESH_RADIUS, &radius, sizeof(radius))) return false;
    float inverse_length[3];
    for (unsigned a = 0; a < 3; ++a) {
        const float length = v[3 * a] * v[3 * a] + v[3 * a + 1] * v[3 * a + 1] + v[3 * a + 2] * v[3 * a + 2];
        if (!(length > 0.0f)) return false;
        inverse_length[a] = 1.0f / length;
    }
    // Model-space light vectors in the original's selection order: directional lights always, point lights when
    // they reach the mesh (range + radius beyond the distance to the mesh origin). The others stay zero.
    memset(local, 0, POD_LIGHTS * sizeof(*local));
    unsigned selected = 0;
    for (unsigned k = 0; k < pod_light_frame.candidates; ++k) {
        const uint32_t type = pod_light_frame.candidate_type[k];
        if (type > 1) continue;
        float d[3];
        memcpy(d, pod_light_frame.candidate[k], sizeof(d));
        if (type == 1) {
            for (unsigned i = 0; i < 3; ++i) d[i] -= v[9 + i];
            const float distance = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (!(pod_light_frame.candidate_range[k] + radius > distance)) continue;
        }
        float *out = local[selected++];
        for (unsigned a = 0; a < 3; ++a)
            out[a] = (d[0] * v[3 * a] + d[1] * v[3 * a + 1] + d[2] * v[3 * a + 2]) * inverse_length[a];
        if (type == 0) {
            const float length = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
            if (!(length > 0.0f)) return false;
            for (unsigned a = 0; a < 3; ++a) out[a] /= length;
        }
    }
    return true;
}

// The vertex light of n points from the model-space light vectors; reads only what it gets (also on the helper thread).
static __attribute__((noinline)) void pod_light_points(unsigned n, const float (*xyz)[3], const float (*normal)[3],
    const float (*base)[4], const float (*local)[3], unsigned count, const PodLight *lights, float falloff, const float *ambient,
    float (*intensity)[4])
{
    for (unsigned p = 0; p < n; ++p) {
        float *out = intensity[p];
        out[0] = ambient[0];
        out[1] = ambient[1];
        out[2] = ambient[2];
        out[3] = 1.0f;
        for (unsigned j = count; j-- > 0;) {
            const PodLight *light = &lights[j];
            const float *l = local[j], *normal_p = normal[p];
            if (light->type == 0) {
                const float d = normal_p[0] * l[0] + normal_p[1] * l[1] + normal_p[2] * l[2];
                if (d > 0.0f) for (unsigned i = 0; i < 3; ++i) out[i] += light->color[i] * d;
            } else if (light->type == 1) {
                float to[3] = {l[0] - xyz[p][0], l[1] - xyz[p][1], l[2] - xyz[p][2]};
                const float distance = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
                if (distance < light->range && distance > 0.0f) {
                    const float d = (normal_p[0] * to[0] + normal_p[1] * to[1] + normal_p[2] * to[2]) / distance;
                    if (d > 0.0f) {
                        const float fade = distance * falloff;
                        for (unsigned i = 0; i < 3; ++i) out[i] += (light->color[i] - fade) * d;
                    }
                }
            }
            // 0x4906ec multiplies by the vertex color inside the light loop: once per camera light, so it enters
            // as often as the camera has lights, and not at all without lights.
            for (unsigned i = 0; i < 4; ++i) out[i] *= base[p][i];
        }
    }
}

static bool pod_light_intensities(uint32_t mesh, const Mesh *header, const float *v, float (*intensity)[4])
{
    const unsigned n = header->point_count;
    if (!n || n > MAX_POINTS || !read_pod_light_frame()) return false;
    // Same callers as relight_pod_mesh with its static buffers, so one set of spare copies is enough.
    static float spare_xyz[MAX_POINTS][3], spare_normal[MAX_POINTS][3], spare_base[MAX_POINTS][4];
    const float (*xyz)[3] = mapped_span(header->points, n * sizeof(*xyz), spare_xyz);
    const float (*normal)[3] = mapped_span(header->normals, n * sizeof(*normal), spare_normal);
    const float (*base)[4] = mapped_span(header->colors, n * sizeof(*base), spare_base);
    float local[POD_LIGHTS][3];
    if (!xyz || !normal || !base || !pod_light_locals(mesh, v, local)) return false;
    pod_light_points(n, xyz, normal, base, (const float (*)[3])local, pod_light_frame.count, pod_light_frame.lights,
        pod_light_frame.falloff, pod_light_frame.ambient, intensity);
    return true;
}

// The face colours of a lit mesh as decode() packs them, one per buffer vertex (point: its point index, light_corner_points).
static __attribute__((noinline)) unsigned pod_light_pack(const Face *faces, unsigned face_count, const uint16_t *point,
    int32_t scene_light, const float *bias_ambient, const float (*intensity)[4], uint32_t *colors)
{
    unsigned written = 0;
    for (unsigned f = 0; f < face_count; ++f) {
        const Face *face = &faces[f];
        const int32_t lighting = face->lighting < scene_light ? face->lighting : scene_light;
        float bias[4];
        for (unsigned i = 0; i < 4; ++i) bias[i] = face->color[i] + bias_ambient[i];
        for (unsigned j = 0; j < face->count; ++j, ++written)
            colors[written] = pack_opaque_face_color(intensity[point[written]], bias, lighting);
    }
    return written;
}

// One fast own-pod mesh: vertex light as rdModel3_DrawMesh (0x48f210) and rdLight_CalcVertexIntensities (0x490550)
// compute it, then the face colors as decode() packs them. The model-space light vectors come from the camera-space
// mesh matrix (orthogonal axes, inverse = transpose over squared axis length, as 0x492680). 1 relit, 0 not needed.
static unsigned relight_reason, relight_where;
// 09.34: meshes whose relight failed in the last relight_player_range (the preview hands them to the original).
enum { RELIGHT_FAILED_LIMIT = 16 };
static struct {
    uint32_t mesh;
    unsigned reason, resident_points, buffer_vertices;
    bool twin;
} relight_failed[RELIGHT_FAILED_LIMIT];
static unsigned relight_failed_count;
static bool relight_twin;
static unsigned opponent_relit, opponent_queued;
static uint64_t opponent_relight_us;
// 11.21 (marker pod-walk-timing): CPU2 time of the pod walks (0 opponents, 1 own pod) and of taking the opponents' colours.
static uint64_t pod_walk_us[2], opponent_finish_us;
static unsigned opponent_calls;  // 11.22: relight_pod_mesh calls of relight_opponents (11.22 timed them too, two clock calls each)

static int relight_fail(unsigned reason)
{
    relight_reason = reason;
    return -1;
}

// 10.73: the corner lists of a lit pod mesh's faces, as the point index of each buffer vertex, per cache slot. They are static model
// data; until 10.72 relight_pod_mesh read them face by face from guest memory in every picture (Kern 2, diagnosis 10.72: face colours
// 0.46 ms per picture on all courses, ≈ 70 meshes of the own pod). An entry holds for its slot's source, pod generation and point
// count; each face is checked against the address and length of its list in every picture, any change reads them anew.
// The point index per buffer vertex, or NULL with the reason of relight_fail (4: corner list, 5: point index, 6: vertex count).
static LightCorners *light_corner_entry(const ResidentMesh *resident)
{
    const ptrdiff_t slot = resident - cache;
    return slot >= 0 && slot < (ptrdiff_t)cache_slots ? &light_corners[slot] : NULL;
}

// 18. Dezember (Punkt 61): the check in two parts, the header on CPU2, the faces also on the helper thread.
static bool light_corners_header(const LightCorners *entry, const ResidentMesh *resident, unsigned face_count, unsigned n)
{
    return entry->point && entry->source == resident->source && entry->generation == resident->generation
        && entry->faces == face_count && entry->points == resident->points && entry->point_count == n;
}

static bool light_corners_faces(const LightCorners *entry, const Face *faces, unsigned face_count)
{
    for (unsigned f = 0; f < face_count; ++f)
        if (faces[f].xyz != entry->face_xyz[f] || faces[f].count != entry->face_count[f]) return false;
    return true;
}

static const uint16_t *light_corner_points(const ResidentMesh *resident, const Face *faces, unsigned face_count, unsigned n,
    unsigned *reason)
{
    LightCorners *entry = light_corner_entry(resident);
    if (!entry) {
        *reason = 4;
        return NULL;
    }
    if (light_corners_header(entry, resident, face_count, n) && light_corners_faces(entry, faces, face_count)) return entry->point;
    entry->source = 0;
    if (entry->face_capacity < face_count) {
        uint32_t *xyz = realloc(entry->face_xyz, face_count * sizeof(*xyz));
        if (xyz) entry->face_xyz = xyz;
        uint32_t *count = realloc(entry->face_count, face_count * sizeof(*count));
        if (count) entry->face_count = count;
        if (!xyz || !count) {
            *reason = 4;
            return NULL;
        }
        entry->face_capacity = face_count;
    }
    if (entry->point_capacity < resident->points) {
        uint16_t *point = realloc(entry->point, resident->points * sizeof(*point));
        if (!point) {
            *reason = 4;
            return NULL;
        }
        entry->point = point;
        entry->point_capacity = resident->points;
    }
    unsigned written = 0;
    for (unsigned f = 0; f < face_count; ++f) {
        const Face *face = &faces[f];
        uint32_t spare_corner[MAX_POINTS];
        if (face->count > MAX_POINTS) {
            *reason = 4;
            return NULL;
        }
        const uint32_t *corner = mapped_span(face->xyz, face->count * sizeof(*corner), spare_corner);
        if (!corner || face->count > resident->points - written) {
            *reason = 4;
            return NULL;
        }
        for (unsigned j = 0; j < face->count; ++j) {
            if (corner[j] >= n) {
                *reason = 5;
                return NULL;
            }
            entry->point[written++] = (uint16_t)corner[j];
        }
        entry->face_xyz[f] = face->xyz;
        entry->face_count[f] = face->count;
    }
    if (written != resident->points) {
        *reason = 6;
        return NULL;
    }
    entry->faces = face_count;
    entry->points = resident->points;
    entry->point_count = n;
    entry->generation = resident->generation;
    entry->source = resident->source;
    ++light_corner_builds;
    return entry->point;
}

// 18. Dezember (Punkt 61, marker pod-light-timing): where the own pod's relight (2.1 ms per picture on Spice Mine Run, ≈ 71 meshes,
// ≈ 1390 points) spends its time: 0 header and twin, 1 vertex light, 2 corner lists, 3 face colours, 4 upload.
static int relight_timing = -1;
static uint64_t relight_phase_us[5], relight_phase_mark;

static void relight_phase(unsigned phase)
{
    if (relight_timing <= 0) return;
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (relight_phase_mark) relight_phase_us[phase] += now - relight_phase_mark;
    relight_phase_mark = now;
}

// 18. Dezember 2026 (Punkt 61, Schritt 1, Entscheidung des Nutzers): the own pod's relight on the helper thread (core3_helper.c).
// place_player_group prepares one job per mesh on CPU2 (header, twin, model-space light vectors, the lights of the picture and the
// pointers to the guest arrays); the helper computes vertex light and face colours; flush_player_group takes the colours right
// before it draws the group, and computes jobs the helper has not started yet itself. The helper calls no read_world, mapped or
// word: resolve() (race_tick.c) gives the image only to CPU2, any other thread would read the live memory the game thread changes.
// It only follows the pointers CPU2 took (image or fixed model data, each array in one piece), which stay as they are until the
// picture is done. Synchronous as before: every 64th picture (colour check corner_checks), menus and preview, the other callers of
// relight_player_range, diagnosis pictures, arrays that are not in one piece (spare copies), new corner lists, a full job list.
// Marker pod-light-sync: everything synchronous. Every picture with (tick & 63) == 32 computes the colours of each job once more on
// CPU2 after the upload and compares them (world_pod_light_async check_mismatches).
// 11.31: 384 jobs and 64 K colours (Buy Parts relights ≈ 230 menu meshes per picture; until 11.30 192 / 32 K for the race).
enum { POD_LIGHT_JOBS = 384, POD_LIGHT_COLORS = 65536, POD_JOB_INDEX_BITS = 12 };
enum { POD_JOB_QUEUED, POD_JOB_DONE, POD_JOB_CORNERS };
typedef struct {
    const float (*xyz)[3], (*normal)[3], (*base)[4];
    const Face *faces;
    const LightCorners *corners;
    uint32_t *colors;
    ResidentMesh *resident;  // CPU2 only
    uint32_t mesh;
    unsigned mesh_index, n, face_count, points, light_count, old_lit_tick;
    int32_t scene_light;
    float falloff, ambient[3], bias_ambient[4];
    float local[POD_LIGHTS][3];
    PodLight lights[POD_LIGHTS];
    atomic_uint state;
} PodLightJob;
static PodLightJob pod_light_jobs[POD_LIGHT_JOBS];
static uint32_t pod_light_colors[POD_LIGHT_COLORS];
// CPU2: jobs and colours of this picture. Shared: next job to take and jobs posted, each as (epoch << 12) | count; a reset starts a
// new epoch, so a thread that took its values before cannot take a job of the next picture.
static unsigned pod_light_prepared, pod_light_colors_used, pod_light_epoch;
// 11.31: the picture of the queued jobs (catalog_tick, in menus menu_tick) for the check in pod_light_finish; in a menu the jobs are
// finished at the scene end, where catalog_tick is the race's again.
static unsigned pod_light_queue_tick;
static atomic_uint pod_light_next, pod_light_posted, pod_light_helper_jobs;
static uint16_t pod_light_job_of[COARSE_POD_MESHES];  // job + 1 of a coarse pod mesh in this picture, 0: none
static struct {
    unsigned frames, jobs, own_jobs, fallbacks, corners, failed, waits, overtaken, checks, check_mismatches, dropped;
    uint64_t wait_us;
} pod_light_stats;

static bool pod_light_claim(unsigned limit, unsigned *index)
{
    unsigned next = atomic_load(&pod_light_next);
    for (;;) {
        const unsigned posted = atomic_load(&pod_light_posted);
        if (next >> POD_JOB_INDEX_BITS != posted >> POD_JOB_INDEX_BITS) return false;  // a reset is going on
        const unsigned taken = next & ((1u << POD_JOB_INDEX_BITS) - 1), count = posted & ((1u << POD_JOB_INDEX_BITS) - 1);
        if (taken >= count || taken >= limit) return false;
        if (atomic_compare_exchange_weak(&pod_light_next, &next, next + 1)) {
            *index = taken;
            return true;
        }
    }
}

// The colours of one job; no guest memory, only what the job holds. Corner lists that no longer fit the faces: CPU2 builds them
// anew in pod_light_finish. The state goes into the job only when the colours do (not for CPU2's own copies).
static unsigned pod_light_compute(PodLightJob *job, float (*intensity)[4], uint32_t *colors)
{
    pod_light_points(job->n, job->xyz, job->normal, job->base, (const float (*)[3])job->local, job->light_count, job->lights,
        job->falloff, job->ambient, intensity);
    unsigned state = POD_JOB_CORNERS;
    if (light_corners_faces(job->corners, job->faces, job->face_count)) {
        pod_light_pack(job->faces, job->face_count, job->corners->point, job->scene_light, job->bias_ambient,
            (const float (*)[4])intensity, colors);
        state = POD_JOB_DONE;
    }
    if (colors == job->colors) atomic_store_explicit(&job->state, state, memory_order_release);
    return state;
}

// Helper thread (core3_helper.c).
void world_renderer_pod_light_help(void)
{
    static float intensity[MAX_POINTS][4];
    unsigned index;
    while (pod_light_claim(UINT32_MAX, &index)) {
        PodLightJob *job = &pod_light_jobs[index];
        pod_light_compute(job, intensity, job->colors);
        atomic_fetch_add_explicit(&pod_light_helper_jobs, 1, memory_order_relaxed);
    }
}

// The job of one mesh after relight_pod_mesh's header and twin. False: this mesh goes the synchronous way.
static bool pod_light_queue(NativeMesh *native, ResidentMesh *resident, const Mesh *header, const Face *faces,
    int32_t scene_light, unsigned mesh_index)
{
    const unsigned n = header->point_count;
    if (pod_light_prepared >= POD_LIGHT_JOBS || mesh_index >= COARSE_POD_MESHES || !n || n > MAX_POINTS || !header->face_count
        || !resident->points || resident->points > MAX_POINTS || resident->points > POD_LIGHT_COLORS - pod_light_colors_used
        || !read_pod_light_frame() || pod_light_frame.count > POD_LIGHTS) return false;
    // Each array in one piece: a spare copy would be overwritten by the next mesh.
    const float (*xyz)[3] = mapped(header->points, n * sizeof(*xyz));
    const float (*normal)[3] = mapped(header->normals, n * sizeof(*normal));
    const float (*base)[4] = mapped(header->colors, n * sizeof(*base));
    const LightCorners *corners = light_corner_entry(resident);
    if (!xyz || !normal || !base || !corners || !light_corners_header(corners, resident, header->face_count, n)) return false;
    PodLightJob *job = &pod_light_jobs[pod_light_prepared];
    if (!pod_light_locals(native->mesh, native->view.matrix, job->local)) return false;
    job->xyz = xyz;
    job->normal = normal;
    job->base = base;
    job->faces = faces;
    job->corners = corners;
    job->colors = pod_light_colors + pod_light_colors_used;
    job->resident = resident;
    job->mesh = native->mesh;
    job->mesh_index = mesh_index;
    job->n = n;
    job->face_count = header->face_count;
    job->points = resident->points;
    job->scene_light = scene_light;
    job->old_lit_tick = resident->lit_tick;
    job->light_count = pod_light_frame.count;
    memcpy(job->lights, pod_light_frame.lights, job->light_count * sizeof(*job->lights));
    job->falloff = pod_light_frame.falloff;
    memcpy(job->ambient, pod_light_frame.ambient, sizeof(job->ambient));
    memcpy(job->bias_ambient, pod_light_frame.bias_ambient, sizeof(job->bias_ambient));
    atomic_store_explicit(&job->state, POD_JOB_QUEUED, memory_order_relaxed);
    pod_light_colors_used += resident->points;
    pod_light_job_of[mesh_index] = (uint16_t)(++pod_light_prepared);
    ++pod_light_stats.jobs;
    pod_light_queue_tick = catalog_tick;
    return true;
}

static void pod_light_post(void)
{
    const unsigned posted = (pod_light_epoch << POD_JOB_INDEX_BITS) | pod_light_prepared;
    if (atomic_load(&pod_light_posted) == posted) return;
    atomic_store(&pod_light_posted, posted);
    core3_helper_wake(CORE3_HELPER_POD_LIGHT);
}

// CPU2, before the next picture prepares jobs (scene begin, abandon): jobs nobody took are dropped, the ones the helper is computing
// end first, because the next picture reuses jobs and colours.
static void pod_light_reset(void)
{
    if (!pod_light_prepared) return;
    ++pod_light_stats.frames;
    const unsigned old = atomic_exchange(&pod_light_next, (pod_light_epoch + 1) << POD_JOB_INDEX_BITS);
    ++pod_light_epoch;
    atomic_store(&pod_light_posted, pod_light_epoch << POD_JOB_INDEX_BITS);
    const unsigned taken = old & ((1u << POD_JOB_INDEX_BITS) - 1);
    for (unsigned i = 0; i < pod_light_prepared; ++i) {
        PodLightJob *job = &pod_light_jobs[i];
        if (i < taken) {
            while (atomic_load_explicit(&job->state, memory_order_acquire) == POD_JOB_QUEUED) {}
        }
        if (pod_light_job_of[job->mesh_index] == i + 1) {
            pod_light_job_of[job->mesh_index] = 0;
            ++pod_light_stats.dropped;
        }
    }
    pod_light_prepared = pod_light_colors_used = 0;
}

static void pod_light_finish(unsigned mesh_index)
{
    const unsigned index = pod_light_job_of[mesh_index] - 1u;
    pod_light_job_of[mesh_index] = 0;
    PodLightJob *job = &pod_light_jobs[index];
    static float intensity[MAX_POINTS][4];
    static uint32_t own_colors[MAX_POINTS];
    // Jobs up to this one that the helper has not taken yet: CPU2 computes them itself.
    unsigned own;
    while (pod_light_claim(index + 1, &own)) {
        pod_light_compute(&pod_light_jobs[own], intensity, pod_light_jobs[own].colors);
        ++pod_light_stats.own_jobs;
    }
    const uint32_t *colors = job->colors;
    unsigned state = atomic_load_explicit(&job->state, memory_order_acquire);
    if (state == POD_JOB_QUEUED) {
        // The helper is on it. Should it stand still (core 0 below RacerRender), CPU2 computes the job into its own buffer.
        ++pod_light_stats.waits;
        const uint64_t began = sceKernelGetSystemTimeWide();
        uint64_t now = began;
        while ((state = atomic_load_explicit(&job->state, memory_order_acquire)) == POD_JOB_QUEUED && now - began < 400)
            now = sceKernelGetSystemTimeWide();
        pod_light_stats.wait_us += now - began;
        if (state == POD_JOB_QUEUED) {
            ++pod_light_stats.overtaken;
            state = pod_light_compute(job, intensity, own_colors);
            colors = own_colors;
        }
    }
    const NativeMesh *native = &coarse_pod_meshes[mesh_index];
    // The mesh list stays as it is until the pod's groups are drawn (flush_player_group relies on it); checked all the same.
    bool okay = native->mesh == job->mesh && native->resident == job->resident;
    if (okay && state == POD_JOB_CORNERS) {
        // The faces' corner lists changed: read anew from the guest (CPU2), then the colours here.
        ++pod_light_stats.corners;
        unsigned reason = 0;
        const uint16_t *point = light_corner_points(job->resident, job->faces, job->face_count, job->n, &reason);
        okay = point != NULL;
        if (okay) {
            pod_light_points(job->n, job->xyz, job->normal, job->base, (const float (*)[3])job->local, job->light_count,
                job->lights, job->falloff, job->ambient, intensity);
            pod_light_pack(job->faces, job->face_count, point, job->scene_light, job->bias_ambient,
                (const float (*)[4])intensity, own_colors);
            colors = own_colors;
        }
    }
    if (okay) {
        const uint64_t upload = stat_clock();
        okay = vita_graphics_update_mesh_colors(&native->buffer, colors, job->points);
        if (upload) pod_relight.upload_us += sceKernelGetSystemTimeWide() - upload;
    }
    if (okay && (pod_light_queue_tick & 63) == 32 && state == POD_JOB_DONE) {
        // Check: the same job once more on CPU2 after the upload.
        static uint32_t check[MAX_POINTS];
        pod_light_compute(job, intensity, check);
        ++pod_light_stats.checks;
        pod_light_stats.check_mismatches += memcmp(check, colors, job->points * sizeof(*check)) != 0;
    }
    if (!okay) {
        job->resident->lit_tick = job->old_lit_tick;
        job->resident->lit_cached = false;  // 11.31: the menu relight cache (relight_pod_mesh) must not keep these colours
        ++pod_light_stats.failed;
        ++pod_relight.failed;
    }
}

static void pod_light_finish_group(const PlayerOrderGroup *group)
{
    for (unsigned i = group->first; i < group->first + group->count && i < COARSE_POD_MESHES; ++i)
        if (pod_light_job_of[i]) pod_light_finish(i);
}

// 11.21 (Punkt 61, Entscheidung des Nutzers): the pod meshes of the walks, remembered per raw mesh. A record keeps what staging takes
// from the resident entry (entry, flat, object, state, buffer, elements, the refusals colorless and translucent) in 128 bytes, so a pod
// mesh costs one record instead of retain()'s search through 370-byte cache entries and the scattered fields read after it (diagnosis
// 11.20: retain 1.1-2.7 µs and staging ≈ 3 µs per mesh, ≈ 230 pod meshes per picture). In a race a resident entry only changes its
// texture (refreshed here as before), its placement (pod_cull, still on the entry) and its light fields; release_meshes and the menu
// paths that clear or take over slots advance cache_epoch, a new pod generation or race does not find the old records. The order of
// the meshes stays that of the walk. Every picture with (tick & 63) == POD_MEMO_CHECK goes the old way and compares the record with
// what retain() found (world_pod_stage checks/mismatches; a mismatch replaces the record). Marker pod-stage-old: the old way only.
// 11.22: 2048 slots and 16 steps (11.21 had 1024 and 8: ≈ 5 pod meshes per picture found no slot), the refusals of retain() that stay
// (rejected slots) and the own pod's twins (key lifted | 3, relight_pod_mesh) as well.
enum { POD_MEMO_SLOTS = 2048, POD_MEMO_BITS = 11, POD_MEMO_PROBES = 16 };
typedef struct __attribute__((aligned(32))) {
    uint32_t raw, lifted, generation, epoch, load;
    ResidentMesh *resident;
    const char *refusal;  // NULL: staged; else the old way's refusal (colorless, translucent, a rejected slot's reason)
    uint32_t object;
    unsigned elements;
    bool flat;
    VitaRetainedMesh buffer;
    VitaGraphicsState state;
} PodMemo;
static PodMemo pod_memo[POD_MEMO_SLOTS];
static const char pod_refusal_colorless[] = "colorless", pod_refusal_translucent[] = "translucent";
static struct {
    unsigned hits, misses, stored, full, checks, mismatches, twin_hits, refusal_hits;
} pod_memo_stats;

static unsigned pod_memo_home(uint32_t raw)
{
    return ((raw ^ (raw >> 15)) * UINT32_C(2654435761)) >> (32 - POD_MEMO_BITS);
}

static bool pod_memo_current(const PodMemo *memo)
{
    return memo->epoch == cache_epoch && memo->generation == pod_generation && memo->load == loaded_race;
}

static void pod_memo_prefetch(uint32_t raw)
{
    const char *at = (const char *)&pod_memo[pod_memo_home(raw)];
    __builtin_prefetch(at);
    __builtin_prefetch(at + 32);
    __builtin_prefetch(at + 64);
    __builtin_prefetch(at + 96);
}

// The record of raw, also an outdated one (the caller decides); NULL: none within POD_MEMO_PROBES slots.
static PodMemo *pod_memo_find(uint32_t raw)
{
    const unsigned home = pod_memo_home(raw);
    for (unsigned i = 0; i < POD_MEMO_PROBES; ++i) {
        PodMemo *memo = &pod_memo[(home + i) & (POD_MEMO_SLOTS - 1)];
        if (memo->raw == raw) return memo;
        if (!memo->raw) return NULL;
    }
    return NULL;
}

// Where raw's record goes: its own slot, an empty one or an outdated one on its way. Records are never removed, so an empty slot
// ends every search.
static PodMemo *pod_memo_place(uint32_t raw)
{
    const unsigned home = pod_memo_home(raw);
    PodMemo *outdated = NULL;
    for (unsigned i = 0; i < POD_MEMO_PROBES; ++i) {
        PodMemo *memo = &pod_memo[(home + i) & (POD_MEMO_SLOTS - 1)];
        if (memo->raw == raw || !memo->raw) return memo;
        if (!outdated && !pod_memo_current(memo)) outdated = memo;
    }
    if (!outdated) ++pod_memo_stats.full;
    return outdated;
}

static bool pod_memo_same_state(const VitaGraphicsState *a, const VitaGraphicsState *b)
{
    return a->depth_func == b->depth_func && a->alpha_func == b->alpha_func && a->alpha_ref == b->alpha_ref && a->cull == b->cull
        && a->src_blend == b->src_blend && a->dst_blend == b->dst_blend && a->texture_blend == b->texture_blend
        && a->address_u == b->address_u && a->address_v == b->address_v && a->min_filter == b->min_filter
        && a->mag_filter == b->mag_filter && a->fog_color == b->fog_color && !memcmp(&a->fog_start, &b->fog_start, sizeof(float))
        && !memcmp(&a->fog_end, &b->fog_end, sizeof(float)) && a->depth_test == b->depth_test && a->depth_write == b->depth_write
        && a->blend == b->blend;
}

// The old way found mesh for raw (NULL: a refusal that stays; memo: its current record in a check picture, else NULL): compare, then
// remember.
static void pod_memo_note(PodMemo *memo, uint32_t raw, uint32_t lifted, ResidentMesh *mesh, bool flat, const char *refusal)
{
    static const ResidentMesh none;
    const ResidentMesh *from = mesh ? mesh : &none;
    if (memo) {
        ++pod_memo_stats.checks;
        if (memo->lifted == lifted && memo->resident == mesh && memo->flat == flat && memo->refusal == refusal
            && memo->object == from->object && memo->elements == from->elements
            && !memcmp(&memo->buffer, &from->buffer, sizeof(memo->buffer)) && pod_memo_same_state(&memo->state, &from->state))
            return;
        ++pod_memo_stats.mismatches;
    }
    PodMemo *place = memo ? memo : pod_memo_place(raw);
    if (!place) return;
    *place = (PodMemo){.raw = raw, .lifted = lifted, .generation = pod_generation, .epoch = cache_epoch, .load = loaded_race,
        .resident = mesh, .refusal = refusal, .object = from->object, .elements = from->elements, .flat = flat,
        .buffer = from->buffer, .state = from->state};
    ++pod_memo_stats.stored;
}

// A current record of key for lifted, NULL if none (or the caller's diagnostics need the old way).
static PodMemo *pod_memo_current_of(uint32_t key, uint32_t lifted)
{
    PodMemo *memo = pod_memo_find(key);
    return memo && memo->lifted == lifted && pod_memo_current(memo) ? memo : NULL;
}



static int relight_pod_mesh(NativeMesh *native, int queue_mesh)
{
    if (relight_timing < 0) relight_timing = sceIoRemove("ux0:/data/SW_RACER/pod-light-timing.txt") >= 0;
    relight_phase_mark = 0;
    relight_phase(0);
    static float intensity[MAX_POINTS][4];
    static uint32_t colors[MAX_POINTS];
    ResidentMesh *resident = (ResidentMesh *)native->resident;
    Mesh header;
    relight_twin = false;
    if (!resident || !resident->pod_lit || native->pose) return 0;
    // 11.23 (Punkt 61): a mesh below lighting mode 3 is never relit (the scene's mode can only lower it), so its header is read again
    // only in the check pictures. Many pod meshes are such ones: in 11.22 relight_opponents called this ≈ 133 times per picture on
    // Spice Mine Run for ≈ 1.5 relit meshes (≈ 0.3 ms), each reading the header from guest memory, because such a mesh never gets a
    // lit_tick and counts as new in every picture. Marker pod-light-mode-old: every header read as before.
    const bool mode_cache = pod_light_mode_cache && !menu_models_scene && !preview_scene;
    const bool mode_check = (catalog_tick & 63) == POD_MEMO_CHECK;
    if (mode_cache && resident->header_lighting_known && resident->header_lighting < 3 && !mode_check) {
        ++pod_light_mode_stats.skips;
        return 0;
    }
    if (!read_world(native->mesh + 0x44, &header, sizeof(header))) return relight_fail(1);
    if (mode_cache) {
        const uint8_t lighting = header.lighting < 255 ? (uint8_t)header.lighting : 255;
        if (mode_check && resident->header_lighting_known) {
            ++pod_light_mode_stats.checks;
            pod_light_mode_stats.mismatches += resident->header_lighting != lighting;
        }
        resident->header_lighting = lighting;
        resident->header_lighting_known = true;
    }
    int32_t scene_light = (int32_t)word(SCENE_LIGHT_MODE);
    if ((int32_t)header.lighting < scene_light) scene_light = (int32_t)header.lighting;
    // Only lighting mode 3 is recomputed by the original; the other modes keep their decoded values.
    if (scene_light != 3) return 0;
    bool is_twin = false;
    if (resident->lit_tick == catalog_tick + 1) {
        // Both engines share their mesh nodes under different matrices: the second instance this frame gets its
        // own copy (key bits 3) so that it keeps its own light, as the original computes it per draw.
        decoding_pod_light = true;
        if (menu_models_scene) {
            // 10.56: the twin has to come from the same decode as its base (menu_twin_origin), see retain.
            retain_expect = menu_twin_origin(resident);
            retain_expect_texture = resident->origin_texture;
        }
        // 11.22 (Punkt 61): a remembered twin (PodMemo, key mesh | 3) outside the menu and preview scenes.
        const bool memo_way = pod_stage_memo && !menu_models_scene && !preview_scene && !menu_walk;
        PodMemo *memo = memo_way ? pod_memo_current_of(native->mesh | 3, native->mesh) : NULL;
        ResidentMesh *twin;
        if (memo && memo->resident && (catalog_tick & 63) != POD_MEMO_CHECK) {
            twin = memo->resident;
            ++pod_memo_stats.twin_hits;
        } else {
            capture_joint_geometry = native->joint != 0;
            twin = retain(native->mesh | 3, native->mesh, 0, false);
            capture_joint_geometry = false;
            if (memo_way && twin) pod_memo_note(memo, native->mesh | 3, native->mesh, twin, false, NULL);
            else if (memo) {
                ++pod_memo_stats.checks;
                ++pod_memo_stats.mismatches;
                memo->epoch = 0;
            }
        }
        retain_expect = retain_expect_texture = 0;
        decoding_pod_light = false;
        if (menu_trace_frame)
            fprintf(report, "menu_trace_twin mesh=%08" PRIx32 " twin=%u decoded=%u points=%u/%u refusal=%s\n", native->mesh, twin != NULL,
                retain_decoded, twin ? twin->points : 0, resident->points, twin ? "-" : retain_refusal ? retain_refusal : "?");
        if (!twin || !twin->pod_lit || twin->points != resident->points || twin->lit_tick == catalog_tick + 1) {
            ++pod_relight.shared;
            // 10.50: a third placement in a menu scene (several figures of one model) would show the light of another one;
            // the original draws all placements of such a mesh (menu_stage_mesh drops it).
            if (menu_models_scene) return relight_fail(8);
            return 0;
        }
        ++pod_relight.twins;
        is_twin = relight_twin = true;
        resident = twin;
        native->resident = twin;
        native->buffer = twin->buffer;
    }
    // 10.54: in a menu scene the colours in this buffer stay valid while matrix and light are those of its last relight (menu
    // figures and parts mostly stand still; 10.50: 12.8 ms light per picture on Buy Parts). Base and face colours are part of
    // the mesh signature (menu_stage_mesh), a change sends the mesh to the original.
    if (menu_models_scene && menu_light_hash && resident->lit_cached && resident->lit_light == menu_light_hash
        && !memcmp(resident->lit_matrix, native->view.matrix, sizeof(resident->lit_matrix))) {
        resident->lit_tick = catalog_tick + 1;
        ++menu_stats.relight_cached;
        return 1;
    }
    resident->lit_cached = false;
    const unsigned n = header.point_count;
    static Face spare_faces[MAX_POINTS];
    if (header.face_count > MAX_POINTS) return relight_fail(2);
    const Face *faces = mapped_span(header.faces, header.face_count * sizeof(*faces), spare_faces);
    if (!faces) return relight_fail(2);
    if (queue_mesh >= 0) {
        // 18. Dezember (Punkt 61): on the helper thread, colours and upload in flush_player_group (pod_light_finish).
        if (faces != spare_faces && pod_light_queue(native, resident, &header, faces, scene_light, (unsigned)queue_mesh)) {
            resident->lit_tick = catalog_tick + 1;
            pod_relight.vertices += n;
            if (menu_models_scene && menu_light_hash) {
                // 11.31: as the synchronous way below; pod_light_finish clears lit_cached should the colours not arrive.
                memcpy(resident->lit_matrix, native->view.matrix, sizeof(resident->lit_matrix));
                resident->lit_light = menu_light_hash;
                resident->lit_cached = true;
                ++menu_stats.relight_done;
                ++menu_stats.relight_queued;
            }
            return 1;
        }
        ++pod_light_stats.fallbacks;
    }
    relight_phase(0);
    if (!pod_light_intensities(native->mesh, &header, native->view.matrix, intensity)) return relight_fail(3);
    relight_phase(1);
    unsigned corner_reason = 0;
    const uint16_t *point = light_corner_points(resident, faces, header.face_count, n, &corner_reason);
    if (!point) return relight_fail(corner_reason);
    relight_phase(2);
    // Face colour and light mode stay per picture (the corner lists only were the same every picture).
    const unsigned written = pod_light_pack(faces, header.face_count, point, scene_light, pod_light_frame.bias_ambient,
        (const float (*)[4])intensity, colors);
    if (!(catalog_tick & 63)) {
        // Check in every 64th picture: the colours as until 10.72, the corner lists read from guest memory (world_pod_light
        // corner_checks / corner_mismatches).
        ++light_corner_checks;
        unsigned at = 0;
        bool differ = false;
        for (unsigned f = 0; f < header.face_count && !differ; ++f) {
            const Face *face = &faces[f];
            const int32_t lighting = face->lighting < scene_light ? face->lighting : scene_light;
            uint32_t spare_corner[MAX_POINTS];
            const uint32_t *corner = face->count <= MAX_POINTS
                ? mapped_span(face->xyz, face->count * sizeof(*corner), spare_corner) : NULL;
            if (!corner || face->count > written - at) {
                differ = true;
                break;
            }
            float bias[4];
            for (unsigned i = 0; i < 4; ++i) bias[i] = face->color[i] + pod_light_frame.bias_ambient[i];
            for (unsigned j = 0; j < face->count && !differ; ++j, ++at)
                differ = corner[j] >= n || colors[at] != pack_opaque_face_color(intensity[corner[j]], bias, lighting);
        }
        light_corner_mismatches += differ || at != written;
    }
    if (pod_branch_frame) {
        const float *v = native->view.matrix;
        fprintf(pod_branch_file, "light_fast tick=%u mesh=%08" PRIx32 " where=%u cam=%08" PRIx32 " amb=%.3f,%.3f,%.3f"
            " lights=%u/%u model_mode=%" PRId32 " points=%u twin=%u v=%.4f,%.4f,%.4f,%.4f,%.4f,"
            "%.4f,%.4f,%.4f,%.4f,%.3f,%.3f,%.3f i0=%.4f,%.4f,%.4f\n", catalog_tick, native->mesh, relight_where,
            word(CAMERA_REF), pod_light_frame.ambient[0], pod_light_frame.ambient[1], pod_light_frame.ambient[2],
            pod_light_frame.candidates, pod_light_frame.count, (int32_t)word(SCENE_LIGHT_MODE), n, is_twin, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11],
            intensity[0][0], intensity[0][1], intensity[0][2]);
    }
    relight_phase(3);
    const uint64_t upload = stat_clock();
    const bool updated = vita_graphics_update_mesh_colors(&native->buffer, colors, written);
    relight_phase(4);
    if (upload) pod_relight.upload_us += sceKernelGetSystemTimeWide() - upload;
    if (!updated) return relight_fail(7);
    resident->lit_tick = catalog_tick + 1;
    pod_relight.vertices += n;
    if (menu_models_scene && menu_light_hash) {
        memcpy(resident->lit_matrix, native->view.matrix, sizeof(resident->lit_matrix));
        resident->lit_light = menu_light_hash;
        resident->lit_cached = true;
        ++menu_stats.relight_done;
    }
    return 1;
}

static typeof(pod_light_frame) own_pod_light;  // the lights the game set for the own pod, last picture
static uint32_t own_pod_light_generation = UINT32_MAX;

static void relight_player_range(unsigned first, unsigned end, bool queue)
{
    static unsigned last_tick = UINT32_MAX;
    const uint64_t began = diagnostic_clock();
    pod_relight.frames += last_tick != catalog_tick;
    last_tick = catalog_tick;
    relight_failed_count = 0;
    for (unsigned i = first; i < end && i < coarse_pod_count; ++i) {
        const int result = relight_pod_mesh(&coarse_pod_meshes[i], queue ? (int)i : -1);
        pod_relight.meshes += result > 0;
        pod_relight.where[relight_where & 3] += result > 0;
        pod_relight.failed += result < 0;
        if (result < 0 && relight_failed_count < RELIGHT_FAILED_LIMIT) {
            const NativeMesh *failed = &coarse_pod_meshes[i];
            const ResidentMesh *resident = failed->resident;
            relight_failed[relight_failed_count++] = (typeof(relight_failed[0])){.mesh = failed->mesh,
                .reason = relight_reason, .twin = relight_twin, .resident_points = resident ? resident->points : 0,
                .buffer_vertices = failed->buffer.vertex_count};
        }
        if (result < 0 && pod_branch_frame)
            fprintf(pod_branch_file, "light_fail tick=%u mesh=%08" PRIx32 " where=%u reason=%u\n", catalog_tick,
                coarse_pod_meshes[i].mesh, relight_where, relight_reason);
    }
    if (queue) pod_light_post();
    if (pod_light_frame.valid && pod_light_frame.tick == catalog_tick && !preview_scene) {
        own_pod_light = pod_light_frame;
        own_pod_light_generation = pod_generation;
    }
    pod_relight.us += diagnostic_clock() - began;
}

// 10.22: the opponents' light. Until 10.19 they kept what the original had computed for them in the camera flight; since the fast path
// draws them from the first picture on, nobody did and they shone white. New meshes at once, the others in turn. 12.21: in the usual light
// of the scene as in the game (read_usual_light); until then in the light of the own pod, which has the colour of the ground below it.
// 11.21 (Punkt 61, Entscheidung des Nutzers): with marker opponent-light-helper (11.22) their vertex light and colours on the helper
// thread as the own pod's (pod_light_queue, same exceptions: every 64th picture, menus, diagnosis pictures, new corner lists, arrays not
// in one piece); flush_coarse_pods takes the colours and uploads them before the pods go out. Measured in 11.21: no gain.
static void relight_opponents(unsigned first)
{
    WORKER_SCOPE(WORKER_IN_OPP_LIGHT);
    enum { REFRESH_PICTURES = 16 };
    if (pod_light_once || render_pod_scope || !own_pod_light.valid || own_pod_light_generation != pod_generation) return;
    const uint64_t began = pod_walk_timing ? (uint64_t)sceKernelGetSystemTimeWide() : stat_clock();
    const bool queue = opponent_light_async && pod_light_async && core3_helper_running() && (catalog_tick & 63)
        && !menu_models_scene && !preview_scene && !pod_branch_frame && !relight_timing && !coarse_actor_cull;
    const unsigned jobs = pod_light_stats.jobs;
    // 11.24: the own pod's lights only for a mesh that is relit (most are below lighting mode 3, see relight_pod_mesh).
    const bool mode_skip = pod_light_mode_cache && (catalog_tick & 63) != POD_MEMO_CHECK;
    bool swapped = false;
    typeof(pod_light_frame) kept;
    for (unsigned i = first; i < coarse_pod_count; ++i) {
        const ResidentMesh *resident = coarse_pod_meshes[i].resident;
        if (!resident || !resident->pod_lit || resident->lit_tick == catalog_tick + 1
            || (resident->lit_tick && (i + catalog_tick) % REFRESH_PICTURES)) continue;
        if (mode_skip && resident->header_lighting_known && resident->header_lighting < 3 && !coarse_pod_meshes[i].pose) {
            // As relight_pod_mesh would return at once.
            ++pod_light_mode_stats.skips;
            continue;
        }
        if (!swapped) {
            kept = pod_light_frame;
            pod_light_frame = !opponent_light_own && !preview_scene && !menu_models_scene && read_usual_light() ? usual_light : own_pod_light;
            pod_light_frame.tick = catalog_tick;
            swapped = true;
        }
        opponent_relit += relight_pod_mesh(&coarse_pod_meshes[i], queue ? (int)i : -1) > 0;
        ++opponent_calls;
    }
    if (swapped) pod_light_frame = kept;
    if (pod_light_stats.jobs != jobs) {
        opponent_queued += pod_light_stats.jobs - jobs;
        pod_light_post();
    }
    if (began) opponent_relight_us += sceKernelGetSystemTimeWide() - began;
}

// At the face loop of rdModel3_DrawMesh (0x48f5f1): frame is its ebp, the model argument at +8, the camera-space
// matrix at -0x70, the effective lighting mode in 0xdf7efc and the vertex light it just computed in mesh + 0x58.
void world_renderer_pod_light_probe(uint32_t frame)
{
    if (pod_light_probe && pod_branch_frame)
    {
        const uint32_t cam = word(CAMERA_REF);
        float ambient[3] = {0};
        if (cam) (void)read_world(cam + CAMERA_LIGHT_AMBIENT, ambient, sizeof(ambient));
        fprintf(pod_branch_file, "light_mode tick=%u mesh=%08" PRIx32 " mode=%" PRId32 " model_mode=%" PRId32
            " cam=%08" PRIx32 " amb=%.3f,%.3f,%.3f lights=%u/%u\n", catalog_tick, word(frame + 8),
            (int32_t)word(LIVE_LIGHT_MODE), (int32_t)word(SCENE_LIGHT_MODE), cam, ambient[0], ambient[1], ambient[2],
            word(LIGHT_CANDIDATE_COUNT), cam ? word(cam + CAMERA_LIGHT_COUNT) : 0);
    }
    if (!pod_light_probe || (int32_t)word(LIVE_LIGHT_MODE) != 3) return;
    static float mine[MAX_POINTS][4];
    // 09.11: the race tick stands still in the menu; read the vehicle selection's lights fresh for every mesh.
    if (preview_scene) pod_light_frame.tick = UINT32_MAX;
    const uint32_t mesh = word(frame + 8);
    Mesh header;
    float v[12];
    if (!mesh || !read_world(mesh + 0x44, &header, sizeof(header)) || !read_world(frame - 0x70, v, sizeof(v))) {
        ++light_probe.failed;
        return;
    }
    const unsigned n = header.point_count;
    if (!n || n > MAX_POINTS) {
        ++light_probe.fail_points;
        return;
    }
    const float (*original)[4] = mapped(header.light, n * sizeof(*original));
    if (!original) {
        ++light_probe.fail_map;
        return;
    }
    // First with the light list as the fast path caches it once per frame, then read fresh for this draw: a
    // difference between both means the game changes its lights between draws within a frame.
    if (!pod_light_intensities(mesh, &header, v, mine)) {
        ++light_probe.fail_calc;
        return;
    }
    float cached = 0.0f;
    for (unsigned p = 0; p < n; ++p)
        for (unsigned i = 0; i < 4; ++i) {
            const float d = fabsf(mine[p][i] - original[p][i]);
            if (d > cached || !(d == d)) cached = d == d ? d : 1e9f;
        }
    light_probe.cached_off += cached > 1.0f / 512.0f;
    if (cached > light_probe.cached_worst) light_probe.cached_worst = cached;
    pod_light_frame.tick = UINT32_MAX;
    const bool fresh = pod_light_intensities(mesh, &header, v, mine);
    if (!fresh) {
        ++light_probe.fail_calc;
        return;
    }
    ++light_probe.probes;
    float mesh_worst = 0.0f;
    for (unsigned p = 0; p < n; ++p)
        for (unsigned i = 0; i < 4; ++i) {
            const float d = fabsf(mine[p][i] - original[p][i]);
            if (d > mesh_worst) mesh_worst = d;
        }
    if (preview_light_lines && preview_light_lines <= 80) {
        fprintf(report, "preview_light_mesh n=%u mesh=%08" PRIx32 " points=%u worst=%.4f mine0=%.3f,%.3f,%.3f"
            " original0=%.3f,%.3f,%.3f\n", preview_light_lines++, mesh, n, mesh_worst, mine[0][0], mine[0][1], mine[0][2],
            original[0][0], original[0][1], original[0][2]);
    }
    if (pod_branch_frame)
        fprintf(pod_branch_file, "light_orig tick=%u mesh=%08" PRIx32 " points=%u worst=%.5f v=%.4f,%.4f,%.4f,%.4f,%.4f,"
            "%.4f,%.4f,%.4f,%.4f,%.3f,%.3f,%.3f i0=%.4f,%.4f,%.4f\n", catalog_tick, mesh, n, mesh_worst, v[0], v[1],
            v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], original[0][0], original[0][1], original[0][2]);
    for (unsigned p = 0; p < n; ++p) {
        float worst = 0.0f;
        for (unsigned i = 0; i < 4; ++i) {
            const float d = fabsf(mine[p][i] - original[p][i]);
            if (d > worst || !(d == d)) worst = d == d ? d : 1e9f;
        }
        light_probe.sum += worst;
        ++light_probe.vertices;
        light_probe.off_vertices += worst > 1.0f / 512.0f;
        if (worst > light_probe.worst) {
            light_probe.worst = worst;
            light_probe.worst_mesh = mesh;
            light_probe.worst_vertex = p;
            light_probe.worst_tick = catalog_tick;
            memcpy(light_probe.worst_mine, mine[p], sizeof(light_probe.worst_mine));
            memcpy(light_probe.worst_original, original[p], sizeof(light_probe.worst_original));
        }
    }
}

static bool partial_trace_open(void)
{
    if (!partial_trace || !active || catalog_tick < 300) return false;
    if (partial_trace_tick != catalog_tick) {
        if (partial_trace_frames == 3) return false;
        ++partial_trace_frames;
        partial_trace_tick = catalog_tick;
    }
    return true;
}

static void partial_trace_line(const char *format, ...)
{
    if (!partial_trace_open()) return;
    char line[256];
    va_list args;
    va_start(args, format);
    const int length = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length <= 0 || (size_t)length >= sizeof(line)
        || partial_trace_used + (size_t)length >= sizeof(partial_trace_text)) {
        ++partial_trace_dropped;
        return;
    }
    memcpy(partial_trace_text + partial_trace_used, line, (size_t)length);
    partial_trace_used += (size_t)length;
}

static void trace_partial_node(uint32_t address, uint32_t stack, const char *what, int value)
{
    const Node *node = address ? mapped(address, sizeof(*node)) : NULL;
    partial_trace_line("partial_trace tick=%u d=%u node=%08" PRIx32 " type=%04" PRIx32 " count=%u settings=%08" PRIx32
        " flags=%08" PRIx32 " what=%s value=%d\n", catalog_tick, partial_pod_stack ? partial_pod_stack - stack : 0,
        address, node ? node->type : 0, node ? node->count : 0, node ? node->settings : 0, node ? node->flags : 0,
        what, value);
}

static void trace_partial_mesh(const char *what, uint32_t raw, uint32_t lifted, const ResidentMesh *mesh)
{
    Mesh header = {0};
    if (lifted) (void)read_world(lifted + 0x44, &header, sizeof(header));
    partial_trace_line("partial_trace tick=%u what=%s raw=%08" PRIx32 " mesh=%08" PRIx32 " points=%u faces=%u"
        " retained=%u translucent=%u\n", catalog_tick, what, raw, lifted, header.point_count, header.face_count,
        mesh != NULL, mesh ? mesh->translucent : 0);
}

static void partial_native_add(uint32_t mesh)
{
    if (!partial_collect) return;
    if (partial_native_count == PARTIAL_NATIVE_MESHES) partial_native_overflow = true;
    else partial_native[partial_native_count++] = mesh;
}

static bool partial_native_has(uint32_t mesh)
{
    for (unsigned i = 0; i < partial_native_count; ++i) if (partial_native[i] == mesh) return true;
    return false;
}

// Diagnostic (marker pod-facing-trace, 10.14): which side of a pod mesh do the GPU culling of the fast path and the original's
// rule (mesh_face_batch.c select_face: face normal against the eye point, reversed for flag 0x800) show? For every face of every
// own-pod mesh and of the opponents, in single frames of the start animation and of the race.

static void trace_pod_facing(uint32_t lifted, const ResidentMesh *mesh, const float m[12], bool mirrored)
{
    static uint32_t first_tick;
    static int phase = -1;
    if (phase != pods_outside_race) {
        phase = pods_outside_race;
        first_tick = catalog_tick;
    }
    const uint32_t frames = catalog_tick - first_tick;
    if (frames != 40 && frames != 70 && frames != 100 && (pods_outside_race || frames != 900)) return;
    Mesh header;
    static Face spare_faces[MAX_POINTS];
    static float spare_points[MAX_POINTS][3];
    uint16_t orientation = 0;
    if (!read_world(lifted + 0x44, &header, sizeof(header)) || header.face_count > MAX_POINTS || header.point_count > MAX_POINTS) return;
    (void)read_world(lifted + 0x86, &orientation, sizeof(orientation));
    const Face *faces = mapped_span(header.faces, header.face_count * sizeof(*faces), spare_faces);
    const float (*points)[3] = mapped_span(header.points, header.point_count * sizeof(*points), spare_points);
    if (!faces || !points) return;
    // Eye point in model space: M * e + t = 0 with the columns of m as M.
    const float *a = m, *b = m + 3, *c = m + 6, *t = m + 9;
    const double det = (double)a[0] * (b[1] * c[2] - b[2] * c[1]) - (double)b[0] * (a[1] * c[2] - a[2] * c[1])
        + (double)c[0] * (a[1] * b[2] - a[2] * b[1]);
    if (!(fabs(det) > 1e-12)) return;
    const double eye[3] = {
        -((double)t[0] * (b[1] * c[2] - b[2] * c[1]) - (double)b[0] * (t[1] * c[2] - t[2] * c[1]) + (double)c[0] * (t[1] * b[2] - t[2] * b[1])) / det,
        -((double)a[0] * (t[1] * c[2] - t[2] * c[1]) - (double)t[0] * (a[1] * c[2] - a[2] * c[1]) + (double)c[0] * (a[1] * t[2] - a[2] * t[1])) / det,
        -((double)a[0] * (b[1] * t[2] - b[2] * t[1]) - (double)b[0] * (a[1] * t[2] - a[2] * t[1]) + (double)t[0] * (a[1] * b[2] - a[2] * b[1])) / det,
    };
    unsigned normal_front = 0, winding_front = 0, agree = 0, along = 0, used = 0;
    PodPlacement placement = mesh->placement;
    for (unsigned i = 0; i < header.face_count; ++i) {
        uint32_t spare[CLIP_INPUT_LIMIT];
        if (faces[i].count < 3 || faces[i].count > CLIP_INPUT_LIMIT) continue;
        const uint32_t *xyz = mapped_span(faces[i].xyz, faces[i].count * sizeof(*xyz), spare);
        if (!xyz || xyz[0] >= header.point_count || xyz[1] >= header.point_count || xyz[2] >= header.point_count) continue;
        const float *p = points[xyz[0]], *q = points[xyz[1]], *r = points[xyz[2]];
        const double u[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]}, v[3] = {r[0] - p[0], r[1] - p[1], r[2] - p[2]};
        const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        const double to_eye[3] = {eye[0] - p[0], eye[1] - p[1], eye[2] - p[2]};
        const double side = to_eye[0] * faces[i].normal[0] + to_eye[1] * faces[i].normal[1] + to_eye[2] * faces[i].normal[2];
        const double turn = to_eye[0] * n[0] + to_eye[1] * n[1] + to_eye[2] * n[2];
        ++used;
        normal_front += side > 0;
        winding_front += turn > 0;
        agree += (side > 0) == (turn > 0);
        along += n[0] * faces[i].normal[0] + n[1] * faces[i].normal[1] + n[2] * faces[i].normal[2] > 0;
    }
    fprintf(report, "pod_facing outside=%u tick=%u own=%u mesh=%08" PRIx32 " flags=%04" PRIx32 " faces=%u normal_front=%u winding_front=%u"
        " agree=%u along=%u orientation=%u cull=%u drawn_cull=%u mirrored=%u det=%.4f y=%.1f modes=%" PRIu32 "/%" PRIu32 "/%" PRIx32 "\n",
        pods_outside_race, catalog_tick, hybrid_player_stack != 0, lifted, faces[0].flags, used, normal_front, winding_front, agree, along,
        orientation, mesh->state.cull, pod_cull(mesh->state, mirrored, &placement, m).cull, mirrored, det, (double)t[1],
        word(MIRROR_MODE), word(SCENE_DRAW_MODE), word(SCENE_FACE_FLAGS));
}

// Every pod mesh that stays with the original, once per race (10.13).
static void note_pod_refusal(uint32_t lifted, const char *reason)
{
    enum { POD_REFUSALS = 64 };
    static uint32_t noted[POD_REFUSALS], generation = UINT32_MAX;
    static unsigned count;
    if (preview_unlit_original) return;
    if (generation != pod_generation) {
        generation = pod_generation;
        count = 0;
    }
    for (unsigned i = 0; i < count; ++i) if (noted[i] == lifted) return;
    if (count == POD_REFUSALS) return;
    noted[count++] = lifted;
    Mesh header = {0};
    Face face = {0};
    if (lifted && read_world(lifted + 0x44, &header, sizeof(header)) && header.faces)
        (void)read_world(header.faces, &face, sizeof(face));
    fprintf(report, "world_pod_refused tick=%u own=%u mesh=%08" PRIx32 " reason=%s points=%u faces=%u light=%u alpha=%.2f"
        " flags=%04" PRIx32 "\n", catalog_tick, hybrid_player_stack != 0, lifted, reason ? reason : "unknown", header.point_count,
        header.face_count, header.lighting, (double)header.tint[3], face.flags);
}

// 10.50: guest data a menu mesh was decoded from: points, for rooms (lighting 0/1) the vertex colours, tint, the first face's state
// and texture cel. A mesh whose data change from one picture to the next (cables, glow, animated textures, colour fades) stays with
// the original from then on; the resident copy would show the old state. A mesh with colour flags (+0x88) gets its colours from
// rdModel3Mesh_ApplySwrModelColors (0x432b80, called by rdModel_AddMeshGroupToScene at 0x44ce32 for every placement): once the
// original skips the node, nobody calls it, so its inputs count too (N64 vertices at node+0x34, material flags, the shader's
// primitive colour at +0x22, see model_color.c).
// 11.30 (Punkt 44): FNV-1a in eight independent lanes (two NEON vectors) over an array of words, folded into the running hash with the
// count. The serial FNV of 10.56 waits for each multiply (≈ 4–5 cycles a word); the vehicle selection hashes ≈ 140 meshes per picture.
static uint32_t menu_hash_words(uint32_t hash, const uint32_t *words, unsigned count)
{
    unsigned i = 0;
#if defined(__ARM_NEON)
    if (!menu_signature_fnv && count >= 16 && !((uintptr_t)words & 3)) {
        const uint32x4_t prime = vdupq_n_u32(UINT32_C(16777619));
        const uint32x4_t seed = vdupq_n_u32(hash);
        const uint32x4_t lane_a = {0, 1, 2, 3}, lane_b = {4, 5, 6, 7};
        uint32x4_t a = veorq_u32(seed, lane_a), b = veorq_u32(seed, lane_b);
        for (; i + 8 <= count; i += 8) {
            a = vmulq_u32(veorq_u32(a, vld1q_u32(words + i)), prime);
            b = vmulq_u32(veorq_u32(b, vld1q_u32(words + i + 4)), prime);
        }
        uint32_t lanes[8];
        vst1q_u32(lanes, a);
        vst1q_u32(lanes + 4, b);
        for (unsigned k = 0; k < 8; ++k) hash = (hash ^ lanes[k]) * UINT32_C(16777619);
        hash = (hash ^ count) * UINT32_C(16777619);
    }
#endif
    for (; i < count; ++i) hash = (hash ^ words[i]) * UINT32_C(16777619);
    if (menu_walk_timing) menu_stats.sig_words += count;
    return hash;
}

static uint32_t menu_mesh_signature(uint32_t raw, uint32_t lifted, const Mesh *header, const Face *first, int32_t light, bool lit,
    uint32_t *inputs)
{
    *inputs = 1;
    static uint32_t spare[MAX_POINTS * 4];
    const unsigned n = header->point_count;
    if (!n || n > MAX_POINTS || !header->faces) return 0;
    uint32_t hash = UINT32_C(2166136261) ^ (uint32_t)light;
#define MENU_MIX(value) (hash = (hash ^ (uint32_t)(value)) * UINT32_C(16777619))
    const uint32_t *points = mapped_span(header->points, n * 3 * sizeof(uint32_t), spare);
    if (!points) return 0;
    hash = menu_hash_words(hash, points, n * 3);
    // Vertex colours: for rooms the colours themselves, for lit meshes the base of the vertex light (10.54, relight cache).
    const uint32_t *colors = mapped_span(header->colors, n * 4 * sizeof(uint32_t), spare);
    if (!colors) return 0;
    hash = menu_hash_words(hash, colors, n * 4);
    if (lit) {
        // Face colours: the bias of the vertex light (relight_pod_mesh).
        static Face spare_faces[MAX_POINTS];
        if (header->face_count > MAX_POINTS) return 0;
        const Face *faces = mapped_span(header->faces, header->face_count * sizeof(*faces), spare_faces);
        if (!faces) return 0;
        for (unsigned f = 0; f < header->face_count; ++f) {
            uint32_t color[4];
            memcpy(color, faces[f].color, sizeof(color));
            for (unsigned i = 0; i < 4; ++i) MENU_MIX(color[i]);
        }
    }
    uint32_t words[6];
    memcpy(words, header->tint, 4 * sizeof(uint32_t));
    memcpy(words + 4, first->offset, 2 * sizeof(uint32_t));
    for (unsigned i = 0; i < 6; ++i) MENU_MIX(words[i]);
    MENU_MIX(first->flags);
    MENU_MIX(first->material);
    MENU_MIX(first->cel);
    if (first->cel == UINT32_MAX && first->material) MENU_MIX(word(first->material + MATERIAL_CURRENT_CEL));
    uint8_t color_flags = 0;
    if (!read_world(lifted + 0x88, &color_flags, sizeof(color_flags))) return 0;
    if (color_flags) {
        uint32_t model[14], material[4] = {0}, rgba = 0;
        const unsigned count = word(lifted + 0x74);
        if (!read_world(raw, model, sizeof(model)) || !count || count > MAX_POINTS
            || (model[0] && !read_world(model[0], material, sizeof(material)))
            || (material[3] && !read_world(material[3] + 0x22, &rgba, sizeof(rgba)))) return 0;
        // 10.59: the inputs of 0x432b80 also on their own (menu_stage_mesh): only the original recomputes the colours from them.
        uint32_t in = UINT32_C(2166136261);
#define MENU_INPUT(value) do { MENU_MIX(value); in = (in ^ (uint32_t)(value)) * UINT32_C(16777619); } while (0)
        MENU_INPUT(color_flags);
        MENU_INPUT(model[0]);
        MENU_INPUT(material[0]);
        MENU_INPUT(rgba);
        const uint32_t *source = model[13] ? mapped_span(model[13], count * 4 * sizeof(uint32_t), spare) : NULL;
        if (!source) return 0;
        for (unsigned i = 0; i < count * 4; ++i) MENU_INPUT(source[i]);
#undef MENU_INPUT
        *inputs = in | 1;
    }
#undef MENU_MIX
    return hash | 1;
}

// 10.59: small sets of mesh addresses, emptied by a new tag (as menu_whole).
static unsigned menu_set_slot(uint32_t key, unsigned size)
{
    return (((key >> 2) * UINT32_C(2654435761)) >> 12) % size;
}

static bool menu_set_has(const uint32_t *keys, const uint32_t *tags, unsigned size, uint32_t tag, uint32_t key)
{
    for (unsigned i = 0, slot = menu_set_slot(key, size); i < size; ++i, slot = (slot + 1) % size) {
        if (tags[slot] != tag) return false;
        if (keys[slot] == key) return true;
    }
    return false;
}

// Adds key; true when it is new (false: there already, or the set is full).
static bool menu_set_add(uint32_t *keys, uint32_t *tags, unsigned size, uint32_t tag, uint32_t key)
{
    for (unsigned i = 0, slot = menu_set_slot(key, size); i < size; ++i, slot = (slot + 1) % size) {
        if (tags[slot] != tag) {
            tags[slot] = tag;
            keys[slot] = key;
            return true;
        }
        if (keys[slot] == key) return false;
    }
    return false;
}

static uint32_t menu_next_node(void)
{
    const uint32_t instance = word(SCENE_INSTANCE);
    return instance ? word(instance + SCENE_MODEL_NODES) : 0;
}

static void menu_original_add(uint32_t lifted)
{
    // 11.92: all faces of a mesh have the flags of its material.
    const uint32_t faces = lifted ? word(lifted + 0x44 + offsetof(Mesh, faces)) : 0;
    menu_order_original(lifted, faces && (word(faces + offsetof(Face, flags)) & 0x400), menu_next_node());
    if (lifted && menu_set_add(menu_original, menu_original_tag, MENU_ORIGINAL_SLOTS, menu_original_scene, lifted))
        ++menu_original_added;
}

static bool menu_original_has(uint32_t lifted)
{
    return lifted && menu_set_has(menu_original, menu_original_tag, MENU_ORIGINAL_SLOTS, menu_original_scene, lifted);
}

static bool menu_shared_has(uint32_t lifted)
{
    return lifted && menu_set_has(menu_shared, menu_shared_tag, MENU_SHARED_SLOTS, pod_generation + 1, lifted);
}

// 10.56 (point 27): check values of the guest data a menu entry is decoded from (retain, menu_stale). Geometry: the mesh header
// without the tint (lighting mode, arrays and their lengths) and the first and the last face (decode takes flags and material of the
// first one and requires them on all faces; corner and texel index arrays). Texture: the texture object of a material with one cel;
// for materials with several cels the texture array (the cel itself belongs to the signature).
// Everything but the texture object is part of the mesh itself, so a new mesh at an old address differs here in practice (other
// arrays or lengths); one of the same layout differs in the signature (menu_stage_mesh). No guest model in particular.
static void menu_origin(const Mesh *header, const Face *first, uint32_t *geometry, uint32_t *texture)
{
    uint32_t hash = UINT32_C(2166136261);
#define ORIGIN_MIX(value) (hash = (hash ^ (uint32_t)(value)) * UINT32_C(16777619))
    ORIGIN_MIX(header->mode);
    ORIGIN_MIX(header->lighting);
    ORIGIN_MIX(header->points);
    ORIGIN_MIX(header->texels);
    ORIGIN_MIX(header->colors);
    ORIGIN_MIX(header->light);
    ORIGIN_MIX(header->faces);
    ORIGIN_MIX(header->normals);
    ORIGIN_MIX(header->point_count);
    ORIGIN_MIX(header->texel_count);
    ORIGIN_MIX(header->face_count);
    ORIGIN_MIX(first->flags);
    ORIGIN_MIX(first->geometry);
    ORIGIN_MIX(first->count);
    ORIGIN_MIX(first->xyz);
    ORIGIN_MIX(first->uv);
    ORIGIN_MIX(first->material);
    Face last;
    if (header->face_count > 1 && header->face_count <= MAX_POINTS
        && read_world(header->faces + (header->face_count - 1) * sizeof(last), &last, sizeof(last))) {
        ORIGIN_MIX(last.count);
        ORIGIN_MIX(last.xyz);
        ORIGIN_MIX(last.uv);
        ORIGIN_MIX(last.material);
    }
#undef ORIGIN_MIX
    *geometry = hash | 1;
    *texture = 0;
    const uint32_t textures = first->material ? word(first->material + MATERIAL_TEXTURES) : 0;
    if (!textures) return;
    // 10.59: the cel is not part of the check values. Faces that step through cels (10.56 on 3 and 8: one translucent mesh with a new
    // cel and texture object in every picture, stale_limit 321) change only the signature; with a single cel the object is that of
    // cel 0, otherwise the texture array stands for the material.
    const unsigned cels = word(first->material + MATERIAL_CEL_COUNT);
    *texture = cels == 1 ? word(textures + SYSTEM_TEXTURE_SOURCE) : textures ^ (uint32_t)cels << 24;
}

// The menu walk's retain() with the decode mode of the lighting and the check values of the guest data now; with a found entry
// whose signature differs (stale) its slot decodes the current data.
static ResidentMesh *menu_retain(uint32_t lifted, bool lit, uint32_t origin, uint32_t origin_texture, ResidentMesh *stale)
{
    const uint32_t key = lit ? lifted | 1 : lifted;
    retain_expect = origin;
    retain_expect_texture = origin_texture;
    if (lit) decoding_pod_light = !pod_colors_white;
    else menu_static_decoding = true;
    ResidentMesh *const mesh = stale ? menu_stale(stale, MENU_STALE_CONTENT, key, lifted, 0, false) : retain(key, lifted, 0, false);
    decoding_pod_light = menu_static_decoding = false;
    retain_expect = retain_expect_texture = 0;
    return mesh;
}

static void menu_refuse(uint32_t lifted, const Mesh *header, unsigned reason, const char *detail)
{
    ++menu_reason_walk[reason];
    ++coarse_pod_missing;
    // 10.59: the original draws this placement (its node is no longer whole), see menu_drop_shared.
    menu_original_add(lifted);
    if (menu_trace_frame)
        fprintf(report, "menu_trace_mesh mesh=%08" PRIx32 " native=0 reason=%s detail=%s points=%u faces=%u in_pod=%u\n", lifted,
            menu_reason_names[reason], detail ? detail : "-", header ? header->point_count : 0, header ? header->face_count : 0,
            menu_walk_in_pod);
    // The first refused meshes of each screen visit, with the decode's reason.
    if (menu_stats.refused_lines >= 24) return;
    ++menu_stats.refused_lines;
    fprintf(report, "menu_models_refused screen=%" PRId32 " mesh=%08" PRIx32 " reason=%s detail=%s light=%" PRId32
        " points=%u faces=%u alpha=%.2f in_pod=%u\n", menu_models_screen, lifted, menu_reason_names[reason],
        detail ? detail : "-", header ? (int32_t)header->lighting : -1, header ? header->point_count : 0,
        header ? header->face_count : 0, header ? (double)header->tint[3] : -1.0, menu_walk_in_pod);
}

static unsigned menu_place_slot(uint32_t node)
{
    return (((node >> 2) * UINT32_C(2654435761)) >> 12) % MENU_PLACES;
}

// A mesh group of the walk. Of two placements of one model the later one counts, as in the original (one word per group).
static void menu_place_add(uint32_t node, const float matrix[12])
{
    for (unsigned i = 0, slot = menu_place_slot(node); i < MENU_PLACES; ++i, slot = (slot + 1) % MENU_PLACES) {
        if (menu_places[slot].scene == retain_frame && menu_places[slot].node != node) continue;
        menu_places[slot].scene = retain_frame;
        menu_places[slot].node = node;
        memcpy(menu_places[slot].matrix, matrix, sizeof(menu_places[slot].matrix));
        return;
    }
}

static const float *menu_place_find(uint32_t node)
{
    for (unsigned i = 0, slot = menu_place_slot(node); i < MENU_PLACES; ++i, slot = (slot + 1) % MENU_PLACES) {
        if (menu_places[slot].scene != retain_frame) return NULL;
        if (menu_places[slot].node == node) return menu_places[slot].matrix;
    }
    return NULL;
}

// The joint of a raw mesh as a menu_joints index + 1. 0: none, or *refused (the original draws the mesh).
static unsigned menu_joint(uint32_t raw, const VitaMeshProjection *view, bool *refused)
{
    *refused = false;
    const int32_t points = menu_joints_on ? (int32_t)word(raw + 0x3c) >> 16 : 0;
    if (!points) return 0;
    const float *const other = points > 0 ? menu_place_find(word(raw + 0x28)) : NULL;
    if (other && menu_joint_count < MENU_JOINTS
        && mesh_joint_relative(menu_joints[menu_joint_count].relative, view->matrix, other)) {
        menu_joints[menu_joint_count].points = (unsigned)points;
        return ++menu_joint_count;
    }
    *refused = true;
    return 0;
}

// The joint points of a staged mesh for this picture, after its light (a second placement has a buffer of its own by then).
static bool menu_joint_update(const NativeMesh *native)
{
    ResidentMesh *const resident = (ResidentMesh *)native->resident;
    const typeof(menu_joints[0]) *const joint = &menu_joints[native->joint - 1];
    if (resident->joint_placed && !memcmp(resident->joint_matrix, joint->relative, sizeof(resident->joint_matrix))) return true;
    Mesh header;
    if (!resident->pod_geometry || !read_world(native->mesh + 0x44, &header, sizeof(header)) || header.face_count > MAX_POINTS
        || header.point_count > MAX_POINTS || joint->points > header.point_count || resident->points > MAX_POINTS) return false;
    static Face spare_faces[MAX_POINTS];
    static float spare_points[MAX_POINTS][3], moved[MAX_POINTS][3];
    static VitaGraphicsVertex vertices[MAX_POINTS];
    const Face *const faces = mapped_span(header.faces, header.face_count * sizeof(*faces), spare_faces);
    const float (*const points)[3] = mapped_span(header.points, joint->points * sizeof(*points), spare_points);
    if (!faces || !points) return false;
    for (unsigned i = 0; i < joint->points; ++i) mesh_joint_point(moved[i], joint->relative, points[i]);
    memcpy(vertices, resident->pod_geometry, resident->points * sizeof(*vertices));
    // The buffer holds the corners of all faces in their order (decode).
    unsigned at = 0;
    for (unsigned f = 0; f < header.face_count; ++f) {
        uint32_t spare_corner[CLIP_INPUT_LIMIT];
        const unsigned count = faces[f].count;
        const uint32_t *const corner = count <= CLIP_INPUT_LIMIT && count <= resident->points - at
            ? mapped_span(faces[f].xyz, count * sizeof(*corner), spare_corner) : NULL;
        if (!corner) return false;
        for (unsigned j = 0; j < count; ++j, ++at) {
            if (corner[j] >= joint->points) continue;
            vertices[at].x = moved[corner[j]][0];
            vertices[at].y = moved[corner[j]][1];
            vertices[at].z = moved[corner[j]][2];
        }
    }
    if (at != resident->points || !vita_graphics_update_mesh_positions(&native->buffer, vertices, at)) return false;
    memcpy(resident->joint_matrix, joint->relative, sizeof(resident->joint_matrix));
    resident->joint_placed = true;
    ++menu_stats.joint_uploads;
    return true;
}

static void menu_check_soon(void)
{
    menu_check_left = MENU_CHECK_PICTURES;
}

// Start of a menu scene. last: start of the one before on this screen, 0 none.
static void menu_check_begin(uint64_t now, uint64_t last)
{
    if (menu_check_left) --menu_check_left;
    menu_check_break = now - last > MENU_CHECK_BREAK_US || menu_check_pod != menu_pod_root;
    if (menu_check_break) menu_check_soon();
    menu_check_pod = menu_pod_root;
    menu_stats.check_all += menu_check_left != 0;
}

// What a mesh can change without other points or colours, from the header and the face the walk has read anyway: tint, scrolling texture,
// cel, material, and for computed colours (0x432b80) the material's primitive colour.
static uint32_t menu_mesh_state(uint32_t raw, uint32_t lifted, const Mesh *header, const Face *first, int32_t light)
{
    uint32_t words[16] = {(uint32_t)light, first->flags, (uint32_t)first->lighting, first->material, first->cel};
    memcpy(words + 5, header->tint, sizeof(header->tint));
    memcpy(words + 9, first->offset, sizeof(first->offset));
    memcpy(words + 11, first->color, sizeof(first->color));
    words[15] = first->cel == UINT32_MAX && first->material ? word(first->material + MATERIAL_CURRENT_CEL) : 0;
    uint32_t hash = UINT32_C(2166136261);
    for (unsigned i = 0; i < 16; ++i) hash = (hash ^ words[i]) * UINT32_C(16777619);
    const uint32_t color_flags = word(lifted + 0x88) & 0xff;
    if (color_flags) {
        const uint32_t model = word(raw), material = model ? word(model) : 0, shader = model ? word(model + 12) : 0;
        uint32_t rgba = 0;
        if (shader) (void)read_world(shader + 0x22, &rgba, sizeof(rgba));
        const uint32_t inputs[4] = {color_flags, model, material, rgba};
        for (unsigned i = 0; i < 4; ++i) hash = (hash ^ inputs[i]) * UINT32_C(16777619);
    }
    return hash;
}

// Nothing speaks for other data: the mesh was drawn in the last picture (or in this one already) in the same state.
static bool menu_check_calm(const ResidentMesh *mesh, uint32_t state)
{
    return mesh->menu_signed && menu_check_state[mesh - cache] == state
        && (retain_previous_frame == retain_frame || retain_previous_frame + 1 == retain_frame);
}

// Does the entry still hold what the guest has at the mesh? false: refused, the original draws it. *mesh: decoded again, or NULL.
static bool menu_check_content(ResidentMesh **mesh, uint32_t raw, uint32_t lifted, const Mesh *header, const Face *face, int32_t light,
    bool joint, uint32_t origin, uint32_t origin_texture)
{
    ResidentMesh *const entry = *mesh;
    const unsigned slot = (unsigned)(entry - cache);
    if (retain_decoded) menu_check_soon();
    const uint32_t state = menu_mesh_state(raw, lifted, header, face, light);
    const bool calm = menu_check_calm(entry, state);
    if (calm && menu_check_rare && !menu_check_left && (slot + retain_frame) % MENU_CHECK_PICTURES) {
        ++menu_stats.check_skips;
        return true;
    }
    ++menu_stats.checks;
    // Pictures that drew the mesh without a check: what this one finds may have been wrong on the screen since then (check_late).
    const uint32_t unchecked = calm && !menu_check_break ? retain_previous_frame - menu_check_frame[slot] : 0;
    menu_check_state[slot] = state;
    menu_check_frame[slot] = retain_frame;
    // The signature belongs to the data of the decode, so it is taken right after it. 10.50 took it at the first use that got
    // past colour stream, translucency and texture, which could be pictures later, after the guest had changed the data.
    uint32_t inputs;
    const uint64_t sig_began = menu_walk_timing ? sceKernelGetSystemTimeWide() : 0;
    const uint32_t signature = menu_mesh_signature(raw, lifted, header, face, light, entry->pod_lit, &inputs);
    if (menu_walk_timing) menu_stats.sig_us += sceKernelGetSystemTimeWide() - sig_began;
    if (!signature) {
        menu_refuse(lifted, header, MENU_REASON_DECODE, "signature");
        return false;
    }
    if (retain_decoded || !entry->menu_signed) {
        entry->menu_signed = true;
        entry->menu_signature = signature;
        entry->menu_color_inputs = inputs;
        return true;
    }
    if (entry->menu_signature == signature) return true;
    menu_check_soon();
    if (unchecked) {
        ++menu_stats.check_late;
        if (unchecked > menu_stats.check_late_most) menu_stats.check_late_most = unchecked;
        if (menu_stats.check_late_lines++ < MENU_CHECK_LINES)
            fprintf(report, "menu_models_late screen=%" PRId32 " mesh=%08" PRIx32 " pictures=%" PRIu32 " points=%u faces=%u light=%" PRId32
                " in_pod=%u\n", menu_models_screen, lifted, unchecked, header->point_count, header->face_count, light, menu_walk_in_pod);
    }
    // Same arrays, other content: once a stale entry (a new mesh of the same layout at this address), decoded again; after
    // that, or when a draw of this scene uses it, the data change while the mesh is shown (animated, the original draws it).
    // 10.59: also when the inputs of the colour function 0x432b80 changed: only the original recomputes the colours from them
    // (nobody calls it for a skipped node), a new decode would read the old colours.
    if (entry->menu_redecodes || retain_previous_frame == retain_frame || inputs != entry->menu_color_inputs) {
        entry->menu_animated = true;
        menu_refuse(lifted, header, MENU_REASON_ANIMATED, NULL);
        return false;
    }
    capture_joint_geometry = joint;
    *mesh = menu_retain(lifted, light == 3, origin, origin_texture, entry);
    capture_joint_geometry = false;
    if (*mesh) {
        (*mesh)->menu_signed = true;
        (*mesh)->menu_signature = signature;
        (*mesh)->menu_color_inputs = inputs;
    }
    return true;
}

static void menu_stage_mesh(uint32_t raw, uint32_t lifted, const VitaMeshProjection *view, bool mirrored, unsigned joint)
{
    Mesh header;
    if (!lifted || !read_world(lifted + 0x44, &header, sizeof(header))) {
        menu_refuse(lifted, NULL, MENU_REASON_DECODE, "header");
        return;
    }
    // 10.59: a mesh with a placement the original drew while another was native (menu_drop_shared) stays with the original in all
    // its placements for this pod generation.
    if (menu_shared_has(lifted)) {
        menu_refuse(lifted, &header, MENU_REASON_SHARED, NULL);
        return;
    }
    const int32_t scene_light = (int32_t)word(SCENE_LIGHT_MODE);
    const int32_t light = (int32_t)header.lighting < scene_light ? (int32_t)header.lighting : scene_light;
    if (menu_walk_in_pod && light != 3) {
        menu_refuse(lifted, &header, MENU_REASON_POD_UNLIT, NULL);
        return;
    }
    if (light != 3 && light != 1 && light != 0) {
        menu_refuse(lifted, &header, MENU_REASON_LIGHTING, NULL);
        return;
    }
    if (!coarse_pod_capacity()) {
        menu_refuse(lifted, &header, MENU_REASON_LIMIT, "meshes");
        return;
    }
    // Lighting mode 3 as the preview pod (vertex light per picture), the others with the vertex colours of the conversion.
    const bool lit = light == 3;
    // 10.56: the cache finds entries by address. Only one decoded from the guest data now at this address is drawn (menu_origin,
    // retain). 10.50/10.54 drew whatever the address had held before within the pod generation (first visit of the upgrades:
    // parts of other models in place of an engine, fins and the dewback; Buy Parts: a figure with the texture of another model).
    Face face;
    if (!header.faces || !read_world(header.faces, &face, sizeof(face))) {
        menu_refuse(lifted, &header, MENU_REASON_DECODE, "faces");
        return;
    }
    uint32_t origin, origin_texture;
    const uint64_t retain_began = menu_walk_timing ? sceKernelGetSystemTimeWide() : 0;
    menu_origin(&header, &face, &origin, &origin_texture);
    capture_joint_geometry = joint != 0;
    ResidentMesh *mesh = menu_retain(lifted, lit, origin, origin_texture, NULL);
    capture_joint_geometry = false;
    if (menu_walk_timing) menu_stats.retain_us += sceKernelGetSystemTimeWide() - retain_began;
    if (mesh && !mesh->menu_animated && !menu_check_content(&mesh, raw, lifted, &header, &face, light, joint != 0, origin, origin_texture))
        return;
    if (!mesh) {
        const char *why = retain_refusal ? retain_refusal : "unknown";
        menu_refuse(lifted, &header, !strcmp(why, "face_alpha") ? MENU_REASON_TRANSLUCENT
            : !strcmp(why, "capacity") ? MENU_REASON_CAPACITY
            : !strcmp(why, "stale") ? MENU_REASON_STALE
            : !strncmp(why, "texture", 7) ? MENU_REASON_TEXTURE : MENU_REASON_DECODE, why);
        return;
    }
    if (mesh->pod_lit && !vita_graphics_mesh_colors_possible(mesh->buffer.vertex_count)) {
        menu_refuse(lifted, &header, MENU_REASON_COLORLESS, NULL);
        return;
    }
    if (mesh->translucent) {
        menu_refuse(lifted, &header, MENU_REASON_TRANSLUCENT, "resident");
        return;
    }
    if (joint && !mesh->pod_lit) {
        // Only a lit mesh gets a second buffer for a second placement (relight_pod_mesh). All figures of the game are lit.
        menu_refuse(lifted, &header, MENU_REASON_JOINT, "unlit");
        return;
    }
    if (!win32_draw_world_texture(draw, mesh->object, &mesh->state.texture)) {
        menu_refuse(lifted, &header, MENU_REASON_TEXTURE, "upload");
        return;
    }
    if (mesh->menu_animated) {
        ++menu_reason_walk[MENU_REASON_ANIMATED];
        ++coarse_pod_missing;
        menu_original_add(lifted);
        if (menu_trace_frame) fprintf(report, "menu_trace_mesh mesh=%08" PRIx32 " native=0 reason=animated\n", lifted);
        return;
    }
    if (menu_trace_frame)
        fprintf(report, "menu_trace_mesh mesh=%08" PRIx32 " native=1 mirrored=%u points=%u faces=%u light=%" PRId32 " in_pod=%u"
            " serial=%" PRIu32 "\n",
            lifted, mirrored, header.point_count, header.face_count, light, menu_walk_in_pod, mesh->serial);
    partial_native_add(lifted);
    coarse_pod_meshes[coarse_pod_count++] = (NativeMesh){
        .mesh = lifted, .buffer = mesh->buffer, .state = pod_cull(mesh->state, mirrored, &mesh->placement, view->matrix),
        .view = *view, .resident = mesh, .elements = mesh->elements, .joint = joint,
        .menu_group = (uint8_t)menu_order_native(lifted, menu_next_node()),
    };
    menu_stats.joints += joint != 0;
}

// 11.63: with the joint of the mesh (menu_places).
static void menu_stage(uint32_t raw, uint32_t lifted, const VitaMeshProjection *view, bool mirrored)
{
    bool refused = false;
    const unsigned missing = coarse_pod_missing, joint = raw && lifted ? menu_joint(raw, view, &refused) : 0;
    if (refused) {
        menu_refuse(lifted, NULL, MENU_REASON_JOINT, "place");
        menu_joint_refused = true;
        return;
    }
    menu_stage_mesh(raw, lifted, view, mirrored, joint);
    if (joint && coarse_pod_missing != missing) menu_joint_refused = true;
}

// The same as the old way below for a remembered mesh.
static void stage_pod_memo(PodMemo *memo, uint32_t lifted, const VitaMeshProjection *view, unsigned pose, bool mirrored)
{
    if (memo->refusal) {
        if (memo->refusal == pod_refusal_colorless) ++pod_colorless_meshes;
        note_pod_refusal(lifted, memo->refusal);
        ++coarse_pod_missing;
        return;
    }
    ResidentMesh *mesh = memo->resident;
    uint32_t texture;
    const bool textured = win32_draw_world_texture(draw, memo->object, &texture);
    if (texture != memo->state.texture) {
        // The old way refreshes it in the resident entry every picture.
        memo->state.texture = texture;
        mesh->state.texture = texture;
    }
    if (!textured) {
        note_pod_refusal(lifted, "texture");
        ++coarse_pod_missing;
        return;
    }
    partial_native_add(lifted);
    coarse_pod_meshes[coarse_pod_count++] = (NativeMesh){
        .mesh = lifted, .buffer = memo->buffer, .state = pod_cull(memo->state, mirrored, &mesh->placement, view->matrix),
        .view = *view, .resident = mesh, .elements = memo->elements, .pose = pose,
    };
    pod_mirrored_meshes[hybrid_player_stack != 0] += mirrored;
    coarse_pod_flat += memo->flat;
}

static void stage_coarse_pod_mesh(uint32_t raw, const VitaMeshProjection *view, unsigned pose, bool mirrored)
{
    WORKER_SCOPE(WORKER_IN_OPP_STAGE + pod_scope_own);
    const uint32_t lifted = raw ? word(raw + 0x30) : 0;
    if (menu_walk) {
        const uint64_t began = menu_walk_timing ? sceKernelGetSystemTimeWide() : 0;
        menu_stage(raw, lifted, view, mirrored);
        if (menu_walk_timing) {
            menu_stats.stage_us += sceKernelGetSystemTimeWide() - began;
            ++menu_stats.stage_calls;
        }
        return;
    }
    if (preview_unlit_original && lifted) {
        Mesh header;
        if (read_world(lifted + 0x44, &header, sizeof(header)) && header.lighting != 3) {
            ++preview_unlit_meshes;
            if (preview_mesh_trace && preview_mesh_lines < 40) {
                // 09.16 diagnostic: what the original animates on these meshes (colors, light, cel, UV offset).
                ++preview_mesh_lines;
                const float *colors = header.colors ? mapped(header.colors, 4 * sizeof(float)) : NULL;
                const float *light = header.light ? mapped(header.light, 4 * sizeof(float)) : NULL;
                const Face *face = header.faces ? mapped(header.faces, sizeof(Face)) : NULL;
                const uint32_t material = face ? face->material : 0;
                fprintf(report, "preview_unlit scene=%u raw=%08" PRIx32 " lighting=%" PRId32 " points=%u faces=%u"
                    " tint=%.2f,%.2f,%.2f,%.2f colors0=%.3f,%.3f,%.3f,%.3f light0=%.3f,%.3f,%.3f,%.3f face_flags=%04" PRIx32
                    " face_lighting=%" PRId32 " cel=%08" PRIx32 " cels=%u current=%u offset=%.4f,%.4f color=%.3f,%.3f,%.3f,%.3f\n",
                    preview_stats.scenes, raw, (int32_t)header.lighting, header.point_count, header.face_count,
                    header.tint[0], header.tint[1], header.tint[2], header.tint[3],
                    colors ? colors[0] : -1.0f, colors ? colors[1] : -1.0f, colors ? colors[2] : -1.0f, colors ? colors[3] : -1.0f,
                    light ? light[0] : -1.0f, light ? light[1] : -1.0f, light ? light[2] : -1.0f, light ? light[3] : -1.0f,
                    face ? face->flags : 0, face ? face->lighting : -9, face ? face->cel : 0,
                    material ? word(material + MATERIAL_CEL_COUNT) : 0, material ? word(material + MATERIAL_CURRENT_CEL) : 0,
                    face ? face->offset[0] : 0.0f, face ? face->offset[1] : 0.0f, face ? face->color[0] : 0.0f,
                    face ? face->color[1] : 0.0f, face ? face->color[2] : 0.0f, face ? face->color[3] : 0.0f);
            }
            ++coarse_pod_missing;
            return;
        }
    }
    if (preview_mesh_trace && lifted && preview_mesh_lines < 40) {
        Mesh header;
        const float (*points)[3] = NULL;
        if (read_world(lifted + 0x44, &header, sizeof(header)) && header.lighting != 3 && header.point_count <= MAX_POINTS)
            points = mapped(header.points, header.point_count * sizeof(*points));
        if (points) {
            ++preview_mesh_lines;
            fprintf(report, "preview_mesh_points scene=%u raw=%08" PRIx32 " lighting=%" PRIu32 " points=%u p0=%.3f,%.3f,%.3f"
                " p1=%.3f,%.3f,%.3f\n", preview_stats.scenes, raw, (uint32_t)header.lighting, header.point_count,
                points[0][0], points[0][1], points[0][2], header.point_count > 1 ? points[1][0] : 0.0f,
                header.point_count > 1 ? points[1][1] : 0.0f, header.point_count > 1 ? points[1][2] : 0.0f);
        }
    }
    if (!lifted || !coarse_pod_capacity()) {
        if (pod_branch_walking) trace_branch_mesh(raw, lifted, NULL, false);
        if (partial_walk_traced) trace_partial_mesh(lifted ? "missing_capacity" : "missing_source", raw, lifted, NULL);
        note_pod_refusal(lifted, lifted ? "capacity" : "source");
        ++coarse_pod_missing;
        return;
    }
    // 11.21: a remembered mesh (PodMemo); diagnostics and the menu and preview scenes go the old way.
    const bool memo_way = pod_stage_memo && !pod_branch_walking && !partial_walk_traced && !pod_leaf_collect && !pod_facing_trace
        && !preview_scene && !preview_unlit_original && !menu_models_scene;
    PodMemo *memo = memo_way ? pod_memo_current_of(raw, lifted) : NULL;
    if (memo && (catalog_tick & 63) != POD_MEMO_CHECK) {
        ++pod_memo_stats.hits;
        pod_memo_stats.refusal_hits += memo->refusal != NULL;
        stage_pod_memo(memo, lifted, view, pose, mirrored);
        return;
    }
    pod_memo_stats.misses += memo_way && !memo;
    bool flat;
    capture_pod_geometry = pod_leaf_collect && !hybrid_player_stack;
    WORKER_WHERE(WORKER_IN_OPP_RETAIN + pod_scope_own);
    ResidentMesh *mesh = retain_coarse_pod(lifted, &flat);
    WORKER_WHERE(WORKER_IN_OPP_STAGE + pod_scope_own);
    capture_pod_geometry = false;
    if (pod_branch_walking) {
        trace_branch_mesh(raw, lifted, mesh, flat);
        Mesh header;
        const float (*points)[3] = NULL;
        if (!pose && read_world(lifted + 0x44, &header, sizeof(header)) && header.point_count <= MAX_POINTS)
            points = mapped(header.points, header.point_count * sizeof(*points));
        if (points) {
            const float *m = view->matrix;
            float near_depth = INFINITY, far_depth = -INFINITY, y_min = INFINITY, y_max = -INFINITY;
            for (unsigned i = 0; i < header.point_count; ++i) {
                const float y = m[1] * points[i][0] + m[4] * points[i][1] + m[7] * points[i][2] + m[10];
                const float depth = 1.0f - view->near_plane / y;
                y_min = fminf(y_min, y);
                y_max = fmaxf(y_max, y);
                near_depth = fminf(near_depth, depth);
                far_depth = fmaxf(far_depth, depth);
            }
            fprintf(pod_branch_file, "mesh_depth source=%08" PRIx32 " y=%.3f..%.3f depth=%.6f..%.6f near=%.4f\n",
                lifted, (double)y_min, (double)y_max, (double)near_depth, (double)far_depth,
                (double)view->near_plane);
        } else {
            fprintf(pod_branch_file, "mesh_depth source=%08" PRIx32 " pose=%u\n", lifted, pose);
        }
    }
    const bool colorless = mesh && mesh->pod_lit && !vita_graphics_mesh_colors_possible(mesh->buffer.vertex_count);
    if (memo_way && (mesh || retain_coarse_rejected)) {
        pod_memo_note(memo, raw, lifted, mesh, flat, !mesh ? retain_refusal : colorless ? pod_refusal_colorless
            : mesh->translucent ? pod_refusal_translucent : NULL);
    } else if (memo) {
        // The record names a mesh that retain() no longer gives.
        ++pod_memo_stats.checks;
        ++pod_memo_stats.mismatches;
        memo->epoch = 0;
    }
    if (colorless) {
        // 09.31: a lit pod mesh without colour stream cannot take the per-frame light; it stays with the original
        // (09.30: a 342-point panel of pod 4 too bright, struts of pod 2 white).
        ++pod_colorless_meshes;
        note_pod_refusal(lifted, pod_refusal_colorless);
        ++coarse_pod_missing;
        return;
    }
    if (!mesh || mesh->translucent || !win32_draw_world_texture(draw, mesh->object, &mesh->state.texture)) {
        if (partial_walk_traced) trace_partial_mesh("missing_mesh", raw, lifted, mesh);
        note_pod_refusal(lifted, !mesh ? retain_refusal : mesh->translucent ? pod_refusal_translucent : "texture");
        ++coarse_pod_missing;
        return;
    }
    partial_native_add(lifted);
    if (pod_facing_trace && !pose && !preview_unlit_original) trace_pod_facing(lifted, mesh, view->matrix, mirrored);
    coarse_pod_meshes[coarse_pod_count++] = (NativeMesh){
        .mesh = lifted, .buffer = mesh->buffer, .state = pod_cull(mesh->state, mirrored, &mesh->placement, view->matrix), .view = *view,
        .resident = mesh, .elements = mesh->elements, .pose = pose,
    };
    pod_mirrored_meshes[hybrid_player_stack != 0] += mirrored;
    coarse_pod_flat += flat;
}

static bool combine_pod_leaf(PodLeafBatch *leaf)
{
    VitaGraphicsVertex vertices[MAX_POINTS];
    uint16_t indices[MAX_ELEMENTS];
    unsigned points = 0, elements = 0;
    for (unsigned i = 0; i < leaf->count; ++i) {
        const ResidentMesh *mesh = leaf->sources[i];
        if (!mesh->pod_geometry || mesh->object != leaf->object
            || memcmp(&mesh->state, &leaf->state, sizeof(leaf->state))
            || mesh->points > MAX_POINTS - points || mesh->elements > MAX_ELEMENTS - elements) return false;
        const unsigned vertex_bytes = mesh->points * sizeof(*vertices);
        memcpy(vertices + points, mesh->pod_geometry, vertex_bytes);
        const uint16_t *original = (const uint16_t *)((const uint8_t *)mesh->pod_geometry + vertex_bytes);
        for (unsigned j = 0; j < mesh->elements; ++j) indices[elements++] = points + original[j];
        points += mesh->points;
    }
    const unsigned bytes = points * sizeof(*vertices) + elements * sizeof(*indices);
    if (bytes > POD_LEAF_GEOMETRY_BUDGET - pod_leaf_resident_bytes
        || !vita_graphics_retain_static_mesh(&leaf->buffer, vertices, points, indices, elements)) return false;
    pod_leaf_resident_bytes += bytes;
    ++pod_leaf_combined;
    return true;
}

static bool build_pod_leaf(PodLeafBatch *leaf, const Node *node, const uint32_t *children)
{
    for (unsigned i = 0; i < node->count; ++i) {
        const uint32_t source = children[i] ? word(children[i] + 0x30) : 0;
        bool flat;
        capture_pod_geometry = true;
        ResidentMesh *mesh = retain_coarse_pod(source, &flat);
        capture_pod_geometry = false;
        if (!mesh || mesh->translucent || mesh->state.blend || !mesh->state.depth_test || !mesh->state.depth_write)
            return false;
        leaf->sources[i] = mesh;
        leaf->flat += flat;
    }
    leaf->count = node->count;
    leaf->object = leaf->sources[0]->object;
    leaf->state = leaf->sources[0]->state;
    // Keep distinct materials in the original order. A merged buffer is an
    // optional storage form for the special case of identical state.
    if (leaf->count > 1) (void)combine_pod_leaf(leaf);
    ++pod_leaf_supported;
    return true;
}

static bool stage_pod_leaf(uint32_t address, const Node *node, const uint32_t *children, const VitaMeshProjection *view,
    bool mirrored)
{
    WORKER_SCOPE(WORKER_IN_OPP_LEAF + pod_scope_own);
    if (!pod_leaf_batch_enabled || hybrid_player_stack || !render_thread_producer() || (node->settings & 0x0d)
        || !node->count || node->count > coarse_pod_capacity()) return false;
    const unsigned slot = mesh_cache_slot(address) % POD_LEAF_BATCHES;
    PodLeafBatch *leaf = &pod_leaf_batches[slot];
    if (!leaf->address) {
        const uint64_t began = sceKernelGetSystemTimeWide();
        *leaf = (PodLeafBatch){.address = address, .child_list = node->children};
        ++pod_leaf_candidates;
        (void)build_pod_leaf(leaf, node, children);
        pod_leaf_build_us += sceKernelGetSystemTimeWide() - began;
    }
    if (leaf->address != address || leaf->child_list != node->children || leaf->count != node->count) return false;
    for (unsigned i = 0; i < node->count; ++i) {
        const ResidentMesh *mesh = leaf->sources[i];
        const uint32_t source = children[i] ? word(children[i] + 0x30) : 0;
        if (!source || (mesh->source & ~UINT32_C(3)) != source || mesh->generation != pod_generation
            || !win32_draw_retained_texture(draw, mesh->object, mesh->state.texture)) return false;
    }
    if (leaf->buffer.count && win32_draw_retained_texture(draw, leaf->object, leaf->state.texture)) {
        coarse_pod_meshes[coarse_pod_count++] = (NativeMesh){
            .buffer = leaf->buffer, .state = pod_cull(leaf->state, mirrored, &leaf->placement, view->matrix), .view = *view,
            .elements = leaf->buffer.count,
        };
        pod_mirrored_meshes[0] += mirrored;
        pod_leaf_removed += leaf->count - 1;
        pod_leaf_triangles += leaf->buffer.count / 3;
    } else {
        for (unsigned i = 0; i < node->count; ++i) {
            ResidentMesh *mesh = leaf->sources[i];
            coarse_pod_meshes[coarse_pod_count++] = (NativeMesh){
                .buffer = mesh->buffer, .state = pod_cull(mesh->state, mirrored, &mesh->placement, view->matrix), .view = *view,
                .resident = mesh, .elements = mesh->elements,
            };
            pod_mirrored_meshes[0] += mirrored;
            pod_leaf_triangles += mesh->elements / 3;
        }
    }
    for (unsigned i = 0; i < node->count; ++i) partial_native_add(word(children[i] + 0x30));
    coarse_pod_flat += leaf->flat;
    ++pod_leaf_groups;
    pod_leaf_cached_meshes += leaf->count;
    return true;
}

static unsigned player_effect_part(uint32_t address)
{
    if (pod_effects_replay == WORLD_POD_EFFECTS_ORIGINAL_COCKPIT && address && address == player_cockpit_node)
        return 1u << 8;
    for (unsigned i = 0; i < sizeof(player_effect_nodes) / sizeof(*player_effect_nodes); ++i) {
        if (player_effect_nodes[i] == address) return 1u << i;
    }
    return 0;
}

static bool coarse_pod_mesh_outside(const NativeMesh *mesh);

static bool cached_pod_mesh_outside(uint32_t raw, const VitaMeshProjection *view)
{
    const uint32_t source = raw ? word(raw + 0x30) : 0;
    if (!source) return false;
    for (unsigned representation = 1; representation <= 2; ++representation) {
        const uint32_t key = source | representation;
        const unsigned first = mesh_cache_slot(key);
        for (unsigned i = 0; i < cache_probes; ++i) {
            const ResidentMesh *resident = &cache[(first + i) & (cache_slots - 1)];
            if (!resident->source) break;
            if (resident->source != key) continue;
            if (resident->rejected) break;
            if (resident->translucent || !win32_draw_retained_texture(draw, resident->object, resident->state.texture))
                return false;
            // A whole-pod rejection uses the screen planes, without reducing the
            // original draw distance of a model beyond the configured track range.
            NativeMesh probe = {.view = *view, .resident = resident};
            probe.view.far_plane = FLT_MAX;
            return coarse_pod_mesh_outside(&probe);
        }
    }
    return false;
}

static unsigned append_pod_pose(unsigned parent, const float local[12])
{
    if (render_pod_pose_count == RENDER_POD_POSES) return 0;
    RenderPodPose *pose = &render_pod_poses[render_pod_pose_count++];
    memcpy(pose->local, local, sizeof(pose->local));
    pose->parent = parent;
    // Zero denotes the camera. Model transformations start at one.
    return render_pod_pose_count;
}

// The original detail-level rule (0x44d740): the game's current model threshold picks the child.
// Returns -1 where the original draws nothing and -2 where the inputs are unavailable.
static int original_pod_lod(uint32_t address, unsigned count, bool player)
{
    if (!count || count > 8) return -2;
    if (!word(SCENE_LOD_ENABLED)) return 0;
    float spare_limits[8];
    const float *limits = mapped_span(address + sizeof(Node), 8 * sizeof(*limits), spare_limits);
    const float *threshold = mapped(LOD_THRESHOLD, sizeof(*threshold));
    if (!limits || !threshold) return -2;
    pod_lod_threshold[player] = *threshold;
    if (*threshold < limits[0]) return -1;
    unsigned i = 1;
    while (i < 8 && limits[i] != -1.0f && limits[i] < *threshold) ++i;
    return i <= count ? (int)i - 1 : -1;
}

static void walk_coarse_pod(uint32_t address, const VitaMeshProjection *view, unsigned pose, unsigned depth,
    unsigned *visited, bool player, unsigned *outside_meshes, bool mirrored);
static void menu_walk_unsupported(uint32_t address, const Node *node, unsigned depth, unsigned reason);

// 10.59: the meshes of a subtree the original draws (a node the menu walk leaves to it), with the original's choices as the walk
// makes them: viewport flags, selector, detail level. Only their addresses matter (menu_drop_shared).
static void menu_collect_original(uint32_t address, unsigned depth)
{
    if (!address || depth >= MAX_LEVELS || menu_collect_visits >= MENU_COLLECT_VISITS) return;
    ++menu_collect_visits;
    Node spare_node;
    const Node *node = mapped_span(address, sizeof(*node), &spare_node);
    if (!node || !node->count || node->count > MENU_GROUP_CHILDREN) return;
    if ((node->flags & coarse_view_exact) != coarse_view_exact || !(node->flags & coarse_view_any)) return;
    if (node->type == TRACK_GROUP) {
        static uint32_t spare_meshes[MENU_GROUP_CHILDREN];  // groups only: no recursion below them
        const uint32_t *meshes = mapped_span(node->children, node->count * sizeof(*meshes), spare_meshes);
        for (unsigned i = 0; meshes && i < node->count; ++i) menu_original_add(meshes[i] ? word(meshes[i] + 0x30) : 0);
        return;
    }
    if (node->count > MAX_CHILDREN) return;
    uint32_t spare_children[MAX_CHILDREN];
    const uint32_t *children = mapped_span(node->children, node->count * sizeof(*children), spare_children);
    if (!children) return;
    int choice = -1;
    if (node->type == SELECTOR) {
        choice = (int32_t)word(address + sizeof(*node));
        if (choice == -2) return;
        if (choice < -2) choice = -1;
    } else if (node->type == LOD) {
        choice = original_pod_lod(address, node->count, true);
        if (choice == -1) return;
        if (choice < -1) choice = -1;
    }
    if (choice >= 0) {
        if ((unsigned)choice < node->count) menu_collect_original(children[choice], depth + 1);
        return;
    }
    for (unsigned i = 0; i < node->count; ++i) menu_collect_original(children[i], depth + 1);
}

static void walk_coarse_pod_node(uint32_t address, const VitaMeshProjection *view, unsigned pose, unsigned depth,
    unsigned *visited, bool player, unsigned *outside_meshes, bool mirrored)
{
    WORKER_SCOPE(WORKER_IN_OPP_WALK + pod_scope_own);
    // 10.50: the menu walk takes whole scenes (more nodes, mesh groups up to 256 meshes: Watto's shop is one group of 78) and
    // left nodes with settings for light set (4) to the original (rdModel_ApplyNodeSettings; 11.39: see below). 10.59: setting 1 only
    // toggles the word at 0x50c6d0, which nothing in the EXE reads (five references: rdModel_ApplyNodeSettings 0x44c46a/0x44c477,
    // rdModel_RevertNodeSettings 0x44c4cd/0x44c4da, a store at 0x44dd88). The upgrades put the right engine and fins of the
    // displayed pod below such a node; the vehicle selection and the race walk it as well.
    unsigned why = MENU_REASON_NODE_TYPE;
    const Node *node = NULL;
    // 10.54: an empty child slot; rdModel_AddNodeToScene returns at once for it (0x44d7cc). 10.50 counted it as missing (limit).
    if (!address && menu_walk) return;
    if (!address || depth == MAX_LEVELS || *visited >= (menu_walk ? MENU_VISITS : COARSE_POD_VISITS)) {
        why = MENU_REASON_LIMIT;
        goto unsupported;
    }
    ++*visited;
    Node spare_node;
    node = mapped_span(address, sizeof(*node), &spare_node);
    const bool traced = pod_branch_walking && !outside_meshes;
    const unsigned child_limit = menu_walk && node && node->type == TRACK_GROUP ? MENU_GROUP_CHILDREN : MAX_CHILDREN;
    if (!node || node->count > child_limit || (outside_meshes && (node->settings & 0x0d))) {
        why = MENU_REASON_LIMIT;
        goto unsupported;
    }
    // 11.39: setting 4 picks a light set for the meshes below (0x50c70c = 1), but rdModel_AddMeshGroupToScene takes it back for every
    // mesh while the draw mode 0x50c530 is set (0x44ce0c: mesh +0x89 = 0), and swrObjHang_SetMenuState (0x454d40) sets it on every
    // menu screen. rdModel3_DrawMesh (0x48f228) then lights the mesh with set 0 like all others. rdModel_RevertNodeSettings calls
    // rdCamera_SetLights(0, 1) once more, which the scene start (0x44e092, 0x44e0ad) already did. So nothing is left of the setting.
    if (menu_walk && (node->settings & 0x04)) {
        if (menu_light_set_original || !word(SCENE_DRAW_MODE)) {
            why = MENU_REASON_SETTINGS;
            goto unsupported;
        }
        ++menu_stats.light_sets_walked;
    }
    if (menu_walk && (node->settings & 0x01)) ++menu_stats.settings_walked;
    if (player && player_effect_part(address)) {
        if (traced) trace_branch_node("walk", address, depth, "effect", 1);
        why = MENU_REASON_EFFECT;
        goto unsupported;
    }
    if ((node->flags & coarse_view_exact) != coarse_view_exact || !(node->flags & coarse_view_any)
        || !node->count) {
        if (traced) trace_branch_node("walk", address, depth, "hidden", (int)node->count);
        return;
    }
    if (traced && node->type != LOD && node->type != SELECTOR) trace_branch_node("walk", address, depth, "draw", 1);
    uint32_t spare_children[MAX_CHILDREN];
    static uint32_t menu_spare_children[MENU_GROUP_CHILDREN];  // groups only: no recursion below them
    const uint32_t *children = mapped_span(node->children, node->count * sizeof(*children),
        node->count > MAX_CHILDREN ? menu_spare_children : spare_children);
    if (!children) {
        why = MENU_REASON_DECODE;
        goto unsupported;
    }
    if (node->type == TRACK_GROUP) {
        if (menu_walk && menu_joints_on) menu_place_add(address, view->matrix);
        if (!outside_meshes && !player && !coarse_actor_cull && !early_pod_cull
            && stage_pod_leaf(address, node, children, view, mirrored)) return;
        // 11.21: the records of the group's meshes are on their way while the first ones are staged (PodMemo).
        if (!outside_meshes && pod_stage_memo && !menu_walk)
            for (unsigned i = 0; i < node->count; ++i) pod_memo_prefetch(children[i]);
        for (unsigned i = 0; i < node->count; ++i) {
            if (!outside_meshes) stage_coarse_pod_mesh(children[i], view, pose, mirrored);
            else if (cached_pod_mesh_outside(children[i], view)) ++*outside_meshes;
            else goto unsupported;
        }
        return;
    }

    VitaMeshProjection placed;
    int choice = -1;
    switch (node->type) {
        case BRANCH:
            break;
        case SELECTOR:
            choice = (int32_t)word(address + sizeof(*node));
            if (traced) trace_branch_node("walk", address, depth, "selector", choice);
            if (choice == -2) return;
            if (choice < -2) goto unsupported;
            break;
        case LOD: {
            WORKER_SCOPE(WORKER_IN_OPP_LOD + pod_scope_own);
            const bool own = player;
            if (pod_lod_first) {
                choice = select_lod(address, node->count, false);
                if (choice < 0) goto unsupported;
                break;
            }
            choice = original_pod_lod(address, node->count, own);
            if (preview_lod_trace) {
                const float *limits = mapped(address + sizeof(Node), 4 * sizeof(*limits));
                const float *threshold = mapped(LOD_THRESHOLD, sizeof(*threshold));
                fprintf(report, "preview_lod node=%08" PRIx32 " count=%u choice=%d enabled=%" PRIu32
                    " threshold=%.2f limits=%.2f,%.2f,%.2f,%.2f children=%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 "\n",
                    address, node->count, choice, word(SCENE_LOD_ENABLED), threshold ? (double)*threshold : -1.0,
                    limits ? (double)limits[0] : 0, limits ? (double)limits[1] : 0, limits ? (double)limits[2] : 0,
                    limits ? (double)limits[3] : 0, children[0], node->count > 1 ? children[1] : 0,
                    node->count > 2 ? children[2] : 0);
            }
            if (traced) trace_branch_node("walk", address, depth, "lod", choice);
            if (choice == -2) goto unsupported;
            if (!outside_meshes) {
                ++pod_lod_nodes[own];
                if (choice < 0) ++pod_lod_hidden[own];
                else {
                    pod_lod_changed[own] += choice != 0;
                    if ((unsigned)choice > pod_lod_highest[own]) pod_lod_highest[own] = (unsigned)choice;
                }
            }
            if (choice < 0) return;
            break;
        }
        case TRANSFORM:
        case PIVOT: {
            WORKER_SCOPE(WORKER_IN_OPP_MATRIX + pod_scope_own);
            // 11.26 (Punkt 27): rdModel_AddTransformedNodeToScene (0x44d240) pushes the node's matrix only while 0x4c3c04 is set;
            // otherwise its children keep the parent's. The menus clear it for some models (Junkyard parts: drawn natively at the
            // wrong place with the menu models). Marker pod-transform-always: the matrix always, as before.
            if (!pod_transform_always && !word(SCENE_LOD_ENABLED)) {
                if (pod_transforms_skipped++ < 8)
                    fprintf(report, "world_pod_transform_skipped node=%08" PRIx32 " type=%04" PRIx32 " menu=%u preview=%u depth=%u\n",
                        address, node->type, menu_walk, preview_scene, depth);
                break;
            }
            float matrix[12];
            if (!read_world(address + sizeof(*node), matrix, sizeof(matrix))) goto unsupported;
            if (node->type == PIVOT && (node->flags3 & 0x10)) {
                float pivot[3];
                if (!read_world(address + sizeof(*node) + sizeof(matrix), pivot, sizeof(pivot))) goto unsupported;
                for (unsigned axis = 0; axis < 3; ++axis)
                    matrix[9 + axis] += pivot[axis]
                        - (matrix[axis] * pivot[0] + matrix[3 + axis] * pivot[1] + matrix[6 + axis] * pivot[2]);
            }
            for (unsigned i = 0; i < 12; ++i) if (!isfinite(matrix[i])) goto unsupported;
            mirrored ^= matrix_mirrors(matrix);
            if (preview_lod_trace && preview_matrix_count < PREVIEW_MATRICES) {
                preview_matrices[preview_matrix_count].node = address;
                memcpy(preview_matrices[preview_matrix_count++].m, matrix, sizeof(matrix));
            }
            if (pose) {
                pose = append_pod_pose(pose, matrix);
                if (!pose) goto unsupported;
            } else {
                placed = *view;
                mesh_transform_matrix(placed.matrix, view->matrix, matrix);
                view = &placed;
            }
            break;
        }
        default:
            goto unsupported;
    }
    if (choice >= 0) {
        if ((unsigned)choice >= node->count) goto unsupported;
        walk_coarse_pod(children[choice], view, pose, depth + 1, visited, player, outside_meshes, mirrored);
    } else {
        const unsigned missing = coarse_pod_missing;
        for (unsigned i = 0; i < node->count; ++i) {
            walk_coarse_pod(children[i], view, pose, depth + 1, visited, player, outside_meshes, mirrored);
            if (outside_meshes && coarse_pod_missing != missing) break;
        }
    }
    return;

unsupported:
    if (partial_walk_traced) {
        const Node *bad = address ? mapped(address, sizeof(*bad)) : NULL;
        partial_trace_line("partial_trace tick=%u what=missing_node walk_depth=%u node=%08" PRIx32 " type=%04" PRIx32
            " count=%u settings=%08" PRIx32 "\n", catalog_tick, depth, address, bad ? bad->type : 0,
            bad ? bad->count : 0, bad ? bad->settings : 0);
    }
    if (menu_walk) {
        menu_walk_unsupported(address, node, depth, why);
        menu_collect_original(address, depth);  // 10.59
    }
    ++coarse_pod_missing;
}

static void menu_whole_add(uint32_t node);

static bool parts_descent_known(uint32_t node)
{
    const unsigned slot = ((node >> 2) * 2654435761u) >> (32 - 6);
    return parts_descent_cache[slot].node == node && parts_descent_cache[slot].load == loaded_race
        && catalog_tick - parts_descent_cache[slot].tick < DESCENT_TICKS;
}

static void parts_descent_note(uint32_t node)
{
    const unsigned slot = ((node >> 2) * 2654435761u) >> (32 - 6);
    parts_descent_cache[slot].node = node;
    parts_descent_cache[slot].tick = catalog_tick;
    parts_descent_cache[slot].load = loaded_race;
}

// 10.50: the menu walk notes each node whose subtree it staged in full (menu_models_node skips it in the original). The displayed
// pod of the header table keeps its lighting mode 1 parts with the original, as the preview pod (09.14).
// 10.47: in a race, a walk of the own pod in parts notes the same (parts_native_note, world_renderer_coarse_pod_root skips them).
static void walk_coarse_pod(uint32_t address, const VitaMeshProjection *view, unsigned pose, unsigned depth,
    unsigned *visited, bool player, unsigned *outside_meshes, bool mirrored)
{
    const unsigned missing = coarse_pod_missing;
    if (!menu_walk) {
        walk_coarse_pod_node(address, view, pose, depth, visited, player, outside_meshes, mirrored);
        if (parts_native_collect && coarse_pod_missing == missing && address) parts_native_note(address);
        if (parts_native_collect && coarse_pod_missing != missing && coarse_pod_count == parts_walk_first)
            parts_leading_refusal = true;
        return;
    }
    const bool pod = address && address == menu_pod_root && !menu_walk_in_pod;
    if (pod) menu_walk_in_pod = true;
    walk_coarse_pod_node(address, view, pose, depth, visited, player, outside_meshes, mirrored);
    if (pod) menu_walk_in_pod = false;
    if (coarse_pod_missing == missing) menu_whole_add(address);
    if (menu_trace_frame && address) {
        const Node *node = mapped(address, sizeof(*node));
        fprintf(report, "menu_trace_node depth=%u node=%08" PRIx32 " type=%04" PRIx32 " count=%u settings=%08" PRIx32 " flags=%08" PRIx32
            " whole=%u mirrored=%u in_pod=%u\n", depth, address, node ? node->type : 0, node ? node->count : 0,
            node ? node->settings : 0, node ? node->flags : 0, coarse_pod_missing == missing, mirrored, menu_walk_in_pod || pod);
    }
}

static bool coarse_pod_mesh_outside(const NativeMesh *mesh)
{
    const VitaMeshProjection *view = &mesh->view;
    if (!view->world_clip || view->focal <= 0 || !world_scene_box_valid(&mesh->resident->raw_bounds))
        return false;
    WorldSceneCamera raster = {
        .near_plane = view->near_plane, .far_plane = view->far_plane,
        .min_x = (-2.0f - vita_graphics_wide_margin() - view->center[0]) / view->focal,
        .max_x = (642.0f + vita_graphics_wide_margin() - view->center[0]) / view->focal,
        .min_z = (view->center[1] - 482.0f) / view->focal,
        .max_z = (view->center[1] + 2.0f) / view->focal,
    };
    memcpy(raster.matrix, view->matrix, sizeof(raster.matrix));
    return world_scene_camera_valid(&raster)
        && world_scene_pod_outside(&raster, &mesh->resident->raw_bounds);
}


static unsigned collect_pod_recipe(uint32_t address, unsigned depth)
{
    if (!address || depth == MAX_LEVELS || pod_catalog.count == POD_PLAN_NODES) return UINT32_MAX;
    Node node;
    if (!read_world(address, &node, sizeof(node)) || !node.count
        || node.count > MAX_CHILDREN || (node.settings & 0x0d)) return UINT32_MAX;
    const uint32_t *children = mapped(node.children, node.count * sizeof(*children));
    if (!children) return UINT32_MAX;
    const unsigned i = pod_catalog.count++;
    PodRecipe *recipe = &pod_catalog.nodes[i];
    *recipe = (PodRecipe){.header = node, .address = address};
    if (node.type == TRACK_GROUP) {
        ++pod_catalog.candidates;
        const unsigned first = pod_catalog.mesh_count;
        if (node.count <= POD_PLAN_MESHES - first) {
            for (unsigned j = 0; j < node.count; ++j) {
                const uint32_t raw = children[j];
                const uint32_t source = raw ? word(raw + 0x30) : 0;
                const uint32_t material = raw ? word(raw) : 0;
                ResidentMesh *mesh = source && material && static_material(material)
                    ? retain(raw, source, material, false) : NULL;
                if (!mesh || !mesh->raw || !world_scene_box_valid(&mesh->raw_bounds)) {
                    ++pod_catalog.material_fallback;
                    break;
                }
                pod_catalog.meshes[pod_catalog.mesh_count++] = (PodMeshSource){raw, source, material, mesh};
            }
            if (pod_catalog.mesh_count == first + node.count) {
                recipe->first_mesh = first;
                recipe->meshes = node.count;
                ++pod_catalog.eligible;
            } else pod_catalog.mesh_count = first;
        }
    } else if (node.type == BRANCH || node.type == SELECTOR || node.type == LOD
        || node.type == TRANSFORM || node.type == PIVOT) {
        for (unsigned j = 0; j < node.count; ++j) {
            if (collect_pod_recipe(children[j], depth + 1) == UINT32_MAX) {
                if (pod_catalog.count == POD_PLAN_NODES) break;
                // Keep the original child index even if its subtree is unsupported.
                PodRecipe *missing = &pod_catalog.nodes[pod_catalog.count++];
                *missing = (PodRecipe){.address = children[j], .end = pod_catalog.count};
            }
        }
    }
    recipe->end = pod_catalog.count;
    return i;
}

static unsigned prepare_pod_node(unsigned index, const float parent[12])
{
    const PodRecipe *recipe = &pod_catalog.nodes[index];
    const PodNodeState *input = &pod_plan.nodes[index];
    if (!input->enabled) return recipe->end;
    if (recipe->header.type == TRACK_GROUP) {
        VitaMeshProjection projection = pod_plan.camera;
        // The adopted part is wholly inside the original clip planes.
        // Match the projected depth of the original ordered alpha draws.
        projection.world_clip = false;
        mesh_transform_matrix(projection.matrix, pod_plan.camera.matrix, parent);
        WorldSceneCamera view = {
            .near_plane = projection.near_plane,
            .far_plane = projection.far_plane ? projection.far_plane : FLT_MAX,
        };
        memcpy(view.matrix, projection.matrix, sizeof(view.matrix));
        for (unsigned i = recipe->first_mesh; i < recipe->first_mesh + recipe->meshes; ++i) {
            const ResidentMesh *mesh = pod_catalog.meshes[i].resident;
            if (!world_scene_depth_inside(&view, &mesh->raw_bounds)) return recipe->end;
            pod_plan.meshes[i] = (RenderPodDraw){mesh->state, mesh->buffer, projection};
        }
        if (recipe->meshes) {
            PodGroupPacket *packet = &pod_plan.groups[index];
            memcpy(packet->placement, parent, sizeof(packet->placement));
            packet->complete = true;
            ++pod_plan.groups_ready;
            for (unsigned i = recipe->first_mesh; i < recipe->first_mesh + recipe->meshes; ++i)
                pod_plan.faces_ready += pod_plan.meshes[i].mesh.count / 3;
        }
        return recipe->end;
    }
    float matrix[12];
    if (recipe->header.type == TRANSFORM || recipe->header.type == PIVOT) {
        mesh_transform_matrix(matrix, parent, input->matrix);
        parent = matrix;
    }
    unsigned child = 0;
    for (unsigned i = index + 1; i < recipe->end; ++child) {
        i = input->choice < 0 || child == (unsigned)input->choice
            ? prepare_pod_node(i, parent) : pod_catalog.nodes[i].end;
    }
    return recipe->end;
}

static void prepare_pod_plan(void)
{
    pod_plan.start = sceKernelGetSystemTimeWide();
    SceKernelThreadInfo info = {.size = sizeof(info)};
    pod_plan.cpu = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0
        ? (unsigned)info.currentCpuId : UINT32_MAX;
    if (pod_plan.load == pod_catalog.load) {
        for (unsigned i = 0; i < pod_catalog.root_count; ++i)
            prepare_pod_node(pod_catalog.roots[i], pod_plan.parent);
    }
    pod_plan.end = sceKernelGetSystemTimeWide();
}

static bool pod_node_matches(const PodRecipe *recipe, const Node *live)
{
    return live && live->type == recipe->header.type && live->count == recipe->header.count
        && live->children == recipe->header.children && !(live->settings & 0x0d);
}

static void add_pod_catalog_root(uint32_t address)
{
    if (!address || pod_catalog.root_count == sizeof(pod_catalog.roots) / sizeof(*pod_catalog.roots)) return;
    for (unsigned i = 0; i < pod_catalog.root_count; ++i) {
        if (pod_catalog.nodes[pod_catalog.roots[i]].address == address) return;
    }
    const unsigned at = collect_pod_recipe(address, 0);
    if (at != UINT32_MAX) pod_catalog.roots[pod_catalog.root_count++] = at;
}

static void publish_pod_plan(uint32_t root)
{
    if (plan_worker < 0 || pod_complete < 0 || pod_request_pending || pod_plan.published
        || word(MIRROR_MODE) == 1 || word(SCENE_DRAW_MODE)) return;
    if (pod_catalog.root != root || pod_catalog.load != loaded_race) {
        pod_catalog.count = pod_catalog.mesh_count = pod_catalog.eligible = pod_catalog.root_count = 0;
        pod_catalog.candidates = pod_catalog.material_fallback = 0;
        pod_catalog.root = root;
        pod_catalog.load = loaded_race;
        const bool saved = catalog_building;
        catalog_building = true;
        pod_catalog_building = true;
        read_coarse_racers();
        note_plumes();
        for (unsigned i = 0; i < 3; ++i) add_pod_catalog_root(player_coarse_nodes[i]);
        for (unsigned i = 0; i < coarse_actor_count; ++i) {
            for (unsigned j = 0; j < 3; ++j) add_pod_catalog_root(coarse_actors[i].nodes[j]);
        }
        pod_catalog_building = false;
        catalog_building = saved;
        fprintf(report, "world_pod_catalog load=%u roots=%u nodes=%u candidates=%u material_fallback=%u"
            " complete=%u meshes=%u ram=%" PRIu32 " shared_resident=%" PRIu64 "\n",
            loaded_race, pod_catalog.root_count, pod_catalog.count, pod_catalog.candidates, pod_catalog.material_fallback,
            pod_catalog.eligible, pod_catalog.mesh_count,
            (uint32_t)(sizeof(pod_catalog) + sizeof(pod_plan)), (uint64_t)resident_bytes);
    }
    if (!pod_catalog.eligible) return;
    const uint64_t started = sceKernelGetSystemTimeWide();
    const unsigned depth = word(SCENE_TRANSFORM_DEPTH);
    if (depth >= 32 || !read_world(POD_MODEL_STACK + depth * sizeof(pod_plan.parent),
            pod_plan.parent, sizeof(pod_plan.parent))) return;
    pod_plan.camera = camera;
    if (pod_plan.camera.far_plane == FLT_MAX) pod_plan.camera.far_plane = 0;
    const bool lod = word(SCENE_LOD_ENABLED) != 0;
    unsigned copies = sizeof(pod_plan.camera) + sizeof(pod_plan.parent);
    for (unsigned i = 0; i < pod_catalog.count; ++i) {
        const PodRecipe *recipe = &pod_catalog.nodes[i];
        const Node *live = mapped(recipe->address, sizeof(*live));
        PodNodeState *input = &pod_plan.nodes[i];
        input->choice = -1;
        pod_plan.groups[i] = (PodGroupPacket){0};
        input->enabled = recipe->header.type && pod_node_matches(recipe, live)
            && (live->flags & coarse_view_exact) == coarse_view_exact && (live->flags & coarse_view_any);
        copies += sizeof(input->choice) + sizeof(input->enabled);
        if (!input->enabled) continue;
        if (live->type == SELECTOR) {
            const int32_t choice = (int32_t)word(recipe->address + sizeof(*live));
            input->choice = choice >= -1 && choice < (int32_t)live->count ? choice : -2;
        }
        if (live->type == LOD) input->choice = select_lod(recipe->address, live->count, lod);
        if (live->type == SELECTOR || live->type == LOD) {
            if (input->choice < -1 || input->choice >= (int)live->count
                || (live->type == LOD && input->choice < 0)) input->enabled = false;
        }
        if (live->type == TRANSFORM || live->type == PIVOT) {
            if (!read_world(recipe->address + sizeof(*live), input->matrix, sizeof(input->matrix))) {
                input->enabled = false;
                continue;
            }
            copies += sizeof(input->matrix);
            if (live->type == PIVOT && (live->flags3 & 0x10)) {
                float pivot[3];
                if (!read_world(recipe->address + sizeof(*live) + sizeof(input->matrix), pivot, sizeof(pivot))) {
                    input->enabled = false;
                    continue;
                }
                copies += sizeof(pivot);
                for (unsigned axis = 0; axis < 3; ++axis)
                    input->matrix[9 + axis] += pivot[axis] - (input->matrix[axis] * pivot[0]
                        + input->matrix[3 + axis] * pivot[1] + input->matrix[6 + axis] * pivot[2]);
            }
            for (unsigned j = 0; j < 12; ++j) input->enabled &= isfinite(input->matrix[j]);
        }
    }
    pod_plan.load = loaded_race;
    pod_plan.tick = catalog_tick;
    pod_plan.copied = copies;
    pod_plan.groups_ready = pod_plan.faces_ready = 0;
    pod_plan.published = sceKernelGetSystemTimeWide();
    pod_plan.capture_us = pod_plan.published - started;
    atomic_store_explicit(&pod_results_ready, false, memory_order_relaxed);
    atomic_store_explicit(&pod_inputs_ready, true, memory_order_release);
    if (sceKernelSignalSema(plan_request, 1) >= 0) pod_request_pending = true;
    else {
        atomic_store_explicit(&pod_inputs_ready, false, memory_order_relaxed);
        pod_plan.published = 0;
    }
}

static void join_pod_plan(void)
{
    if (!pod_request_pending) return;
    const uint64_t began = sceKernelGetSystemTimeWide();
    if (sceKernelPollSema(pod_complete, 1) < 0) sceKernelWaitSema(pod_complete, 1, NULL);
    (void)atomic_load_explicit(&pod_results_ready, memory_order_acquire);
    pod_request_pending = false;
    pod_plan.join_us += sceKernelGetSystemTimeWide() - began;
}

static bool stage_pod_group(uint32_t address)
{
    if (!ordered_pod_blocks || !pod_plan.published) return false;
    if (!atomic_load_explicit(&pod_results_ready, memory_order_acquire)) {
        ++pod_plan.late;
        return false;
    }
    if (pod_plan.load != loaded_race || pod_plan.tick != catalog_tick || pod_plan.cpu != 2
        || word(MIRROR_MODE) == 1 || word(SCENE_DRAW_MODE) || (word(SCENE_FACE_FLAGS) & 0x602)) return false;
    const unsigned depth = word(SCENE_TRANSFORM_DEPTH);
    if (!depth || depth >= 32) return false;
    const float *placement = mapped(POD_MODEL_STACK + depth * sizeof(pod_plan.parent), sizeof(pod_plan.parent));
    if (!placement) return false;
    const uint64_t began = sceKernelGetSystemTimeWide();
    const Node *live = mapped(address, sizeof(*live));
    for (unsigned i = 0; i < pod_catalog.count; ++i) {
        const PodRecipe *recipe = &pod_catalog.nodes[i];
        PodGroupPacket *group = &pod_plan.groups[i];
        if (recipe->address != address || !group->complete || group->consumed
            || !pod_node_matches(recipe, live) || recipe->meshes > coarse_pod_capacity()
            || memcmp(placement, group->placement, sizeof(group->placement))) continue;
        const uint32_t *raw = mapped(live->children, live->count * sizeof(*raw));
        if (!raw) return false;
        for (unsigned j = 0; j < recipe->meshes; ++j) {
            const PodMeshSource *mesh = &pod_catalog.meshes[recipe->first_mesh + j];
            const uint32_t *material = mapped(mesh->material, sizeof(mesh->resident->raw_material));
            if (raw[j] != mesh->raw || word(mesh->raw + 0x30) != mesh->source || word(mesh->raw) != mesh->material
                || !material || memcmp(material, mesh->resident->raw_material, sizeof(mesh->resident->raw_material))
                || !win32_draw_retained_texture(draw, mesh->resident->object, mesh->resident->state.texture)) return false;
        }
        if (ordered_scene_list && !static_track_scene_enqueue(&pod_plan.meshes[recipe->first_mesh], recipe->meshes,
                word(0x006930c8), catalog_scene ? scene_plan.scene_id : 0, catalog_tick, false)) return false;
        for (unsigned j = 0; j < recipe->meshes; ++j) {
            const RenderPodDraw *packet = &pod_plan.meshes[recipe->first_mesh + j];
            if (!ordered_scene_list) coarse_pod_meshes[coarse_pod_count++] = (NativeMesh){
                .buffer = packet->mesh, .state = packet->state, .view = packet->projection,
                .elements = packet->mesh.count,
            };
            pod_plan.faces_used += packet->mesh.count / 3;
        }
        group->consumed = true;
        ++pod_plan.used;
        pod_plan.adopt_us += sceKernelGetSystemTimeWide() - began;
        return true;
    }
    return false;
}
static void log_pod_matrix(const char *side, uint32_t address, unsigned depth, const float m[12])
{
    ++pod_trace_lines;
    fprintf(pod_trace_file, "pod_matrix tick=%u side=%s group=%08" PRIx32 " depth=%u m=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,"
        "%.4f,%.4f,%.4f,%.3f,%.3f,%.3f\n", catalog_tick, side, address, depth, (double)m[0], (double)m[1],
        (double)m[2], (double)m[3], (double)m[4], (double)m[5], (double)m[6], (double)m[7], (double)m[8],
        (double)m[9], (double)m[10], (double)m[11]);
}

// Same node rules as walk_coarse_pod, composing model matrices on the CPU.
static void trace_fast_pod(uint32_t address, const float model[12], unsigned depth)
{
    if (!address || depth == MAX_LEVELS) return;
    const Node *node = mapped(address, sizeof(*node));
    if (!node || node->count > MAX_CHILDREN) return;
    if ((node->flags & coarse_view_exact) != coarse_view_exact || !(node->flags & coarse_view_any) || !node->count)
        return;
    const uint32_t *children = mapped(node->children, node->count * sizeof(*children));
    if (!children) return;
    if (node->type == TRACK_GROUP) {
        log_pod_matrix("fast", address, depth, model);
        return;
    }
    float placed[12];
    const float *next = model;
    int choice = -1;
    switch (node->type) {
        case BRANCH: break;
        case SELECTOR:
            choice = (int32_t)word(address + sizeof(*node));
            if (choice < -1) return;
            break;
        case LOD:
            choice = pod_lod_first ? 0 : original_pod_lod(address, node->count, true);
            if (choice < 0) return;
            break;
        case TRANSFORM:
        case PIVOT: {
            float matrix[12];
            if (!read_world(address + sizeof(*node), matrix, sizeof(matrix))) return;
            if (node->type == PIVOT && (node->flags3 & 0x10)) {
                float pivot[3];
                if (!read_world(address + sizeof(*node) + sizeof(matrix), pivot, sizeof(pivot))) return;
                for (unsigned axis = 0; axis < 3; ++axis)
                    matrix[9 + axis] += pivot[axis]
                        - (matrix[axis] * pivot[0] + matrix[3 + axis] * pivot[1] + matrix[6 + axis] * pivot[2]);
            }
            mesh_transform_matrix_private(placed, model, matrix);
            next = placed;
            break;
        }
        default:
            fprintf(pod_trace_file, "pod_matrix tick=%u side=fast unsupported=%08" PRIx32 " type=%04" PRIx32 "\n",
                catalog_tick, address, node->type);
            return;
    }
    if (choice >= 0) {
        if ((unsigned)choice < node->count) trace_fast_pod(children[choice], next, depth + 1);
    } else {
        for (unsigned i = 0; i < node->count; ++i) trace_fast_pod(children[i], next, depth + 1);
    }
}

static void trace_original_pod(uint32_t address)
{
    const Node *node = mapped(address, sizeof(*node));
    if (!node || node->type != TRACK_GROUP) return;
    const unsigned depth = word(SCENE_TRANSFORM_DEPTH);
    float m[12], origin[3] = {0};
    if (depth >= 32 || !read_world(POD_MODEL_STACK + depth * sizeof(m), m, sizeof(m))) return;
    (void)read_world(SCENE_CLIP_ORIGIN, origin, sizeof(origin));
    fprintf(pod_trace_file, "pod_matrix_state tick=%u group=%08" PRIx32 " stack=%u dirty=%" PRIu32 " shift=%" PRIu32
        " transforms=%" PRIu32 " origin=%.3f,%.3f,%.3f\n", catalog_tick, address, depth,
        word(SCENE_MODEL_MATRIX_DIRTY), word(SCENE_CLIP_ORIGIN_SHIFT), word(SCENE_LOD_ENABLED),
        (double)origin[0], (double)origin[1], (double)origin[2]);
    log_pod_matrix("original", address, depth, m);
}

static void trace_pod_cameras(void)
{
    if (pod_trace_tick == catalog_tick) return;
    pod_trace_tick = catalog_tick;
    const uint32_t current = word(CAMERA_REF);
    float game[12] = {0}, clip[16] = {0};
    if (current) (void)read_world(current + 8, game, sizeof(game));
    (void)read_world(SCENE_CLIP_CAMERA, clip, sizeof(clip));
    const float *c = camera.matrix;
    fprintf(pod_trace_file, "pod_matrix_camera tick=%u fast=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.3f,%.3f,%.3f"
        " game=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.3f,%.3f,%.3f focal=%.3f center=%.2f,%.2f"
        " clip_row3=%.3f,%.3f,%.3f,%.3f\n", catalog_tick,
        (double)c[0], (double)c[1], (double)c[2], (double)c[3], (double)c[4], (double)c[5], (double)c[6],
        (double)c[7], (double)c[8], (double)c[9], (double)c[10], (double)c[11],
        (double)game[0], (double)game[1], (double)game[2], (double)game[3], (double)game[4], (double)game[5],
        (double)game[6], (double)game[7], (double)game[8], (double)game[9], (double)game[10], (double)game[11],
        (double)camera.focal, (double)camera.center[0], (double)camera.center[1],
        (double)clip[12], (double)clip[13], (double)clip[14], (double)clip[15]);
}

void world_renderer_original_pods(bool original, bool outside_race)
{
    scene_original_pods = original;
    pods_outside_race = outside_race;
    // The original's face selection: with this mode it draws reversed faces from both sides (see pod_cull).
    static uint32_t logged = UINT32_MAX;
    const uint32_t mode = word(SCENE_DRAW_MODE);
    pod_reversed_two_sided = outside_race && !original && mode == 1;
    if ((mode << 1 | outside_race) != logged) {
        logged = mode << 1 | outside_race;
        fprintf(report, "world_scene_draw_mode=%" PRIu32 " outside_race=%u original_pods=%u\n", mode, outside_race, original);
    }
}

bool world_renderer_catalog_ready(unsigned load)
{
    return loaded_race == load && catalog_count && scene_catalog && scene_catalog->group_count;
}

void world_renderer_original_player_frame(void)
{
    original_player_request = true;
    pod_branch_request = pod_branch_trace;
}

void world_renderer_trace_player_frame(void)
{
    pod_branch_request = pod_branch_trace;
}

static void trace_branch_frame(void)
{
    const uint32_t score = word(LOCAL_SCORE_REF);
    const uint32_t pod = score ? word(score + POD_SCORE_MODEL) : 0;
    const uint32_t parts = pod ? word(pod + POD_MODEL_PARTS) : 0;
    memset(pod_branch_parts, 0, sizeof(pod_branch_parts));
    if (parts) (void)read_world(parts, pod_branch_parts, sizeof(pod_branch_parts));
    const float *threshold = mapped(LOD_THRESHOLD, sizeof(*threshold));
    ++pod_branch_frames;
    fprintf(pod_branch_file, "frame tick=%u mode=%s near=%.4f pod=%08" PRIx32 " parts=%08" PRIx32 " roots=%08" PRIx32 ",%08" PRIx32
        ",%08" PRIx32 " cockpit=%08" PRIx32 " lod_enabled=%" PRIu32 " lod_threshold=%.3f effects=", catalog_tick,
        original_player_frame ? "original" : "fast", (double)camera.near_plane, pod, parts, player_coarse_nodes[0], player_coarse_nodes[1],
        player_coarse_nodes[2], player_cockpit_node, word(SCENE_LOD_ENABLED), threshold ? (double)*threshold : -1.0);
    for (unsigned i = 0; i < sizeof(player_effect_nodes) / sizeof(*player_effect_nodes); ++i)
        fprintf(pod_branch_file, "%s%08" PRIx32, i ? "," : "", player_effect_nodes[i]);
    fputs(" table=", pod_branch_file);
    for (unsigned i = 0; i < POD_BRANCH_PARTS; ++i)
        fprintf(pod_branch_file, "%s%08" PRIx32, i ? "," : "", pod_branch_parts[i]);
    fputc('\n', pod_branch_file);
}

static void trace_branch_hook(uint32_t address, uint32_t stack, const char *decision, int value)
{
    if (pod_branch_frame) trace_branch_node("hook", address, hybrid_player_stack - stack, decision, value);
}

static bool player_shadow_node(uint32_t address)
{
    if (!active || !address || pod_effects_replay != WORLD_POD_EFFECTS_HIDE_SHADOW) return false;
    const uint32_t score = word(LOCAL_SCORE_REF);
    const uint32_t pod = score ? word(score + POD_SCORE_MODEL) : 0;
    const uint32_t parts = pod ? word(pod + POD_MODEL_PARTS) : 0;
    if (!parts) return false;
    for (unsigned i = 0x3d; i <= 0x40; ++i) {
        if (word(parts + i * sizeof(uint32_t)) == address) return true;
    }
    return false;
}

static void trace_preview_node(uint32_t address, unsigned depth, unsigned *budget)
{
    if (!*budget) return;
    --*budget;
    const Node *node = address ? mapped(address, sizeof(*node)) : NULL;
    fprintf(report, "preview_node d=%u node=%08" PRIx32 " type=%04" PRIx32 " count=%u flags=%08" PRIx32
        " settings=%08" PRIx32 "\n", depth, address, node ? node->type : 0, node ? node->count : 0,
        node ? node->flags : 0, node ? node->settings : 0);
    if (!node || !node->count || node->count > MAX_CHILDREN || depth >= 12) return;
    const uint32_t *children = mapped(node->children, node->count * sizeof(*children));
    if (!children) return;
    if (node->type != TRACK_GROUP) {
        for (unsigned i = 0; i < node->count; ++i) trace_preview_node(children[i], depth + 1, budget);
        return;
    }
    for (unsigned i = 0; i < node->count && *budget; ++i, --*budget) {
        // Read only: no resident copy here, the menu's model memory is reloaded before the race.
        const uint32_t raw = children[i];
        const uint32_t lifted = raw ? word(raw + 0x30) : 0;
        Mesh header = {0};
        const bool has_header = lifted && read_world(lifted + 0x44, &header, sizeof(header));
        fprintf(report, "preview_mesh d=%u raw=%08" PRIx32 " lifted=%08" PRIx32 " header=%u mode=%08" PRIx32
            " lighting=%08" PRIx32 " light=%08" PRIx32 " faces=%" PRIu32 " points=%" PRIu32 " texels=%" PRIu32
            " colors=%08" PRIx32 " normals=%08" PRIx32 "\n", depth + 1, raw, lifted, has_header, header.mode,
            header.lighting, header.light, header.face_count, header.point_count, header.texel_count, header.colors,
            header.normals);
    }
}

// Camera, lights and node tree of the preview pod; three scenes, 90 scenes apart.
void world_renderer_preview_probe(uint32_t viewport, uint32_t root)
{
    // Scenes 1, 15 and 45 with a known pod: the header table is still empty in the screen's first scene.
    if (!preview_trace || preview_trace_done >= 3 || !root) return;
    const unsigned scene = ++preview_trace_scene;
    if (scene != 1 && scene != 15 && scene != 45) return;
    ++preview_trace_done;
    if (pod_light_probe) {
        const float *m = light_probe.worst_mine, *o = light_probe.worst_original;
        fprintf(report, "preview_light_probe scene=%u probes=%u failed=%u,%u,%u,%u vertices=%u off=%u mean=%.5f worst=%.4f"
            " mesh=%08" PRIx32 " vertex=%u mine=%.3f,%.3f,%.3f original=%.3f,%.3f,%.3f\n", scene, light_probe.probes,
            light_probe.failed, light_probe.fail_points, light_probe.fail_map, light_probe.fail_calc, light_probe.vertices,
            light_probe.off_vertices, light_probe.vertices ? light_probe.sum / light_probe.vertices : 0.0,
            (double)light_probe.worst, light_probe.worst_mesh, light_probe.worst_vertex, m[0], m[1], m[2], o[0], o[1], o[2]);
        preview_light_lines = scene == 15 ? 1 : 0;
    }
    const uint32_t cam = word(CAMERA_REF);
    const uint32_t canvas = cam ? word(cam + 4) : 0, clip = cam ? word(cam + 0x48) : 0;
    const uint32_t project = cam ? word(cam + 0x50) : 0;
    float matrix[12] = {0}, center[2] = {0};
    ClipFrustum planes = {0};
    const bool matrix_ready = cam && read_world(cam + 8, matrix, sizeof(matrix));
    const bool center_ready = canvas && read_world(canvas + 8, center, sizeof(center));
    const bool clip_ready = clip && read_world(clip, &planes, sizeof(planes));
    const uint32_t focal_bits = cam ? word(cam + 0x3c) : 0;
    float focal;
    memcpy(&focal, &focal_bits, sizeof(focal));
    fprintf(report, "preview_camera probe=%u viewport=%08" PRIx32 " scene_root=%08" PRIx32 " pod=%08" PRIx32
        " cam=%08" PRIx32 " canvas=%08" PRIx32 " clip=%08" PRIx32 " project=%08" PRIx32 " square=%u ready=%u%u%u"
        " focal=%.3f center=%.2f,%.2f near=%.4f far=%.2f far_enabled=%" PRIu32 " lights=%" PRIu32 " candidates=%" PRIu32
        " matrix=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.3f,%.3f,%.3f\n", preview_trace_done, viewport,
        viewport ? word(viewport + 0x168) : 0, root, cam, canvas, clip, project, project == PROJECT_SQUARE,
        matrix_ready, center_ready, clip_ready, (double)focal, (double)center[0], (double)center[1],
        (double)planes.near_y, (double)planes.far_y, planes.far_enabled, cam ? word(cam + CAMERA_LIGHT_COUNT) : 0,
        word(LIGHT_CANDIDATE_COUNT), (double)matrix[0], (double)matrix[1], (double)matrix[2], (double)matrix[3],
        (double)matrix[4], (double)matrix[5], (double)matrix[6], (double)matrix[7], (double)matrix[8],
        (double)matrix[9], (double)matrix[10], (double)matrix[11]);
    float ambient[4] = {0}, falloff = 0;
    if (cam) {
        read_world(cam + CAMERA_LIGHT_AMBIENT, ambient, sizeof(ambient));
        read_world(cam + CAMERA_LIGHT_FALLOFF, &falloff, sizeof(falloff));
    }
    fprintf(report, "preview_light_frame ambient=%.3f,%.3f,%.3f,%.3f falloff=%.3f live_flags=%08" PRIx32
        " scene_light=%" PRId32 " depth=%" PRIu32 "\n", (double)ambient[0], (double)ambient[1], (double)ambient[2],
        (double)ambient[3], (double)falloff, word(LIVE_LIGHT_FLAGS), (int32_t)word(SCENE_LIGHT_MODE),
        word(SCENE_TRANSFORM_DEPTH));
    const unsigned lights = cam ? word(cam + CAMERA_LIGHT_COUNT) : 0;
    for (unsigned j = 0; j < lights && j < POD_LIGHTS; ++j) {
        uint32_t index = 0;
        PodLight light = {0};
        const bool ready = read_pod_light(word(cam + CAMERA_LIGHTS + j * 4), &index, &light);
        float vector[3] = {0};
        if (ready && index < 128) read_world(cam + CAMERA_LIGHT_VECTORS + index * 12, vector, sizeof(vector));
        fprintf(report, "preview_light j=%u ready=%u index=%" PRIu32 " type=%" PRIu32 " color=%.3f,%.3f,%.3f range=%.2f"
            " vector=%.3f,%.3f,%.3f\n", j, ready, index, light.type, (double)light.color[0], (double)light.color[1],
            (double)light.color[2], (double)light.range, (double)vector[0], (double)vector[1], (double)vector[2]);
    }
    unsigned budget = 200;
    trace_preview_node(root, 0, &budget);
    preview_trace_root = root;
    fflush(report);
}

// Every menu scene start: a preview scene opens only in the vehicle selection (root of the displayed pod).
void world_renderer_preview_begin(uint32_t viewport, uint32_t root)
{
    if (preview_scene || preview_partial) partial_native_count = 0;
    native_order_node = UINT32_MAX;
    native_order_placed = menu_order_live = false;
    preview_visit_lines = 0;
    preview_scene = preview_partial = false;
    if (!preview_native || !root || !viewport || active) return;
    if (native_mesh_count || coarse_pod_count) {
        // The previous preview never reached a draw that submits it.
        ++preview_stats.rejected;
        return;
    }
    if (atomic_exchange(&preview_models_changed, false)) {
        ++pod_generation;
        ++preview_stats.reloads;
    }
    preview_cache_used = true;
    const uint32_t current = word(CAMERA_REF);
    const uint32_t canvas = current ? word(current + 4) : 0, clip = current ? word(current + 0x48) : 0;
    const uint32_t focal = current ? word(current + 0x3c) : 0;
    if (!current || word(current + 0x50) != PROJECT_SQUARE || !read_world(current + 8, camera.matrix, sizeof(camera.matrix))
        || !canvas || !read_world(canvas + 8, camera.center, sizeof(camera.center))
        || !clip || !read_world(clip, &frustum, sizeof(frustum))) {
        ++preview_stats.rejected;
        return;
    }
    memcpy(&camera.focal, &focal, sizeof(focal));
    if (!isfinite(camera.focal) || camera.focal <= 0 || !(frustum.near_y > 0)) {
        ++preview_stats.rejected;
        return;
    }
    camera.near_plane = frustum.near_y;
    camera.world_clip = true;
    camera.far_plane = 0;
    camera.reciprocal_depth = false;
    coarse_view_exact = word(viewport + 0x158);
    coarse_view_any = word(viewport + 0x15c);
    coarse_pod_missing = coarse_pod_flat = 0;
    pod_leaf_groups = pod_leaf_removed = pod_leaf_triangles = pod_leaf_cached_meshes = 0;
    partial_native_count = 0;
    partial_collect = partial_native_overflow = false;
    render_pod_scope = false;
    render_pod_pose_count = 0;
    opaque_submitted = coarse_scene_drawn = coarse_hud_pass = false;
    pod_light_reset();
    player_order_count = player_order_next = player_order_placed = player_pod_groups_out = glow_groups = 0;
    hybrid_player_stack = player_effect_stack = partial_pod_stack = player_parts_stack = 0;
    pod_root_seen = coarse_pod_scene = false;
    catalog_scene = plan_requested = coarse_track_replaced = false;
    preview_original = original_player_request;
    original_player_request = false;
    // 09.10: with pod-light-probe the original draws the whole pod in every scene and the probe compares the native
    // vertex light with the original's result for each of its meshes (camera and lights read here as for the fast path).
    if (pod_light_probe) preview_original = true;
    preview_flip = preview_flip_request;
    preview_flip_request = false;
    preview_pending = false;
    if (preview_draw_lines) {
        fprintf(report, "preview_draw_end lines=%u\n", preview_draw_lines - 1);
        preview_draw_lines = 0;
    }
    if (preview_state_lines < 3 || preview_flip) {
        ++preview_state_lines;
        fprintf(report, "preview_state mirror=%" PRIu32 " draw_mode=%" PRIu32 " face_flags=%08" PRIx32 " flip=%u\n",
            word(MIRROR_MODE), word(SCENE_DRAW_MODE), word(SCENE_FACE_FLAGS), preview_flip);
    }
    preview_root = root;
    preview_root_done = false;
    preview_scene = active = true;
    ++preview_stats.scenes;
}

void world_renderer_preview_flip_next(void)
{
    preview_flip_request = true;
}

bool world_renderer_preview_partial(void)
{
    return preview_partial;
}

// 09.34: a preview mesh whose light the native walk cannot recompute would keep the colours of its decode (09.33,
// pod 4: two meshes per frame, visibly brighter than the original). All its instances go to the original, as the lit
// meshes without colour stream do (09.31); the original then draws them with its own light.
static unsigned preview_drop_unlit(unsigned first)
{
    if (!relight_failed_count) return 0;
    unsigned kept = first, dropped = 0;
    for (unsigned i = first; i < coarse_pod_count; ++i) {
        const uint32_t mesh = coarse_pod_meshes[i].mesh;
        bool failed = false;
        for (unsigned k = 0; k < relight_failed_count && !failed; ++k) failed = relight_failed[k].mesh == mesh;
        if (!failed) {
            coarse_pod_meshes[kept++] = coarse_pod_meshes[i];
            continue;
        }
        ++dropped;
        ++coarse_pod_missing;
    }
    coarse_pod_count = kept;
    unsigned listed = 0;
    for (unsigned i = 0; i < partial_native_count; ++i) {
        bool failed = false;
        for (unsigned k = 0; k < relight_failed_count && !failed; ++k)
            failed = relight_failed[k].mesh == partial_native[i];
        if (!failed) partial_native[listed++] = partial_native[i];
    }
    partial_native_count = listed;
    if (preview_stats.reloads != preview_fail_reload) {
        // First failing scene of a newly loaded pod: why the light failed (relight_fail reasons 1-7).
        preview_fail_reload = preview_stats.reloads;
        for (unsigned k = 0; k < relight_failed_count; ++k) {
            Mesh header = {0};
            (void)read_world(relight_failed[k].mesh + 0x44, &header, sizeof(header));
            fprintf(report, "preview_relight_fail scene=%u reload=%u mesh=%08" PRIx32 " reason=%u twin=%u points=%u"
                " faces=%u lighting=%u resident_points=%u buffer_vertices=%u normals=%08" PRIx32 " colors=%08" PRIx32
                "\n", preview_stats.scenes, preview_stats.reloads, relight_failed[k].mesh, relight_failed[k].reason,
                relight_failed[k].twin, header.point_count, header.face_count, header.lighting,
                relight_failed[k].resident_points, relight_failed[k].buffer_vertices, header.normals, header.colors);
        }
    }
    relight_failed_count = 0;
    return dropped;
}

// rdModel3_DrawHNode on the preview pod's root: true when the whole pod is native, false when the original draws it or
// the parts that do not convert (rdModel3_DrawMesh then skips the native meshes, world_renderer_partial_mesh).
static bool preview_pod_root(uint32_t address)
{
    if (preview_visit_lines && address != preview_root) {
        // The original's own traversal of the same frame (pod drawn in parts): which nodes it draws.
        const Node *node = mapped(address, sizeof(*node));
        float now[12];
        if (node && (node->type == TRANSFORM || node->type == PIVOT)
            && read_world(address + sizeof(*node), now, sizeof(now))) {
            for (unsigned k = 0; k < preview_matrix_count; ++k) {
                if (preview_matrices[k].node != address) continue;
                const float *w = preview_matrices[k].m;
                float diff = 0.0f;
                for (unsigned i = 0; i < 12; ++i) diff = fmaxf(diff, fabsf(w[i] - now[i]));
                if ((diff > 1e-4f || preview_matrix_lines < 6) && preview_matrix_lines < 60) {
                    ++preview_matrix_lines;
                    fprintf(report, "preview_matrix node=%08" PRIx32 " type=%04" PRIx32 " flags3=%02x diff=%.4f walk=%.3f,%.3f,%.3f,"
                        "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.2f,%.2f,%.2f now=%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,"
                        "%.2f,%.2f,%.2f\n", address, node->type, (unsigned)node->flags3, diff, w[0], w[1], w[2], w[3], w[4],
                        w[5], w[6], w[7], w[8], w[9], w[10], w[11], now[0], now[1], now[2], now[3], now[4], now[5], now[6],
                        now[7], now[8], now[9], now[10], now[11]);
                }
                break;
            }
        }
        if (++preview_visit_lines > 400) preview_visit_lines = 0;
        return false;
    }
    if (address != preview_root || preview_root_done) return false;
    preview_root_done = true;
    if (preview_original) {
        ++preview_stats.original;
        return false;
    }
    const uint64_t began = sceKernelGetSystemTimeWide();
    const unsigned depth = word(SCENE_TRANSFORM_DEPTH);
    float placement[12];
    bool placed = depth < 32 && read_world(POD_MODEL_STACK + depth * sizeof(placement), placement, sizeof(placement));
    for (unsigned i = 0; placed && i < 12; ++i) placed = isfinite(placement[i]);
    if (!placed) {
        ++preview_stats.fallback;
        return false;
    }
    VitaMeshProjection view = camera;
    mesh_transform_matrix(view.matrix, camera.matrix, placement);
    // 09.23: the original writes 1 - near * w with w from one Newton step on the bit estimate of 1 / y (face_pack.c
    // reciprocal), about 1 % farther than exact. The glow and other parts it still draws test against the native pod,
    // so the native depth has to follow the same estimate (shader mode 3), else the nozzles hide the glow.
    view.reciprocal_depth = true;
    // Own tick range: the light cache and the twin check of the relight count menu scenes, the race keeps its ticks.
    const unsigned race_tick = catalog_tick;
    catalog_tick = UINT32_C(0x80000000) + ++preview_ticks;
    const unsigned before = coarse_pod_count, missing = coarse_pod_missing;
    unsigned visited = 0;
    partial_native_count = 0;
    partial_collect = true;
    partial_native_overflow = false;
    // 09.07: the vehicle selection's header table holds the pod's part nodes as the race's parts table does
    // (entry 0 is the root); cables, binder and exhaust parts stay with the original as for the own pod.
    const uint32_t header = word(HANGAR_POD_TABLE);
    const uint32_t *parts = header ? mapped(header, 0x47 * sizeof(*parts)) : NULL;
    preview_effect_parts = 0;
    for (unsigned i = 0; i < sizeof(player_effect_nodes) / sizeof(*player_effect_nodes); ++i) {
        player_effect_nodes[i] = parts && parts[0] == address ? parts[player_effect_parts[i]] : 0;
        preview_effect_parts += player_effect_nodes[i] != 0;
    }
    player_cockpit_node = 0;
    preview_lod_trace = preview_trace && preview_stats.scenes == 30;
    if (preview_lod_trace) {
        fprintf(report, "preview_parts header=%08" PRIx32 " root_match=%u effects=%u nodes=%08" PRIx32 ",%08" PRIx32
            ",%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 ",%08" PRIx32 "\n", header,
            parts && parts[0] == address, preview_effect_parts, player_effect_nodes[0], player_effect_nodes[1],
            player_effect_nodes[2], player_effect_nodes[3], player_effect_nodes[4], player_effect_nodes[5],
            player_effect_nodes[6], player_effect_nodes[7]);
        preview_visit_lines = 1;
        preview_matrix_count = 0;
    }
    preview_mesh_trace = preview_trace && (preview_stats.scenes == 30 || preview_stats.scenes == 31);
    pod_reversed_two_sided = word(SCENE_DRAW_MODE) == 1;
    preview_unlit_original = true;
    walk_coarse_pod(address, &view, 0, 0, &visited, true, NULL, matrix_mirrors(placement) != preview_flip);
    pod_reversed_two_sided = preview_unlit_original = false;
    preview_lod_trace = preview_mesh_trace = false;
    partial_collect = false;
    bool drawn = coarse_pod_count != before && !partial_native_overflow;
    if (drawn) {
        relight_where = 0;
        // 11.31: on the helper as the menu models (menu_light_helper); the colours go up when the pod is submitted (flush_coarse_pods).
        const bool queue = menu_light_helper && pod_light_async && core3_helper_running() && (catalog_tick & 63) && !preview_trace
            && !pod_light_probe;
        relight_player_range(before, coarse_pod_count, queue);
        preview_stats.dropped += preview_drop_unlit(before);
        drawn = coarse_pod_count != before;
    }
    if (!drawn) {
        coarse_pod_count = before;
        partial_native_count = 0;
    }
    catalog_tick = race_tick;
    const bool whole = drawn && coarse_pod_missing == missing;
    preview_partial = drawn && !whole;
    preview_pending = drawn;
    if (preview_trace && preview_stats.scenes == 30) {
        preview_draw_lines = 1;
        fprintf(report, "preview_draw_start pods=%u early_flush=%u\n", coarse_pod_count, preview_early_flush);
    }
    if (!drawn) ++preview_stats.fallback;
    else if (whole) ++preview_stats.whole;
    else ++preview_stats.partial;
    preview_stats.meshes += coarse_pod_count - before;
    preview_stats.missing += coarse_pod_missing - missing;
    preview_stats.us += sceKernelGetSystemTimeWide() - began;
    if (preview_stats.scenes % 64 == 1) {
        fprintf(report, "world_preview scenes=%u rejected=%u whole=%u partial=%u fallback=%u original=%u meshes=%u"
            " missing=%u unlit=%u reloads=%u colorless=%u unrelit=%u us_per_scene=%.1f light_jobs=%u light_own=%u light_waits=%u"
            " light_overtaken=%u light_failed=%u light_checks=%u light_mismatches=%u\n", preview_stats.scenes,
            preview_stats.rejected, preview_stats.whole, preview_stats.partial, preview_stats.fallback,
            preview_stats.original, preview_stats.meshes, preview_stats.missing, preview_unlit_meshes,
            preview_stats.reloads, pod_colorless_meshes, preview_stats.dropped,
            (double)preview_stats.us / preview_stats.scenes, pod_light_stats.jobs, pod_light_stats.own_jobs, pod_light_stats.waits,
            pod_light_stats.overtaken, pod_light_stats.failed, pod_light_stats.checks, pod_light_stats.check_mismatches);
    }
    return whole;
}

// 10.50 (point 27): menu models over resident meshes, see menu_models_on.
static bool menu_models_flushing;
static unsigned menu_models_flushes;

static unsigned menu_whole_slot(uint32_t node)
{
    return ((node >> 2) * UINT32_C(2654435761)) >> 20;
}

static void menu_whole_add(uint32_t node)
{
    if (!node) return;
    for (unsigned i = 0, slot = menu_whole_slot(node); i < MENU_WHOLE_SLOTS; ++i, slot = (slot + 1) % MENU_WHOLE_SLOTS) {
        if (menu_whole_tag[slot] != menu_whole_generation) {
            menu_whole_tag[slot] = menu_whole_generation;
            menu_whole[slot] = node;
            return;
        }
        if (menu_whole[slot] == node) return;
    }
}

static bool menu_whole_has(uint32_t node)
{
    for (unsigned i = 0, slot = menu_whole_slot(node); i < MENU_WHOLE_SLOTS; ++i, slot = (slot + 1) % MENU_WHOLE_SLOTS) {
        if (menu_whole_tag[slot] != menu_whole_generation) return false;
        if (menu_whole[slot] == node) return true;
    }
    return false;
}

static void menu_whole_clear(void)
{
    if (!++menu_whole_generation) ++menu_whole_generation;
}

// 10.54: the light of this menu scene as the vertex light reads it (read_pod_light_frame), for the relight cache.
static uint32_t menu_light_signature(void)
{
    if (!read_pod_light_frame()) return 0;
    typeof(pod_light_frame) copy;
    memset(&copy, 0, sizeof(copy));
    memcpy(copy.ambient, pod_light_frame.ambient, sizeof(copy.ambient));
    memcpy(copy.bias_ambient, pod_light_frame.bias_ambient, sizeof(copy.bias_ambient));
    copy.falloff = pod_light_frame.falloff;
    copy.candidates = pod_light_frame.candidates;
    copy.count = pod_light_frame.count;
    for (unsigned k = 0; k < pod_light_frame.candidates && k < POD_LIGHTS; ++k) {
        memcpy(copy.candidate[k], pod_light_frame.candidate[k], sizeof(copy.candidate[k]));
        copy.candidate_type[k] = pod_light_frame.candidate_type[k];
        copy.candidate_range[k] = pod_light_frame.candidate_range[k];
    }
    for (unsigned j = 0; j < pod_light_frame.count && j < POD_LIGHTS; ++j) copy.lights[j] = pod_light_frame.lights[j];
    const uint8_t *bytes = (const uint8_t *)&copy;
    uint32_t hash = UINT32_C(2166136261);
    for (size_t i = 0; i < sizeof(copy); ++i) hash = (hash ^ bytes[i]) * UINT32_C(16777619);
    return hash | 1;
}

// A node of the menu walk that stays with the original, with its reason; the first ones of each screen visit in the protocol.
static void menu_walk_unsupported(uint32_t address, const Node *node, unsigned depth, unsigned reason)
{
    ++menu_reason_walk[reason];
    if (menu_stats.node_lines >= 16 && !menu_trace_frame) return;
    ++menu_stats.node_lines;
    fprintf(report, "menu_models_node screen=%" PRId32 " node=%08" PRIx32 " type=%04" PRIx32 " count=%u settings=%08" PRIx32
        " depth=%u reason=%s\n", menu_models_screen, address, node ? node->type : 0, node ? node->count : 0,
        node ? node->settings : 0, depth, menu_reason_names[reason]);
}

// 10.59: a mesh found native and with the original in one scene, from now on with the original (pod generation); the first ones of
// each screen visit in the protocol.
static void menu_shared_note(uint32_t mesh, const char *where)
{
    if (!menu_set_add(menu_shared, menu_shared_tag, MENU_SHARED_SLOTS, pod_generation + 1, mesh)) return;
    ++menu_stats.shared_noted;
    if (menu_stats.shared_lines >= MENU_SHARED_LINES && !menu_trace_frame) return;
    ++menu_stats.shared_lines;
    Mesh header = {0};
    (void)read_world(mesh + 0x44, &header, sizeof(header));
    fprintf(report, "menu_models_shared screen=%" PRId32 " mesh=%08" PRIx32 " where=%s points=%u faces=%u light=%" PRId32 "\n",
        menu_models_screen, mesh, where, header.point_count, header.face_count, (int32_t)header.lighting);
}

// 10.59 (point 27): rdModel3_DrawMesh skips every draw of a mesh on the skip list (world_renderer_partial_mesh), whichever placement
// it belongs to. A mesh native in one placement and drawn by the original in another (refused there, or below a node the walk
// leaves to the original) lost the second one: on the upgrades the right engine and fins of the displayed pod, the same meshes as
// the left ones below a node with setting 1 (10.50 to 10.56; 10.54 hid it on the second visit because these meshes counted as
// animated). Such a mesh now goes to the original in all placements: in this root its native placements are dropped (the root is
// no longer whole, the original traverses it), in earlier roots of the scene it only leaves the skip list (the original draws its
// queued placements, the native ones stay: at most this one picture twice), and from the next scene on it is refused at once
// (menu_shared_has in menu_stage_mesh). Returns the native placements dropped in this root.
static unsigned menu_drop_shared(unsigned first, bool check_earlier)
{
    if (!menu_original_added) return 0;
    unsigned kept = first, dropped = 0, earlier = 0;
    for (unsigned i = first; i < coarse_pod_count; ++i) {
        const uint32_t mesh = coarse_pod_meshes[i].mesh;
        if (!menu_original_has(mesh)) {
            coarse_pod_meshes[kept++] = coarse_pod_meshes[i];
            continue;
        }
        menu_shared_note(mesh, "root");
        ++dropped;
        ++coarse_pod_missing;
    }
    coarse_pod_count = kept;
    for (unsigned i = 0; check_earlier && i < first; ++i) {
        if (!menu_original_has(coarse_pod_meshes[i].mesh)) continue;
        menu_shared_note(coarse_pod_meshes[i].mesh, "scene");
        ++earlier;
    }
    if (!dropped && !earlier) return 0;
    unsigned listed = 0;
    for (unsigned i = 0; i < partial_native_count; ++i)
        if (!menu_original_has(partial_native[i])) partial_native[listed++] = partial_native[i];
    partial_native_count = listed;
    menu_stats.shared_dropped += dropped;
    menu_stats.shared_unskipped += earlier;
    return dropped;
}

// Per screen visit (and every 256 scenes): scenes on the new path, time per picture (scene start to scene start), the native
// work, meshes per scene native and on the original path, reasons per scene, cache use.
static void menu_models_report(void)
{
    if (!menu_stats.scenes && !menu_stats.rejected) return;
    const double scenes = menu_stats.scenes ? menu_stats.scenes : 1.0;
    char reasons[384];
    size_t used = 0;
    reasons[0] = 0;
    for (unsigned r = 0; r < MENU_REASON_COUNT && used < sizeof(reasons); ++r) {
        if (!menu_stats.reasons[r]) continue;
        const int n = snprintf(reasons + used, sizeof(reasons) - used, "%s%s:%.1f", used ? "," : "", menu_reason_names[r],
            menu_stats.reasons[r] / scenes);
        if (n > 0) used += (size_t)n;
    }
    unsigned occupied = 0, menu_entries = 0, animated = 0;
    for (unsigned i = 0; i < cache_slots; ++i) {
        if (!cache[i].source) continue;
        ++occupied;
        menu_entries += cache[i].menu_entry;
        animated += cache[i].menu_animated;
    }
    // 10.56: stale = entries found by their address but decoded from other guest data, decoded again (sum of the kinds after it);
    // stale_busy = such entries a draw of the same scene already used, stale_limit = slots decoded again too often (both refused).
    const unsigned stale = menu_stats.stale[MENU_STALE_GEOMETRY] + menu_stats.stale[MENU_STALE_TEXTURE]
        + menu_stats.stale[MENU_STALE_CONTENT] + menu_stats.stale[MENU_STALE_TWIN];
    fprintf(report, "menu_models screen=%" PRId32 " scenes=%u rejected=%u reject=%s frame_us=%.0f scene_us=%.0f walk_us=%.0f"
        " light_us=%.0f native=%.1f original=%.1f skipped_draws=%.1f skipped_nodes=%.1f whole_roots=%u walks=%u dropped=%u"
        " reused=%u reused_race=%u relight=%u relight_cached=%u stale=%u stale_geometry=%u stale_texture=%u stale_content=%u"
        " stale_twin=%u stale_busy=%u stale_limit=%u shared_dropped=%u shared_unskipped=%u shared=%u settings_walked=%.1f"
        " flush_errors=%u abandoned=%u cache=%u/%u menu_entries=%u animated=%u generation=%u reasons=%s wide_nodes=%.1f"
        " pending_nodes=%.1f light_sets=%.1f kept_nodes=%.1f joints=%.1f joint_uploads=%.1f order_groups=%.1f order_end=%.1f"
        " order_full=%u shadows=%.1f shadow_after_pod=%u checks=%.1f check_skips=%.1f check_all=%u check_late=%u check_late_most=%u\n",
        menu_models_screen, menu_stats.scenes, menu_stats.rejected, menu_stats.reject_reason ? menu_stats.reject_reason : "-",
        menu_stats.intervals ? (double)menu_stats.frame_us / menu_stats.intervals : 0.0, menu_stats.scene_us / scenes,
        menu_stats.walk_us / scenes, menu_stats.light_us / scenes, menu_stats.native / scenes,
        (menu_stats.original_draws - menu_stats.skipped_draws) / scenes, menu_stats.skipped_draws / scenes,
        menu_stats.skipped_nodes / scenes, menu_stats.whole_roots, menu_stats.walks, menu_stats.dropped, menu_stats.reused,
        menu_stats.reused_race, menu_stats.relight_done, menu_stats.relight_cached, stale, menu_stats.stale[MENU_STALE_GEOMETRY],
        menu_stats.stale[MENU_STALE_TEXTURE], menu_stats.stale[MENU_STALE_CONTENT], menu_stats.stale[MENU_STALE_TWIN],
        menu_stats.stale_busy, menu_stats.stale_limit, menu_stats.shared_dropped, menu_stats.shared_unskipped,
        menu_stats.shared_noted, menu_stats.settings_walked / scenes, menu_stats.flush_errors, menu_stats.abandoned,
        occupied, cache_slots, menu_entries, animated, pod_generation, used ? reasons : "-",
        menu_stats.wide_nodes / scenes, menu_stats.pending_nodes / scenes, menu_stats.light_sets_walked / scenes,
        menu_stats.kept_nodes / scenes, menu_stats.joints / scenes, menu_stats.joint_uploads / scenes,
        menu_stats.order_groups / scenes, menu_stats.order_end / scenes, menu_stats.order_full, menu_stats.shadows / scenes,
        menu_stats.shadow_after_pod, menu_stats.checks / scenes, menu_stats.check_skips / scenes, menu_stats.check_all,
        menu_stats.check_late, menu_stats.check_late_most);
    fprintf(report, "menu_light_async screen=%" PRId32 " queued=%.1f jobs=%u own=%u fallbacks=%u waits=%u overtaken=%u failed=%u checks=%u"
        " check_mismatches=%u\n", menu_models_screen, menu_stats.relight_queued / scenes, pod_light_stats.jobs, pod_light_stats.own_jobs,
        pod_light_stats.fallbacks, pod_light_stats.waits, pod_light_stats.overtaken, pod_light_stats.failed, pod_light_stats.checks,
        pod_light_stats.check_mismatches);
    if (menu_walk_timing)
        fprintf(report, "menu_models_timing screen=%" PRId32 " scenes=%u stage_us=%.0f stage_calls=%.1f retain_us=%.0f signature_us=%.0f"
            " signature_words=%.0f flush_us=%.0f signature=%s\n", menu_models_screen, menu_stats.scenes, menu_stats.stage_us / scenes,
            menu_stats.stage_calls / scenes, menu_stats.retain_us / scenes, menu_stats.sig_us / scenes, menu_stats.sig_words / scenes,
            menu_stats.flush_us / scenes, menu_signature_fnv ? "fnv" : "lanes");
    const uint64_t last_begin = menu_stats.last_begin;
    const unsigned refused_lines = menu_stats.refused_lines, node_lines = menu_stats.node_lines;
    const unsigned stale_lines = menu_stats.stale_lines, shared_lines = menu_stats.shared_lines;
    const unsigned late_lines = menu_stats.check_late_lines;
    memset(&menu_stats, 0, sizeof(menu_stats));
    menu_stats.last_begin = last_begin;
    menu_stats.refused_lines = refused_lines;
    menu_stats.node_lines = node_lines;
    menu_stats.stale_lines = stale_lines;
    menu_stats.shared_lines = shared_lines;
    menu_stats.check_late_lines = late_lines;
}

static void menu_models_reject(const char *reason)
{
    ++menu_stats.rejected;
    menu_stats.reject_reason = reason;
    menu_stats.last_begin = 0;  // frame_us: only between two scenes on the new path
}

// Scene start of a menu screen (race_tick.c, after world_renderer_preview_begin).
// 10.57: screens whose models are drawn as resident meshes on CPU1 (as wanted in world_renderer_menu_models_begin). CPU2 does not
// use them and took 141–183 ms per picture there (10.54), so race_tick keeps these screens on CPU1 without a trial.
bool world_renderer_menu_models_screen(int32_t screen)
{
    return (menu_models_on
        && (screen == 3 || screen == 4 || screen == 5 || screen == 7 || screen == 8 || screen == 16 || screen == 17))
        || (menu_models_racer && screen == 9) || (menu_models_splash && screen == 18);
}

void world_renderer_menu_models_begin(uint32_t viewport, int32_t screen)
{
    if (menu_models_scene) {
        // The last menu scene never reached its end (the region stopped and the rest ran emulated, which drew everything):
        // its native meshes are dropped.
        world_renderer_abandon();
        active = preview_scene = menu_models_scene = menu_trace_frame = false;
        ++menu_stats.abandoned;
    }
    if (screen != menu_models_screen) {
        menu_models_report();
        menu_models_screen = screen;
        memset(&menu_stats, 0, sizeof(menu_stats));
        menu_faces_after = false;
        menu_unopened = 0;
    }
    menu_models_scene = false;
    menu_walk_stack = 0;
    if (menu_draw_due) menu_draw_due = menu_faces_after = false;  // the last picture had no draw after its scene
    const bool wanted = viewport && world_renderer_menu_models_screen(screen);
    if (!wanted) return;
    if (active || preview_scene) {
        menu_models_reject("active");
        return;
    }
    if (native_mesh_count || coarse_pod_count) {
        // The previous scene's native meshes are still waiting for their draw (no D3D scene open at its end).
        menu_models_reject("pending");
        if (!menu_room_original) menu_unopened = MENU_UNOPENED_SCENES;
        return;
    }
    if (menu_unopened) {
        --menu_unopened;
        menu_models_reject("unopened");
        return;
    }
    const uint32_t current = word(CAMERA_REF);
    const uint32_t canvas = current ? word(current + 4) : 0, clip = current ? word(current + 0x48) : 0;
    const uint32_t focal = current ? word(current + 0x3c) : 0;
    if (!current || word(current + 0x50) != PROJECT_SQUARE || !read_world(current + 8, camera.matrix, sizeof(camera.matrix))
        || !canvas || !read_world(canvas + 8, camera.center, sizeof(camera.center))
        || !clip || !read_world(clip, &frustum, sizeof(frustum))) {
        menu_models_reject("camera");
        return;
    }
    memcpy(&camera.focal, &focal, sizeof(focal));
    if (!isfinite(camera.focal) || camera.focal <= 0 || !(frustum.near_y > 0)) {
        menu_models_reject("camera");
        return;
    }
    // A menu change loads its models from out_modelblock.bin: entries of the previous ones are not found again (retain).
    if (atomic_exchange(&preview_models_changed, false)) {
        ++pod_generation;
        ++preview_stats.reloads;
    }
    preview_cache_used = true;  // released with the next race load (world_renderer_track_unload)
    camera.near_plane = frustum.near_y;
    camera.world_clip = true;
    camera.far_plane = 0;
    camera.reciprocal_depth = false;
    coarse_view_exact = word(viewport + 0x158);
    coarse_view_any = word(viewport + 0x15c);
    coarse_pod_missing = coarse_pod_flat = 0;
    pod_leaf_groups = pod_leaf_removed = pod_leaf_triangles = pod_leaf_cached_meshes = 0;
    partial_native_count = 0;
    partial_collect = partial_native_overflow = false;
    render_pod_scope = false;
    render_pod_pose_count = 0;
    opaque_submitted = coarse_scene_drawn = coarse_hud_pass = false;
    pod_light_reset();
    player_order_count = player_order_next = player_order_placed = player_pod_groups_out = glow_groups = 0;
    hybrid_player_stack = player_effect_stack = partial_pod_stack = 0;
    pod_root_seen = coarse_pod_scene = false;
    catalog_scene = plan_requested = coarse_track_replaced = false;
    preview_original = original_player_request = false;
    preview_flip = false;
    preview_pending = false;
    // The displayed pod (vehicle upgrades, pre-race menu after them): its effect parts and lighting mode 1 parts (cables, glow,
    // flames) stay with the original as in the vehicle selection (09.07, 09.14).
    const uint32_t header = word(HANGAR_POD_TABLE);
    const uint32_t *parts = header ? mapped(header, 0x47 * sizeof(*parts)) : NULL;
    menu_pod_root = parts ? parts[0] : 0;
    for (unsigned i = 0; i < sizeof(player_effect_nodes) / sizeof(*player_effect_nodes); ++i)
        player_effect_nodes[i] = menu_pod_root ? parts[player_effect_parts[i]] : 0;
    player_cockpit_node = 0;
    if (!++retain_frame) ++retain_frame;
    menu_joint_count = 0;
    menu_tick = UINT32_C(0x80000000) + ++preview_ticks;
    menu_cache_full = false;
    // Plans of the last race read cache entries on their thread; the menu walk may reuse those entries (retain).
    join_scene_plan();
    join_pod_plan();
    preview_root = 0;
    preview_root_done = true;
    preview_partial = false;
    preview_scene = active = true;
    menu_models_scene = true;
    const uint64_t now = sceKernelGetSystemTimeWide();
    menu_check_begin(now, menu_stats.last_begin);
    if (menu_stats.last_begin) {
        menu_stats.frame_us += now - menu_stats.last_begin;
        ++menu_stats.intervals;
    }
    menu_stats.last_begin = menu_scene_started = now;
    if (!++menu_original_scene) ++menu_original_scene;
    menu_original_added = 0;
    menu_order_begin();
    if (++menu_stats.scenes == 256) menu_models_report();
    menu_trace_frame = menu_trace_on && menu_stats.scenes == MENU_TRACE_SCENE;
    if (menu_trace_frame)
        fprintf(report, "menu_trace_scene screen=%" PRId32 " retain_frame=%u generation=%u\n", menu_models_screen, retain_frame,
            pod_generation);
}

// rdModel_AddNodeToScene in a menu scene. Outside a walked subtree: walk this node (all of its subtree), true when the original
// may skip it. Inside: true for a node the walk staged in full, false for the others (the original traverses them, and
// rdModel3_DrawMesh skips the native meshes of their mixed groups).
static bool menu_models_node(uint32_t address, uint32_t stack)
{
    if (menu_walk_stack && stack < menu_walk_stack) {
        if (!menu_whole_has(address)) return false;
        ++menu_stats.skipped_nodes;
        return true;
    }
    menu_walk_stack = 0;
    if (!address) return false;
    // A pending material assignment (0x50c0cc) goes to the next mesh rdModel_AddMeshGroupToScene queues and is cleared there
    // (0x44cd43, 0x44ce1c). Until 11.38 (now marker menu-room-original) the original kept queueing while it was set, and the text of
    // the picture before always leaves it set: the first group of the scene, the room, never came to the walk. 11.39: an old value has
    // no effect. The EXE has one store (0x432194), one read (0x44cd39) and one clear (0x44ce1c); the read and the clear are in the mesh
    // loop of rdModel_AddMeshGroupToScene, which assigns the material of each mesh itself just before (0x44ccf5 or 0x44cd15).
    // pending_nodes: nodes that came with the word set. With the marker they went to the original; without it they are walked (more
    // of them than the old check refused, because a native room no longer clears the word).
    if (word(0x0050c0cc)) {
        ++menu_stats.pending_nodes;
        if (menu_room_original) return false;
    }
    // 11.41: the root of the menu scene (0xe2a660, 151 children) has more children than a walk takes. The original goes into it, and its
    // children come here as roots of their own. Until 11.38 the word above did that by chance. 11.39 walked the root, refused it for
    // its size, and everything below counted as walked: the original drew the whole scene (Upgrades 12 instead of 22 fps).
    Node spare_node;
    const Node *node = mapped_span(address, sizeof(*node), &spare_node);
    if (node && node->type != TRACK_GROUP && node->count > MAX_CHILDREN) {
        ++menu_stats.wide_nodes;
        return false;
    }
    // 11.39: no faces after the scene in the last picture (menu_faces_after): the original keeps the nodes up to its first mesh group,
    // so that its face list is not empty. The scene's model starts with one node (0x44dd3b), a mesh group adds its own (0x44cbe1).
    if (!menu_room_original && !menu_faces_after) {
        const uint32_t instance = word(SCENE_INSTANCE);
        if (instance && word(instance + SCENE_MODEL_NODES) <= 1) {
            ++menu_stats.kept_nodes;
            return false;
        }
    }
    const uint64_t began = sceKernelGetSystemTimeWide();
    const unsigned depth = word(SCENE_TRANSFORM_DEPTH);
    float placement[12];
    bool placed = depth < 32 && read_world(POD_MODEL_STACK + depth * sizeof(placement), placement, sizeof(placement));
    for (unsigned i = 0; placed && i < 12; ++i) placed = isfinite(placement[i]);
    // Without a placement the original draws this node; its children come here as roots of their own.
    if (!placed) return false;
    VitaMeshProjection view = camera;
    mesh_transform_matrix(view.matrix, camera.matrix, placement);
    // As the preview pod (09.23): the original's estimate of 1/y, so that its remaining parts test against the native ones.
    view.reciprocal_depth = true;
    const unsigned race_tick = catalog_tick;
    catalog_tick = menu_tick;
    const unsigned before = coarse_pod_count, missing = coarse_pod_missing, listed = partial_native_count;
    const unsigned originals = menu_original_added;
    unsigned visited = 0;
    menu_collect_visits = 0;
    memset(menu_reason_walk, 0, sizeof(menu_reason_walk));
    menu_whole_clear();
    partial_collect = true;
    partial_native_overflow = false;
    pod_reversed_two_sided = word(SCENE_DRAW_MODE) == 1;  // 09.12: reversed faces from both sides in the menus
    menu_walk = true;
    menu_walk_in_pod = menu_joint_refused = false;
    walk_coarse_pod(address, &view, 0, 0, &visited, true, NULL, matrix_mirrors(placement));
    menu_walk = menu_walk_in_pod = false;
    pod_reversed_two_sided = false;
    partial_collect = false;
    bool whole = coarse_pod_missing == missing;
    if (partial_native_overflow) {
        // More native meshes than the skip list holds: the original draws this root as it is.
        coarse_pod_count = before;
        partial_native_count = listed;
        menu_whole_clear();
        ++menu_reason_walk[MENU_REASON_LIMIT];
        whole = false;
        menu_collect_visits = 0;
        menu_collect_original(address, 0);  // 10.59: all of it with the original
    }
    // 10.59: meshes native here or earlier in this scene that the original also draws go to the original (menu_drop_shared).
    const unsigned shared = menu_drop_shared(before, menu_original_added != originals);
    if (shared) {
        menu_reason_walk[MENU_REASON_SHARED] += shared;
        menu_whole_clear();
        whole = false;
    }
    if (!partial_native_overflow && coarse_pod_count != before) {
        const uint64_t light_began = sceKernelGetSystemTimeWide();
        relight_where = 0;
        menu_light_hash = menu_light_signature();
        const bool queue = menu_light_helper && pod_light_async && core3_helper_running() && (menu_tick & 63) && !menu_trace_frame;
        relight_player_range(before, coarse_pod_count, queue);
        for (unsigned i = before; i < coarse_pod_count; ++i) {
            const NativeMesh *const native = &coarse_pod_meshes[i];
            if (!native->joint || menu_joint_update(native) || relight_failed_count == RELIGHT_FAILED_LIMIT) continue;
            relight_failed[relight_failed_count++] = (typeof(relight_failed[0])){.mesh = native->mesh, .reason = 9,
                .resident_points = native->resident->points, .buffer_vertices = native->buffer.vertex_count};
        }
        // A mesh whose light cannot be recomputed goes to the original in all its placements (09.34); the nodes above it are no
        // longer whole, so the original traverses the whole root and skips only the native meshes.
        const unsigned dropped = preview_drop_unlit(before);
        menu_stats.light_us += sceKernelGetSystemTimeWide() - light_began;
        if (dropped) {
            menu_reason_walk[MENU_REASON_RELIGHT] += dropped;
            menu_stats.dropped += dropped;
            menu_whole_clear();
            whole = false;
        }
    }
    if (menu_joint_refused) {
        menu_whole_clear();
        whole = false;
    }
    catalog_tick = race_tick;
    for (unsigned r = 0; r < MENU_REASON_COUNT; ++r) menu_stats.reasons[r] += menu_reason_walk[r];
    menu_stats.native += coarse_pod_count - before;
    ++menu_stats.walks;
    menu_stats.walk_us += sceKernelGetSystemTimeWide() - began;
    // Native meshes anywhere in the scene: every original rdModel3_DrawMesh checks the skip list (also behind a node the original
    // had to traverse because of a non-empty x87 stack).
    if (partial_native_count) preview_partial = true;
    if (menu_trace_frame)
        fprintf(report, "menu_trace_root root=%08" PRIx32 " whole=%u native=%u shared_dropped=%u originals=%u skip_list=%u\n", address,
            whole, coarse_pod_count - before, shared, menu_original_added, partial_native_count);
    if (whole) {
        ++menu_stats.whole_roots;
        return true;
    }
    menu_walk_stack = stack;
    return false;
}

// The native meshes behind a shadow wait for their place in the face cache (flush_player_order). wait: false with a D3D scene open
// already, the native meshes then all go out at once as until 11.91 (the next menu scene would not know of waiting groups).
static void menu_order_groups_ready(bool wait)
{
    menu_order_live = menu_order_groups() != 0;
    menu_order_most = 0;
    if (!menu_order_live) return;
    menu_order_done(word(CACHE_XYZ_USED), word(CACHE_FLUSHED));
    menu_stats.order_groups += menu_order_groups();
    menu_stats.order_full += menu_order_full();
    for (unsigned i = 0; i < coarse_pod_count; ++i) {
        NativeMesh *const mesh = &coarse_pod_meshes[i];
        if (!mesh->menu_group) continue;
        menu_order_most = mesh->menu_group;
        if (!menu_order_on || !wait) continue;
        PlayerOrderGroup *group = player_order_count ? &player_order[player_order_count - 1] : NULL;
        if (!group || group->node != mesh->menu_group) {
            group = &player_order[player_order_count++];
            *group = (PlayerOrderGroup){.first = i, .node = mesh->menu_group};
            menu_order_place(mesh->menu_group, &group->position, &group->generation);
        }
        ++group->count;
        mesh->deferred = true;
    }
    player_order_placed = player_order_count;
}

// After the groups of this draw: the shadows in it, and those on a pod that should cover them (shadow_after_pod).
static void menu_order_check(int32_t cache_index)
{
    if (cache_index < 0 || !opaque_submitted) return;
    const unsigned most = !player_order_count ? menu_order_most : player_order_next ? player_order[player_order_next - 1].node : 0;
    unsigned late;
    menu_stats.shadows += menu_order_drawn((uint32_t)cache_index, word(CACHE_FLUSHED), most, &late);
    menu_stats.shadow_after_pod += late;
}

static Win32Device3 *open_scene(void)
{
    for (unsigned i = 0; draw && i < WIN32_D3D_DEVICE_COUNT; ++i)
        if (draw->d3d_devices[i].references && draw->d3d_devices[i].scene_open) return &draw->d3d_devices[i];
    return NULL;
}

// Scene end of a menu scene: the native meshes go out now, ahead of the lists the viewport draws after the scene and of the 2D
// menu, as the original draws its opaque scene first.
static void menu_models_end(void)
{
    Win32Device3 *const device = open_scene();
    menu_order_groups_ready(!device);
    menu_models_scene = false;
    menu_walk_stack = 0;
    // 10.54: the skip list belongs to this scene, its rdModel3_DrawMesh calls are over. 10.50 left preview_partial set until the next
    // menu scene; the race came first, and worker_direct_allowed (race_tick.c) kept CPU2 off its direct path for the whole race
    // (Boonta at the start line 34.9 instead of 28.0 ms, Sunken City 41-44 instead of 31-34 ms), also in the menu pictures of CPU2.
    preview_partial = false;
    partial_native_count = 0;
    menu_trace_frame = false;
    menu_stats.scene_us += sceKernelGetSystemTimeWide() - menu_scene_started;
    menu_end_faces = word(CACHE_FACES);
    menu_end_flushed = word(CACHE_FLUSHED);
    menu_draw_due = !menu_room_original;
    if (!coarse_pod_count || opaque_submitted || !device) return;
    menu_models_flushing = true;
    const uint64_t flush_began = menu_walk_timing ? sceKernelGetSystemTimeWide() : 0;
    if (!world_renderer_flush(device)) ++menu_stats.flush_errors;
    if (menu_walk_timing) menu_stats.flush_us += sceKernelGetSystemTimeWide() - flush_began;
    menu_models_flushing = false;
    ++menu_models_flushes;
}

static void note_partial_near(const float placement[12])
{
    float placed[12];
    mesh_transform_matrix(placed, camera.matrix, placement);
    const float *at = placed + 9;
    if (!(at[1] > 1.0f) || !(at[1] < partial_near[1]) || !(camera.focal > 0.0f)) return;
    const float x = camera.center[0] + at[0] * camera.focal / at[1];
    const float y = camera.center[1] - at[2] * camera.focal / at[1];
    if (x < 80.0f || x > 560.0f || y < 60.0f || y > 420.0f) return;
    memcpy(partial_near, at, sizeof(partial_near));
}

static bool coarse_pod_root(uint32_t address, uint32_t stack);

bool world_renderer_coarse_pod_root(uint32_t address, uint32_t stack)
{
    if (pod_root_stack && address != POD_ROOT && stack >= pod_root_stack) pod_root_left = true;
    if (active && (!computed_stack || stack >= computed_stack)) computed_stack = word(address) == COMPUTED ? stack : 0;
    WORKER_SCOPE(WORKER_IN_POD);
    const bool skip = coarse_pod_root(address, stack);
    // 11.20 (diagnosis, Punkt 61): inside which pod the original goes on drawing (see worker_samples.h).
    WORKER_CONTEXT(!active || menu_models_scene || preview_scene ? WORKER_CONTEXT_NONE
        : partial_pod_stack ? WORKER_CONTEXT_OPPONENT
        : hybrid_player_stack || player_parts_stack || player_effect_stack ? WORKER_CONTEXT_OWN : WORKER_CONTEXT_NONE);
    return skip;
}

static bool coarse_pod_root(uint32_t address, uint32_t stack)
{
    if (menu_models_scene) return menu_models_node(address, stack);
    if (preview_trace_root && address == preview_trace_root) {
        // Placement of the probed preview pod as rdModel3_DrawHNode receives it.
        preview_trace_root = 0;
        const unsigned depth = word(SCENE_TRANSFORM_DEPTH);
        float m[12] = {0};
        const bool ready = depth < 32 && read_world(POD_MODEL_STACK + depth * sizeof(m), m, sizeof(m));
        fprintf(report, "preview_placement depth=%u ready=%u active=%u mirrored=%u m=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,"
            "%.4f,%.4f,%.4f,%.3f,%.3f,%.3f\n", depth, ready, active, ready && matrix_mirrors(m), (double)m[0],
            (double)m[1], (double)m[2], (double)m[3], (double)m[4], (double)m[5], (double)m[6], (double)m[7],
            (double)m[8], (double)m[9], (double)m[10], (double)m[11]);
    }
    if (preview_scene) return preview_pod_root(address);
    if (pod_trace_stack) {
        // Inside an own-pod subtree that the original draws for the matrix comparison.
        if (stack < pod_trace_stack) {
            trace_original_pod(address);
            return false;
        }
        pod_trace_stack = 0;
    }
    if (player_shadow_node(address)) {
        ++player_shadow_skips;
        return true;
    }
    if (ordered_pod_blocks && ordered_scene_replay != 2 && ordered_scene_replay != 5 && active && address == POD_ROOT)
        publish_pod_plan(address);
    if (original_pods || scene_original_pods || (!coarse_pods && !empty_pods) || !active || !address
        || (!coarse_pod_scene && (!coarse_track || !catalog_scene))) return false;
    if (address == POD_ROOT) {
        if (pod_root_seen) return empty_pods;
        pod_root_seen = true;
        pod_root_stack = stack;
        if (empty_pods) return true;
        read_coarse_racers();
        note_plumes();
        if (pod_branch_frame) trace_branch_frame();
        return false;
    }
    if (!pod_root_seen || empty_pods) return false;
    if (!coarse_pod_scene && (hybrid_player || coarse_actor_cull)
        && (!coarse_track_replaced || !native_mesh_count)) return false;
    const bool player_root = address == player_coarse_nodes[0] || address == player_coarse_nodes[1]
        || address == player_coarse_nodes[2];
    if (hybrid_player && hybrid_player_stack && stack >= hybrid_player_stack) hybrid_player_stack = 0;
    if (hybrid_player && player_root && !hybrid_player_stack) {
        // Keep the real root and its state changes. Its recursive calls can transfer complete children.
        coarse_player_root = address;
        hybrid_player_stack = stack;
        trace_branch_hook(address, stack, "root", 0);
        return false;
    }
    const bool player = (hybrid_player && hybrid_player_stack) || player_root;
    if (partial_pod_stack && stack >= partial_pod_stack) partial_pod_stack = 0;
    // Photo pairs: the original frame keeps every opponent pod on the original path.
    if (!player && original_player_frame) return false;
    // A node inside an opponent pod drawn in parts: the original draws it, rdModel3_DrawMesh skips the native meshes.
    if (!player && partial_pod_stack) {
        ++partial_pod_attempts;
        return false;
    }
    if (player_effect_stack && stack >= player_effect_stack) player_effect_stack = 0;
    if (player && hybrid_player) {
        const unsigned effect = player_effect_part(address);
        if (effect) {
            // Keep the entire animated branch on the original material, clipping and alpha path.
            if (!player_effect_stack) player_effect_stack = stack;
            ++player_effect_entries;
            player_effect_mask |= effect;
            const unsigned exhaust_flame_parts = (1u << 4) | (1u << 5);
            if (pod_effects_replay == WORLD_POD_EFFECTS_HIDE_EXHAUST && (effect & exhaust_flame_parts)) {
                ++skipped_exhaust_branches;
                trace_branch_hook(address, stack, "exhaust_skip", (int)effect);
                return true;
            }
        }
        if (player_effect_stack || pod_effects_replay == WORLD_POD_EFFECTS_ORIGINAL_PLAYER || original_player_frame) {
            trace_branch_hook(address, stack, effect ? "effect" : player_effect_stack ? "in_effect" : "original",
                (int)effect);
            return false;
        }
    }
    if (player_parts_stack && stack >= player_parts_stack) player_parts_stack = 0;
    // A node inside an own-pod branch drawn in parts: the original draws it, rdModel3_DrawMesh skips the native meshes.
    if (player && player_parts_stack) {
        WORKER_WHERE(WORKER_IN_POD_NESTED);
        ++player_parts_nested;
        if (parts_native_has(address)) {
            // All of this node's meshes are native already (noted by the walk of the branch): the original skips it.
            ++player_parts_native_nodes;
            trace_branch_hook(address, stack, "parts_native", 0);
            return true;
        }
        trace_branch_hook(address, stack, "in_parts", 0);
        return false;
    }
    if (player_root && !hybrid_player && (!coarse_player || coarse_player_root)) return false;
    CoarsePodActor *actor = NULL;
    for (unsigned i = 0; !player && i < coarse_actor_count; ++i) {
        CoarsePodActor *candidate = &coarse_actors[i];
        for (unsigned root = 0; root < 3; ++root) {
            if (candidate->nodes[root] != address) continue;
            if (actor && actor != candidate) return false;
            actor = candidate;
        }
    }
    if (!player && (!actor || actor->adopted)) return false;
    WORKER_WHERE(WORKER_IN_POD_FIND);
    const unsigned stack_depth = word(SCENE_TRANSFORM_DEPTH);
    float placement[12];
    if (stack_depth >= 32 || !read_world(POD_MODEL_STACK + stack_depth * sizeof(placement), placement, sizeof(placement))) {
        if (player) trace_branch_hook(address, stack, "no_placement", (int)stack_depth);
        return false;
    }
    for (unsigned i = 0; i < 12; ++i) {
        if (!isfinite(placement[i])) {
            if (player) trace_branch_hook(address, stack, "no_placement", -1);
            return false;
        }
    }
    if (player && hybrid_player && pod_matrix_trace && !(catalog_tick & 63)
        && pod_trace_tick != catalog_tick && pod_trace_frames == 12) {
        // The race report keeps only its last megabyte; the trace has its own file.
        fclose(pod_trace_file);
        pod_trace_file = NULL;
        pod_matrix_trace = false;
        fprintf(report, "world_pod_matrix_trace_done frames=%u lines=%u\n", pod_trace_frames, pod_trace_lines);
    }
    if (player && hybrid_player && pod_matrix_trace && !(catalog_tick & 63) && !pod_trace_file) {
        pod_trace_file = fopen("uma0:/Transfer/SW_RACER/pod-matrix.txt", "w");
        if (!pod_trace_file) pod_trace_file = fopen("ux0:/data/SW_RACER/pod-matrix.txt", "w");
        fprintf(report, "world_pod_matrix_trace_file=%s\n", pod_trace_file ? "open" : "failed");
        if (!pod_trace_file) pod_matrix_trace = false;
    }
    if (player && hybrid_player && pod_matrix_trace && !(catalog_tick & 63)) {
        if (pod_trace_tick != catalog_tick) ++pod_trace_frames;
        trace_pod_cameras();
        fprintf(pod_trace_file, "pod_matrix_root tick=%u node=%08" PRIx32 " stack=%u\n", catalog_tick, address,
            word(SCENE_TRANSFORM_DEPTH));
        trace_fast_pod(address, placement, 0);
        pod_trace_stack = stack;
        return false;
    }
    VitaMeshProjection view = camera;
    if (player && pod_effects_replay == WORLD_POD_EFFECTS_PLAYER_DEPTH) view.reciprocal_depth = true;
    const unsigned poses_before = render_pod_pose_count;
    const unsigned pose = render_pod_scope ? append_pod_pose(0, placement) : 0;
    if (render_pod_scope && !pose) return false;
    if (!pose) mesh_transform_matrix(view.matrix, camera.matrix, placement);
    const unsigned before = coarse_pod_count;
    const unsigned missing = coarse_pod_missing, flat = coarse_pod_flat;
    const unsigned leaf_groups = pod_leaf_groups, leaf_removed = pod_leaf_removed, leaf_triangles = pod_leaf_triangles;
    const unsigned leaf_cached_meshes = pod_leaf_cached_meshes;
    unsigned visited = 0;
    coarse_actor_attempted += !player;
    const uint64_t walk_started = old_reasons ? sceKernelGetSystemTimeWide() : 0;
    if (!player && early_pod_cull) {
        unsigned outside_meshes = 0;
        ++early_pod_attempts;
        walk_coarse_pod(address, &view, 0, 0, &visited, false, &outside_meshes, false);
        const bool outside = outside_meshes && coarse_pod_missing == missing;
        coarse_pod_missing = missing;
        visited = 0;
        if (outside) {
            ++early_pod_rejects;
            early_pod_meshes += outside_meshes;
            return true;
        }
    }
    if (player && hybrid_player && player_parts && partial_pods && !pose && !parts_from_root
        && parts_descent_known(address)) {
        // As the fallback below, without walking the branch first: its children are asked each on their own.
        ++parts_descents_cached;
        ++hybrid_fallbacks;
        trace_branch_hook(address, stack, "descend_cached", 0);
        return false;
    }
    if (player) trace_branch_hook(address, stack, "walk", 0);
    pod_branch_walking = player && pod_branch_frame;
    partial_walk_traced = !player && partial_trace_open();
    if (partial_walk_traced) trace_partial_node(address, stack, "root_walk", (int)stack_depth);
    const unsigned native_before = partial_native_count;
    const bool player_collect = player && hybrid_player && player_parts && partial_pods && !pose;
    partial_collect = player ? player_collect : partial_pods;
    partial_native_overflow = false;
    if (player_collect) parts_native_begin();
    parts_walk_first = before;
    parts_leading_refusal = false;
    parts_native_collect = player_collect;
#if RACE_WORKER_SAMPLES
    pod_scope_own = player ? WORKER_POD_OWN : 0;
#endif
    const uint64_t walk_clock = pod_walk_timing ? sceKernelGetSystemTimeWide() : 0;
    walk_coarse_pod(address, &view, pose, 0, &visited, player && hybrid_player && !legacy_player_effects, NULL,
        matrix_mirrors(placement));
    if (walk_clock) pod_walk_us[player] += sceKernelGetSystemTimeWide() - walk_clock;
    WORKER_WHERE(player ? WORKER_IN_OWN_FINISH : WORKER_IN_OPP_FINISH);
    parts_native_collect = false;
    if (coarse_pod_count != before) note_native_order();
    if (old_reasons) {
        counter_pod_walk_us += sceKernelGetSystemTimeWide() - walk_started;
        ++counter_pod_walks;
    }
    pod_branch_walking = partial_walk_traced = partial_collect = false;
    if (coarse_pod_count == before) render_pod_pose_count = poses_before;
    if (!player && coarse_pod_missing != missing && partial_pods && coarse_pod_count != before
        && !partial_native_overflow) {
        // Opponent pod in parts: the converted meshes stay native, the original draws the rest of the pod.
        actor->adopted = true;
        relight_opponents(before);
        partial_pod_stack = stack;
        ++partial_pod_roots;
        partial_pod_meshes += coarse_pod_count - before;
        trace_partial_node(address, stack, "root_partial", (int)(coarse_pod_missing - missing));
        if (partial_near_watch) note_partial_near(placement);
        return false;
    }
    // Own pod in parts (marker pod-player-parts): as above, but with the own pod's light and order below.
    const bool player_wants_parts = player_collect && coarse_pod_missing != missing && coarse_pod_count != before
        && !partial_native_overflow;
    const bool player_in_parts = player_wants_parts && (parts_from_root || !parts_leading_refusal);
    if (player_wants_parts && !player_in_parts) {
        ++parts_descents;
        parts_descent_note(address);
    }
    // Only pods drawn in parts keep their meshes in the set; a whole native pod never reaches rdModel3_DrawMesh.
    if (!player_in_parts) partial_native_count = native_before;
    if (coarse_pod_missing != missing && !player_in_parts && (!player || hybrid_player || pose)) {
        render_pod_pose_count = poses_before;
        coarse_pod_count = before;
        coarse_pod_flat = flat;
        pod_leaf_groups = leaf_groups;
        pod_leaf_removed = leaf_removed;
        pod_leaf_triangles = leaf_triangles;
        pod_leaf_cached_meshes = leaf_cached_meshes;
        if (player) ++hybrid_fallbacks;
        else {
            ++pod_fallbacks;
            trace_partial_node(address, stack, "root_fallback", (int)(coarse_pod_missing - missing));
        }
        if (player) trace_branch_hook(address, stack, "fallback", (int)(coarse_pod_missing - missing));
        return false;
    }
    if (player) {
        note_pod_light(address);
        if (!hybrid_player) coarse_player_root = address;
        for (unsigned i = before; i < coarse_pod_count; ++i) coarse_pod_meshes[i].player = true;
        bool light_deferred = false;
        if (hybrid_player && player_cache_order && !render_pod_scope && coarse_pod_count != before) {
            // The next scene node; its cache position is taken when the game draws it.
            const uint32_t instance = word(SCENE_INSTANCE);
            const uint32_t node = instance ? word(instance + SCENE_MODEL_NODES) : 0;
            const uint32_t generation = word(CACHE_FLUSHED);
            PlayerOrderGroup *last = player_order_count ? &player_order[player_order_count - 1] : NULL;
            bool grouped = instance != 0;
            if (grouped && last && !last->glow && last->first + last->count == before
                && (last->node == node || player_order_count == PLAYER_ORDER_GROUPS)) {
                last->count += coarse_pod_count - before;
            } else if (grouped && player_order_count < PLAYER_ORDER_GROUPS) {
                player_order[player_order_count++] = (PlayerOrderGroup){before, coarse_pod_count - before, node,
                    UINT32_MAX, generation, false};
            } else {
                grouped = false;
            }
            for (unsigned i = before; grouped && i < coarse_pod_count; ++i) coarse_pod_meshes[i].deferred = true;
            light_deferred = grouped;
            if (pod_branch_frame) fprintf(pod_branch_file, "pod_order tick=%u group=%u first=%u count=%u node=%u"
                " generation=%u grouped=%u\n", catalog_tick, player_order_count - 1, before, coarse_pod_count - before,
                node, generation, grouped);
        }
        // The game sets the camera lights for the own pod while it draws the pod's scene nodes and resets them
        // afterwards (grey ambient 0.251 before and after on Boonta, 08.76). Grouped meshes get their light when
        // their group takes its cache position (place_player_group), the others here.
        if (hybrid_player && !pod_light_once && !render_pod_scope && !light_deferred) {
            WORKER_SCOPE(WORKER_IN_OWN_LIGHT);
            relight_where = 0;
            relight_player_range(before, coarse_pod_count, false);
        }
        coarse_player_count += coarse_pod_count - before;
        coarse_player_missing += coarse_pod_missing - missing;
        coarse_player_flat += coarse_pod_flat - flat;
        if (player_in_parts) {
            // The original goes on into this branch: it draws only the refused meshes (windscreen, decals, effect
            // branches); its nested nodes return false above.
            player_parts_stack = stack;
            ++player_parts_roots;
            player_parts_meshes += coarse_pod_count - before;
            trace_branch_hook(address, stack, "parts", (int)(coarse_pod_missing - missing));
            return false;
        }
        trace_branch_hook(address, stack, coarse_pod_count != before ? "fast" : "empty_to_original",
            (int)(coarse_pod_count - before));
    } else if (coarse_pod_count != before) {
        actor->adopted = true;
        relight_opponents(before);
        ++coarse_actor_adopted;
        if (coarse_actor_cull) {
            bool outside = true;
            for (unsigned i = before; outside && i < coarse_pod_count; ++i)
                outside = coarse_pod_mesh_outside(&coarse_pod_meshes[i]);
            if (outside) {
                ++coarse_culled_actors;
                coarse_culled_draws += coarse_pod_count - before;
                coarse_pod_count = before;
            }
        }
        return true;
    }
    return coarse_pod_count != before;
}

bool world_renderer_replaces(uint32_t group, unsigned visibility, bool bounds_enabled)
{
    WORKER_SCOPE(WORKER_IN_REPLACES);
#if VITA_GOG_WORLD_CULL
    if (!active || preview_scene || !visibility || coarse_track_replaced || !ordered_opaque_pass())
        return old_group(group, WORLD_OLD_LIVE_STATE);
    if (visibility == 2 && stage_pod_group(group)) {
        note_native_order();
        return true;
    }
    if (world_renderer_track_root_packets_enabled() && !track_root_keep_fallbacks) return false;
    if (ordered_scene_replay == 4) return false;
    if (catalog_cpu2) {
        if (!catalog_scene) return old_group(group, WORLD_OLD_NO_CATALOG);
        if (!bounds_enabled || visibility > 2) return old_group(group, WORLD_OLD_LIVE_STATE);
        if (general_course_track && !plan_requested) world_renderer_track_clip_ready(group);
        if (!plan_nowait && plan_pending && scene_plan.cpu2_track
            && !atomic_load_explicit(&plan_results_ready, memory_order_acquire)
            && cpu2_group_index(group) < scene_catalog->group_count) {
            join_scene_plan();
            ++cpu2_plan_joins;
        }
        if (!cpu2_ready()) return old_group(group, WORLD_OLD_PLAN_STATE);
        const uint64_t started = diagnostic_clock();
        const unsigned index = cpu2_group_index(group);
        const bool allow_partial = keep_scene_nodes && mixed_ordered_track;
        if (word(SCENE_TRANSFORM_DEPTH)) return old_group(group, WORLD_OLD_TRANSFORMED);
        if (!cpu2_valid_group(index, mapped(group, sizeof(Node)), allow_partial))
            return old_group(group, old_reasons ? cpu2_group_old_reason(index, mapped(group, sizeof(Node)), allow_partial)
                : WORLD_OLD_CATALOG_OTHER);
        const WorldGroup *span = &scene_catalog->groups[index].span;
        if (span->count > MAX_NATIVE_MESHES - native_mesh_count) return old_group(group, WORLD_OLD_CAPACITY);
        if (general_course_track || visibility == 1 || catalog_cpu2_clip) {
            WorldCullFrustum cull;
            if (!world_cull_snapshot(guest, &cull)) return old_group(group, WORLD_OLD_LIVE_STATE);
            if (general_course_track) {
                if (visibility != scene_plan.original_visibility[index]
                    || memcmp(&cull, &scene_plan.original_frustum, sizeof(cull))) {
                    ++cpu2_frustum_mismatch;
                    return old_group(group, WORLD_OLD_PLAN_STATE);
                }
            } else if (!cpu2_meshes_selected(span, &cull, visibility == 1)) {
                return old_group(group, old_reasons ? cpu2_selection_old_reason(span, &cull, visibility == 1)
                    : WORLD_OLD_CATALOG_OTHER);
            }
        }
        if (ordered_scene_list && keep_scene_nodes) {
            register_track_draws(span);
            note_catalog_group(group, index);
            cpu2_select_us += diagnostic_clock() - started;
            // Keep the guest scene records intact until their real drawing routine.
            return false;
        }
        const unsigned start = native_mesh_count;
        unsigned selected = 0;
        for (unsigned i = span->first; i < span->first + span->count; ++i) {
            if (general_course_track && !scene_plan.selected_meshes[i]) continue;
            if (!bind_catalog_texture(&scene_catalog->meshes[i], &native_mesh[start + selected]))
                return old_group(group, WORLD_OLD_TEXTURE_ALPHA);
            ++selected;
        }
        if (!selected) return old_group(group, WORLD_OLD_NOT_SELECTED);
        if (ordered_scene_list && !queue_ordered_scene(&native_mesh[start], selected, true))
            return old_group(group, WORLD_OLD_CAPACITY);
        if (!ordered_scene_list) native_mesh_count += selected;
        ++cpu2_groups;
        cpu2_filtered_meshes += span->count - selected;
        cpu2_count_faces(start, selected);
        scene_scheduled_meshes += selected;
        frame.bypassed_meshes += selected;
        ++frame.bypassed_groups;
        note_catalog_group(group, index);
        note_native_order();
        cpu2_select_us += diagnostic_clock() - started;
        return true;
    }
    if (original_coarse_track()) return false;
    if (catalog_scene) {
        const unsigned index = find_catalog_group(group);
        if (!bounds_enabled || visibility != 2 || index == scene_catalog->group_count) return false;
        const CatalogGroup *candidate = &scene_catalog->groups[index];
        if (!candidate->complete || candidate->span.count > MAX_NATIVE_MESHES - native_mesh_count) return false;
        // Preserve the early exit even if the Worker has not delivered its packet yet.
        // The completed frame packet is joined only when ordered draws need it.
        WorldSceneCoverage coverage;
        if (plan_pending && atomic_load_explicit(&plan_results_ready, memory_order_acquire)
            && sceKernelPollSema(plan_complete, 1) >= 0) plan_pending = false;
        if (plan_pending) coverage = world_scene_coverage(&scene_plan.camera, &candidate->bounds);
        else coverage = scene_plan.coverage[index];
        if (coverage != WORLD_SCENE_CONTAINED) return false;

        // Recheck the original mesh addresses before dropping the guest group. These checks do not
        // transform vertices, build lighting, or access any guest memory on the preparation worker.
        const unsigned start = native_mesh_count;
        for (unsigned j = 0; j < candidate->span.count; ++j) {
            if (!copy_catalog_mesh(&scene_catalog->meshes[candidate->span.first + j], &native_mesh[start + j])) {
                ++scene_missing;
                return false;
            }
        }
        if (catalog_group_hidden(candidate)) return true;
        // Only accepted opaque geometry from this scene can hide a later group.
        for (unsigned j = 0; j < candidate->span.count; ++j)
            record_scene_wall(&scene_catalog->meshes[candidate->span.first + j]);
        const unsigned view = (unsigned)(scene_catalog - catalogs);
        if (!catalog_early_logged[view][index]) {
            catalog_early_logged[view][index] = true;
            fprintf(report, "world_catalog_early load=%u tick=%u view=%u group=%08" PRIx32 " meshes=%u\n",
                loaded_race, catalog_tick, view, group, candidate->span.count);
        }
        native_mesh_count += candidate->span.count;
        scene_scheduled_meshes += candidate->span.count;
        frame.bypassed_meshes += candidate->span.count;
        ++frame.bypassed_groups;
        ++frame.submitted_groups;
        ++scene_adopted;
        note_catalog_group(group, index);
        note_native_order();
        return true;
    }
    if (!whole_groups || visibility > 2) {
        ++frame.old_groups;
        return false;
    }
    for (unsigned i = 0; i < replaced_count; ++i) {
        const WorldGroup *replacement = &replaced[i];
        if (replacement->address != group || replacement->count > MAX_CHILDREN) continue;
        bool visible[MAX_CHILDREN];
        for (unsigned j = 0; j < replacement->count; ++j) {
            visible[j] = true;
            if (visibility == 1 && !world_cull_mesh_visibility(guest, native_mesh[replacement->first + j].mesh, &visible[j])) {
                ++frame.old_groups;
                return false;
            }
        }
        unsigned drawn = 0;
        for (unsigned j = 0; j < replacement->count; ++j) {
            const unsigned k = replacement->first + j;
            const uint32_t raw = native_mesh[k].mesh;
            const uint32_t converted = word(raw + 0x30);
            if (!visible[j] || (bounds_enabled && world_cull_mesh_reject(guest, raw, converted))) continue;
            native_mesh[k].view.far_plane = world_cull_mesh_crossing(converted) ? camera.far_plane : 0.0f;
            native_mesh[k].bypassed = true;
            ++drawn;
        }
        frame.submitted_groups += drawn != 0;
        ++frame.bypassed_groups;
        note_native_order();
        return true;
    }
    ++frame.old_groups;
#else
    (void)group;
    (void)visibility;
    (void)bounds_enabled;
#endif
    return false;
}

#if VITA_GOG_WORLD_CULL
static bool replace_partial_track_mesh(uint32_t address, uint32_t mesh, unsigned slot, bool clip_far)
{
    if (!partial_track || !catalog_scene) return false;
    if (clip_far) return old_raw_mesh(mesh, WORLD_OLD_FAR_PLANE);
    if (native_mesh_count == MAX_NATIVE_MESHES) return old_raw_mesh(mesh, WORLD_OLD_CAPACITY);
    const unsigned index = cpu2_group_index(address);
    if (index == scene_catalog->group_count) return false;
    if (!cpu2_ready()) return old_raw_mesh(mesh, WORLD_OLD_PLAN_STATE);
    if (!scene_plan.partial_groups[index]) return false;
    const CatalogGroup *group = &scene_catalog->groups[index];
    if (!partial_validated[index]) {
        const unsigned id = track_tree_lookup[track_lookup(address)];
        const Node *live = mapped(address, sizeof(*live));
        const Node *original = &track_tree[id - 1].header;
        const WorldSceneBox *bounds = mapped(address + sizeof(*live), sizeof(*bounds));
        WorldCullFrustum frustum;
        if (!live || !bounds || live->type != TRACK_GROUP || live->count != original->count
            || live->children != original->children || (live->settings & 0x0d)
            || memcmp(bounds, &group->bounds, sizeof(*bounds)) || word(SCENE_TRANSFORM_DEPTH)
            || !word(SCENE_BOUNDS_ENABLED) || !world_cull_snapshot(guest, &frustum)
            || memcmp(&frustum, &scene_plan.original_frustum, sizeof(frustum))) return old_raw_mesh(mesh, WORLD_OLD_LIVE_STATE);
        partial_validated[index] = true;
    }
    if (word(SCENE_TRANSFORM_DEPTH)) return old_raw_mesh(mesh, WORLD_OLD_TRANSFORMED);
    for (unsigned i = group->span.first; i < group->span.first + group->span.count; ++i) {
        const NativeMesh *source = &scene_catalog->meshes[i];
        if (source->source_slot != slot || source->mesh != mesh || !scene_plan.selected_meshes[i]
            || partial_adopted[i]) continue;
        const WorldSceneBox *bounds = mapped(mesh + 8, sizeof(*bounds));
        if (!bounds || memcmp(bounds, &source->original_bounds, sizeof(*bounds))
            || !copy_catalog_mesh(source, &native_mesh[native_mesh_count])) return old_raw_mesh(mesh, WORLD_OLD_LIVE_STATE);
        partial_adopted[i] = true;
        if (!(scene_group_bits[index / 32] & (UINT32_C(1) << (index % 32)))) {
            ++cpu2_groups;
            ++partial_groups;
            note_catalog_group(address, index);
        }
        ++native_mesh_count;
        ++partial_meshes;
        partial_faces += source->elements / 3;
        cpu2_faces += source->elements / 3;
        ++scene_scheduled_meshes;
        ++frame.bypassed_meshes;
        note_native_order();
        return true;
    }
    return false;
}
#endif

// 12.08 (Punkt 92): parts of the course the catalog does not hold, because their place changes: the sky (nodes 0xd066, they follow the camera)
// and what moves (ships, animated nodes). The geometry stays the same, so the resident copy is drawn with the matrix the game has on its
// stack at this mesh. Measured in 12.05: the old way costs about 9 us per face, the sky of Dethro's Revenge has 252 of them in every picture.
//
// The sky tests the depth but does not write it (face flag 0x20), it has to come first: flush_sky, ahead of the first draw of the game in this
// scene. Only below a node 0xd066 (12.15): layers on the ground have that flag too, on The Gauntlet they went under the ground as sky. Its parts lie on top of each other, so either all of them are native or none: a picture that finds one that cannot be native
// ends it for this race. The first picture with a sky only prepares it.
// Moving parts write depth and go out with the pods. A mesh placed twice in one picture shows its other side, as in the game (pod_cull).
// A mesh placed twice counts as such for the picture after it too: the game knows of both before it draws the first.
// The data are compared with those of the decode, in its first 30 pictures always, then for one part in eight; a part that changes goes back to
// the game.
// 12.09: also what glows (translucent, no depth writes) and moves, in the track and behind the pods in the scene: the smoke on Inferno
// has up to 512 faces. It is drawn in the place the game gives it, as the groups of the own pod (player_order). Its texture may move
// (material + 4, written by the game's animations): the shift is read in every picture. Marker single-glow-off: such parts as until 12.08.
// 12.13: also parts of the course that keep their place but are not in the catalog, because their material changes: lava and water with a moving
// texture or one picture after another. Inferno has up to 800 such faces in view. Everything that blends goes out in its place (order_glow).
// Marker single-fixed-off: these as until 12.12.
// Marker single-parts-off: all of it as until 12.07.
enum { SINGLE_PARTS = 1024, SINGLE_LIMIT = 640, SKY_MESHES = 64, SINGLE_CHECK = 8, SINGLE_YOUNG = 30, SINGLE_TRIES = 60,
    SINGLE_NEW = 16 };
typedef struct {
    uint32_t mesh, check, scene;  // converted mesh, check value of its data, last scene with it
    ResidentMesh *resident;       // NULL: not decoded, or left to the game (done)
    uint8_t tries, checks, count, before;  // placements in that scene and in the one ahead of it
    bool done, sky, glow;
    bool colored;                   // the game gives its points a colour of the material (0x432b80), tint: the one drawn last
    uint32_t tint;
} SinglePart;
static SinglePart single_parts[SINGLE_PARTS];
static unsigned single_part_count, single_lines, single_scene, single_new;  // the last: decoded in this picture
static NativeMesh sky_meshes[SKY_MESHES];
static unsigned sky_count, sky_seen, sky_left, sky_wait;  // in this picture: to draw, met, left to the game, not decoded yet
static bool sky_ready, sky_blocked, sky_native;
static struct { unsigned pictures, sky, moving, glow, tinted, left, changed, dust; } single_stats;

static void reset_single_parts(void)
{
    memset(single_parts, 0, sizeof(single_parts));
    single_part_count = single_lines = 0;
    sky_count = sky_seen = sky_left = sky_wait = 0;
    sky_ready = sky_blocked = sky_native = false;
}

static void begin_single_parts(void)
{
    ++single_scene;
    single_new = 0;
    if (sky_left) sky_blocked = true;
    if (sky_blocked || sky_wait) sky_ready = false;
    else if (sky_seen) sky_ready = true;
    sky_count = sky_seen = sky_left = sky_wait = 0;
    // Photo pairs: the second picture draws the pods on the old way, these parts as well.
    sky_native = sky_ready && !original_player_frame;
    if (!single_part_count || ++single_stats.pictures % 512) return;
    fprintf(report, "single_parts load=%u pictures=%u parts=%u sky=%u moving=%u glow=%u tinted=%u left=%u changed=%u dust=%u sky_ready=%u sky_blocked=%u\n", loaded_race,
        single_stats.pictures, single_part_count, single_stats.sky, single_stats.moving, single_stats.glow, single_stats.tinted, single_stats.left, single_stats.changed, single_stats.dust, sky_ready,
        sky_blocked);
}

// 12.11: 0x432b80 gives the points of some meshes the primitive colour of their material, in every walk. The smoke of the game (model 147, 40
// clouds with 64 faces each, on Inferno eight of them at once) fades in and out that way. rgba: that colour. False: not such a mesh.
static bool material_color(uint32_t raw, uint32_t mesh, uint32_t *rgba, uint8_t *flags, bool *flat)
{
    const uint32_t material = word(raw), shader = material ? word(material + 12) : 0;
    *rgba = 0;
    *flags = 0;
    if (!read_world(mesh + 0x88, flags, sizeof(*flags)) || !*flags || !material) return false;
    if (shader) (void)read_world(shader + 0x22, rgba, sizeof(*rgba));
    else *flags &= 4;  // white
    *flat = (word(material) & 0x11) || (*flags & 4);
    return true;
}

// Everything else the resident copy was made from. The game brings the converted mesh up to date in the walk that a native part skips
// (material of the faces, texture shift), so what these come from counts too.
static bool single_check(uint32_t raw, uint32_t mesh, const Mesh *header, uint32_t *check)
{
    static uint32_t spare[MAX_POINTS * 4];
    Face face;
    const unsigned n = header->point_count;
    if (!n || n > MAX_POINTS || !header->face_count || !read_world(header->faces, &face, sizeof(face))) return false;
    const uint32_t material = word(raw), source = word(raw + 0x34);
    uint32_t hash = UINT32_C(2166136261), rgba;
    uint8_t flags;
    bool flat;
    const bool colored = material_color(raw, mesh, &rgba, &flags, &flat);
    const uint32_t *words = mapped_span(header->points, n * 3 * sizeof(*words), spare);
    if (!words) return false;
    hash = menu_hash_words(hash, words, n * 3);
    // The points of the N64 model or the colours made from them once.
    words = colored ? source ? mapped_span(source, n * 4 * sizeof(*words), spare) : NULL : mapped_span(header->colors, n * 4 * sizeof(*words), spare);
    if (!words) return false;
    hash = menu_hash_words(hash, words, n * 4);
    hash = menu_hash_words(hash, (const uint32_t *)header->tint, 4);
    // The texture may change (single_texture), and with it the material of the faces whenever the game draws the part.
    const uint32_t state[] = {face.flags, face.cel, (uint32_t)face.lighting, header->face_count, header->points, material,
        material ? word(material) : 0, flags};
    hash = menu_hash_words(hash, state, sizeof(state) / sizeof(*state));
    *check = menu_hash_words(hash, (const uint32_t *)face.offset, 2);
    return true;
}

static const char *decode_single(SinglePart *part, uint32_t raw, const Mesh *header)
{
    Face face;
    if (header->face_count > MAX_POINTS || !read_world(header->faces, &face, sizeof(face))) return "faces";
    const bool translucent = face.flags & 2;
    part->glow = translucent;
    const bool layer = (face.flags & FACE_NO_DEPTH_WRITE) && !translucent;
    part->sky = layer && computed_stack;
    if (part->glow && single_glow_off) return "glow";
    if (face.material && word(face.material + MATERIAL_CEL_COUNT) > 1) return "cels";
    if (word(raw) && (word(word(raw)) & 0x80)) return "material";
    if (!single_check(raw, part->mesh, header, &part->check)) return "check";
    decoding_single = menu_static_decoding = true;
    ResidentMesh *const resident = retain(part->mesh, part->mesh, 0, false);
    decoding_single = menu_static_decoding = false;
    if (!resident) return retain_refusal ? retain_refusal : "unknown";
    if (resident->translucent != translucent) return "face_alpha";
    part->glow = !part->sky && (resident->state.blend || layer);
    if (part->glow && single_glow_off) return "glow";
    uint32_t rgba;
    uint8_t flags;
    bool flat;
    part->colored = material_color(raw, part->mesh, &rgba, &flags, &flat);
    part->tint = ~rgba;  // the converted mesh has the colours of the last walk
    if (part->colored && !vita_graphics_mesh_colors_possible(resident->points)) return "colors";
    part->resident = resident;
    return NULL;
}

static SinglePart *single_part(uint32_t raw, uint32_t mesh)
{
    unsigned slot = mesh_cache_slot(mesh) % SINGLE_PARTS;
    while (single_parts[slot].mesh && single_parts[slot].mesh != mesh) slot = (slot + 1) % SINGLE_PARTS;
    SinglePart *const part = &single_parts[slot];
    if (!part->mesh) {
        if (single_part_count == SINGLE_LIMIT) return NULL;
        ++single_part_count;
        part->mesh = mesh;
    }
    Mesh header = {0};
    if (!part->done) {
        // The game draws it, the next picture goes on. Not at the start of the scene: the sky needs all of its parts at once.
        if (single_new >= SINGLE_NEW && (native_order_node != UINT32_MAX || native_mesh_count || coarse_pod_count)) return part;
        ++single_new;
        uint8_t tag[3];
        const char *const reason = !read_world(mesh, tag, sizeof(tag)) || !read_world(mesh + 0x44, &header, sizeof(header)) ? "header"
            : memcmp(tag, "aes", sizeof(tag)) ? "unconverted" : decode_single(part, raw, &header);
        // Some reasons pass (not converted yet, no room for the upload in this picture).
        const bool passing = reason && (!strcmp(reason, "unconverted") || !strcmp(reason, "texture_upload") || !strcmp(reason, "buffer_upload")
            || !strcmp(reason, "capacity"));
        part->done = !passing || ++part->tries == SINGLE_TRIES;
        if (part->done && single_lines++ < 160)
            fprintf(report, "single_part load=%u mesh=%08" PRIx32 " raw=%08" PRIx32 " sky=%u glow=%u native=%u reason=%s points=%u faces=%u"
                " light=%u behind_pods=%u\n", loaded_race, mesh, raw, part->sky, part->glow, part->resident != NULL, reason ? reason : "-",
                header.point_count, header.face_count, header.lighting, pod_root_left);
    } else if (part->resident && (part->checks < SINGLE_YOUNG || !((catalog_tick + slot) % SINGLE_CHECK))) {
        uint32_t check;
        if (part->checks < SINGLE_YOUNG) ++part->checks;
        if (!read_world(mesh + 0x44, &header, sizeof(header)) || !single_check(raw, mesh, &header, &check) || check != part->check) {
            part->resident = NULL;
            ++single_stats.changed;
            if (single_lines++ < 160) fprintf(report, "single_part_changed load=%u mesh=%08" PRIx32 " sky=%u\n", loaded_race, mesh, part->sky);
        }
    }
    return part;
}

// The colours of a part with a material colour, when that has changed: as 0x432b80 and then decode() make them.
static bool single_colors(SinglePart *part, uint32_t raw)
{
    static uint32_t packed[MAX_POINTS], spare_source[MAX_POINTS][4];
    static float colors[MAX_POINTS][4];
    static Face spare_faces[MAX_POINTS];
    uint32_t rgba;
    uint8_t flags;
    bool flat;
    if (!part->colored || !material_color(raw, part->mesh, &rgba, &flags, &flat) || part->tint == rgba) return true;
    Mesh header;
    if (!read_world(part->mesh + 0x44, &header, sizeof(header)) || header.point_count > MAX_POINTS || header.face_count > MAX_POINTS) return false;
    const uint32_t (*const source)[4] = mapped_span(word(raw + 0x34), header.point_count * sizeof(*source), spare_source);
    const Face *const faces = mapped_span(header.faces, header.face_count * sizeof(*faces), spare_faces);
    if (!source || !faces) return false;
    static const float unit = 1.0f / 255.0f;
    uint8_t bytes[4];
    memcpy(bytes, &rgba, sizeof(bytes));
    const float tint[4] = {flags & 1 ? bytes[0] * unit : 1.0f, flags & 1 ? bytes[1] * unit : 1.0f, flags & 1 ? bytes[2] * unit : 1.0f,
        flags & 2 ? bytes[3] * unit : 1.0f};
    for (unsigned i = 0; i < header.point_count; ++i) {
        uint8_t point[4];
        memcpy(point, &source[i][3], sizeof(point));
        for (unsigned k = 0; k < 3; ++k) colors[i][k] = flat ? tint[k] : point[k] * tint[k] * unit;
        colors[i][3] = flat && !(flags & 4) ? tint[3] : point[3] * tint[3] * unit;
    }
    const int32_t scene_light = (int32_t)word(SCENE_LIGHT_MODE);
    unsigned written = 0;
    for (unsigned i = 0; i < header.face_count; ++i) {
        uint32_t spare[CLIP_INPUT_LIMIT];
        static const float none[4];
        const unsigned corners = faces[i].count;
        const int32_t lighting = faces[i].lighting < scene_light ? faces[i].lighting : scene_light;
        if (corners > CLIP_INPUT_LIMIT || corners > MAX_POINTS - written) return false;
        const uint32_t *const positions = mapped_span(faces[i].xyz, corners * sizeof(*positions), spare);
        if (!positions || !corners || positions[0] >= header.point_count) return false;
        for (unsigned j = 0; j < corners; ++j) {
            if (positions[j] >= header.point_count) return false;
            const float *const color = colors[positions[j]];
            double alpha = lighting ? color[3] : colors[positions[0]][3];
            if (header.tint[3] != 1.0f) alpha = alpha * header.tint[3] * 0.5;
            packed[written++] = part->resident->translucent ? pack_translucent_face_color(color, none, lighting, alpha)
                : pack_opaque_face_color(color, none, lighting);
        }
    }
    if (written != part->resident->points || !vita_graphics_update_mesh_colors(&part->resident->buffer, packed, written)) return false;
    part->tint = rgba;
    ++single_stats.tinted;
    return true;
}

// The game adds 1 - shift / size of the texture to the coordinates (scene_walk.c walk_mesh, +0x8c). A repeating texture looks the same without the
// whole 1, but the sky of Dethro's Revenge does not repeat: its coordinates run from -1 to 0, in 12.09 every part of it had one colour.
static bool texture_shift(uint32_t raw, float bias[2])
{
    const uint32_t material = word(raw), shift = material ? word(material + 4) : 0, texture = material ? word(material + 8) : 0;
    bias[0] = bias[1] = 1.0f;
    if (!texture) return true;
    const uint32_t size = word(texture + 4);
    const int16_t width = (int16_t)size, height = (int16_t)(size >> 16);
    if (width <= 0 || height <= 0) return false;
    bias[0] = 1.0f - (float)(int16_t)shift / (float)width;
    bias[1] = 1.0f - (float)(int16_t)(shift >> 16) / (float)height;
    return true;
}

// The mesh about to be appended goes out at its own entry in the scene of the game (place_player_group). The walk has entered all meshes of the
// group by now (scene_walk.c add_entries), this one is number slot of them.
static bool order_glow(NativeMesh *native, uint32_t group, unsigned slot)
{
    const uint32_t instance = word(SCENE_INSTANCE), entries = instance ? word(instance + SCENE_MODEL_NODES) : 0;
    Node header;
    if (!hybrid_player || !player_cache_order || !instance || !read_world(group, &header, sizeof(header)) || slot >= header.count
        || header.count > entries) return false;
    const uint32_t node = entries - header.count + slot;
    PlayerOrderGroup *const last = player_order_count ? &player_order[player_order_count - 1] : NULL;
    if (last && last->glow && last->node + last->count == node && last->first + last->count == coarse_pod_count) {
        ++last->count;
    } else if (glow_groups < GLOW_GROUPS && player_order_count < PLAYER_ORDER_GROUPS) {
        ++glow_groups;
        player_order[player_order_count++] = (PlayerOrderGroup){coarse_pod_count, 1, node, UINT32_MAX, word(CACHE_FLUSHED), true};
    } else {
        return false;
    }
    native->deferred = true;
    return true;
}

// The texture of this picture: the walk of the game takes it from the material each time (face_materials), an animation changes it there.
static bool single_texture(uint32_t raw, const SinglePart *part, VitaGraphicsState *state)
{
    const ResidentMesh *const resident = part->resident;
    const uint32_t material = word(raw), description = material ? word(material + 8) : 0;
    const uint32_t texture = description && word(description + 0x1c) ? word(description + 0x38) : 0;
    uint32_t object = resident->object;
    if (texture) {
        if (word(texture + MATERIAL_CEL_COUNT) != 1) return false;
        const uint32_t system = word(texture + MATERIAL_TEXTURES);
        object = system ? word(system + SYSTEM_TEXTURE_SOURCE) : 0;
        if (!object || (object != resident->object && !state->blend && !win32_draw_retained_opaque(draw, object))) return false;
    }
    // 12.23 (Punkt 55): the ground dust stays with the game, whose draws win32_draw.c softens by their texture. From 12.11 to 12.21 its 16
    // clouds (each with a mesh of its own) went out here like smoke, with depth writes and the opaque texture: hard wedges.
    if (state->blend && !single_dust_native && win32_draw_texture_watched(object)) {
        ++single_stats.dust;
        return false;
    }
    return win32_draw_world_texture(draw, object, &state->texture);
}

// A mesh that stays in its place and that the catalog of this course does not hold.
static bool catalog_never(uint32_t group, uint32_t raw)
{
    if (single_fixed_off || !partial_track || !cpu2_ready()) return false;
    const unsigned index = cpu2_group_index(group);
    if (index == scene_catalog->group_count) return true;
    const WorldGroup *const span = &scene_catalog->groups[index].span;
    for (unsigned i = 0; i < span->count; ++i) if (scene_catalog->meshes[span->first + i].mesh == raw) return false;
    return true;
}

// A mesh of the course that is not in its catalog. True: drawn natively, the game leaves it out.
static bool place_single(uint32_t group, uint32_t raw, unsigned slot, bool clip_far)
{
    const unsigned depth = word(SCENE_TRANSFORM_DEPTH);
    if (single_parts_off || (pod_root_seen && !pod_root_left) || !catalog_scene || opaque_submitted || original_player_frame || render_pod_scope
        || depth >= 32 || word(SCENE_DRAW_MODE) || (word(SCENE_FACE_FLAGS) & 0x602) || (word(0x00e996dc) & 0x6010) || word(MIRROR_MODE) == 1)
        return false;
    if ((!depth && !catalog_never(group, raw)) || word(raw + 0x3c) >> 16) return false;  // the latter: a joint, two matrices (mesh_joint.h)
    const uint32_t mesh = word(raw + 0x30);
    float placement[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    if (!mesh || (depth && !read_world(POD_MODEL_STACK + depth * sizeof(placement), placement, sizeof(placement)))) return false;
    for (unsigned i = 0; i < 12; ++i) if (!isfinite(placement[i])) return false;
    SinglePart *const part = single_part(raw, mesh);
    if (!part) return false;
    if (part->scene != single_scene) {
        part->before = part->scene + 1 == single_scene ? part->count : 0;
        part->count = 0;
        part->scene = single_scene;
    }
    if (part->count < UINT8_MAX) ++part->count;
    // Behind something else a sky would paint over the course: the game draws it in its place. And nothing goes ahead of the sky: until the
    // first mesh of the catalog the game draws what is no sky.
    const bool begun = native_order_node != UINT32_MAX || native_mesh_count || coarse_pod_count;
    if (part->sky ? begun : !begun) return false;
    sky_seen += part->sky;
    NativeMesh native = {.mesh = mesh, .resident = part->resident, .view = camera};
    if (part->resident) native.state = part->resident->state;
    if (!part->resident || !single_texture(raw, part, &native.state)
            || (part->sky ? sky_count == SKY_MESHES : !coarse_pod_capacity())) {
        sky_left += part->sky && part->done && !part->resident;
        sky_wait += part->sky && (!part->done || part->resident);
        ++single_stats.left;
        return false;
    }
    if (part->sky && !sky_native) return false;
    if (!texture_shift(raw, native.view.uv_bias) || !single_colors(part, raw)) {
        sky_wait += part->sky;
        ++single_stats.left;
        return false;
    }
    native.buffer = part->resident->buffer;
    native.elements = part->resident->elements;
    // Cull 2 and 3 are the two windings; 1 draws both sides.
    if (native.state.cull > 1 && (part->count > 1 || part->before > 1) != matrix_mirrors(placement)) native.state.cull ^= 1;
    mesh_transform_matrix(native.view.matrix, camera.matrix, placement);
    if (!clip_far) native.view.far_plane = 0.0f;
    ++frame.bypassed_meshes;
    ++scene_scheduled_meshes;
    if (part->sky) {
        sky_meshes[sky_count++] = native;
        ++single_stats.sky;
        return true;
    }
    if (part->glow && !order_glow(&native, group, slot)) return false;
    coarse_pod_meshes[coarse_pod_count++] = native;
    ++*(part->glow ? &single_stats.glow : &single_stats.moving);
    note_native_order();
    return true;
}

bool world_renderer_replaces_mesh(uint32_t group, uint32_t mesh, unsigned slot, bool clip_far)
{
    if (!active || preview_scene || coarse_track_replaced || ordered_scene_replay == 4) return false;
#if VITA_GOG_WORLD_CULL
    if (general_course_track && catalog_cpu2)
        return (!world_renderer_track_root_packets_enabled() || track_root_keep_fallbacks) && !keep_scene_nodes
            && (replace_partial_track_mesh(group, mesh, slot, clip_far) || place_single(group, mesh, slot, clip_far));
#else
    (void)slot;
#endif
    if (original_coarse_track()) return false;
    if (catalog_scene) {
        if (clip_far || native_mesh_count == MAX_NATIVE_MESHES) return false;
        const unsigned index = find_catalog_group(group);
        if (index == scene_catalog->group_count) return false;
        const WorldGroup *span = &scene_catalog->groups[index].span;
        for (unsigned i = 0; i < span->count; ++i) {
            const NativeMesh *source = &scene_catalog->meshes[span->first + i];
            if (source->mesh == mesh && copy_catalog_mesh(source, &native_mesh[native_mesh_count])) {
                record_scene_wall(source);
                ++native_mesh_count;
                ++frame.bypassed_meshes;
                ++scene_scheduled_meshes;
                note_catalog_group(group, index);
                note_native_order();
                return true;
            }
        }
        return false;
    }
    for (unsigned i = 0; i < native_mesh_count; ++i) {
        if (native_mesh[i].group == group && native_mesh[i].mesh == mesh) {
            // The original path clips and packs the polygon before rasterization.
            // Keep its coverage for terrain touching the artificial far plane.
            if (clip_far && course_default && terrain_replay != WORLD_REPLAY_GPU_FAR_CLIP) {
                ++far_clip_legacy_meshes;
                return false;
            }
            native_mesh[i].view.far_plane = clip_far ? camera.far_plane : 0.0f;
            native_mesh[i].bypassed = true;
            ++frame.bypassed_meshes;
            note_native_order();
            return true;
        }
    }
    return false;
}

unsigned world_renderer_track_draw_candidate(uint32_t mesh, uint32_t placement, int32_t secondary)
{
#if VITA_GOG_WORLD_CULL
    if (!keep_scene_nodes || !active || !catalog_scene || !scene_groups || secondary > 0
        || !ordered_opaque_pass() || ordered_scene_replay == 4) return 0;
    const unsigned handle = *track_draw_slot(mesh);
    if (!handle || (handle & TRACK_DRAW_AMBIGUOUS)) return 0;
    // A crossing mesh must still use the original far plane when the late
    // packet uses the camera transform without the world-clip shader.
    if (mixed_ordered_track && !ordered_track_gpu_far && world_cull_mesh_crossing(mesh)) return 0;
    const float *matrix = mapped(placement, 12 * sizeof(float));
    const float identity[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    if (!matrix) return 0;
    for (unsigned i = 0; i < 12; ++i) {
        if (matrix[i] != identity[i]) return 0;
    }
    return handle;
#else
    (void)mesh;
    (void)placement;
    (void)secondary;
    return 0;
#endif
}

unsigned world_renderer_track_draw_submit(unsigned handle)
{
#if VITA_GOG_WORLD_CULL
    const NativeMesh *source = &scene_catalog->meshes[handle - 1];
    const unsigned group = cpu2_group_index(source->group);
    const unsigned faces = word(source->original_mesh + 0x7c);
    NativeMesh packet;
    if (group == scene_catalog->group_count || !faces || !ordered_opaque_pass()
        || !copy_catalog_mesh(source, &packet) || !queue_ordered_scene(&packet, 1, true)) return 0;
    *track_draw_slot(source->original_mesh) |= TRACK_DRAW_AMBIGUOUS;
    if (!track_drawn_groups[group]) {
        track_drawn_groups[group] = true;
        ++cpu2_groups;
        ++frame.bypassed_groups;
    }
    cpu2_faces += packet.elements / 3;
    ++scene_scheduled_meshes;
    ++frame.bypassed_meshes;
    return faces;
#else
    (void)handle;
    return 0;
#endif
}

static bool snapshot_colors(const Mesh *header, unsigned points, bool translucent)
{
    if (points > MAX_FRAME_COLORS - color_count) return false;
    const Face *faces = mapped(header->faces, header->face_count * sizeof(*faces));
    const float (*current)[4] = mapped(header->light, header->point_count * sizeof(*current));
    if (!faces || !current) return false;
    const int32_t light_limit = (int32_t)word(LIVE_LIGHT_MODE);
    float ambient[4] = {0};
    if ((word(LIVE_LIGHT_FLAGS) & 2) && !read_world(word(CAMERA_REF) + 0x5c, ambient, sizeof(ambient))) return false;

    unsigned written = 0;
    for (unsigned i = 0; i < header->face_count; ++i) {
        const Face *face = &faces[i];
        const int32_t mode = face->lighting < light_limit ? face->lighting : light_limit;
        if (mode < 0 || mode == 2 || mode > 3 || face->count > points - written) return false;
        const uint32_t *src = mapped(face->xyz, face->count * sizeof(*src));
        if (!src) return false;
        float bias[4];
        for (unsigned j = 0; j < 4; ++j) bias[j] = face->color[j] + ambient[j];
        const bool tinted = header->tint[3] != 1.0f;
        if (tinted) bias[3] = (float)((double)bias[3] * header->tint[3] * 0.5);
        if (!face->count || src[0] >= header->point_count) return false;
        for (unsigned j = 0; j < face->count; ++j) {
            if (src[j] >= header->point_count) return false;
            const float *value = current[src[j]];
            if (mode) {
                for (unsigned channel = 0; channel < 3; ++channel) {
                    const float component = value[channel] + (mode == 3 ? bias[channel] : 0.0f);
                    if (!(component >= 0.0f && component <= 64.0f)) return false;
                }
            }
            if (translucent) {
                double alpha = mode ? value[3] : current[src[0]][3];
                if (tinted) alpha = (float)(alpha * header->tint[3] * 0.5);
                if (mode == 3 && bias[3] != 1.0f) alpha += bias[3];
                if (!(alpha >= 0.0 && alpha <= 64.0)) return false;
                scene_colors[color_count + written++] = pack_translucent_face_color(value, bias, mode, alpha);
            } else {
                scene_colors[color_count + written++] = pack_opaque_face_color(value, bias, mode);
            }
        }
    }
    return written == points;
}

static bool queue_alpha_faces(const Mesh *header, const VitaMeshProjection *view, unsigned packet)
{
    if (header->face_count > MAX_ALPHA_FACES - alpha_count) return false;
    const Face *faces = mapped(header->faces, header->face_count * sizeof(*faces));
    const float (*points)[3] = mapped(header->points, header->point_count * sizeof(*points));
    if (!faces || !points) return false;
    const float *m = view->matrix;
    unsigned first = 0;
    for (unsigned i = 0; i < header->face_count; ++i) {
        const Face *face = &faces[i];
        const uint32_t *index = mapped(face->xyz, face->count * sizeof(*index));
        if (!index || face->count < 3 || face->count > CLIP_INPUT_LIMIT) return false;
        float nearest = INFINITY;
        for (unsigned j = 0; j < face->count; ++j) {
            if (index[j] >= header->point_count) return false;
            const float *p = points[index[j]];
            const float x = m[0]*p[0] + m[3]*p[1] + m[6]*p[2] + m[9];
            const float y = m[1]*p[0] + m[4]*p[1] + m[7]*p[2] + m[10];
            const float z = m[2]*p[0] + m[5]*p[1] + m[8]*p[2] + m[11];
            if (!(y >= view->near_plane && (!view->far_plane || y <= view->far_plane)
                    && x >= y * frustum.min_x && x <= y * frustum.max_x
                    && z >= y * frustum.min_z && z <= y * frustum.max_z)) return false;
            nearest = fminf(nearest, y);
        }
        const unsigned elements = 3 * (face->count - 2);
        const unsigned at = alpha_count + i;
        alpha_faces[at] = (AlphaFace){nearest, packet, first, elements, at};
        first += elements;
    }
    alpha_count += header->face_count;
    return true;
}

static unsigned place_mesh(uint32_t lifted, uint32_t model, WorldCategory category, bool live)
{
    const unsigned slot = native_mesh_count;
    if (slot == MAX_NATIVE_MESHES) {
        ++category_totals[category].rejected_capacity;
        return false;
    }

    Mesh header;
    VitaMeshProjection view = camera;
    float placement[12];
    const uint32_t face_flags = word(SCENE_FACE_FLAGS);
    if (!read_world(lifted + 0x44, &header, sizeof(header)) || !header.mode
        || !read_world(model, placement, sizeof(placement)) || word(MIRROR_MODE) == 1
        || word(SCENE_DRAW_MODE) != 0 || (face_flags & (2u | 0x200u | 0x400u))) {
        ++category_totals[category].rejected_inputs;
        return false;
    }
    for (unsigned i = 0; i < 12; ++i) {
        if (!isfinite(placement[i])) {
            ++category_totals[category].rejected_inputs;
            return false;
        }
    }

    // Keep animated transparency and per-vertex lighting on the existing path
    // until their material state can be reproduced from the current model.
    ResidentMesh *resident = retain(lifted | UINT32_C(0x80000000), lifted, 0, live);
    if (!resident || !win32_draw_world_texture(draw, resident->object, &resident->state.texture)) {
        ++category_totals[category].rejected_material;
        return false;
    }

    if (live && (!snapshot_colors(&header, resident->points, resident->translucent)
            || !read_world(lifted + 0x8c, view.uv_bias, sizeof(view.uv_bias))
            || !isfinite(view.uv_bias[0]) || !isfinite(view.uv_bias[1]))) {
        ++category_totals[category].rejected_inputs;
        return 0;
    }
    mesh_transform_matrix(view.matrix, camera.matrix, placement);
    view.far_plane = 0.0f;
#if VITA_GOG_WORLD_CULL
    if (world_cull_mesh_crossing(lifted)) view.far_plane = camera.far_plane;
#endif
    if (resident->translucent && !queue_alpha_faces(&header, &view, slot)) {
        ++category_totals[category].rejected_inputs;
        return 0;
    }
    native_mesh[slot].group = 0;
    native_mesh[slot].mesh = lifted;
    native_mesh[slot].state = resident->state;
    native_mesh[slot].buffer = resident->buffer;
    native_mesh[slot].view = view;
    native_mesh[slot].elements = resident->elements;
    native_mesh[slot].first_color = color_count;
    native_mesh[slot].colors = live ? resident->points : 0;
    native_mesh[slot].translucent = resident->translucent;
    color_count += native_mesh[slot].colors;
    if (live) {
        uint16_t orientation;
        if (read_world(lifted + 0x86, &orientation, sizeof(orientation)) && orientation > 1
            && native_mesh[slot].state.cull > 1) {
            native_mesh[slot].state.cull = native_mesh[slot].state.cull == 2 ? 3 : 2;
        }
    }
    native_mesh[slot].bypassed = true;
    native_mesh[slot].raw = false;
    ++native_mesh_count;
    ++category_totals[category].validated;
    return header.face_count;
}

static unsigned place_request(WorldCategory category, uint32_t mesh, uint32_t model, bool live)
{
    const bool diagnostic = replay_player_limit && category == WORLD_PLAYER;
    if (!active || live != (live_colors || diagnostic)
        || (!(placed_categories & (1u << category)) && !diagnostic) || !mesh || !model) return 0;
    unsigned attempt = 0;
    if (diagnostic) {
        attempt = replay_player_attempts++;
        if (attempt < replay_player_first || attempt >= replay_player_limit) return 0;
    }
    ++category_totals[category].entered;
    const uint64_t began = diagnostic_clock();
    const unsigned replaced = place_mesh(mesh, model, category, live);
    if (diagnostic) fprintf(report, "world_replay_player object=%08" PRIx32 " placement=%08" PRIx32
        " accepted_faces=%u draw_order=%u attempt=%u\n", mesh, model, replaced, native_mesh_count, attempt);
    category_totals[category].preparation_us += diagnostic_clock() - began;
    return replaced;
}

bool world_renderer_place(WorldCategory category, uint32_t mesh, uint32_t model)
{
    return place_request(category, mesh, model, false) != 0;
}

unsigned world_renderer_place_lit(WorldCategory category, uint32_t mesh, uint32_t model)
{
    return place_request(category, mesh, model, true);
}

void world_renderer_old_mesh(WorldCategory category)
{
    if (active) ++category_totals[category].old;
}

void world_renderer_old_faces(unsigned opaque, unsigned alpha)
{
    if (!active) return;
    frame.old_opaque_faces += opaque;
    frame.old_alpha_faces += alpha;
    old_opaque_faces += opaque;
    old_alpha_faces += alpha;
}

void world_renderer_old_draw(void)
{
    if (loaded_race && world_renderer_requested()) ++old_draws;
}

void world_renderer_count_old_reasons(bool enabled)
{
    old_reasons = enabled;
}

// Marker scene-counters: N64 material of a track mesh by its converted mesh (recorded while the catalog was built).
bool world_renderer_old_material(uint32_t mesh, uint32_t *mode, uint32_t *flags, uint32_t *wrap, uint32_t *cels)
{
    const OldMeshReason *entry = old_reasons && mesh ? old_mesh_entry(mesh, false) : NULL;
    const uint32_t material = entry && entry->raw ? word(entry->raw) : 0;
    if (!material) return false;
    const uint32_t desc = word(material + 8), render = word(material + 12);
    *flags = word(material);
    *mode = render ? word(render + 0x18) | word(render + 0x1c) : 0;
    const uint32_t spec = desc ? word(desc + 0x1c) : 0, texture = desc ? word(desc + 0x38) : 0;
    *wrap = spec ? word(spec) : 0;
    *cels = texture ? word(texture + MATERIAL_CEL_COUNT) : 0;
    return true;
}

const char *world_renderer_old_reason_name(unsigned reason)
{
    return reason < WORLD_OLD_REASON_COUNT ? old_reason_names[reason] : "unknown";
}

// Marker scene-counters: called on the scene's thread for every track mesh that reaches rdModel3_DrawMesh on the old
// path (mesh: the converted mesh). Order: static catalog reason, then the most specific reason of this frame.
WorldOldReason world_renderer_old_reason(uint32_t mesh)
{
    if (!world_renderer_requested()) return WORLD_OLD_RENDERER_OFF;
    if (!active) return WORLD_OLD_SCENE_INACTIVE;
    if (!catalog_scene || !scene_catalog) return WORLD_OLD_NO_CATALOG;
    const OldMeshReason *entry = old_mesh_entry(mesh, false);
    if (!entry) return WORLD_OLD_UNKNOWN_MESH;
    if (entry->reason != OLD_CAPABLE) return (WorldOldReason)entry->reason;
    const OldSceneReason *own = old_scene_entry(mesh | 1, false);
    if (own && own->reason) return (WorldOldReason)(own->reason - 1);
    // The views of the walked catalog (Boonta) number their meshes differently: check the index, else search.
    unsigned index = entry->index;
    if (index >= scene_catalog->mesh_count || scene_catalog->meshes[index].original_mesh != mesh) {
        index = 0;
        while (index < scene_catalog->mesh_count && scene_catalog->meshes[index].original_mesh != mesh) ++index;
        // Dropped from the catalog with an incomplete or repeated group.
        if (index == scene_catalog->mesh_count) return WORLD_OLD_GROUP_INCOMPLETE;
    }
    unsigned group = 0;
    while (group < scene_catalog->group_count && (index < scene_catalog->groups[group].span.first
            || index >= scene_catalog->groups[group].span.first + scene_catalog->groups[group].span.count)) ++group;
    // The worker writes the plan before it publishes plan_results_ready; it starts again only after the next submit.
    const bool plan = scene_plan.cpu2_track && scene_plan.catalog == scene_catalog && scene_plan.load == loaded_race
        && atomic_load_explicit(&plan_results_ready, memory_order_acquire);
    if (plan && scene_plan.old_mesh_reason[index]) return (WorldOldReason)(scene_plan.old_mesh_reason[index] - 1);
    if (plan && group < scene_catalog->group_count && scene_plan.old_group_reason[group])
        return (WorldOldReason)(scene_plan.old_group_reason[group] - 1);
    const OldSceneReason *scene = old_scene_entry(scene_catalog->meshes[index].group, false);
    if (scene && scene->reason) return (WorldOldReason)(scene->reason - 1);
    if (plan && group < scene_catalog->group_count && !scene_plan.complete_groups[group]
        && !scene_plan.partial_groups[group]) return WORLD_OLD_NOT_PLANNED;
    return WORLD_OLD_CATALOG_OTHER;
}

void world_renderer_scene_counter_times(uint64_t *pod_walk_us, unsigned *pod_walks, uint64_t *pod_light_us)
{
    *pod_walk_us = counter_pod_walk_us;
    *pod_walks = counter_pod_walks;
    *pod_light_us = pod_relight.us;
}

static void finish_catalog_scene(void)
{
    if (plan_requested) {
        scene_first_join = diagnostic_clock();
        join_scene_plan();
        // 11.87: the pieces after the first one have formats no filter knows. Until 11.86 the hexadecimal numbers came with every picture.
        if (race_report_picture_lines()) {
            fprintf(report, "world_catalog_scene scene=%u tick=%u load=%u view=%u submitted=%" PRIu64
                " worker_start=%" PRIu64 " worker_end=%" PRIu64 " cpu=%u copied=%u"
                " first_group_join=%" PRIu64 " wait=%" PRIu64 " tick_start=%" PRIu64 " tick_end=%" PRIu64
                " groups=%u group_hash=%08" PRIx32 " early_groups=%u native_meshes=%u missing=%u walls=%u occluded=%u gxm=%u group_mask=",
                scene_plan.scene_id, scene_plan.tick, loaded_race, (unsigned)(scene_plan.catalog - catalogs),
                scene_plan.submitted, scene_plan.start, scene_plan.end,
                scene_plan.processor, (unsigned)(sizeof(scene_plan.camera) + sizeof(scene_plan.projection)),
                scene_first_join, scene_plan.wait, catalog_tick_start, catalog_tick_end,
                scene_groups, scene_group_hash, scene_adopted, scene_scheduled_meshes, scene_missing, scene_wall_count,
                scene_occluded, scene_plan.direct_gxm);
            unsigned words = (scene_plan.catalog->group_count + 31) / 32;
            for (unsigned i = 0; i < words; ++i) fprintf(report, "%s%08" PRIx32, i ? "," : "", scene_group_bits[i]);
            fputc('\n', report);
        }
        if ((ordered_track_blocks || catalog_subtrees) && (subtree_attempted || subtree_used)) {
            fprintf(report, "world_subtree_scene scene=%u tick=%u attempts=%u adopted=%u nodes=%u groups=%u hidden=%u meshes=%u us=%" PRIu64 "\n",
                scene_plan.scene_id, scene_plan.tick, subtree_attempted, subtree_used, subtree_nodes, subtree_groups,
                subtree_hidden, subtree_meshes, subtree_us);
        }
        if (scene_plan.cpu2_track) {
            const uint64_t common_end = scene_plan.end < scene_plan.producer_end ? scene_plan.end : scene_plan.producer_end;
            const uint64_t overlap = !scene_plan.inline_plan && common_end > scene_plan.start
                ? common_end - scene_plan.start : 0;
            const unsigned snapshot = (unsigned)(scene_plan.copied_nodes * sizeof(TrackNodeInput)
                + sizeof(scene_plan.camera) + sizeof(scene_plan.projection) + sizeof(scene_plan.original_frustum)
                + sizeof(scene_plan.exact) + sizeof(scene_plan.any));
            if (scene_plan.processor == 2) {
                render_thread_scene_work(false, &(RenderSceneWork){
                    .groups = cpu2_groups, .faces = cpu2_faces, .meshes = frame.bypassed_meshes, .nodes = subtree_nodes,
                    .snapshot_bytes = snapshot, .worker_us = scene_plan.end - scene_plan.start,
                    .snapshot_us = scene_plan.snapshot_us, .join_us = scene_plan.wait, .overlap_us = overlap,
                });
            }
            fprintf(report, "world_cpu2_frame tick=%u cpu=%u prepared_groups=%u prepared_faces=%u"
                " adopted_groups=%u adopted_faces=%u early_children=%u pending=%u snapshot_bytes=%u"
                " snapshot_us=%" PRIu64 " worker_us=%" PRIu64 " select_us=%" PRIu64 " wait_us=%" PRIu64
                " scene_overlap_us=%" PRIu64 " bypassed_meshes=%u worker_filtered=%u frustum_mismatch=%u near_fallbacks=%u far_crossing=%u inline=%u plan_joins=%u\n",
                catalog_tick, scene_plan.processor, scene_plan.planned_groups, scene_plan.planned_faces,
                cpu2_groups, cpu2_faces, subtree_used, cpu2_not_ready,
                snapshot,
                scene_plan.snapshot_us, scene_plan.end - scene_plan.start, cpu2_select_us + subtree_us, scene_plan.wait,
                overlap, frame.bypassed_meshes, cpu2_filtered_meshes, cpu2_frustum_mismatch,
                scene_plan.near_fallbacks, scene_plan.far_crossing, scene_plan.inline_plan, cpu2_plan_joins);
            if (partial_meshes) fprintf(report, "world_partial_frame tick=%u groups=%u meshes=%u triangles=%u\n",
                catalog_tick, partial_groups, partial_meshes, partial_faces);
            if (track_audit && general_course_track && (catalog_tick == 8 || catalog_tick == 16 || catalog_tick == 72)) {
                for (unsigned i = 0; i < scene_plan.catalog->group_count; ++i) {
                    const CatalogGroup *group = &scene_plan.catalog->groups[i];
                    const bool used = scene_group_bits[i / 32] & (UINT32_C(1) << (i % 32));
                    unsigned triangles = 0, flat_original = 0;
                    for (unsigned m = group->span.first; m < group->span.first + group->span.count; ++m) {
                        const NativeMesh *mesh = &scene_plan.catalog->meshes[m];
                        triangles += mesh->elements / 3;
                        if (partial_adopted[m]) flat_original += mesh->elements / 3;
                    }
                    fprintf(report, "world_track_plan tick=%u group=%08" PRIx32
                        " complete=%u planned=%u partial=%u used=%u resident_triangles=%u partial_drawn=%u\n",
                        catalog_tick, group->span.address, group->complete, scene_plan.complete_groups[i],
                        scene_plan.partial_groups[i], used, triangles, flat_original);
                }
            }
        }
        plan_requested = false;
    }
}

void world_renderer_end(void)
{
    WORKER_SCOPE(WORKER_IN_WORLD_END);
    WORKER_CONTEXT(WORKER_CONTEXT_NONE);
    if (!active) return;
    active = false;
    if (preview_scene) {
        // The preview pod is submitted with the next drawing call that needs it; nothing else of the race scene.
        preview_scene = false;
        if (menu_models_scene) menu_models_end();
        return;
    }
    if (track_records.root_blocks) {
        ++root_totals.frames;
        root_totals.blocks += track_records.root_blocks;
        root_totals.nodes += track_records.root_nodes;
        root_totals.records += track_records.root_records;
        root_totals.offered += track_records.mesh_count;
        root_totals.queued += track_records.queued;
        root_totals.triangles += track_records.triangles;
    }
    if (track_root_packets && (catalog_tick <= 4 || (catalog_tick <= 128 && catalog_tick % 8 == 0)
            || catalog_tick % 256 == 0)) {
        fprintf(report, "world_track_root_frame load=%u tick=%u scene=%u blocks=%u nodes=%u groups=%u records=%u"
            " draws=%u queued=%u triangles=%u rejected_state=%u rejected_branch=%u rejected_queue=%u\n",
            loaded_race, catalog_tick, catalog_scene ? scene_plan.scene_id : 0, track_records.root_blocks,
            track_records.root_nodes, track_records.root_groups, track_records.root_records,
            track_records.mesh_count, track_records.queued, track_records.triangles,
            track_records.root_rejected_state, track_records.root_rejected_branch, track_records.root_rejected_queue);
    }
    track_records.root_blocks = track_records.root_nodes = track_records.root_groups = track_records.root_records = 0;
    track_records.root_rejected_state = track_records.root_rejected_branch = track_records.root_rejected_queue = 0;
    if (track_records.mesh_count || track_records.next_count || track_records.declined) {
        static_track_cancel_scene_draws(track_records.mesh_count - track_records.queued + track_records.next_count);
        if (!track_root_packets)
            fprintf(report, "world_track_ordered_records load=%u tick=%u prepared=%u queued=%u triangles=%u original_mesh_setups_skipped=%u declined=%u\n",
                loaded_race, catalog_tick, track_records.mesh_count, track_records.queued,
                track_records.triangles, track_records.original_skipped, track_records.declined);
        track_records.group = 0;
        track_records.mesh_count = track_records.next_count = track_records.queued = track_records.triangles = 0;
        track_records.original_skipped = track_records.declined = track_records.first = 0;
    }
    if (plan_requested) scene_plan.producer_end = diagnostic_clock();
    if (!native_mesh_count) finish_catalog_scene();
    if (pod_plan.published) {
        const uint64_t producer_end = sceKernelGetSystemTimeWide();
        join_pod_plan();
        const uint64_t common_end = pod_plan.end < producer_end ? pod_plan.end : producer_end;
        if (pod_plan.cpu == 2) {
            render_thread_scene_work(true, &(RenderSceneWork){
                .groups = pod_plan.used, .faces = pod_plan.faces_used, .snapshot_bytes = pod_plan.copied,
                .worker_us = pod_plan.end - pod_plan.start, .snapshot_us = pod_plan.capture_us, .join_us = pod_plan.join_us,
                .overlap_us = common_end > pod_plan.start ? common_end - pod_plan.start : 0,
            });
        }
        fprintf(report, "world_pod_packet tick=%u load=%u cpu=%u snapshot_bytes=%u snapshot_us=%" PRIu64
            " worker_start=%" PRIu64 " worker_end=%" PRIu64 " join_us=%" PRIu64 " adopt_us=%" PRIu64
            " prepared_groups=%u prepared_faces=%u used=%u faces=%u pending=%u\n",
            catalog_tick, loaded_race, pod_plan.cpu, pod_plan.copied, pod_plan.capture_us,
            pod_plan.start, pod_plan.end, pod_plan.join_us, pod_plan.adopt_us, pod_plan.groups_ready,
            pod_plan.faces_ready, pod_plan.used, pod_plan.faces_used, pod_plan.late);
    }
    ++measured_scenes;
    if (pod_effects_replay == WORLD_POD_EFFECTS_HIDE_SHADOW)
        fprintf(report, "world_player_shadow_probe tick=%u removed_nodes=%u\n", catalog_tick, player_shadow_skips);
    if (pod_root_seen) {
        fprintf(report, "world_coarse_pods tick=%u empty=%u actors=%u attempts=%u adopted=%u"
            " meshes=%u rejected_parts=%u flat_parts=%u culled_actors=%u culled_draws=%u\n",
            catalog_tick, empty_pods, coarse_actor_count, coarse_actor_attempted, coarse_actor_adopted,
            coarse_pod_count, coarse_pod_missing, coarse_pod_flat, coarse_culled_actors, coarse_culled_draws);
        fprintf(report, "world_pod_selection tick=%u opponent_roots=%u original=%u early_checks=%u early_rejects=%u meshes_avoided=%u"
            " partial_roots=%u partial_nodes=%u partial_meshes=%u partial_skipped=%u partial_double=%u\n",
            catalog_tick, coarse_actor_attempted, pod_fallbacks, early_pod_attempts, early_pod_rejects, early_pod_meshes,
            partial_pod_roots, partial_pod_attempts, partial_pod_meshes, partial_pod_skipped, partial_pod_double);
        if (coarse_player || hybrid_player) fprintf(report, "world_coarse_player tick=%u root=%08" PRIx32
            " meshes=%u rejected_parts=%u flat_parts=%u original_branches=%u effect_branches=%u effect_mask=%02" PRIx32
            " parts=%u part_meshes=%u part_nested=%u part_native_nodes=%u part_descents=%u part_descents_cached=%u\n",
            catalog_tick, coarse_player_root, coarse_player_count, coarse_player_missing, coarse_player_flat, hybrid_fallbacks,
            player_effect_entries, player_effect_mask, player_parts_roots, player_parts_meshes, player_parts_nested,
            player_parts_native_nodes, parts_descents, parts_descents_cached);
        if (pod_effects_replay == WORLD_POD_EFFECTS_HIDE_EXHAUST)
            fprintf(report, "world_player_exhaust_ablation tick=%u excluded_branches=%u\n",
                catalog_tick, skipped_exhaust_branches);
        if (!(catalog_tick & 63) && (pod_lod_nodes[0] || pod_lod_nodes[1] || pod_mirrored_meshes[0]))
            fprintf(report, "world_pod_lod_choice tick=%u player_nodes=%u player_changed=%u player_hidden=%u"
                " player_highest=%u player_threshold=%.2f opponent_nodes=%u opponent_changed=%u opponent_hidden=%u"
                " opponent_highest=%u opponent_threshold=%.2f player_mirrored=%u opponent_mirrored=%u\n",
                catalog_tick, pod_lod_nodes[1], pod_lod_changed[1], pod_lod_hidden[1], pod_lod_highest[1],
                (double)pod_lod_threshold[1], pod_lod_nodes[0], pod_lod_changed[0], pod_lod_hidden[0],
                pod_lod_highest[0], (double)pod_lod_threshold[0], pod_mirrored_meshes[1], pod_mirrored_meshes[0]);
    }
    replaced_count = 0;
    frame.preparation_us = diagnostic_clock() - frame.started;
    if (!native_mesh_count && !coarse_pod_count) report_frame();
}

void world_renderer_hud_pass(void)
{
    if ((coarse_track_replaced || coarse_pod_count || cpu2_groups) && !active) coarse_hud_pass = true;
}

bool world_renderer_is_hud(void)
{
    return !active && coarse_hud_pass;
}

bool world_renderer_hud_pending(void)
{
    // 11.39: after a menu scene the first draw sends the native meshes (every draw tests depth), nothing has to wait for them.
    return early_world_order && !menu_draw_due && !active && coarse_hud_pass && !opaque_submitted
        && (((coarse_track_replaced || cpu2_groups) && native_mesh_count) || coarse_pod_count);
}

static bool flush_player_order(Win32Device3 *device, int32_t cache_index, bool end, bool translucent);

// 09.49: the first native adoption of a scene notes the next scene node of the original's model list.
static void note_native_order(void)
{
    if (native_order_node != UINT32_MAX || !active || preview_scene) return;
    const uint32_t instance = word(SCENE_INSTANCE);
    native_order_node = instance ? word(instance + SCENE_MODEL_NODES) : 0;
}

static void place_native_order(void)
{
    native_order_position = word(CACHE_XYZ_USED);
    native_order_generation = word(CACHE_FLUSHED);
    native_order_placed = true;
}

// 09.49: an original face cache batch that lies entirely before the native content's cache position waits for no
// native flush (the native content follows it, as in the original's insertion order).
// 09.52: once the cache reaches the native position, or the first group of the own pod (its groups wait for the native
// content in flush_player_order), the native content is due before this batch whatever its depth state. Until 09.51
// only a depth-tested batch flushed it; the own pod's shadow is none, so on Boonta the pod often slid to the frame end
// and the shadow showed through it (world_pod_order at_end).
enum { NATIVE_ORDER_FREE, NATIVE_ORDER_HOLD, NATIVE_ORDER_DUE };
static int native_order_state(uint32_t vertex_buffer)
{
    if (native_order_early || native_order_node == UINT32_MAX || active || opaque_submitted
        || vertex_buffer != GOG_CACHE_VERTICES) return NATIVE_ORDER_FREE;
    const uint32_t xyz = word(CACHE_XYZ_REF);
    if (xyz < CACHE_XYZ_POOL || xyz >= CACHE_XYZ_POOL + CACHE_XYZ_LIMIT * 12) return NATIVE_ORDER_FREE;
    const uint32_t index = (xyz - CACHE_XYZ_POOL) / 12;
    const uint32_t generation = word(CACHE_FLUSHED);
    if (player_order_next < player_order_placed) {
        const PlayerOrderGroup *group = &player_order[player_order_next];
        if (group->generation != generation || index >= group->position) return NATIVE_ORDER_DUE;
    }
    if (!native_order_placed || (native_order_generation == generation && index < native_order_position)) {
        ++native_order_holds;
        return NATIVE_ORDER_HOLD;
    }
    return NATIVE_ORDER_DUE;
}

// rdModel3_DrawMesh for a scene node: groups staged before this node take the current cache position.
static void place_player_group(int drawn_index)
{
    WORKER_SCOPE(WORKER_IN_PLACE);
    PlayerOrderGroup *group = &player_order[player_order_placed++];
    if (!pod_light_once) {
        relight_where = drawn_index >= 0 ? 3 : 2;
        // 18. Dezember (Punkt 61): on the helper thread, see pod_light_queue. relight_timing is 0 once a relight ran without the marker.
        const bool queue = pod_light_async && core3_helper_running() && (catalog_tick & 63) && !menu_models_scene
            && !preview_scene && !pod_branch_frame && !relight_timing && !render_pod_scope;
        relight_player_range(group->first, group->first + group->count, queue);
    }
    group->position = word(CACHE_XYZ_USED);
    group->generation = word(CACHE_FLUSHED);
    if (pod_branch_frame) fprintf(pod_branch_file, "pod_order_place tick=%u group=%u node=%u drawn_node=%d"
        " position=%u generation=%u\n", catalog_tick, player_order_placed - 1, group->node, drawn_index,
        group->position, group->generation);
}

// 08.94/08.95 diagnostic (marker legacy-mesh-trace): race meshes that stay on the old rdModel3_DrawMesh path, counted
// per mesh object, only in race scenes (08.94 counted every DrawMesh of the loaded race per scene node slot; the slots
// turned out to be refilled every frame, so they do not name objects). Run-to-run variation in the race
// (legacy_meshes 18-49 per frame, 58-66 ms on Boonta in 08.92-08.94) shows which objects switch to the old path.

void world_renderer_watch_partial_near(void)
{
    partial_near_watch = true;
}

// Partial opponent roots of the most recent scene, the camera position of the nearest one in the middle of the picture,
// their native meshes and the original draws skipped for them.
unsigned world_renderer_partial_near(float position[3], unsigned *meshes, unsigned *skipped)
{
    memcpy(position, partial_near, sizeof(partial_near));
    *meshes = partial_pod_meshes;
    *skipped = partial_pod_skipped;
    return partial_pod_roots;
}

bool world_renderer_partial_mesh(uint32_t mesh)
{
    // Meshes of opponent pods drawn in parts that stay native are not drawn again. rdModel3_DrawHNode queues the
    // meshes and the scene draws the queue later (SCENE_DRAIN_MODELS), outside the pod traversal (08.98 skipped
    // nothing while it checked the pod's stack range), so the set of this scene decides on its own.
    const bool skip = partial_native_count && partial_native_has(mesh);
    if (menu_trace_frame && menu_models_scene) fprintf(report, "menu_trace_draw mesh=%08" PRIx32 " skipped=%u\n", mesh, skip);
    if (!skip) return false;
    ++partial_pod_skipped;
    if (menu_models_scene) ++menu_stats.skipped_draws;
    return true;
}

void world_renderer_pod_node_skipped(uint32_t address, uint32_t stack)
{
    // DRAW_NODE with a non-empty x87 stack does not reach world_renderer_coarse_pod_root (race_tick.c).
    if (partial_pod_stack && stack < partial_pod_stack) trace_partial_node(address, stack, "fpu_skip", 0);
}

void world_renderer_legacy_mesh(uint32_t node, uint32_t model, uint32_t mesh)
{
    if (pod_branch_frame && mesh && branch_mesh_known(mesh)) {
        branch_mesh_path = original_player_frame ? "original" : "parts";
        trace_branch_mesh(mesh, mesh, NULL, false);
        branch_mesh_path = "walk";
    }
    // A native mesh of an opponent pod in parts that the original still draws (x87 stack not empty at the call).
    if (partial_native_count && partial_native_has(mesh)) ++partial_pod_double;
    if (partial_trace && partial_native_count && mesh) {
        Mesh header = {0};
        (void)read_world(mesh + 0x44, &header, sizeof(header));
        partial_trace_line("partial_trace tick=%u what=original_mesh node=%08" PRIx32 " mesh=%08" PRIx32
            " points=%u faces=%u\n", catalog_tick, node, mesh, header.point_count, header.face_count);
    }
    // Only race scenes (active), and only meshes that stay on the old path: called where world_renderer_old_mesh is.
    if (!legacy_mesh_trace || !loaded_race || !active || !mesh) return;
    if (legacy_mesh_load != loaded_race) {
        legacy_mesh_load = loaded_race;
        legacy_mesh_distinct = legacy_mesh_overflow = 0;
        legacy_mesh_scenes = frames;
        legacy_mesh_total = 0;
        memset(legacy_mesh_table, 0, sizeof(legacy_mesh_table));
    }
    ++legacy_mesh_total;
    unsigned slot = ((mesh >> 2) * UINT32_C(2654435761)) >> 21;
    for (unsigned probe = 0; probe < LEGACY_MESH_SLOTS; ++probe, slot = (slot + 1) & (LEGACY_MESH_SLOTS - 1)) {
        LegacyMesh *entry = &legacy_mesh_table[slot];
        if (entry->mesh == mesh) {
            ++entry->count;
            return;
        }
        if (entry->mesh) continue;
        if (legacy_mesh_distinct >= LEGACY_MESH_SLOTS * 3 / 4) break;
        ++legacy_mesh_distinct;
        entry->mesh = mesh;
        entry->placement = model;
        entry->count = 1;
        const uint32_t instance = word(SCENE_INSTANCE);
        const uint32_t base = instance ? word(instance + SCENE_NODES) : 0;
        entry->first_slot = base && node >= base && !((node - base) % SCENE_NODE_BYTES)
            ? (node - base) / SCENE_NODE_BYTES : UINT32_MAX;
        if (read_world(mesh, entry->name, 32))
            for (unsigned c = 0; c < 32 && entry->name[c]; ++c)
                if (entry->name[c] < 0x21 || entry->name[c] > 0x7e) entry->name[c] = '_';
        entry->name[32] = 0;
        read_world(mesh + 0x20, entry->words, sizeof(entry->words));
        Mesh header;
        if (read_world(mesh + 0x44, &header, sizeof(header))) {
            entry->vertex_count = header.point_count;
            entry->face_count = header.face_count;
        }
        return;
    }
    ++legacy_mesh_overflow;
}

static void report_legacy_meshes(void)
{
    if (!legacy_mesh_trace || !legacy_mesh_load) return;
    fprintf(report, "legacy_mesh_summary load=%u total=%" PRIu64 " distinct=%u overflow=%u scenes=%u\n", legacy_mesh_load,
        legacy_mesh_total, legacy_mesh_distinct, legacy_mesh_overflow, frames - legacy_mesh_scenes);
    for (unsigned rank = 0; rank < 80; ++rank) {
        LegacyMesh *best = NULL;
        for (unsigned i = 0; i < LEGACY_MESH_SLOTS; ++i)
            if (legacy_mesh_table[i].count && (!best || legacy_mesh_table[i].count > best->count)) best = &legacy_mesh_table[i];
        if (!best) break;
        fprintf(report, "legacy_mesh_object rank=%u count=%u mesh=%08" PRIx32 " placement=%08" PRIx32 " slot=%d"
            " name=%s w20=%08" PRIx32 " w24=%08" PRIx32 " w28=%08" PRIx32 " w2c=%08" PRIx32 " vertices=%u faces=%u\n",
            rank, best->count, best->mesh, best->placement, best->first_slot == UINT32_MAX ? -1 : (int)best->first_slot,
            best->name[0] ? best->name : "-", best->words[0], best->words[1], best->words[2], best->words[3],
            best->vertex_count, best->face_count);
        best->count = 0;
    }
}

static void menu_order_mesh(uint32_t node, uint32_t mesh)
{
    if (!menu_order_groups()) return;
    const uint32_t instance = word(SCENE_INSTANCE);
    const uint32_t base = instance ? word(instance + SCENE_NODES) : 0;
    const uint32_t index = base && node >= base ? (node - base) / SCENE_NODE_BYTES : SCENE_NODE_LIMIT;
    if (index < SCENE_NODE_LIMIT) menu_order_draw(index, mesh, word(CACHE_XYZ_USED), word(CACHE_FLUSHED), partial_native_has);
}

void world_renderer_scene_mesh(uint32_t node, uint32_t mesh)
{
    if (menu_models_scene) {
        ++menu_stats.original_draws;  // every rdModel3_DrawMesh of the scene, skipped ones included
        menu_order_mesh(node, mesh);
    }
    const bool native_order_pending = native_order_node != UINT32_MAX && !native_order_placed;
    if (player_order_placed >= player_order_count && !native_order_pending) return;
    const uint32_t instance = word(SCENE_INSTANCE);
    const uint32_t base = instance ? word(instance + SCENE_NODES) : 0;
    if (!base || node < base || (node - base) % SCENE_NODE_BYTES || (node - base) / SCENE_NODE_BYTES >= SCENE_NODE_LIMIT)
        return;
    const uint32_t index = (node - base) / SCENE_NODE_BYTES;
    if (native_order_pending && index >= native_order_node) place_native_order();
    while (player_order_placed < player_order_count && index >= player_order[player_order_placed].node)
        place_player_group((int)index);
}

// The scene list is drained: groups whose node came last go where the original appended them, before the HUD.
// CPU2 stopped in the middle of a picture (race_tick.c, stage B) and its draw commands are dropped: nothing of that scene may
// wait for a draw of the next one. Content left over switched the native renderer off for the whole race (09.69).
void world_renderer_abandon(void)
{
    pod_light_reset();
    native_mesh_count = coarse_pod_count = alpha_count = sky_count = 0;
    player_order_count = player_order_next = player_order_placed = player_order_original_draws = 0;
    player_pod_groups_out = glow_groups = 0;
    native_order_node = UINT32_MAX;
    native_order_placed = menu_order_live = false;
    opaque_submitted = true;
}

// 11.54: the picture read a page of the running tick (race_tick.c view_image). Whatever it took from the lists of triggers and animations
// is read again: prepare_track_tree looks at them only when their number changes.
void world_renderer_forget_registries(void)
{
    track_trigger_count = track_animation_count = UINT32_MAX;
}

static uint32_t scene_end_position, scene_end_generation;
static unsigned shadows_after_pod;

void world_renderer_scene_done(void)
{
    if (native_order_node != UINT32_MAX && !native_order_placed) place_native_order();
    while (player_order_placed < player_order_count) place_player_group(-1);
    scene_end_position = word(CACHE_XYZ_USED);
    scene_end_generation = word(CACHE_FLUSHED);
}

// The first draw after a menu scene comes out of rdCache_Flush, which empties the face list only after sending it: is there more in it
// than at the end of the scene?
static void menu_first_draw(void)
{
    menu_draw_due = false;
    const uint32_t faces = word(CACHE_FACES);
    menu_faces_after = word(CACHE_FLUSHED) == menu_end_flushed ? faces > menu_end_faces : faces != 0;
}

bool world_renderer_before_draw(Win32Device3 *device, bool depth_test, bool depth_write, bool blend, uint32_t texture,
    uint32_t vertex_buffer)
{
    if (menu_draw_due && !active) menu_first_draw();
    if (sky_count && !flush_sky(device)) return false;
    if (preview_draw_lines && preview_draw_lines <= 200) {
        fprintf(report, "preview_draw n=%u active=%u scene=%u pods=%u submitted=%u test=%u write=%u blend=%u texture=%08"
            PRIx32 "\n", preview_draw_lines++, active, preview_scene, coarse_pod_count, opaque_submitted, depth_test,
            depth_write, blend, texture);
    }
    if (preview_early_flush && preview_pending && coarse_pod_count && !opaque_submitted) {
        // 09.09: the original draws the pod's remaining parts (glow, binder) after this point; the native pod goes first
        // as the tree's opaque parts would, so the translucent parts stay on top.
        preview_pending = false;
        const bool was_active = active;
        active = false;
        const bool drew = world_renderer_flush(device);
        active = was_active;
        if (preview_draw_lines) fprintf(report, "preview_flush early active=%u drew=%u\n", was_active, drew);
        if (!drew) return false;
    }
    const bool submitted_before = opaque_submitted;
    const bool writes_depth = depth_test && depth_write;
    const bool native_track_before_depth = replay_cpu2_early_flush && general_course_track && cpu2_groups && depth_test;
    const bool pending = ((coarse_track_replaced || cpu2_groups) && native_mesh_count) || coarse_pod_count;
    const int native_order = pending ? native_order_state(vertex_buffer) : NATIVE_ORDER_FREE;
    // From 10.03 on a blended batch did not hold the native content outside the race, because of the beam. But every batch with an alpha
    // texture is blended (0x48dfe6), the sky as well: it came after the track and painted over everything behind its dome (Sunken City:
    // the city at the start line until the start signal). The broken beam came from the full face cache (10.19).
    const bool hold = native_order == NATIVE_ORDER_HOLD
        && !(outside_sky_late && (scene_original_pods || pods_outside_race) && blend && depth_test);
    if (active) {
        ++order_active_draws;
        order_active_blend += blend;
    }
    if (!active && !opaque_submitted && pending) {
        if (!hold && (native_order == NATIVE_ORDER_DUE || writes_depth || native_track_before_depth
                || (flush_on_depth_test && depth_test))) {
            order_flush_reason = writes_depth ? 1 : native_track_before_depth ? 3
                : flush_on_depth_test && depth_test ? 2 : 4;
            coarse_order_trigger = coarse_hud_pass ? 2 : 1;
            if (pod_branch_frame) fprintf(pod_branch_file, "native_flush tick=%u reason=%u after_draws=%u\n",
                catalog_tick, order_flush_reason, pod_branch_draws);
            if (!world_renderer_flush(device)) return false;
        } else {
            // An original draw ahead of the native opaque content.
            ++order_early_draws;
            order_early_test += depth_test;
            order_early_blend += blend;
            if (pod_branch_frame && pod_branch_early_lines < POD_BRANCH_EARLY_LINES) {
                ++pod_branch_early_lines;
                fprintf(pod_branch_file, "early_draw tick=%u n=%u test=%u write=%u blend=%u hud=%u texture=%08" PRIx32 "\n",
                    catalog_tick, order_early_draws, depth_test, depth_write, blend, coarse_hud_pass, texture);
            }
        }
    }
    if (!active && (coarse_track_replaced || coarse_pod_count || coarse_scene_drawn) && coarse_hud_pass) {
        if (opaque_submitted) ++coarse_overlay_after;
        else ++coarse_overlay_before;
    }
    if (!writes_depth || hold || world_renderer_flush(device)) {
        // 09.53: only a flush in the middle of the scene drains the queue; at the end of the scene (flush_alpha) the
        // queue stays behind the pod's last groups and the native translucent faces, as the HUD needs.
        if (!submitted_before && opaque_submitted && !hud_queue_end && native_done_hook
            && !native_done_hook(device, true)) return false;
        int32_t cache_index = -1;
        if (vertex_buffer == GOG_CACHE_VERTICES) {
            const uint32_t xyz = word(CACHE_XYZ_REF);
            if (xyz >= CACHE_XYZ_POOL && xyz < CACHE_XYZ_POOL + CACHE_XYZ_LIMIT * 12)
                cache_index = (int32_t)((xyz - CACHE_XYZ_POOL) / 12);
        }
        // In a menu a draw outside the face cache comes after the scene: panels and text lie over the models.
        const bool okay = flush_player_order(device, cache_index, menu_order_live && cache_index < 0, blend && depth_test && !depth_write);
        if (menu_order_live) menu_order_check(cache_index);
        if (!active && opaque_submitted) ++player_order_original_draws;
        return okay;
    }
    return false;
}

bool world_renderer_drew_early(void)
{
    return order_active_draws != 0;
}

bool world_renderer_draw_traced(void)
{
    return pod_branch_frame && !active && pod_branch_draws < 160;
}

// Diagnostic (pod-branch-trace): every original draw of a photo frame with its state and depth range.
void world_renderer_trace_draw(const VitaGraphicsState *state, const VitaGraphicsVertex *vertices, unsigned count,
    unsigned elements, bool worker)
{
    if (!pod_branch_frame || active || pod_branch_draws >= 160) return;
    ++pod_branch_draws;
    float z0 = INFINITY, z1 = -INFINITY, w0 = INFINITY, w1 = -INFINITY;
    float x0 = INFINITY, x1 = -INFINITY, y0 = INFINITY, y1 = -INFINITY;
    for (unsigned i = 0; vertices && i < count; ++i) {
        z0 = fminf(z0, vertices[i].z);
        z1 = fmaxf(z1, vertices[i].z);
        w0 = fminf(w0, vertices[i].reciprocal_w);
        w1 = fmaxf(w1, vertices[i].reciprocal_w);
        x0 = fminf(x0, vertices[i].x);
        x1 = fmaxf(x1, vertices[i].x);
        y0 = fminf(y0, vertices[i].y);
        y1 = fmaxf(y1, vertices[i].y);
    }
    const uint32_t color = vertices && count ? vertices[0].diffuse : 0;
    unsigned alpha_low = 255, alpha_high = 0;
    for (unsigned i = 0; vertices && i < count; ++i) {
        const unsigned alpha = vertices[i].diffuse >> 24;
        alpha_low = alpha < alpha_low ? alpha : alpha_low;
        alpha_high = alpha > alpha_high ? alpha : alpha_high;
    }
    const uint32_t xyz = word(CACHE_XYZ_REF);
    const int cache_index = xyz >= CACHE_XYZ_POOL && xyz < CACHE_XYZ_POOL + CACHE_XYZ_LIMIT * 12
        ? (int)((xyz - CACHE_XYZ_POOL) / 12) : -1;
    fprintf(pod_branch_file, "draw tick=%u n=%u cache=%d generation=%u native_done=%u hud=%u test=%u write=%u func=%u blend=%u src=%u dst=%u"
        " alpha=%u texture=%08" PRIx32 " vertices=%u elements=%u worker=%u z=%.6f..%.6f rhw=%.5f..%.5f"
        " x=%.0f..%.0f y=%.0f..%.0f color0=%08" PRIx32 " a=%u..%u fog=%.0f..%.0f\n", catalog_tick, pod_branch_draws, cache_index,
        word(CACHE_FLUSHED), opaque_submitted,
        coarse_hud_pass, state->depth_test, state->depth_write, state->depth_func, state->blend, state->src_blend,
        state->dst_blend, state->alpha_func, state->texture, count, elements, worker, (double)z0, (double)z1,
        (double)w0, (double)w1, (double)x0, (double)x1, (double)y0, (double)y1, color, alpha_low, alpha_high,
        (double)state->fog_start, (double)state->fog_end);
}

void world_renderer_draw_end(void)
{
    if (native_order_node != UINT32_MAX && (catalog_tick <= 4 || !(catalog_tick & 255)))
        fprintf(report, "world_native_order_frame tick=%u node=%u position=%u generation=%u placed=%u held_draws=%u\n",
            catalog_tick, native_order_node, native_order_position, native_order_generation, native_order_placed,
            native_order_holds);
    native_order_holds = 0;
    if (pod_relight.frames && !(catalog_tick & 127)) {
        fprintf(report, "world_opponent_light tick=%u meshes=%u us=%" PRIu64 " queued=%u usual=%u failed=%u\n", catalog_tick, opponent_relit,
            opponent_relight_us, opponent_queued, usual_light_pictures, usual_light_failed);
        // 11.21 (Punkt 61): the pod meshes' records (PodMemo) and retain()'s search for pod meshes (slots per lookup); every 1024th
        // tick also the occupied cache slots.
        unsigned used = 0;
        if (!(catalog_tick & 1023)) for (unsigned i = 0; i < cache_slots; ++i) used += cache[i].source != 0;
        fprintf(report, "world_pod_stage tick=%u mode=%s hits=%u misses=%u stored=%u full=%u checks=%u mismatches=%u"
            " lookups=%" PRIu64 " probes_per_lookup=%.2f probes_most=%u cache_used=%u epoch=%" PRIu32 " twin_hits=%u refusal_hits=%u"
            " light_mode_skips=%u light_mode_checks=%u light_mode_mismatches=%u transforms_skipped=%u"
            " cache_slots=%u cache_refused=%u cache_farthest=%u\n",
            catalog_tick, pod_stage_memo ? "memo" : "old", pod_memo_stats.hits, pod_memo_stats.misses, pod_memo_stats.stored,
            pod_memo_stats.full, pod_memo_stats.checks, pod_memo_stats.mismatches, pod_probes.lookups,
            pod_probes.lookups ? (double)pod_probes.probes / (double)pod_probes.lookups : 0.0, pod_probes.most, used, cache_epoch,
            pod_memo_stats.twin_hits, pod_memo_stats.refusal_hits, pod_light_mode_stats.skips, pod_light_mode_stats.checks,
            pod_light_mode_stats.mismatches, pod_transforms_skipped, cache_slots, cache_refused, cache_farthest);
        if (pod_walk_timing)
            fprintf(report, "world_pod_walk_timing tick=%u frames=%u opponent_walk_us=%.1f own_walk_us=%.1f opponent_light_us=%.1f"
                " opponent_finish_us=%.1f opponent_calls=%.2f\n", catalog_tick, pod_relight.frames,
                (double)pod_walk_us[0] / pod_relight.frames, (double)pod_walk_us[1] / pod_relight.frames,
                (double)opponent_relight_us / pod_relight.frames, (double)opponent_finish_us / pod_relight.frames,
                (double)opponent_calls / pod_relight.frames);
        fprintf(report, "world_pod_light tick=%u frames=%u meshes=%u vertices=%u twins=%u shared=%u failed=%u"
            " walk=%u scene_end=%u placed=%u us_per_frame=%.3f upload_us_per_frame=%.3f corner_builds=%u"
            " corner_checks=%u corner_mismatches=%u\n", catalog_tick,
            pod_relight.frames, pod_relight.meshes, pod_relight.vertices, pod_relight.twins, pod_relight.shared,
            pod_relight.failed, pod_relight.where[0], pod_relight.where[2], pod_relight.where[3],
            (double)pod_relight.us / pod_relight.frames, (double)pod_relight.upload_us / pod_relight.frames, light_corner_builds,
            light_corner_checks, light_corner_mismatches);
        fprintf(report, "pod_light_table tick=%u pictures=%u drawn=%u differs=%u slot=%" PRIu32 " lamps=%" PRIu32 "\n", catalog_tick,
            pod_light_table.pictures, pod_light_table.drawn, pod_light_table.differs, word(LIGHT_NUMBER), word(LIGHT_LAMPS));
        if (pod_light_stats.jobs || pod_light_stats.fallbacks)
            fprintf(report, "world_pod_light_async tick=%u core=%d frames=%u jobs=%u helper=%u own=%u fallbacks=%u waits=%u"
                " wait_us_per_frame=%.1f overtaken=%u corners=%u failed=%u dropped=%u checks=%u check_mismatches=%u\n", catalog_tick,
                core3_helper_core(), pod_light_stats.frames, pod_light_stats.jobs, atomic_load(&pod_light_helper_jobs),
                pod_light_stats.own_jobs, pod_light_stats.fallbacks, pod_light_stats.waits,
                pod_light_stats.frames ? (double)pod_light_stats.wait_us / pod_light_stats.frames : 0.0, pod_light_stats.overtaken,
                pod_light_stats.corners, pod_light_stats.failed, pod_light_stats.dropped, pod_light_stats.checks,
                pod_light_stats.check_mismatches);
        if (relight_timing > 0)
            fprintf(report, "world_pod_light_phases tick=%u frames=%u header_twin_us=%.1f light_us=%.1f corners_us=%.1f"
                " colours_us=%.1f upload_us=%.1f\n", catalog_tick, pod_relight.frames,
                (double)relight_phase_us[0] / pod_relight.frames, (double)relight_phase_us[1] / pod_relight.frames,
                (double)relight_phase_us[2] / pod_relight.frames, (double)relight_phase_us[3] / pod_relight.frames,
                (double)relight_phase_us[4] / pod_relight.frames);
    }
    if (light_probe.probes && !(catalog_tick & 127)) {
        const float *m = light_probe.worst_mine, *o = light_probe.worst_original;
        fprintf(report, "world_pod_light_probe tick=%u probes=%u failed=%u,%u,%u,%u cached_off_meshes=%u cached_worst=%.6f"
            " vertices=%u off=%u mean=%.6f worst=%.6f"
            " mesh=%08" PRIx32 " vertex=%u at=%u mine=%.4f,%.4f,%.4f,%.4f original=%.4f,%.4f,%.4f,%.4f\n",
            catalog_tick, light_probe.probes, light_probe.failed, light_probe.fail_points, light_probe.fail_map,
            light_probe.fail_calc, light_probe.cached_off, light_probe.cached_worst,
            light_probe.vertices, light_probe.off_vertices,
            light_probe.sum / light_probe.vertices, light_probe.worst, light_probe.worst_mesh,
            light_probe.worst_vertex, light_probe.worst_tick, m[0], m[1], m[2], m[3], o[0], o[1], o[2], o[3]);
    }
    if (player_order_count) ++player_order_frames;
    if (player_cache_order && player_order_count && !(catalog_tick & 511)) {
        fprintf(report, "world_pod_order tick=%u frames=%u groups=%u in_cache=%u after_cache=%u at_end=%u dropped=%u"
            " hud_native=%u/%u hud_end=%u/%u hud_after_pod=%u misplaced=%u ahead=%u shadow_after_pod=%u\n",
            catalog_tick, player_order_frames, player_order_count, player_order_reasons[PLAYER_ORDER_CACHE],
            player_order_reasons[PLAYER_ORDER_FLUSHED], player_order_reasons[PLAYER_ORDER_END], player_order_reasons[0],
            hud_queue_native_frames, hud_queue_native_batches, hud_queue_end_frames, hud_queue_end_batches,
            hud_queue_after_pod, misplaced_sprites, player_order_reasons[PLAYER_ORDER_AHEAD], shadows_after_pod);
    }
    if (pod_branch_file && (pod_branch_frame || !(catalog_tick & 31)) && (coarse_pod_count || coarse_scene_drawn)) {
        fprintf(pod_branch_file, "order tick=%u traced=%u active_draws=%u active_blend=%u early_draws=%u early_test=%u"
            " early_blend=%u flush_reason=%u pod_meshes=%u player_meshes=%u player_groups=%u player_flushed=%u\n",
            catalog_tick, pod_branch_frame, order_active_draws, order_active_blend, order_early_draws, order_early_test,
            order_early_blend, order_flush_reason, coarse_pod_count, coarse_player_count, player_order_count,
            player_order_next);
        if (pod_branch_frame) fflush(pod_branch_file);
    }
    if ((coarse_track_replaced || coarse_scene_drawn) && catalog_tick <= 128
        && (coarse_player || hybrid_player || early_world_order)) {
        fprintf(report, "world_coarse_order tick=%u hud_before_world=%u hud_after_world=%u trigger=%u\n",
            catalog_tick, coarse_overlay_before, coarse_overlay_after, coarse_order_trigger);
    }
}

// Point 22 (09.58): the original gives every model face the fog flag of the scene (0x48f954) and Direct3D fogs it by depth.
// Native meshes take the same flag and the device's current fog.
static void read_scene_fog(const Win32Device3 *device)
{
    static VitaGraphicsState reported;
    static unsigned lines;
    scene_fog = (VitaGraphicsState){0};
    if (word(SCENE_FACE_FLAGS) & 0x100) win32_draw_fog(device, &scene_fog);
    if (scene_fog.fog_color == reported.fog_color && scene_fog.fog_start == reported.fog_start
        && scene_fog.fog_end == reported.fog_end) return;
    reported = scene_fog;
    if (lines < 400) {
        ++lines;
        fprintf(report, "world_fog_change load=%u tick=%u color=%06" PRIx32 " start=%.1f end=%.1f\n", loaded_race,
            catalog_tick, scene_fog.fog_color, (double)scene_fog.fog_start, (double)scene_fog.fog_end);
    }
}

static VitaGraphicsState fogged(VitaGraphicsState state)
{
    state.fog_color = scene_fog.fog_color;
    state.fog_start = scene_fog.fog_start;
    state.fog_end = scene_fog.fog_end;
    return state;
}

static bool draw_fogged_mesh(const NativeMesh *mesh)
{
    const VitaGraphicsState state = fogged(mesh->state);
    return vita_graphics_draw_mesh(draw->graphics, &state, 640, 480, &mesh->buffer, &mesh->view);
}

// The sky of this scene, ahead of everything else in it.
static bool flush_sky(Win32Device3 *device)
{
    static RenderPodDraw packets[SKY_MESHES];
    const unsigned count = sky_count;
    if (!count) return true;
    sky_count = 0;
    read_scene_fog(device);
    bool okay = true;
    for (unsigned i = 0; i < count; ++i) {
        packets[i] = (RenderPodDraw){fogged(sky_meshes[i].state), sky_meshes[i].buffer, sky_meshes[i].view};
        draw->drawn_triangles += sky_meshes[i].elements / 3;
        if (!render_thread_producer()) okay = draw_fogged_mesh(&sky_meshes[i]) && okay;
    }
    if (render_thread_producer())
        okay = render_thread_run((RenderCommand){.operation = RENDER_POD_BATCH, .graphics = draw->graphics, .width = 640, .height = 480,
            .pixels = packets, .count = count});
    draw->drawn_batches += count;
    frame.draws += count;
    frame.submit_errors += !okay;
    device->scene_changed = true;
    return okay;
}

static bool flush_coarse_pods(Win32Device3 *device)
{
    if (!coarse_pod_count) return true;
    if (pod_light_prepared) {
        // 11.21: the opponents' colours from the helper (relight_opponents); the own pod's groups take theirs in flush_player_group.
        const uint64_t began = pod_walk_timing ? sceKernelGetSystemTimeWide() : 0;
        for (unsigned i = 0; i < coarse_pod_count && i < COARSE_POD_MESHES; ++i)
            if (pod_light_job_of[i] && !coarse_pod_meshes[i].deferred) pod_light_finish(i);
        if (began) opponent_finish_us += sceKernelGetSystemTimeWide() - began;
    }
    read_scene_fog(device);
    const bool threaded = render_thread_producer();
    unsigned pod_draws = 0, pod_errors = 0, player_draws = 0;
    for (unsigned i = 0; i < coarse_pod_count; ++i) {
        const NativeMesh *mesh = &coarse_pod_meshes[i];
        if (mesh->deferred) continue;
        if (render_pod_scope) {
            render_pod_sources[i] = (RenderPodSource){fogged(mesh->state), mesh->buffer, mesh->pose};
        } else if (threaded) {
            render_pods[pod_draws] = (RenderPodDraw){fogged(mesh->state), mesh->buffer, mesh->view};
        } else if (!draw_fogged_mesh(mesh)) {
            ++pod_errors;
            continue;
        }
        draw->drawn_triangles += mesh->elements / 3;
        ++pod_draws;
        player_draws += mesh->player;
    }
    bool queued = true;
    if (render_pod_scope) {
        const RenderPodHierarchy input = {.poses = render_pod_poses, .meshes = render_pod_sources,
            .pose_count = render_pod_pose_count, .mesh_count = coarse_pod_count, .camera = camera,
            .scene = catalog_tick, .generation = loaded_race};
        queued = render_thread_pod_hierarchy(draw->graphics, &input);
    } else if (threaded && pod_draws) {
        queued = render_thread_run((RenderCommand){.operation = RENDER_POD_BATCH, .graphics = draw->graphics,
            .width = 640, .height = 480, .pixels = render_pods, .count = pod_draws});
    }
    if (!queued) {
        pod_errors += pod_draws;
        pod_draws = player_draws = 0;
    }
    draw->drawn_batches += pod_draws;
    device->scene_changed |= pod_draws != 0;
    // 10.50: in the menu models only the first ones and errors (one line per picture otherwise).
    if (coarse_pod_count && (!menu_models_flushing || menu_models_flushes < 4 || pod_errors))
        fprintf(report, "world_coarse_pod_draws tick=%u draws=%u errors=%u player=%u opponents=%u\n",
        catalog_tick, pod_draws, pod_errors, player_draws, pod_draws - player_draws);
    if (pod_leaf_groups) fprintf(report, "world_pod_leaf_draw tick=%u groups=%u cached_meshes=%u omitted_mesh_packets=%u triangles=%u errors=%u\n",
        catalog_tick, pod_leaf_groups, pod_leaf_cached_meshes, pod_leaf_removed, pod_leaf_triangles, pod_errors);
    coarse_pod_count = 0;
    coarse_scene_drawn = true;
    frame.draws += pod_draws;
    frame.submit_errors += pod_errors;
    return pod_errors == 0;
}

static bool flush_player_group(Win32Device3 *device, const PlayerOrderGroup *group)
{
    if (pod_light_prepared) pod_light_finish_group(group);
    const bool threaded = render_thread_producer();
    unsigned draws = 0, errors = 0;
    for (unsigned i = group->first; i < group->first + group->count; ++i) {
        const NativeMesh *mesh = &coarse_pod_meshes[i];
        if (threaded) {
            render_pods[draws] = (RenderPodDraw){fogged(mesh->state), mesh->buffer, mesh->view};
        } else if (!draw_fogged_mesh(mesh)) {
            ++errors;
            continue;
        }
        draw->drawn_triangles += mesh->elements / 3;
        ++draws;
    }
    if (threaded && draws && !render_thread_run((RenderCommand){.operation = RENDER_POD_BATCH,
            .graphics = draw->graphics, .width = 640, .height = 480, .pixels = render_pods, .count = draws})) {
        errors += draws;
        draws = 0;
    }
    draw->drawn_batches += draws;
    device->scene_changed |= draws != 0;
    frame.draws += draws;
    frame.submit_errors += errors;
    return errors == 0;
}

// Draws the own pod's deferred groups whose place in the game's face cache has come. cache_index is the cache
// vertex position of the last face in the original batch about to be drawn, or -1 for other draws.
static bool flush_player_order(Win32Device3 *device, int32_t cache_index, bool end, bool translucent)
{
    if (active || !opaque_submitted || player_order_next >= player_order_count) return true;
    const uint32_t generation = word(CACHE_FLUSHED);
    bool okay = true;
    while (player_order_next < player_order_count) {
        const PlayerOrderGroup *group = &player_order[player_order_next];
        unsigned reason;
        if (end) reason = PLAYER_ORDER_END;
        else if (group->generation != generation) reason = PLAYER_ORDER_FLUSHED;
        else if (cache_index >= 0 && (uint32_t)cache_index >= group->position) reason = PLAYER_ORDER_CACHE;
        else if (translucent && cache_index >= 0 && player_pod_groups_out && !group->glow && player_order_next < player_order_placed
            && !pod_beam_original && !menu_order_live) reason = PLAYER_ORDER_AHEAD;
        else break;
        if (pod_branch_frame) fprintf(pod_branch_file, "pod_order_flush tick=%u group=%u reason=%u cache_index=%d"
            " position=%u original_draws=%u\n", catalog_tick, player_order_next, reason, (int)cache_index,
            group->position, player_order_original_draws);
        if (!menu_order_live) ++player_order_reasons[reason];
        else menu_stats.order_end += reason == PLAYER_ORDER_END;
        okay = flush_player_group(device, group) && okay;
        player_pod_groups_out += !group->glow;
        ++player_order_next;
    }
    return okay;
}

void world_renderer_set_native_done(bool (*hook)(Win32Device3 *device, bool all))
{
    native_done_hook = hook;
}

void world_renderer_cache_position(uint32_t vertex_buffer, int32_t *index, uint32_t *generation)
{
    *index = -1;
    *generation = word(CACHE_FLUSHED);
    if (vertex_buffer != GOG_CACHE_VERTICES) return;
    const uint32_t xyz = word(CACHE_XYZ_REF);
    if (xyz >= CACHE_XYZ_POOL && xyz < CACHE_XYZ_POOL + CACHE_XYZ_LIMIT * 12)
        *index = (int32_t)((xyz - CACHE_XYZ_POOL) / 12);
}

// 17. Dezember: a blended draw of the scene (not the HUD, which comes after scene_end_position) while a pod group is already out.
// On the near plane it is a ground shadow on top of the pod; win32_draw.c checks the vertices and calls note_shadow. The older
// counter hud_after_pod only sees the near plane queue. CACHE_XYZ_USED runs three vertices ahead of the place of a draw (10.91: the
// first HUD draw of every picture counted as a shadow).
bool world_renderer_shadow_suspect(uint32_t vertex_buffer)
{
    int32_t index;
    uint32_t generation;
    if (!player_pod_groups_out || menu_order_live) return false;  // menus: menu_order_check
    world_renderer_cache_position(vertex_buffer, &index, &generation);
    return index >= 0 && generation == scene_end_generation && (uint32_t)index + 3 <= scene_end_position;
}

void world_renderer_note_shadow(void)
{
    ++shadows_after_pod;
}

// The pod group comes before the face cache position (an earlier cache generation or an earlier place).
static bool player_group_before(const PlayerOrderGroup *group, int32_t index, uint32_t generation)
{
    if (group->generation != generation) return (int32_t)(generation - group->generation) > 0;
    return index >= 0 && (uint32_t)index >= group->position;
}

bool world_renderer_pod_after(int32_t index, uint32_t generation)
{
    if (active || !opaque_submitted || player_order_next >= player_order_placed) return false;
    return !player_group_before(&player_order[player_order_placed - 1], index, generation);
}

bool world_renderer_pods_before(Win32Device3 *device, int32_t index, uint32_t generation)
{
    if (active || !opaque_submitted) return true;
    bool okay = true;
    while (player_order_next < player_order_placed
        && player_group_before(&player_order[player_order_next], index, generation)) {
        if (pod_branch_frame) fprintf(pod_branch_file, "pod_order_flush tick=%u group=%u reason=%u cache_index=%d"
            " position=%u original_draws=%u hud=1\n", catalog_tick, player_order_next, PLAYER_ORDER_CACHE, (int)index,
            player_order[player_order_next].position, player_order_original_draws);
        ++player_order_reasons[PLAYER_ORDER_CACHE];
        okay = flush_player_group(device, &player_order[player_order_next]) && okay;
        player_pod_groups_out += !player_order[player_order_next].glow;
        ++player_order_next;
    }
    return okay;
}

bool world_renderer_pod_covers(int32_t index, uint32_t generation)
{
    return index >= 0 && player_order_placed && !player_group_before(&player_order[player_order_placed - 1], index, generation);
}

void world_renderer_note_misplaced(unsigned batches)
{
    misplaced_sprites += batches;
}

void world_renderer_note_hud_queue(unsigned batches, bool at_native)
{
    if (!batches) return;
    if (at_native) {
        ++hud_queue_native_frames;
        hud_queue_native_batches += batches;
        return;
    }
    ++hud_queue_end_frames;
    hud_queue_end_batches += batches;
    // Near-plane sprites drawn after a group of the own pod lie on top of it (the shadow until 09.52).
    if (player_pod_groups_out && !menu_order_live) ++hud_queue_after_pod;
}

static bool submit_world_draws(const VitaWorldDraw *draws, unsigned count, unsigned *meshes, unsigned *faces)
{
    if (!count) return true;
    const VitaWorldProjection *view = &scene_plan.packet_projection;
    if (render_thread_producer())
        return render_thread_run((RenderCommand){.operation = RENDER_WORLD_BATCH,
            .graphics = draw->graphics, .width = 640, .height = 480, .pixels = draws,
            .world_projection = *view, .count = count,
            .world_scene = scene_plan.scene_id, .world_tick = scene_plan.tick});
    bool drawn = true;
    vita_graphics_world_batch_begin(draw->graphics, 640, 480, view);
    for (unsigned i = 0; i < count; ++i) {
        if (vita_graphics_world_batch_mesh(draw->graphics, &draws[i].state, 640, 480, &draws[i].mesh, view->direct_gxm)) {
            ++*meshes;
            *faces += draws[i].mesh.count / 3;
        } else drawn = false;
    }
    vita_graphics_world_batch_end(draw->graphics);
    return drawn;
}

bool world_renderer_flush(Win32Device3 *device)
{
    if (sky_count && !flush_sky(device)) return false;
    if ((!native_mesh_count && !coarse_pod_count) || active || opaque_submitted) return true;

    const uint64_t started = diagnostic_clock();
    finish_catalog_scene();
    if (!native_mesh_count && coarse_pod_count) {
        const bool drew = flush_coarse_pods(device);
        opaque_submitted = true;
        frame.submission_us += diagnostic_clock() - started;
        report_frame();
        return drew;
    }
    read_scene_fog(device);
    if (catalog_scene) {
        // The opaque ones from the front, those with holes from the back of the array, both in the order of the tree.
        unsigned opaque = 0, holes = 0, hole_faces = 0;
        for (unsigned i = 0; i < native_mesh_count; ++i) holes += cutout_state(&native_mesh[i].state);
        unsigned next_hole = native_mesh_count - holes;
        for (unsigned i = 0; i < native_mesh_count; ++i) {
            const NativeMesh *mesh = &native_mesh[i];
            const bool cutout = cutout_state(&mesh->state);
            VitaWorldDraw *const packet = &ordered_world[cutout ? next_hole++ : opaque++];
            *packet = planned_world[mesh->catalog_index];
            packet->state = fogged(packet->state);
            packet->state.texture = mesh->state.texture;
            if (replay_cpu2_two_sided) packet->state.cull = 1;
            draw->drawn_triangles += mesh->elements / 3;
            if (cutout) hole_faces += mesh->elements / 3;
            frame.raw_draws += mesh->raw;
        }
        unsigned submitted_meshes = 0, submitted_faces = 0;
        bool queued = submit_world_draws(ordered_world, opaque, &submitted_meshes, &submitted_faces);
        if (cpu2_groups) {
            fprintf(report, "world_cpu2_submit tick=%u groups=%u mesh_packets=%u drawn_meshes=%u drawn_faces=%u"
                " order_hash=%08" PRIx32 " old_opaque_faces=%u old_alpha_faces=%u queued=%u cutout_packets=%u cutout_faces=%u\n",
                catalog_tick, cpu2_groups, native_mesh_count, submitted_meshes, submitted_faces, scene_group_hash,
                frame.old_opaque_faces, frame.old_alpha_faces, queued, holes, hole_faces);
        }
        device->scene_changed |= queued;
        frame.submit_errors += !queued;
        queued = flush_coarse_pods(device) && queued;
        if (holes) {
            const bool drew = submit_world_draws(ordered_world + opaque, holes, &submitted_meshes, &submitted_faces);
            frame.submit_errors += !drew;
            queued = drew && queued;
        }
        draw->drawn_batches += native_mesh_count;
        frame.draws += native_mesh_count;
        frame.queued_bytes += native_mesh_count * sizeof(*ordered_world)
            + (1 + (opaque && holes)) * sizeof(scene_plan.packet_projection);
        opaque_submitted = true;
        native_mesh_count = 0;
        frame.submission_us += diagnostic_clock() - started;
        report_frame();
        return queued;
    }
    for (unsigned i = 0; i < native_mesh_count; ++i) {
        if (!native_mesh[i].bypassed || native_mesh[i].translucent) continue;
        frame.queued_bytes += sizeof(native_mesh[i]) + native_mesh[i].colors * sizeof(scene_colors[0]);
        if (native_mesh[i].colors && !vita_graphics_update_mesh_colors(&native_mesh[i].buffer,
                scene_colors + native_mesh[i].first_color, native_mesh[i].colors)) {
            ++frame.submit_errors;
            continue;
        }
        const VitaGraphicsState state = fogged(native_mesh[i].state);
        if (!vita_graphics_draw_mesh(draw->graphics, &state, 640, 480,
                &native_mesh[i].buffer, &native_mesh[i].view)) {
            ++frame.submit_errors;
            continue;
        }
        device->scene_changed = true;
        ++draw->drawn_batches;
        draw->drawn_triangles += native_mesh[i].elements / 3;
        ++frame.draws;
        frame.raw_draws += native_mesh[i].raw;
    }
    opaque_submitted = true;
    frame.submission_us += diagnostic_clock() - started;
    if (!alpha_count) {
        native_mesh_count = 0;
        report_frame();
    }
    return frame.submit_errors == 0;
}

static int compare_alpha(const void *left, const void *right)
{
    const AlphaFace *a = left, *b = right;
    if (a->depth != b->depth) return a->depth > b->depth ? -1 : 1;
    return (int)a->order - (int)b->order;
}

bool world_renderer_flush_alpha(Win32Device3 *device)
{
    if (!world_renderer_flush(device)) return false;
    // 09.53: queued near-plane sprites ahead of a deferred pod group (the shadow) go out between the pod's groups.
    if (!active && !hud_queue_end && native_done_hook && !native_done_hook(device, false)) return false;
    if (active || !alpha_count) return flush_player_order(device, -1, true, false);
    if (!flush_player_order(device, -1, true, false)) return false;

    const uint64_t started = diagnostic_clock();
    qsort(alpha_faces, alpha_count, sizeof(alpha_faces[0]), compare_alpha);
    unsigned last = MAX_NATIVE_MESHES;
    for (unsigned i = 0; i < alpha_count; ++i) {
        const AlphaFace *face = &alpha_faces[i];
        const unsigned k = face->packet;
        if (k != last) {
            frame.queued_bytes += sizeof(native_mesh[k]) + native_mesh[k].colors * sizeof(scene_colors[0]);
            if (!vita_graphics_update_mesh_colors(&native_mesh[k].buffer,
                    scene_colors + native_mesh[k].first_color, native_mesh[k].colors)) {
                ++frame.submit_errors;
                break;
            }
            last = k;
        }
        const VitaGraphicsState state = fogged(native_mesh[k].state);
        if (!vita_graphics_draw_mesh_range(draw->graphics, &state, 640, 480,
                &native_mesh[k].buffer, &native_mesh[k].view, face->first, face->elements)) {
            ++frame.submit_errors;
            break;
        }
        device->scene_changed = true;
        ++draw->drawn_batches;
        draw->drawn_triangles += face->elements / 3;
        ++frame.draws;
        ++frame.alpha_draws;
    }
    native_mesh_count = alpha_count = 0;
    frame.submission_us += diagnostic_clock() - started;
    report_frame();
    return frame.submit_errors == 0;
}

static void report_frame(void)
{
    if (++frames > 150 && frames % 256) return;
    fprintf(report, "world_native load=%u frame=%u candidates=%u adopted=%u culled=%u fallback=%u missing=%u"
        " unsupported=%u lod=%u transforms=%u visits=%u draws=%u state_bytes=%" PRIu32 " resident_bytes=%" PRIu32 " capacity=%u"
        " bypassed_groups=%u old_groups=%u bypassed_meshes=%u fallback_meshes=%u track_nodes=%u pod_nodes=%u other_nodes=%u old_pods=%u old_effects=%u"
        " camera_us=%" PRIu64 " traversal_us=%" PRIu64 " elapsed_us=%" PRIu64 " submit_us=%" PRIu64
        " submitted_bytes=%" PRIu32 " raw_draws=%u alpha_draws=%u submitted_groups=%u submit_errors=%u"
        " old_opaque_faces=%u old_alpha_faces=%u\n",
        loaded_race, frames, frame.candidates, frame.adopted, frame.culled, frame.fallback,
        frame.missing, frame.unsupported, frame.lod, frame.transform, frame.visits, frame.draws, (uint32_t)frame.state_bytes,
        (uint32_t)resident_bytes, frame.capacity, frame.bypassed_groups, frame.old_groups, frame.bypassed_meshes,
        frame.fallback_meshes, frame.track_nodes, frame.pod_nodes, frame.other_nodes, frame.old_pods, frame.old_effects, frame.camera_us,
        frame.traversal_us, frame.preparation_us, frame.submission_us, (uint32_t)frame.queued_bytes, frame.raw_draws, frame.alpha_draws, frame.submitted_groups, frame.submit_errors,
        frame.old_opaque_faces, frame.old_alpha_faces);
}
