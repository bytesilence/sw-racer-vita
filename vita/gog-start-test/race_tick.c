#include "race_tick.h"
#include "thread_load.h"
#include "race_view_serial.h"
#if VITA_GOG_RACE_PLAY
#include "unicorn_ledger.h"
#endif
#if VITA_GOG_NATIVE
#include "race_native.h"
#include "race_native_worker.h"
#include "menu_text.h"
#include "minimap_points.h"
#include "model_animation.h"
#include "spline_hits.h"
#include "stat_clock.h"
#include "scene_walk.h"
#include "tree_walk.h"
#include "frame_image.h"
#if VITA_GOG_FRAME_GAP
#include "frame_gap.h"
#endif
#include "load_paths.h"
#include "core3_helper.h"
#include "worker_samples.h"
#endif
#include "race_scene_model.h"
#include "race_scene_hud.h"
#include "race_scene_world_mesh.h"
#if VITA_GOG_RACE_PLAY
#include "gog_start.h"
#include "static_track.h"
#include "texture_order.h"
#include "texture_watch.h"
#include "vertex_light.h"
#include "world_renderer.h"
#include "wide_view.h"
#include "win32_draw.h"
#include "spline_matrix_live.h"
#include "menu_quad.h"
#include "hud_sprite_cache.h"
#if VITA_GOG_COLLISION_LIVE
#include "collision_live.h"
#endif
#endif
#if VITA_GOG_SCENE_BLOCK_PAGES
#include "race_scene_dispatch_cpu.h"
#else
#include "race_tick_cpu.h"
#endif
#if VITA_GOG_RACE_PLAY
#include "scene_tick_probe.h"
#include "render_thread.h"
#endif
#if VITA_GOG_RACE_PLAY
#include "win32_audio.h"
#endif
#if VITA_GOG_RACE_SCENE
#include "mesh_face_batch.h"
#include "mesh_transform.h"
#include "world_cull.h"
#endif
#if VITA_GOG_RACE_HUD || VITA_GOG_RACE_LIST
#include "race_drive.h"
#include "text_entry.h"
#endif
#if VITA_GOG_RACE_LIST
#include "face_pack.h"
#include "face_pack_live.h"
#endif

#include <float.h>
#include <inttypes.h>
#include <malloc.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <psp2/kernel/processmgr.h>
#if VITA_GOG_RACE_PLAY
#include <psp2/io/fcntl.h>
#endif
#include <psp2/kernel/threadmgr.h>
#include <psp2/ctrl.h>
#include <unicorn/x86.h>
#include <unicorn/vita-profile.h>
#include "guest_function_starts.h"

enum { REGIONS = 128, ADDRESS_CACHE = 128, CALL_DEPTH = 192, INITIAL_REFERENCE = 8,
    MAX_BLOCKS = 2500000, FLAGS = 0x08d5, FP_COMPARE = 0x4700, FP_TOP = 0x3800,
    CR0_NATIVE_EXCEPTIONS = 0x20, FP_EXCEPTION_PENDING = 0x80,
    FP_ROUND_TO_ZERO = 0x0c00, FTOL = 0x0049ed20,
    FTOL_CHECKS = 32, BRIDGE_SITES = 128, TICK_START = 0x00445991, TICK_END = 0x00445a05,
    BOUNDED_MESH = 0x0044cc23, BOUNDED_MESH_NEXT = 0x0044ce79, SCENE_BOUNDS_ENABLED = 0x004c3b98,
    BOUNDED_GROUP = 0x0044ca6d, BOUNDED_GROUP_DONE = 0x0044ce9b,
    TRACK_RECORD_DRAW = 0x0048f180, TRACK_RECORD_CHILDREN = 0x0048f1d8,
    TRACK_RECORD_RETURN = 0x0048f1f7, TRACK_RECORD_FINISH = 0x0048f20b,
    TRACK_BRANCH_CHILDREN = 0x0044d87d, TRACK_BRANCH_NEXT = 0x0044d88c,
    TRACK_BRANCH_DRAW_CHILD = 0x0044d8cb, TRACK_BRANCH_CHILD_RETURN = 0x0044d8d1, TRACK_BRANCH_FINISH = 0x0044dac0,
    SCENE_ROOT_RETURN = 0x0044dd98,
    SCENE_START = 0x0044db70, SCENE_GROUP_CULL_RETURN = 0x0044ca5c, SCENE_END = 0x00483b92, SCENE_CULL = 0x0044c510,
    HUD_START = 0x00483cb0, HUD_END = 0x00445a1f,
    HUD_HANDOFF = 0x00483f39, HUD_EPILOGUE = 0x00483fa9,
    HUD_HANDOFF_STACK_BYTES = 24, WORLD_HANDOFF_STACK_BYTES = 16 * sizeof(uint32_t),
    HUD_PAUSE_STATE_QUERY = 0x00445690, HUD_PAUSE_STATE = 0x0050c5f0,
    SCENE_FLAT_NORMALS = 0x00433680, SCENE_FLAT_NORMALS_STATE = 0x0050c0d0,
    WORLD_HANDOFF = 0x0044dd4e, WORLD_VIEW_RETURN = 0x00483b92, WORLD_WRAPPER_RETURN = 0x00483eda,
    VIEW_POSITION_WRITE = 0x00483edd, VIEW_POSITION_DONE = 0x00483f1a,
    HUD_OCCLUSION = 0x0042be60, HUD_OCCLUSION_END = 0x00445a15,
    DRAW_SPRITE_PASS = 0x004283b0, HUD_SPRITES_RETURN = 0x00483f6a, TOP_SPRITES_RETURN = 0x00483f97,
    PROJECT_VIEWPORT_SPRITES = 0x0042d490, PROJECT_VIEWPORT_RETURN = 0x00483ed1,
    SPRITE_SET_VISIBLE = 0x004285d0, SPRITE_COUNT = 0x004b91b8, SPRITE_ARRAY = 0x00e9ba60,
    DRAW_HUD_TEXT = 0x00450280, DRAW_TOP_TEXT = 0x004502b0, DRAW_MINIMAP_DOTS = 0x0044ff30,
    HUD_TEXT_COUNT = 0x0050c750, TOP_TEXT_COUNT = 0x0050c758, MINIMAP_DOT_COUNT = 0x0050c764,
    GENERATE_RACE_HUD = 0x0045f230, GENERATE_RACE_HUD_RETURN = 0x00463940,
    MINIMAP_UPDATE_RETURN = 0x00463949, HUD_SPRITE_DRAW_RETURN = 0x0042848a,
    HUD_SPRITE_DRAW = 0x00428030, HUD_TEXT_RETURN = 0x00483f90, TOP_TEXT_RETURN = 0x00483f9f,
    HUD_SPLINE_SAMPLE = 0x00480170, HUD_SPLINE_SAMPLE_RETURN = 0x0045f9f6, HUD_SUMMARY_FADE = 0x0045fdf1,
    HUD_SPLINE_MODE = 0x0050cb58, HUD_SPLINE_BASIS = 0x004c3c38,
    HUD_SPLINE_SAMPLE_LIMIT = 170,
    HUD_DOT_POSITION = 0x00e2c080, HUD_DOT_TYPE = 0x00e345a0,
    RACE_HUD_BEFORE_COUNTDOWN = 0x0046394c, RESET_MAP_POSITION = 0x0042c420, RESET_MAP_RETURN = 0x0046388c,
    HUD_TIMER_LAYOUT_RETURN = 0x004609e8, HUD_TIMER_EPILOGUE = 0x004610e1, HUD_TIMER_LABEL = 0x0050ca5c,
    MENU_ANIMATION = 0x00426660, MENU_ANIMATION_RETURN = 0x004459d6,
    MENU_PRELUDE = 0x00423592, MENU_PRELUDE_END = 0x004235a6, MENU_TREE = 0x00415020, MENU_DEFAULT_CALLBACK = 0x00415850,
    MAIN_MENU_DIALOG_MODE = 0x004d5570, MAIN_MENU_QUIT_DIALOG = 0x10, MENU_SHUTDOWN = 0x004240d0,
    LIST_START = 0x0048df30, LIST_PACK = 0x0048e027, LIST_SUBMIT = 0x0048e461,
    LIST_RETURN_OPAQUE = 0x0048dd2d, LIST_RETURN_ALPHA = 0x0048ddbe,
    TRANSFORM_PRIMARY = 0x0048f2a4, TRANSFORM_PRIMARY_DONE = 0x0048f2bc, TRANSFORM_SECONDARY = 0x0048f2d8,
    MESH_FACE_LOOP = 0x0048f5f1, MESH_FACE_DONE = 0x0048f6d8, FLOAT_FORMAT = 0x004a2900 };

typedef struct {
    uint32_t start, size;
    uint8_t *bytes;
    bool owned;
} Shared;

typedef struct {
    uint64_t mantissa;
    uint16_t exponent;
} Float80;

typedef struct {
    uint32_t pc;
    RaceRegion region;
    unsigned calls, native_interval_calls;
    uint64_t elapsed;
} BridgeSite;

static uc_engine *guest;
static FILE *report;
static unsigned shared_count;
static unsigned ticks, ftol_checked;
static bool disabled, armed, ftol_mismatch, x87_native_exceptions;

typedef struct {
    CPU cpu;
    jmp_buf failure;
    uint32_t return_address[CALL_DEPTH], return_stack[CALL_DEPTH], guest_flags, failed_address;
    size_t failed_size;
    uc_err failed_error;
    unsigned call_depth, divisions;
    uint16_t x87_sticky, x87_control;
    bool running, failed_write, div_native;
    RaceRegion pending;
} RaceArmExecution;

static RaceArmExecution game_execution;
#if VITA_GOG_NATIVE
static bool native_in_vehicle;
uint64_t race_tick_native_await_steps;  // race_native.c reports it
uint64_t race_tick_native_view_due;  // scene worker passed a game fiber's await
static unsigned native_tick_frames, native_page_count = ~0u;
static const Shared *native_page_draw;
// 11.37: the pixels of the surfaces, one entry per slab of win32_draw.c. They stay out of shared[], which the dispatcher searches.
// Until 11.36 the translations reached them only through uc_mem_read and uc_mem_write (the alpha loops of the texture loader: one
// call per pixel). The page of the COM objects and their method tables is mapped for reads: two or three reads per device call.
static struct {
    uint32_t start, size;
    uint8_t *bytes;
} surface_memory[WIN32_DRAW_SURFACE_SLABS];
static unsigned surface_memory_count;
// 11.43: the pages with the objects and method tables of sound and input (race_tick_method_page), out of shared[] for the same reason.
enum { METHOD_PAGES = 2 };
static struct {
    uint32_t start;
    uint8_t *bytes;
} method_pages[METHOD_PAGES];
static unsigned method_page_count;
static void native_fail(uint32_t address, unsigned reason);
static bool native_tick_region;
#endif
#if VITA_GOG_RACE_PLAY
static RaceArmExecution view_execution;
static atomic_uintptr_t view_execution_owner;
static bool view_fast_execution_owner;
atomic_bool race_tick_view_stack_active;
enum { SCENE_TEXTURE_UPDATES = 2048, SCENE_MATERIAL_WORDS = 2048 };
typedef struct {
    uint32_t guest, value;
} SceneMaterialWord;
typedef struct {
    uint32_t *positions, *count, *current_viewport;
    uint32_t default_viewport;
    uint32_t camera_position[3];
} SceneViewportOutput;
typedef enum {
    VIEW_TRANSFER_READY, VIEW_TRANSFER_STACK, VIEW_TRANSFER_VIEWPORT, VIEW_TRANSFER_EXTRA_VIEW,
    VIEW_TRANSFER_CAMERA, VIEW_TRANSFER_POSITION, VIEW_TRANSFER_FACE_LIST, VIEW_TRANSFER_HUD,
    VIEW_TRANSFER_MODEL, VIEW_TRANSFER_RESERVATION, VIEW_TRANSFER_PODS,
} SceneViewportTransfer;
static SceneViewportTransfer capture_scene_view_output(const CPU *cpu, SceneViewportOutput *output);
enum { VIEW_OUTPUT_CHECKS = 3, VIEW_DEFORM_SPANS = 32 };

typedef struct {
    SceUID worker, ready, done, outer_ready;
    RaceTickBridge bridge;
    RaceTickDraw draw;
    void *user;
    uint32_t first_bridge, stopped_pc, stopped_ebp, stopped_ecx, texture_updates[SCENE_TEXTURE_UPDATES];
    unsigned textures_gone, textures_misplaced;  // apply_scene_texture_touches
    unsigned stop_reason;
    SceneMaterialWord material_words[SCENE_MATERIAL_WORDS];
    RaceSceneHud hud;
    uint32_t first_material_word, last_material_word;
    unsigned texture_count, texture_rejected;
    uint64_t began, ended, tail_capture_us, world_next_tick_start, world_next_tick_end;
    unsigned tail_capture_bytes;
    int cpu;
    unsigned submitted, completed, fallback, tail_submitted, tail_completed;
    unsigned tail_frame, tail_load;
    unsigned tail_gate, tail_registers, tail_stack, tail_reservation, hud_rejected, hud_completed, hud_last_rejected;
    unsigned world_completed, world_rejected, world_last_rejected;
    SceneViewportOutput world_expected;
    WorldViewPods world_pods;
    unsigned world_checked, world_check_load, world_check_last;
    uint32_t world_viewport, world_viewport_live, world_viewport_stack;
    unsigned world_viewport_index, world_position_count, world_projected;
    struct {
        uint32_t guest;
        unsigned bytes;
    } deform[VIEW_DEFORM_SPANS];
    unsigned deform_count, deform_load, world_deform_count;
    uintptr_t owner_key;
    atomic_bool tail_inflight;
    bool tail_requested, tail_job, tail_serial;
    bool hud_requested, hud_ready, hud_job, skip_outer, stock_prefix, snapshot_counting, long_hud;
    // Point 11 (09.61): scene-parallel. A HUD texture missing at the end drops its faces; the next frame runs serially and loads it.
    bool drop_cold, serial_next;
    unsigned cold_faces, cold_frames, serial_frames;
    // Stage B (default since 09.96): the whole picture on CPU2 from its own memory image (frame_image.c).
    bool image_requested, image_disabled, image_job, copy_job;
    bool handoff_helper;  // 18. Dezember (Punkt 61): the helper thread (core3_helper.c) copies along at the handoff
    bool image_before_start;       // this picture belongs to the camera flight or the countdown
    unsigned image_prestart_load;  // the load whose camera flight CPU2 already draws, it goes on into the race
    unsigned image_prestart, image_cold_stops;
    unsigned image_direct;  // pictures whose scene tree ran without the dispatcher
    unsigned image_load, image_regions, image_gate, image_failures, image_live_writes, image_crossings, image_late_stops, image_completed;
    unsigned lose_next, lose_nodes;  // race_tick_lose_picture; counts down in the picture
    bool late_read, late_stop;  // 11.54 (view_image): the picture needed a page that was not copied; a longjmp may end it now
    bool validate_hud_materials, outer_check, outer_waited, outer_seen, original_outer_pending, original_alpha_pending;
    bool force_original_hud_list, outer_forced;
    RaceSceneOuterStatus outer_status;
    unsigned outer_race, outer_private_count, outer_original_count, outer_failed_count;
    uint32_t outer_cold_material;
    uint64_t outer_wait_us;
    bool native_hud_map, native_hud_text, native_hud_admitted, native_world_mesh;
    unsigned native_world_materials, native_world_faces, native_world_colors, native_world_vertices, native_world_declined;
    unsigned native_world_hud_admitted, native_world_maps, native_world_strings;
    unsigned native_hud_maps, native_hud_quads, native_hud_map_fallbacks;
    unsigned native_hud_strings, native_hud_glyphs, native_hud_text_fallbacks, hud_original_resumes, world_original_resumes;
    uint64_t tail_view_done, tail_opaque_done;
    bool world_requested, world_ready, world_job;
    bool world_check_pending, world_check_failed;
    bool deform_overflow;
    bool enabled, private_stack, capture_draws, reserve_draws, reserved_this, viewport_tail;
    bool fast_owner, stopping, running, okay;
} SceneDispatch;

static SceneDispatch scene_dispatch = {.worker = -1, .ready = -1, .done = -1, .outer_ready = -1};
// Where the time of a whole picture on CPU2 goes, and how long each side waits (stage B).
enum { PACE_FRAMES = 4, PACE_MARGIN_US = 3000, PACE_MOST_US = 25000 };
static struct {
    uint64_t wait_us, gap_us, capture_us, start_us, view_us, opaque_us, rest_us, other_us, delay_us;
    uint64_t released, joined, last_end;
    unsigned pictures, gaps, late;
    // Late start of the input and the tick: the last pictures of CPU2 and the last times CPU1 needed for its part.
    uint32_t scene[PACE_FRAMES], other[PACE_FRAMES];
    unsigned at, filled;
    bool early;
} image_pace;
// 11.50: every fourth handover of a picture, mark by mark; one time stamp costs about 2 us. sums[HANDOFF_JOINED]: from the end on CPU2
// (or from the arrival of the game thread, if that was later) until the game thread goes on.
enum { HANDOFF_EVERY = 4 };
static struct {
    uint64_t at[HANDOFF_MARKS], sums[HANDOFF_MARKS], all, most, copied, start_us;
    unsigned joins, pictures, late, starts;
    bool on;
} handoff;
extern bool race_worker_direct;  // the translations of CPU2 run through the scene tree (worker_direct_allowed)
extern bool race_game_direct;    // 10.27: those of the game thread do, only in the viewport region of a menu (menu_direct_blocked)
static bool menu_direct_off;     // marker menu-direct-off: the menu pictures through the dispatcher as until 10.26
static bool menu_direct_check;   // marker menu-direct-check: four pictures each way in turn
static bool image_check_requested;  // marker scene-parallel-check, see begin_image_check
static bool direct_host_off;  // marker race-host-emulated: Win32 and input calls of the race through the emulator as until 09.83
// 11.34 (main list step 3): the same host calls also in the menus (keyboard, pad, cursor, timer; 11.32: four bridges per menu picture,
// 0.2-0.26 ms each). Marker menu-host-emulated: in the menus through the emulator as until 11.33.
static bool menu_host_emulated;
static unsigned menu_host_calls[RACE_MENU_HOST_DRAW + 1];  // 11.37: calls of the loaders and menus without the emulator, by kind
static bool worker_draw_off;  // 11.46, marker worker-draw-dispatch: Direct3D calls of CPU2 through the dispatcher as until 11.45
static bool worker_colors_off, worker_light_off;  // 11.46, markers worker-colors-old and worker-light-old: the translations
static bool node_counters;  // 11.50, marker scene-node-counters: see count_scene_node
static bool worker_direct_off;  // marker scene-parallel-dispatch: the scene tree of CPU2 through the dispatcher as until 09.79
static bool scene_walk_old, scene_walk_here;  // 11.55, marker scene-walk-old: without the C of scene_walk.c; here: in this picture
static bool group_matrix_old;  // 11.86, marker group-matrix-old: the matrix pointers of the groups open their pages, until 11.85
static bool scene_group_old;  // 11.61, marker scene-group-old: the mesh groups in this walk as translations, until 11.60
static const char scene_early_world_marker[] = "ux0:/data/SW_RACER/race-scene-early-world.txt";
enum { SCENE_MATERIAL_SEEN = 1024, SCENE_MATERIAL_MISSES = 96 };
static bool scene_material_audit;
static struct {
    uint32_t texture, source;
    unsigned first, last_resident;
} scene_material_seen[SCENE_MATERIAL_SEEN];
typedef struct {
    unsigned load, race, frame, pass, face, first, last_resident;
    uint32_t material, texture, source, cached, bytes, cel, cels;
} SceneMaterialMiss;
static SceneMaterialMiss scene_material_misses[SCENE_MATERIAL_MISSES];
static unsigned scene_material_miss_count, scene_material_miss_dropped, scene_material_seen_load;
static inline RaceArmExecution *arm_execution(void);
#if VITA_GOG_SCENE_BLOCK_PAGES
bool race_scene_step(CPU *cpu);
#endif

// One block of the original code for the C paths that finish a part of it. The game's pages use direct operands on the live
// memory while the tick runs; CPU2 needs the scene pages, which resolve its private memory (until 09.72 run_mesh_pipeline read
// and wrote the live stack from CPU2).
static bool step_block(CPU *cpu)
{
#if VITA_GOG_SCENE_BLOCK_PAGES
    if (scene_dispatch.tail_job && arm_execution() == &view_execution) return race_scene_step(cpu);
#endif
    return race_tick_step(cpu);
}

// Default since 09.96 (user decision, 13 December 2026): CPU2 builds the whole picture. Marker scene-parallel-off: one picture after
// the other on CPU1 as until 09.60. Marker scene-parallel: only HUD and final lists on CPU2 (09.61). The old marker of the trial,
// scene-parallel-full, changes nothing any more. win32_draw.c asks as well; the first caller consumes the markers.
bool race_tick_scene_parallel_requested(void)
{
    static int requested = -1;
    if (requested < 0) {
        const bool off = sceIoRemove("ux0:/data/SW_RACER/scene-parallel-off.txt") >= 0;
        const bool lists_only = sceIoRemove("ux0:/data/SW_RACER/scene-parallel.txt") >= 0;
        sceIoRemove("ux0:/data/SW_RACER/scene-parallel-full.txt");
        scene_dispatch.image_requested = !off && !lists_only;
        requested = !off;
    }
    return requested > 0;
}

static bool start_scene_dispatch(void);
static void native_pages(void);
static bool run_scene_dispatch(RaceArmExecution *from, RaceTickBridge bridge, RaceTickDraw draw, void *user);
static void close_scene_dispatch(void);
static bool scene_list_materials_resident(uint32_t first, unsigned count, uint32_t *cold_material);
static bool scene_material_resident(uint32_t material, unsigned pass, unsigned face);

// 32 KB since 09.77: one deep model on Ando reached 400 bytes below 16 KB. Only what lies above esp - 16 KB is copied.
enum { VIEW_STACK_WINDOW = 32 * 1024, VIEW_STACK_COPY = 16 * 1024 };
// 11.34 (main list step 2, race_tick.h race_tick_inline_read): CPU2's TLS key during a picture job; saved while a bridge exposes
// the guest stack. Marker mapped-read-old: no inline reads.
uintptr_t race_tick_inline_reader;
static uintptr_t exposed_inline_reader;
static bool mapped_read_old;
static struct {
    uint8_t bytes[VIEW_STACK_WINDOW];
    uint8_t *live;
    uint32_t base;
    unsigned low;  // offset of the first byte that is copied
    unsigned began, refused, out_of_range, exposures;
    uint64_t copied, copying_us;
    bool exposed, inline_before;
} view_stack;

void race_tick_bind_view_execution(bool bound)
{
    // This Vita build does not provide compiler TLS for native threads.
    // The guest broker borrows the view state while CPU2 is parked and
    // returns ownership with the bounded guest-call reply.
    if (bound) view_fast_execution_owner = (scene_dispatch.running && scene_dispatch.fast_owner)
        || race_view_fast_owner_enabled();
    const uintptr_t identity = !bound ? 0
        : view_fast_execution_owner ? race_view_tls_key() : (uintptr_t)sceKernelGetThreadId();
    atomic_store_explicit(&view_execution_owner, identity, memory_order_release);
}
#endif

static inline RaceArmExecution *arm_execution(void)
{
#if VITA_GOG_RACE_PLAY
    const uintptr_t owner = atomic_load_explicit(&view_execution_owner, memory_order_acquire);
    if (owner && owner == (view_fast_execution_owner ? race_view_tls_key() : (uintptr_t)sceKernelGetThreadId()))
        return &view_execution;
#endif
    return &game_execution;
}

#if VITA_GOG_RACE_PLAY
static void copy_view_stack(bool to_live)
{
    const uint64_t started = sceKernelGetSystemTimeWide();
    const unsigned low = view_stack.low, bytes = VIEW_STACK_WINDOW - low;
    if (to_live) memcpy(view_stack.live + low, view_stack.bytes + low, bytes);
    else memcpy(view_stack.bytes + low, view_stack.live + low, bytes);
    view_stack.copied += bytes;
    view_stack.copying_us += sceKernelGetSystemTimeWide() - started;
}

static bool begin_view_stack_at(uint32_t esp)
{
    if (arm_execution() != &view_execution) return false;
    const RaceTickMemory *stack = &race_tick_stack_memory;
    if (!stack->bytes || stack->size < VIEW_STACK_WINDOW) {
        ++view_stack.refused;
        return false;
    }
    const unsigned offset = stack->size - VIEW_STACK_WINDOW;
    const uint32_t base = stack->start + offset;
    if (esp < base || esp - base >= VIEW_STACK_WINDOW) {
        ++view_stack.refused;
        return false;
    }
    view_stack.base = base;
    view_stack.low = esp - base > VIEW_STACK_COPY ? esp - base - VIEW_STACK_COPY : 0;
    view_stack.live = stack->bytes + offset;
    view_stack.exposed = false;
    view_stack.inline_before = race_tick_inline_memory;
    // Use the ordinary bordered memory accessor for this serial probe. It
    // selects the private stack without changing the existing profiled code.
    race_tick_inline_memory = false;
    copy_view_stack(false);
    ++view_stack.began;
    atomic_store_explicit(&race_tick_view_stack_active, true, memory_order_release);
    return true;
}

static bool begin_view_stack(void)
{
    if (!race_view_serial_private_stack()) return false;
    uint32_t esp;
    return uc_reg_read(guest, UC_X86_REG_ESP, &esp) == UC_ERR_OK && begin_view_stack_at(esp);
}

static void end_view_stack(bool began, bool completed)
{
    if (!began) return;
    if (completed) copy_view_stack(true);
    if (!scene_dispatch.tail_job) race_tick_inline_memory = view_stack.inline_before;
    atomic_store_explicit(&race_tick_view_stack_active, false, memory_order_release);
}

// The guest addresses remain the same for linked ARM operands and pointers
// embedded in queue entries. Only the scene owner can resolve the aliases.
enum {
    SCENE_SCRATCH_BLOCK = 4096,
    SCENE_MODEL_RECORD_BYTES = 0x124,
    SCENE_MODEL_QUEUE_BYTES = 0x1abbc0,
    SCENE_CLIPPED_MESH_BYTES = 0xd8cc0,
    SCENE_MATRIX_BYTES = 0xc00 * 64,
    SCENE_FACE_CACHE_BYTES = 1024 * 0x40,
    SCENE_PROC_VERTICES = 0x14000,
    SCENE_ROOT_ARENAS = 8,
    SCENE_FIRST_FACE_ARRAY = 11,
    SCENE_FACE_ARENAS = 19,
    SCENE_D3D_STATE_END = 22,
    SCENE_TAIL_BLOCKED = 3,
    SCENE_LATE_READ = 5,
    SCENE_OPAQUE_RETURN = 0x0042371e,
    SCENE_ALPHA_RETURN = 0x00423723,
    SCENE_ADDRESS_HINTS = 4096,
};

typedef struct {
    uint32_t guest;
    uint8_t *live, *scratch;
    size_t bytes;
    uint8_t used[(SCENE_MODEL_QUEUE_BYTES + SCENE_SCRATCH_BLOCK - 1) / SCENE_SCRATCH_BLOCK];
} SceneArena;

typedef struct {
    unsigned race_frame, frame, load, entries, private, replay_arm, replay_frame;
    uint32_t root, queue, order, bridge, refused_address;
    unsigned refused_arena;
    uint32_t input_bytes, output_bytes, drain_blocks, drain_reads;
    uint64_t begin, root_begin, producer_done, drain_begin, drain_end, end;
    uint64_t capture_us, bind_us, model_us;
    RaceSceneModelStats model;
} SceneArenaTiming;

enum { SCENE_ARENA_TIMINGS = 512 };
bool race_tick_scene_scratch_live;
static bool scene_arena_enabled, scene_arena_capture, scene_model_enabled;
static bool scene_arena_worker_only, scene_arena_restore_inline;
static bool scene_arena_compare, scene_arena_faces, scene_arena_fast, scene_arena_view_lists;
static bool scene_arena_lists_pending, scene_arena_faces_consumed;
static unsigned scene_arena_replay_arm;
static unsigned scene_arena_mode, scene_arena_refused, scene_arena_count;
static SceneArena scene_arenas[] = {
    {.bytes = 0x90},                        // model instance
    {.bytes = 0x3c},                        // type-1 consumer instance
    {.bytes = SCENE_MODEL_QUEUE_BYTES},
    {.bytes = SCENE_CLIPPED_MESH_BYTES},
    {.bytes = SCENE_MATRIX_BYTES},
    {.bytes = 0x16c},                     // viewport, including camera and clip limits
    {.bytes = 0x5c},                      // traversal epoch, light selector and transform depth
    {.bytes = 0x770},                     // camera matrices, candidate counts and model matrix stack
    {.bytes = sizeof(uint32_t)},           // opaque face count
    {.bytes = sizeof(uint32_t)},           // alpha face count
    {.bytes = 0x20},                      // face allocator cursors and render totals
    {.bytes = SCENE_FACE_CACHE_BYTES},     // opaque records
    {.bytes = SCENE_FACE_CACHE_BYTES},     // alpha records
    {.bytes = SCENE_PROC_VERTICES * 12},   // opaque positions
    {.bytes = SCENE_PROC_VERTICES * 8},    // opaque UVs
    {.bytes = SCENE_PROC_VERTICES * 16},   // opaque colors
    {.bytes = SCENE_PROC_VERTICES * 12},   // alpha positions
    {.bytes = SCENE_PROC_VERTICES * 8},    // alpha UVs
    {.bytes = SCENE_PROC_VERTICES * 16},   // alpha colors
    {.bytes = sizeof(uint32_t)},           // std3D scene count
    {.bytes = sizeof(uint32_t)},           // std3D render flags
    {.bytes = sizeof(uint32_t)},           // std3D current texture
    {.bytes = 8},                         // submitted vertex count
    {.bytes = 2 * sizeof(uint32_t)},       // submitted index count and unused padding
    {.bytes = 8192 * 32},                 // transformed/lit D3D vertices
    {.bytes = 3 * 8192 * sizeof(uint16_t)},// 16-bit triangle indices
    {.bytes = 2 * sizeof(uint32_t)},       // original list near plane and lighting
};
static unsigned scene_arenas_active, scene_arenas_first;
static bool scene_face_lists_initially_empty;
static uint32_t scene_address_hints[SCENE_ADDRESS_HINTS];
static unsigned scene_hint_first, scene_hint_limit;
static bool scene_hints_dirty = true;

static unsigned scene_address_hint(uint32_t address)
{
    return ((address >> 12) ^ (address >> 24)) % SCENE_ADDRESS_HINTS;
}
static SceneArenaTiming scene_arena_timings[SCENE_ARENA_TIMINGS], *scene_arena_timing;

static void publish_scene_arenas(unsigned first, unsigned limit)
{
    for (unsigned i = first; i < limit; ++i) {
        SceneArena *arena = &scene_arenas[i];
        for (size_t offset = 0; offset < arena->bytes; offset += SCENE_SCRATCH_BLOCK) {
            if (!arena->used[offset / SCENE_SCRATCH_BLOCK]) continue;
            const size_t remaining = arena->bytes - offset;
            const size_t size = remaining < SCENE_SCRATCH_BLOCK ? remaining : SCENE_SCRATCH_BLOCK;
            memcpy(arena->live + offset, arena->scratch + offset, size);
            if (scene_arena_timing) scene_arena_timing->output_bytes += size;
        }
    }
}

static void finish_scene_arena(bool publish)
{
    if (!race_tick_scene_scratch_live) return;
    if (publish) {
        const unsigned limit = scene_arena_faces_consumed ? SCENE_FIRST_FACE_ARRAY : scene_arenas_active;
        publish_scene_arenas(scene_arenas_first, limit);
    }
    race_scene_model_finish(publish);
    if (scene_arena_timing && scene_model_enabled && scene_arena_timing->private)
        scene_arena_timing->model = race_scene_model_stats();
    race_tick_scene_scratch_live = false;
    scene_arena_lists_pending = scene_arena_faces_consumed = false;
    if (!scene_dispatch.tail_job) race_tick_inline_memory = scene_arena_restore_inline;
}

void race_tick_scene_scratch_bridge(uint32_t pc)
{
    if (!race_tick_scene_scratch_live || (scene_arena_worker_only && arm_execution() != &view_execution)) return;
    if (scene_arena_timing) scene_arena_timing->bridge = pc;
    if (scene_dispatch.tail_job) {
        scene_dispatch.first_bridge = pc;
        scene_dispatch.stopped_pc = view_execution.cpu.eip;
        if (view_execution.running) longjmp(view_execution.failure, SCENE_TAIL_BLOCKED);
        finish_scene_arena(false);
        return;
    }
    // The x86 interpreter cannot see the ARM overlay. Release it here and
    // finish the scene on the original ranges without repeating any calls.
    finish_scene_arena(true);
}

bool race_tick_scene_scratch_game_tail(uint32_t pc)
{
    // At VIEW_RETURN, the stock main frame performs sound and controller
    // bookkeeping, then reaches the registered opaque or alpha entry hook.
    return scene_arena_lists_pending
        && (race_view_serial_active() || scene_dispatch.tail_requested)
        && (pc == HUD_END || pc == SCENE_OPAQUE_RETURN || (pc == SCENE_ALPHA_RETURN && scene_dispatch.tail_job));
}

static void *image_at(uint32_t address, size_t length, bool write);

bool race_tick_scene_scratch_guest(uc_engine *uc)
{
    return race_tick_scene_scratch_live && uc == guest;
}

bool race_tick_scene_tail_check_store(uint32_t address, size_t bytes)
{
    if (!race_tick_scene_tail_producer()) return true;
    if (scene_dispatch.image_job) {
        if (image_at(address, bytes, true)) return true;
        // Never go on after a write without a target: a loop with wrong values ran on into the live heap (09.70).
        race_tick_scene_scratch_bridge(address);
        return false;
    }
    if (race_tick_scene_scratch_at(address, bytes) || race_tick_view_stack_at(address, bytes)) return true;
    race_tick_scene_scratch_bridge(address);
    return false;
}

static void *scene_owned_address(uint32_t address, size_t bytes, RaceSceneScalarBinding *binding)
{
    uint32_t candidates = scene_address_hints[scene_address_hint(address)];
    if (bytes > SCENE_SCRATCH_BLOCK) {
        candidates = (UINT32_C(1) << scene_arenas_active) - 1;
    } else {
        const uint32_t end = address + bytes - 1;
        candidates |= scene_address_hints[scene_address_hint(end)];
    }
    candidates &= ~((UINT32_C(1) << scene_arenas_first) - 1);
    RaceSceneScalarBinding *const model_binding = candidates ? NULL : binding;
    while (candidates) {
        const unsigned i = (unsigned)__builtin_ctz(candidates);
        candidates &= candidates - 1;
        SceneArena *arena = &scene_arenas[i];
        const uint32_t offset = address - arena->guest;
        if (offset < arena->bytes && bytes <= arena->bytes - offset) {
            const size_t first = offset / SCENE_SCRATCH_BLOCK;
            const size_t last = (offset + bytes - 1) / SCENE_SCRATCH_BLOCK;
            for (size_t block = first; block <= last; ++block) {
                if (arena->used[block]) continue;
                const size_t start = block * SCENE_SCRATCH_BLOCK;
                const size_t remaining = arena->bytes - start;
                const size_t size = remaining < SCENE_SCRATCH_BLOCK ? remaining : SCENE_SCRATCH_BLOCK;
                memcpy(arena->scratch + start, arena->live + start, size);
                arena->used[block] = 1;
                if (scene_dispatch.snapshot_counting) scene_dispatch.tail_capture_bytes += size;
                if (scene_arena_timing) {
                    scene_arena_timing->input_bytes += size;
                    scene_arena_timing->drain_blocks += scene_arena_timing->drain_begin != 0;
                }
            }
            if (scene_arena_timing && scene_arena_timing->drain_begin && i == 2)
                ++scene_arena_timing->drain_reads;
            // Keep the address binding inside the copied block. A wide
            // access still goes through the typed boundaries on a miss.
            if (binding && first == last) {
                const size_t start = first * SCENE_SCRATCH_BLOCK;
                const size_t remaining = arena->bytes - start;
                const size_t size = remaining < SCENE_SCRATCH_BLOCK ? remaining : SCENE_SCRATCH_BLOCK;
                *binding = (RaceSceneScalarBinding){arena->guest + start, size, arena->scratch + start};
            }
            return arena->scratch + offset;
        }
        // A wide access crossing a typed arena boundary cannot see partly
        // live and partly staged data. Stay on the coherent serial path.
        if ((offset < arena->bytes) || (address < arena->guest && bytes > arena->guest - address)) {
            race_tick_scene_scratch_bridge(address);
            return NULL;
        }
    }
    return race_scene_model_at(address, bytes, model_binding);
}

// CPU2 in its picture job: the image behind an address. 11.54: a closed page is opened first. If it was asleep (not copied for a while),
// the picture is thrown away. The read itself goes through with the memory of this moment: hand-written C may be in the middle of its
// tables here (world_renderer.c). The picture stops at the next place without open C state (race_tick_stop_late) or at its end.
static void *view_image(uint32_t address, size_t bytes)
{
    void *const mapped = frame_image_pointer(address, bytes);
    if (mapped && __builtin_expect(frame_image_closed(address, bytes), false) && !frame_image_uncover(address, bytes)) {
        scene_dispatch.late_read = true;
        view_execution.failed_address = address;
    }
    return mapped;
}

// CPU2: the dispatcher between two blocks, a slow access of a translation, the start and the end of a C hook, after a Direct3D call.
void race_tick_stop_late(void)
{
    if (__builtin_expect(scene_dispatch.late_read, false) && scene_dispatch.late_stop) longjmp(view_execution.failure, SCENE_LATE_READ);
}

const void *race_tick_scene_image_read(uint32_t address, size_t bytes)
{
    return __builtin_expect(scene_dispatch.image_job, false) && arm_execution() == &view_execution
        ? view_image(address, bytes) : NULL;
}

void *race_tick_scene_scratch_at(uint32_t address, size_t bytes)
{
    if (!race_tick_scene_scratch_live || !bytes) return NULL;
    if (scene_arena_worker_only && arm_execution() != &view_execution) return NULL;
    if (scene_dispatch.image_job) {
        void *image = view_image(address, bytes);
        if (image) frame_image_note_scene(address, bytes);
        return image;
    }
    if (scene_dispatch.hud_job && race_tick_scene_tail_producer()) {
        void *owned = race_scene_hud_at(&scene_dispatch.hud, address, bytes, NULL);
        if (owned) return owned;
    }
    return scene_owned_address(address, bytes, NULL);
}

#if VITA_GOG_SCENE_BLOCK_PAGES
bool race_scene_step(CPU *cpu);

bool race_scene_dispatch_fast_operands(void)
{
    return !race_tick_scene_tail_producer() && race_tick_inline_memory;
}

bool race_scene_checked_operands(void)
{
    // Only the separately compiled scene pages call this accessor.
    return scene_dispatch.tail_job;
}

RaceSceneScalarBinding race_scene_scalar_bindings[RACE_SCENE_SCALAR_BINDINGS];

void *race_scene_owned_scalar(uint32_t address, size_t bytes)
{
    // The specialized pages execute only while the scene owner is bound.
    const uint32_t stack_offset = address - view_stack.base;
    RaceSceneScalarBinding *binding = &race_scene_scalar_bindings[race_scene_scalar_slot(address)];
    if (atomic_load_explicit(&race_tick_view_stack_active, memory_order_relaxed) && !view_stack.exposed
        && stack_offset <= VIEW_STACK_WINDOW - bytes) {
        *binding = (RaceSceneScalarBinding){view_stack.base, VIEW_STACK_WINDOW, view_stack.bytes};
        return view_stack.bytes + stack_offset;
    }
    if (scene_dispatch.image_job) {
        // Reads and writes look the same here: the page counts as written. One page per binding, so each one is noted.
        const uint32_t page = address & ~UINT32_C(4095);
        uint8_t *image = (address & 4095) <= 4096 - bytes ? view_image(page, 4096) : NULL;
        if (image) {
            frame_image_note_scene(page, 4096);
            *binding = (RaceSceneScalarBinding){page, 4096, image};
            return image + (address - page);
        }
        return frame_image_pointer(address, bytes) ? image_at(address, bytes, true) : NULL;
    }
    if (scene_dispatch.hud_job) {
        void *hud = race_scene_hud_at(&scene_dispatch.hud, address, bytes, binding);
        if (hud) return hud;
    }
    void *owned = scene_owned_address(address, bytes, binding);
    if (owned) return owned;
    if (scene_dispatch.tail_job) return NULL;
    const uint32_t offset = address - race_tick_heap_memory.start;
    if (race_tick_heap_memory.bytes && bytes <= race_tick_heap_memory.size
        && offset <= race_tick_heap_memory.size - bytes)
        return race_tick_heap_memory.bytes + offset;
    return NULL;
}
#endif

void *race_tick_view_stack_at(uint32_t address, size_t bytes)
{
    if (!atomic_load_explicit(&race_tick_view_stack_active, memory_order_relaxed)
        || arm_execution() != &view_execution || view_stack.exposed) return NULL;
    const uint32_t offset = address - view_stack.base;
    if (bytes <= VIEW_STACK_WINDOW && offset <= VIEW_STACK_WINDOW - bytes)
        return view_stack.bytes + offset;
    const RaceTickMemory *stack = &race_tick_stack_memory;
    if (bytes <= stack->size && address - stack->start <= stack->size - bytes)
        ++view_stack.out_of_range;
    return NULL;
}

bool race_tick_expose_view_stack(void)
{
    if (!atomic_load_explicit(&race_tick_view_stack_active, memory_order_relaxed)
        || arm_execution() != &view_execution || view_stack.exposed) return false;
    copy_view_stack(true);
    view_stack.exposed = true;
#if VITA_GOG_RACE_PLAY
    exposed_inline_reader = race_tick_inline_reader;  // the table maps the private window, the guest stack is live now
    race_tick_inline_reader = 0;
#endif
    ++view_stack.exposures;
    return true;
}

void race_tick_restore_view_stack(bool exposed)
{
    if (!exposed) return;
    copy_view_stack(false);
    view_stack.exposed = false;
#if VITA_GOG_RACE_PLAY
    race_tick_inline_reader = exposed_inline_reader;
    exposed_inline_reader = 0;
#endif
}

void race_tick_report_view_stack(FILE *log)
{
    fprintf(log, "race_view_stack windows=%u refused=%u outside=%u exposures=%u"
        " window_bytes=%u copied=%" PRIu64 " copying_us=%" PRIu64 "\n",
        view_stack.began, view_stack.refused, view_stack.out_of_range,
        view_stack.exposures, VIEW_STACK_WINDOW, view_stack.copied, view_stack.copying_us);
}
#endif

static bool scene_native, hud_native, list_native;
// 09.41: the frame prelude before the tick (swrMain2_GuiAdvance: swrControl_ProcessInputs, swrMain_UpdateNetworkTick,
// swrSprite_DisplayCursor, swrUI_ProcessMouse) also runs translated in the race, not only in the menus. It cost
// ≈ 4.2 ms per frame on the x86 path (09.40). Marker race-prelude-off keeps it on x86.
static bool prelude_native, prelude_off;
#if VITA_GOG_RACE_PLAY
enum { POD_LOD_COMPARE = 0x004707f4, POD_LOD_FAR = 0x004707fd, PREVIEW_ALLOC = 0x0048d7e0,
    PREVIEW_ALLOC_LARGE = 0x0048d7ef, PREVIEW_ALLOC_NEW_ARENA = 0x0048d833,
    VEHICLE_CONTROL = 0x0047ab40, VEHICLE_PHYSICS = 0x0047b520, GROUND_CONTACT = 0x00479e10, VEHICLE_BYTES = 0x1f28,
    LOAD_SYSTEM_TEXTURE = 0x0048a5e0,
    RACE_TEARDOWN = 0x0045dd80,
    PLAYER_CONTROL = 0x0046bec0, AUTOPILOT_CONTROL = 0x0046bb70 };
enum { POD_LOD_ORIGINAL_DISTANCE = 100, POD_LOD_PREVIOUS_DISTANCE = 65, POD_LOD_MINIMUM_DISTANCE = 50,
    POD_LOD_NEAR_DISTANCE = 35, POD_LOD_CLOSE_DISTANCE = 0 };
static bool mesh_native, earlier_pod_lod, hud_occlusion_arm, hud_occlusion_off;
static int32_t pod_lod_distance;
static bool hangar_native, hangar_disabled, hangar_pack_direct;
static bool hangar_tick;
// 10.35: stage B in the 3D menus (build/analyse/menue-kern2.md). After MENU_IMAGE_HOLD calm pictures a menu takes the paths of the
// race (armed with menu_race): CPU2 builds the picture from its memory image while the game thread runs the next input and menu tick,
// as in a race, without collision, track spline and pod LOD. Models and textures come and go with the menu. Before the game thread
// allocates, frees, loads a texture or reads a file, it waits for CPU2 and leaves the image (menu_memory_event); the next pictures
// are drawn on CPU1 again. CPU2 never converts a mesh (menu_image_conversion). Marker menu-image-off: the menus as until 10.34.
// Addresses without leading zeros: generate_native_functions.py takes 0x00... for an address with host work.
// 10.48: CPU2 takes the race paths, CPU1 alone the menu direct paths (10.35 with world_renderer). Measured with 10.35 on the same
// build: the main menu 34.3 fps with CPU2 against 23.1 without, the screens with models slower with CPU2 (pre-race menu 21.8 against
// 40.9, splash 17.4 against 29.9). Each visit of a screen therefore tries both: MENU_TRIAL_PICTURES pictures with CPU2, as many on
// CPU1 (each after MENU_TRIAL_WARM pictures), then the faster one for the rest of the visit (menu_image_trial).
enum { MENU_TRIAL_PICTURES = 24, MENU_TRIAL_WARM = 3, MENU_TRIAL_CPU2_PERCENT = 95 };
enum { MENU_IMAGE_HOLD = 12, MENU_IMAGE_LEARN_FRAMES = 12, MENU_IMAGE_LEARN_PAGES = 400, MENU_IMAGE_SCRUB_PAGES = 64,
    MENU_WAIT_LINES = 64,
    MENU_RNG = 0x0050cb7c };
enum { MENU_WAIT_ALLOC, MENU_WAIT_FREE, MENU_WAIT_CRT, MENU_WAIT_ASSET, MENU_WAIT_TEXTURE, MENU_WAIT_FILE, MENU_WAIT_LOAD,
    MENU_WAIT_SWITCH, MENU_WAIT_INPUT, MENU_WAIT_KINDS };
static const char *const menu_wait_names[MENU_WAIT_KINDS] = {
    "da_alloc", "da_free", "crt_heap", "asset_buffer", "texture", "file_read", "load", "switch", "input"};
static const struct {
    uint32_t entry;
    uint8_t code[8];
    unsigned kind;
} menu_memory_sites[] = {
    {0x48d7e0, {0x8b, 0x44, 0x24, 0x04, 0x53, 0x55, 0x56, 0x3d}, MENU_WAIT_ALLOC},    // daAlloc
    {0x48d9a0, {0x8b, 0x44, 0x24, 0x04, 0x56, 0x83, 0xc0, 0xf8}, MENU_WAIT_FREE},     // daFree
    {0x49f270, {0xa1, 0x64, 0xab, 0xdf, 0x00, 0x8b, 0x4c, 0x24}, MENU_WAIT_CRT},      // malloc
    {0x49f200, {0x51, 0x56, 0x8b, 0x74, 0x24, 0x0c, 0x85, 0xf6}, MENU_WAIT_CRT},      // free
    {0x4a1380, {0x83, 0xec, 0x08, 0x53, 0x55, 0x56, 0x8b, 0x74}, MENU_WAIT_CRT},      // realloc
    {0x4a8cc0, {0x53, 0x8b, 0x5c, 0x24, 0x0c, 0x0f, 0xaf, 0x5c}, MENU_WAIT_CRT},      // calloc
    {0x445aa0, {0x8b, 0x44, 0x24, 0x04, 0x56, 0xa3, 0x14, 0xc6}, MENU_WAIT_ASSET},    // swrAssetBuffer_ResetToIndex
    {0x445b20, {0x8b, 0x0d, 0x14, 0xc6, 0x50, 0x00, 0x8b, 0x44}, MENU_WAIT_ASSET},    // swrAssetBuffer_SetBuffer
    {0x48a5e0, {0x81, 0xec, 0xc4, 0x01, 0x00, 0x00, 0x53, 0x55}, MENU_WAIT_TEXTURE},  // std3D_AllocSystemTexture
    {0x4a4260, {0x8b, 0x44, 0x24, 0x0c, 0x83, 0xec, 0x0c, 0x53}, MENU_WAIT_FILE},     // _read (ReadFile)
};
static bool menu_image_off, menu_image_hooked;
#if VITA_GOG_NATIVE
static bool worker_native;  // defined with the CPU2 translations below
#endif
static bool menu_race, menu_race_wanted;  // this picture and the next one take the race paths
static unsigned menu_image_conversions;   // counted on CPU2, read after the join
static unsigned menu_image_cold_frames;   // scene_dispatch.cold_frames at the last menu picture
static struct {
    bool context;        // the memory image belongs to a menu
    bool job;            // CPU2 builds a menu picture
    bool frame_cpu2;     // the picture of this frame went to CPU2
    int32_t screen;      // the screen of the image
    int32_t shown_screen;  // screen of the last menu_image_state line
    unsigned hold;       // calm pictures on CPU1 still needed before CPU2 may take over
    unsigned since_enter;  // pictures since the image was entered for this page
    unsigned quick;      // events soon after an enter on this page: each one doubles the hold (at most 16 times)
    const char *reason;  // why the menu stays on CPU1, NULL: CPU2 may take it
    const char *gate;    // the last reason a single picture stayed on CPU1
    uint32_t rng_expected;
    unsigned wait_lines;
    // Per screen, printed with menu_image_screen.
    unsigned pictures, cpu2, stops, cold, conversions, gates, enters, rng_mismatch;
    unsigned waits[MENU_WAIT_KINDS];
    uint64_t cpu2_us, serial_us, wait_us, enter_us, presented;
    // 10.48: trial of this visit: 0 CPU2, 1 CPU1, 2 decided (serial_faster); counts and sums per core (0 CPU1, 1 CPU2).
    unsigned trial, trial_warm, trial_n[2];
    uint64_t trial_us[2];
    bool serial_faster;
} menu_image = {.screen = -1, .shown_screen = -1};
// 10.29: the functions of the loader that compute for seconds without a file access (build/analyse/ladezeiten.md): the rays along the
// track spline (up to 11 s) and the meshes the first picture converts (6 s). They are translated, but nothing starts a region while
// a race or the main menu loads. The hooks stop the emulator at their entry and run each call whole as a translation.
// Written without leading zeros: generate_native_functions.py takes 0x00... for an address with host work.
// 11.38: the model loader (reading, unpacking, byte order, textures of a model) and the sprite loader ran block by block in the
// emulator, ≈ 4.9 s per load. Both call trees are translated since 11.37. Marker load-models-emulated: as until 11.37.
// 11.42: the TGA pictures (swrSprite_GetTextureFromTGA: reading, tiles, conversion to 16 bit). The hangar loads 79 of them at the start
// and again after every race; four of 640 x 480 took 5 s in the emulator. Marker load-tga-emulated: as until 11.41.
// 11.43: the pass over the new models (rdModel_BuildSceneNoDraw). The model loader sets 0x50c600, and the next viewport call first walks
// the whole scene without drawing it, to convert every mesh. As an island of its own it saves two stops of the emulator per mesh (up to
// 1360 meshes) and the translation of its code by the JIT; the meshes and normals inside it no longer count as islands. At a menu page
// change it runs translated since 10.46. Marker load-scene-emulated: as until 11.42.
// 11.43: the release of the old models and textures at the beginning of every load (swrAssetBuffer_ResetToIndex), 0.25 to 0.3 s in the
// emulator, most of it daFree. Marker load-free-emulated: as until 11.42.
// 11.44: the settings pages (swrRace_SettingsMenu, once per start): 48 functions that run once, ≈ 1.5 s in the emulator, nearly all of it
// for their translation by the JIT. They have no whole translation, but blocks (the menus use them): this island runs block by block.
// Marker load-settings-emulated: as until 11.43.
// 11.49: the rest of the tick in which a course loads. The region ends at the load (GOG_RACE_LOAD, RACE_TEARDOWN), and the emulator went on
// to the end of the tick: twelve racers and the first update of every object, 1.5 s for the first course of a session and 0.5 s for the
// others (unicorn_ledger of 11.44 and 11.47). SpawnRacers opens the parts of the tick (load_ticks); they are the same translations as in
// the ticks behind it. swrEvent_CallAllF0 is under way at the load and stays. Marker load-tick-emulated: as until 11.48.
enum { LOAD_SPLINE = 0x47f6f0, LOAD_MESH = 0x432d30, LOAD_NORMALS = 0x409290, LOAD_MODEL = 0x448780, LOAD_SPRITE = 0x446fb0,
    LOAD_TGA = 0x4114d0, LOAD_SCENE = 0x44de10, LOAD_FREE = 0x445aa0, LOAD_SETTINGS = 0x411950, LOAD_SPAWN = 0x4663e0,
    LOAD_TICK_F1 = 0x450930, LOAD_TICK_F2 = 0x4509b0, LOAD_TICK_F3 = 0x450a30, LOAD_TICK_VIEWS = 0x429540, LOAD_TICKS = 2 };
static const struct {
    uint32_t entry;
    uint8_t code[8];
    const char *name;
    bool blocks;  // no whole translation of the function itself: it runs in blocks, the translated functions it calls run whole
    bool tick;    // a part of every tick: only in the ticks behind a load that the emulator still runs (load_ticks)
} load_sites[] = {
    {LOAD_SPLINE, {0x81, 0xec, 0xf4, 0x01, 0x00, 0x00, 0xc7, 0x05}, "spline", false, false},
    {LOAD_MESH, {0xb8, 0x4c, 0x40, 0x02, 0x00, 0xe8, 0xf6, 0xdc}, "mesh", false, false},
    {LOAD_NORMALS, {0x83, 0xec, 0x08, 0x53, 0x8b, 0x5c, 0x24, 0x10}, "normals", false, false},
    {LOAD_MODEL, {0x83, 0xec, 0x14, 0x53, 0x55, 0x56, 0x57, 0x6a}, "model", false, false},
    {LOAD_SPRITE, {0x8b, 0x44, 0x24, 0x04, 0x50, 0xe8, 0xe6, 0xfc}, "sprite", false, false},
    {LOAD_TGA, {0x8b, 0x44, 0x24, 0x04, 0x83, 0xec, 0x20, 0x53}, "tga", false, false},
    {LOAD_SCENE, {0x8b, 0x44, 0x24, 0x04, 0x53, 0xa3, 0x04, 0x7c}, "scene", false, false},
    {LOAD_FREE, {0x8b, 0x44, 0x24, 0x04, 0x56, 0xa3, 0x14, 0xc6}, "free", false, false},
    {LOAD_SETTINGS, {0x56, 0xe8, 0xfa, 0x0c, 0x00, 0x00, 0x6a, 0x00}, "settings", true, false},
    {LOAD_SPAWN, {0x81, 0xec, 0xec, 0x01, 0x00, 0x00, 0x53, 0x55}, "spawn", false, false},
    {LOAD_TICK_F1, {0x51, 0xa1, 0xc0, 0xfe, 0x4b, 0x00, 0x56, 0x89}, "tick1", false, true},
    {LOAD_TICK_F2, {0x51, 0xa1, 0xc0, 0xfe, 0x4b, 0x00, 0x56, 0x89}, "tick2", false, true},
    {LOAD_TICK_F3, {0x51, 0xa1, 0xc0, 0xfe, 0x4b, 0x00, 0x56, 0x89}, "tick3", false, true},
    {LOAD_TICK_VIEWS, {0x81, 0xec, 0xc4, 0x00, 0x00, 0x00, 0xba, 0x20}, "views", false, true},
};
enum { LOAD_SITES = sizeof(load_sites) / sizeof(*load_sites) };
static unsigned load_site, load_refused, load_emulated;
// 11.49: ticks behind SpawnRacers whose parts may run as islands: the one that loads and, on the first course of a session, the next one
// (the paths of the race begin with its picture). The first tick that runs as a region closes them.
static unsigned load_ticks;
// 10.31: native_block_reason of the calls that ran emulated. 15 Dec: 12 = eligible, but the translation did not start.
static unsigned load_block_reasons[16];
// 10.31: per site: disabled, another region running, (15 Dec) the island's own emulated call, translations off. Until 15 Dec the
// second field also took the own call: the hook stops again at the entry when the fallback hands it to the emulator.
static unsigned load_skips[LOAD_SITES][4];
static unsigned load_stale;  // 15 Dec: islands entered while a fiber of an earlier region still waited (diagnostics)
// 15 Dec: page tables of the translations rewritten in full / extended by new entries, and their time (all regions).
static unsigned native_page_rebuilds, native_page_adds;
static uint64_t native_page_us;
static unsigned load_reported_load = ~0u;  // the load whose load_island line is out
static bool load_region;  // set for the length of RACE_REGION_LOAD
static bool first_menu_pending;  // 11.43: the menu loads, none of its pictures was presented yet (first_menu_picture)
static struct {
    unsigned calls, blocks, bridges, emulated;
    uint64_t us, emulated_us;
} load_sums[LOAD_SITES];
static bool direct_operands, direct_viewport_operands, lift_list_pack, direct_mesh_inputs, mesh_benchmark;
static bool group_benchmark, native_group_records, group_records_failed;
static bool dispatch_benchmark, batch_dispatch;
static bool list_memory_benchmark, direct_list_operands, list_locals_mismatch;
enum { BOONTA_PLANET = 0x0050ca8c, BOONTA_TRACK = 0x0050ca90 };
static bool vehicle_benchmark, link_vehicle;
static unsigned linked_contact_calls, linked_contact_blocks;
static struct {
    unsigned calls, blocks, bridges, load;
    uint64_t elapsed_us, bridge_us;
} boonta_occlusion;
static LinkedVehicleTest linked_vehicle_test;
static unsigned vehicle_frame;
static const unsigned *boonta_drawn_batches;
static unsigned boonta_replayed_frame;
static bool boonta_reference_pod;

// 0 until the race of the loaded course runs. The counter itself keeps the end of the previous race until then (09.93): from the
// second race of a session on, stage B took over in the camera flight, where the game still makes its textures and the port the
// track catalog. Ando lost all 213 track meshes that way and drove the whole race on the old path.
unsigned race_tick_boonta_frame(void)
{
    return armed && !menu_race && !race_drive_before_start() ? race_drive_boonta_frame() : 0;
}

void race_tick_boonta_replay_frame(unsigned frame)
{
    boonta_replayed_frame = frame;
}

void race_tick_boonta_replay_pod(bool reference)
{
    boonta_reference_pod = reference;
}

static bool scene_cost_probe, scene_cost_skip;

void race_tick_scene_cost_probe(bool enabled, bool skip)
{
    scene_cost_probe = enabled;
    scene_cost_skip = skip;
}

bool race_tick_scene_cost_active(void)
{
    return scene_cost_probe;
}

void race_tick_boonta_draw_counter(const unsigned *drawn_batches)
{
    boonta_drawn_batches = drawn_batches;
}

enum { TICK_COST_DEPTH = 16, VECTOR_LENGTH = 0x0042f8c0, VECTOR_LENGTH_CHECKS = 128 };
static const struct {
    uint32_t pc;
    const char *name;
} tick_cost_sites[] = {
    {VEHICLE_CONTROL, "move"},
    {VEHICLE_PHYSICS, "contact"},
    {GROUND_CONTACT, "ground_contact"},
    {0x004772f0, "ground_ray"},
    {0x0044acb0, "track_collision"},
    {0x0046b430, "neighbors"},
    {0x0046af20, "steering"},
    {0x0044ed80, "spline"},
    {0x0047ffb0, "progress"},
    {0x0046ecd0, "engine_proximity"},
    {VECTOR_LENGTH, "vector_length"},
    {0x004439f0, "collision_faces"},
    {0x00481c30, "pod_connection"},
    {0x00470610, "pod_animation"},
    {0x00471760, "pod_visual_motion"},
    {0x00472a50, "pod_visual_steering"},
};
enum { TICK_COST_SITES = sizeof(tick_cost_sites) / sizeof(tick_cost_sites[0]) };

typedef struct {
    uint64_t inclusive, exclusive;
    unsigned calls;
} TickCost;

typedef struct {
    TickCost sites[TICK_COST_SITES];
    uint64_t elapsed;
    unsigned ticks, incomplete, nesting_overflow;
} TickCosts;

typedef struct {
    uint64_t began, children;
    uint32_t resume, stack;
    unsigned site;
} TickSpan;

static const char *const tick_cost_windows[] = {
    "start", "later", "lap2_25_35", "lap3_25_35", "lap2_60_80", "lap3_60_80",
    "lap2_10_20", "lap3_80_90",
};
static TickCosts tick_costs[sizeof(tick_cost_windows) / sizeof(*tick_cost_windows)];
enum { TICK_FUNCTION_BUCKETS = 512 };

typedef struct {
    uint32_t pc;
    TickCost cost;
    uint64_t bridge;
} TickFunction;

typedef struct {
    TickFunction functions[TICK_FUNCTION_BUCKETS];
    uint64_t elapsed, overflow;
    unsigned ticks, unfinished;
} TickFunctions;

typedef struct {
    uint32_t pc;
    uint64_t start, child, bridge;
} TickFunctionSpan;

static TickFunctions tick_function_windows[sizeof(tick_cost_windows) / sizeof(*tick_cost_windows)], *tick_functions;
static bool tick_cost_report_written;
static TickFunctionSpan tick_function_stack[CALL_DEPTH + 1];

static void tick_function_finish(unsigned level, uint64_t end)
{
    TickFunctionSpan *span = &tick_function_stack[level];
    const uint64_t elapsed = end - span->start;
    const uint64_t own = elapsed - span->child;
    TickFunction *function = NULL;
    const unsigned first = (span->pc >> 4 ^ span->pc >> 12) % TICK_FUNCTION_BUCKETS;
    for (unsigned i = 0; i < TICK_FUNCTION_BUCKETS; ++i) {
        TickFunction *entry = &tick_functions->functions[(first + i) % TICK_FUNCTION_BUCKETS];
        if (!entry->pc || entry->pc == span->pc) {
            function = entry;
            break;
        }
    }
    if (function) {
        function->pc = span->pc;
        ++function->cost.calls;
        function->cost.inclusive += elapsed;
        function->cost.exclusive += own;
        function->bridge += span->bridge;
    } else {
        tick_functions->overflow += own;
    }
    if (level) tick_function_stack[level - 1].child += elapsed;
}


enum { TICK_SAMPLE_BUCKETS = 512 };
static const uint32_t sample_later_bit = UINT32_C(0x80000000);
static atomic_uint sampled_function;
static atomic_bool stop_tick_sampler;
static SceUID tick_sampler = -1;
static bool tick_sampling;
static unsigned sample_window;
static uint32_t sample_stack[CALL_DEPTH + 1];
static uint64_t sample_started, sample_tick_us[2];
static unsigned sample_ticks[2];
static struct {
    uint32_t pc;
    unsigned hits;
} tick_samples[2][TICK_SAMPLE_BUCKETS];
static unsigned sample_missed[2], sample_net[2];
static SceKernelThreadInfo sampler_info;

// Marker region-sampled: every dispatcher region of the race (tick, scene/HUD,
// lists) and the time between them, from race frame 9 to the finish, on Path A.
// A sample key packs the guest function (bits 0-23), the region (24-27) and a
// class (28-31): 0 no translator entry, 1-11 entry blocked (native_block_reason),
// 12 translator running, 13 outside any region (region = the one that ended),
// 14 entry run on the old path although eligible, 15 an old function while the
// game thread is not inside a lifted block (dispatcher checks, hand-written C at
// its addresses, host bridges).
enum {
    REGION_CLASS_OLD = 0,
    REGION_CLASS_NATIVE = 12,
    REGION_CLASS_OUTSIDE = 13,
    REGION_CLASS_ELIGIBLE_OLD = 14,
    REGION_CLASS_OLD_HOOK = 15,
    REGION_SAMPLE_BUCKETS = 8192,
    REGION_TREE_BUCKETS = 4096,
};
typedef struct {
    uint32_t key;
    unsigned hits;
} RegionSample;
static bool region_sampled, region_sampling_done, menu_sampling;
// 09.82: where the region's own code is, when no called function runs: 1 before and 2 after the dispatcher loop, else the block.
static volatile uint32_t region_detail;
static uint32_t region_entry;
static unsigned sample_region;
static uint32_t view_sample_stack[CALL_DEPTH + 1];
static atomic_uint sampled_tree[2];
// Set while the game thread runs a lifted block (step_region), for class 15.
static atomic_uchar sampled_in_block;
static RegionSample region_samples[REGION_SAMPLE_BUCKETS], region_trees[REGION_TREE_BUCKETS];
// 09.02 (marker menu-outside with menu-sampled): what runs outside the port regions. The game thread publishes its phase
// there: RACE_OUTSIDE_GUEST while Unicorn runs guest code (the sampler then takes the entry of the current x86 block,
// published by the patched JIT), otherwise a host code 0x8NNNNN (Win32 import, DirectDraw/Direct3D or DirectInput
// method, port work after a presented frame, other port work between guest calls).
static bool outside_detail;
static atomic_uint outside_phase = RACE_OUTSIDE_HOST;
static uint8_t outside_named[3 * 65536 / 8];

// 09.03: one key per known x86 function instead of per block (09.02 filled the sample table with block entries).
static uint32_t guest_function_of(uint32_t pc)
{
    unsigned low = 0, high = sizeof(guest_function_starts) / sizeof(*guest_function_starts);
    while (low < high) {
        const unsigned middle = (low + high) / 2;
        if (guest_function_starts[middle] <= pc) low = middle + 1;
        else high = middle;
    }
    if (low && pc - guest_function_starts[low - 1] < 0x4000) return guest_function_starts[low - 1];
    return pc & ~UINT32_C(0xff);
}
uint32_t race_tick_guest_function(uint32_t pc)
{
    return guest_function_of(pc);
}
// Samples per region: translated code running, old block, neither (dispatcher,
// hand-written C at its addresses, fiber switches).
static unsigned region_phase[16][3];
static unsigned region_sample_net, region_sample_missed, region_tree_missed, region_sample_runs;

static inline uint32_t *sample_stack_of(const RaceArmExecution *execution)
{
    return execution == &view_execution ? view_sample_stack : sample_stack;
}

static inline uint32_t region_sample_key(uint32_t pc, unsigned klass)
{
    return (pc & UINT32_C(0x00ffffff)) | (uint32_t)(sample_region & 15) << 24 | (uint32_t)klass << 28;
}

static void region_sample_count(RegionSample *table, unsigned size, uint32_t key, unsigned *missed)
{
    const unsigned first = (key * UINT32_C(2654435761)) >> 19;
    for (unsigned i = 0; i < size; ++i) {
        RegionSample *bucket = &table[(first + i) % size];
        if (!bucket->key || bucket->key == key) {
            bucket->key = key;
            ++bucket->hits;
            return;
        }
    }
    ++*missed;
}

// 11.33 (Hauptliste 1, markers region-sampled and menu-outside): Kern 1 fully assigned. Every sample of the game thread also goes
// to core1_samples by layer: Unicorn (guest code in the main loop, or a bridge of a region), lifted block, translated function,
// dispatcher and hand-written C, platform (Win32 import, DirectDraw/Direct3D or DirectInput method, frame end, other port work), the
// picture handoff to CPU2, waiting and preempted (the kernel's thread state). Key: bits 28-31 layer, 24-27 region (the menu screen
// with menu-sampled), 0-23 detail (x86 function, RACE_OUTSIDE_* code, step or wait reason). The run clocks of the game thread over
// the window check the sampled running share. tools/auswertung/kern1-zuordnung.py adds it up to the frame time.
enum {
    CORE1_UNASSIGNED, CORE1_UNICORN, CORE1_BLOCK, CORE1_NATIVE, CORE1_HOOK, CORE1_PLATFORM, CORE1_IMAGE, CORE1_WAIT,
    CORE1_READY, CORE1_STATE_UNKNOWN,
};
// What the game thread does around CPU2's picture (core1_step) and why it waits (core1_wait, else where it is).
enum { CORE1_STEP_IMAGE_BEGIN = 1, CORE1_STEP_IMAGE_JOIN };
enum { CORE1_WAIT_JOIN = 1, CORE1_WAIT_PACE, CORE1_WAIT_OUTER, CORE1_WAIT_HANDOFF };
static volatile uint32_t core1_step, core1_wait;
static SceUID core1_thread = -1;
static RegionSample core1_samples[REGION_SAMPLE_BUCKETS];
static unsigned core1_missed, core1_status[5], core1_dumps;
typedef struct {
    uint64_t wall_us, run_us;
    unsigned frame, pictures;
} Core1Mark;
static Core1Mark core1_first, core1_last;
static bool core1_open;
static uint64_t core1_dumped_us;

static void core1_step_end(const uint32_t *before) { core1_step = *before; }
#define CORE1_STEP(step) const uint32_t core1_step_before __attribute__((cleanup(core1_step_end))) = core1_step; \
    core1_step = (step)

// 11.42 (markers load-sampled and menu-outside): the samples of core 1 since the previous picture, whole and in slices of 0.25 s, printed for pictures
// over 0.7 s: a load, the way back from a race, a menu page, the start. Only the sampler thread writes. The game thread prints, then
// asks for a new picture, and the sampler clears its tables with its next sample.
enum { LOAD_KEYS = 1024, LOAD_SLICES = 160, LOAD_SLICE_US = 250000, LOAD_SLICE_KEYS = 6, LOAD_LAYERS = 10 };
static bool load_profile_on;
static atomic_uint load_profile_wanted;
static struct {
    unsigned picture, samples, missed;
    uint64_t since;
    RegionSample keys[LOAD_KEYS];
    struct {
        unsigned layers[LOAD_LAYERS];
        RegionSample keys[LOAD_SLICE_KEYS];
    } slices[LOAD_SLICES];
} load_profile;

static void load_profile_count(uint32_t key)
{
    const unsigned wanted = atomic_load_explicit(&load_profile_wanted, memory_order_acquire);
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (wanted != load_profile.picture || !load_profile.since) {
        memset(&load_profile, 0, sizeof(load_profile));
        load_profile.picture = wanted;
        load_profile.since = now;
    }
    key &= UINT32_C(0xf0ffffff);  // without the menu screen
    region_sample_count(load_profile.keys, LOAD_KEYS, key, &load_profile.missed);
    ++load_profile.samples;
    const uint64_t at = (now - load_profile.since) / LOAD_SLICE_US;
    const unsigned slice = at < LOAD_SLICES ? (unsigned)at : LOAD_SLICES - 1;
    ++load_profile.slices[slice].layers[key >> 28 < LOAD_LAYERS ? key >> 28 : 0];
    // The most frequent keys of the slice (space saving): a new one takes the place and the count of the rarest.
    RegionSample *keys = load_profile.slices[slice].keys, *rarest = keys;
    for (unsigned i = 0; i < LOAD_SLICE_KEYS; ++i) {
        if (keys[i].key == key) {
            ++keys[i].hits;
            return;
        }
        if (keys[i].hits < rarest->hits) rarest = &keys[i];
    }
    rarest->key = key;
    ++rarest->hits;
}

// tools/auswertung/bildprofil.py reads these lines.
void race_tick_load_profile(bool print, int32_t screen, unsigned load)
{
    static uint64_t translate_us, flush_us;
    static uint32_t translated, flushes;
    if (!load_profile_on) return;
    const UnicornVitaProfile jit = unicorn_vita_profile;
    if (print && load_profile.samples) {
        fprintf(report, "load_profile screen=%" PRId32 " race_load=%u us=%" PRIu64 " samples=%u missed=%u jit_blocks=%" PRIu32
            " jit_us=%" PRIu64 " jit_flushes=%" PRIu32 " jit_flush_us=%" PRIu64 "\n", screen, load,
            sceKernelGetSystemTimeWide() - load_profile.since, load_profile.samples, load_profile.missed, jit.translate.calls - translated,
            jit.exact_translate_us - translate_us, jit.cache_flushes - flushes, jit.exact_flush_us - flush_us);
        for (unsigned i = 0; i < LOAD_KEYS; ++i)
            if (load_profile.keys[i].key)
                fprintf(report, "load_profile_key key=%08" PRIx32 " hits=%u\n", load_profile.keys[i].key, load_profile.keys[i].hits);
        for (unsigned i = 0; i < LOAD_SLICES; ++i) {
            unsigned total = 0;
            for (unsigned k = 0; k < LOAD_LAYERS; ++k) total += load_profile.slices[i].layers[k];
            if (!total) continue;
            fprintf(report, "load_profile_slice at=%u layers=", i);
            for (unsigned k = 0; k < LOAD_LAYERS; ++k) fprintf(report, "%s%u", k ? "/" : "", load_profile.slices[i].layers[k]);
            fputs(" keys=", report);
            for (unsigned k = 0; k < LOAD_SLICE_KEYS; ++k)
                if (load_profile.slices[i].keys[k].hits)
                    fprintf(report, "%s%08" PRIx32 ":%u", k ? "," : "", load_profile.slices[i].keys[k].key,
                        load_profile.slices[i].keys[k].hits);
            fputc('\n', report);
        }
        fflush(report);
    }
    translate_us = jit.exact_translate_us;
    flush_us = jit.exact_flush_us;
    translated = jit.translate.calls;
    flushes = jit.cache_flushes;
    atomic_fetch_add_explicit(&load_profile_wanted, 1, memory_order_release);
}

static void core1_count(uint32_t key)
{
    if (load_profile_on) load_profile_count(key);
    else region_sample_count(core1_samples, REGION_SAMPLE_BUCKETS, key, &core1_missed);
}

static volatile uint32_t gap_where;  // 11.41: the address the gap runs (race_tick_gap_step)

static void core1_note(uint32_t key, bool in_block, bool running)
{
    SceKernelThreadInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    const bool known = sceKernelGetThreadInfo(core1_thread, &info) >= 0;
    core1_last = (Core1Mark){sceKernelGetSystemTimeWide(), known ? info.runClocks : core1_last.run_us, race_tick_boonta_frame(),
        image_pace.pictures};
    if (!core1_open) {
        core1_first = core1_last;
        core1_open = true;
    }
    const unsigned klass = key >> 28;
    // In a race the region bits of a sample outside the regions are 0 (the menu profile keeps the screen there).
    const uint32_t region = klass == REGION_CLASS_OUTSIDE && !menu_sampling ? 0 : key & UINT32_C(0x0f000000);
    const uint32_t phase = atomic_load_explicit(&outside_phase, memory_order_relaxed);
    const bool guest = phase == RACE_OUTSIDE_GUEST, host = phase == RACE_OUTSIDE_HOST;
    const bool gap = phase == RACE_OUTSIDE_GAP;
    uint32_t detail = key & UINT32_C(0x00ffffff);
    if (klass != REGION_CLASS_OUTSIDE && detail == region_entry) detail = region_detail & UINT32_C(0x00ffffff);
    // SceThreadStatus: 1 running, 2 ready, 8 waiting.
    ++core1_status[!known ? 4 : info.status == 1 ? 0 : info.status == 2 ? 1 : info.status == 8 ? 2 : 3];
    uint32_t layer;
    if (!known) {
        layer = CORE1_STATE_UNKNOWN;
    } else if (info.status == 2) {
        layer = CORE1_READY;
    } else if (info.status != 1) {
        layer = CORE1_WAIT;
        // A known reason (1-4), else where the thread waits: a Win32 import (Sleep), a method or the frame end (0x8N0000 codes),
        // other port work (0x8f0000) or the x86 function of a region.
        const uint32_t reason = core1_wait;
        detail = reason ? reason : !guest && !host ? phase & UINT32_C(0x00ffffff)
            : klass == REGION_CLASS_OUTSIDE || guest ? RACE_OUTSIDE_HOST : detail;
    } else if (core1_step) {
        layer = CORE1_IMAGE;
        detail = core1_step;
    } else if (guest) {
        layer = CORE1_UNICORN;
        detail = guest_function_of(__atomic_load_n(&unicorn_vita_guest_pc, __ATOMIC_RELAXED) & UINT32_C(0x007fffff));
    } else if (gap) {
        // 11.41: as inside a region. A translation counts for the code of the frame that called it.
        layer = running ? CORE1_NATIVE : in_block ? CORE1_BLOCK : CORE1_HOOK;
        detail = guest_function_of(gap_where & UINT32_C(0x007fffff));
    } else if (!host) {
        layer = CORE1_PLATFORM;
        detail = phase & UINT32_C(0x00ffffff);
    } else if (klass == REGION_CLASS_OUTSIDE) {
        layer = CORE1_PLATFORM;
        detail = RACE_OUTSIDE_HOST;
    } else {
        layer = running ? CORE1_NATIVE : in_block ? CORE1_BLOCK : CORE1_HOOK;
    }
    core1_count(layer << 28 | region | (detail & UINT32_C(0x00ffffff)));
}

// The table so far (also every 15 s while menu-sampled runs: a menu session ends without a race, Racer is closed from outside).
static void core1_report(bool final)
{
    unsigned samples = 0;
    for (unsigned i = 0; i < 5; ++i) samples += core1_status[i];
    fprintf(report, "core1_window dump=%u final=%u wall_us=%" PRIu64 " run_us=%" PRIu64 " frames=%u pictures=%u samples=%u missed=%u"
        " running=%u ready=%u waiting=%u other=%u unknown=%u\n", core1_dumps++, final, core1_last.wall_us - core1_first.wall_us,
        core1_last.run_us - core1_first.run_us, core1_last.frame - core1_first.frame, core1_last.pictures - core1_first.pictures,
        samples, core1_missed, core1_status[0], core1_status[1], core1_status[2], core1_status[3], core1_status[4]);
    for (unsigned i = 0; i < REGION_SAMPLE_BUCKETS; ++i)
        if (core1_samples[i].key) fprintf(report, "core1_sample key=%08" PRIx32 " hits=%u\n", core1_samples[i].key, core1_samples[i].hits);
    fflush(report);
}

static void publish_region_depth(const uint32_t *stack, unsigned depth)
{
    // While CPU2 builds a picture the samples belong to the game thread; CPU2 has its own (worker_samples.h).
    if (stack == view_sample_stack && scene_dispatch.tail_job) return;
    // Subtrees: the region's direct callee (tag 1) and the one below it (tag 2).
    atomic_store_explicit(&sampled_tree[0], depth >= 1 ? (stack[1] & UINT32_C(0x0fffffff)) | UINT32_C(0x10000000) : 0,
        memory_order_relaxed);
    atomic_store_explicit(&sampled_tree[1], depth >= 2 ? (stack[2] & UINT32_C(0x0fffffff)) | UINT32_C(0x20000000) : 0,
        memory_order_relaxed);
    atomic_store_explicit(&sampled_function, stack[depth], memory_order_relaxed);
}

static void publish_region_value(uint32_t key, uint32_t tree0, uint32_t tree1)
{
    atomic_store_explicit(&sampled_tree[0], tree0, memory_order_relaxed);
    atomic_store_explicit(&sampled_tree[1], tree1, memory_order_relaxed);
    atomic_store_explicit(&sampled_function, key, memory_order_relaxed);
}

// Stall watchdog (marker region-sampled): when no dispatcher region starts for
// 5 s during the sampled race, record where the game thread is (at most 3 times).
static void report_stall(unsigned runs)
{
    const RaceArmExecution *const e = &game_execution;
    const unsigned d = e->call_depth;
    fprintf(report, "race_stall runs=%u eip=%08" PRIx32 " esp=%08" PRIx32 " depth=%u ret=%08" PRIx32 ",%08" PRIx32
        " key=%08x in_block=%u", runs, e->cpu.eip, e->cpu.esp, d, d ? e->return_address[d - 1] : 0,
        d > 1 ? e->return_address[d - 2] : 0, atomic_load_explicit(&sampled_function, memory_order_relaxed),
        (unsigned)atomic_load_explicit(&sampled_in_block, memory_order_relaxed));
#if VITA_GOG_NATIVE
    fprintf(report, " fibers=%u fiber_entry=%08" PRIx32 " await=%08" PRIx32 "/%08" PRIx32 " await_steps=%llu",
        race_native_fiber_depth(), race_native_fiber_entry(), race_native_await_eip, race_native_await_esp,
        (unsigned long long)race_tick_native_await_steps);
#endif
    fputc('\n', report);
}

static int sample_tick_functions(SceSize bytes, void *args)
{
    (void)bytes;
    (void)args;
    sampler_info.size = sizeof(sampler_info);
    sceKernelGetThreadInfo(sceKernelGetThreadId(), &sampler_info);
    uint32_t random = (uint32_t)sceKernelGetSystemTimeWide();

    while (!atomic_load_explicit(&stop_tick_sampler, memory_order_relaxed)) {
        random = random * UINT32_C(1664525) + UINT32_C(1013904223);
        sceKernelDelayThread(200 + (random >> 24));
        if (region_sampled) {
            static unsigned stall_runs, stall_reports;
            static uint64_t stall_since;
            const unsigned runs = region_sample_runs;  // racy read, diagnostics only
            const uint64_t now = sceKernelGetSystemTimeWide();
            if (runs != stall_runs || !runs || region_sampling_done) {
                stall_runs = runs;
                stall_since = now;
            } else if (stall_reports < 3 && now - stall_since > 5000000) {
                report_stall(runs);
                stall_since = now;
                ++stall_reports;
            }
            if (!menu_sampling && !race_drive_region_sampled_at(race_tick_boonta_frame())) continue;
            uint32_t key = atomic_load_explicit(&sampled_function, memory_order_relaxed);
            if (!key) {
                // 11.33: inside the window every sample has a key; a sample without one counts as unassigned.
                if (outside_detail && core1_open && !region_sampling_done) {
                    ++core1_status[3];
                    core1_count(CORE1_UNASSIGNED << 28);
                }
                continue;
            }
            const unsigned klass = key >> 28;
            const bool in_block = atomic_load_explicit(&sampled_in_block, memory_order_relaxed);
#if VITA_GOG_NATIVE
            const bool running = race_native_running;
#else
            const bool running = false;
#endif
            if (outside_detail && core1_thread >= 0) core1_note(key, in_block, running);
            if (klass == REGION_CLASS_OUTSIDE && outside_detail) {
                const uint32_t phase = atomic_load_explicit(&outside_phase, memory_order_relaxed);
                const uint32_t detail = phase != RACE_OUTSIDE_GUEST ? phase
                    : guest_function_of(__atomic_load_n(&unicorn_vita_guest_pc, __ATOMIC_RELAXED) & UINT32_C(0x007fffff));
                key = (key & UINT32_C(0xff000000)) | (detail & UINT32_C(0x00ffffff));
            }
            if (klass != REGION_CLASS_OUTSIDE && (key & UINT32_C(0x00ffffff)) == region_entry)
                key = (key & UINT32_C(0xff000000)) | (region_detail & UINT32_C(0x00ffffff));
            if (klass != REGION_CLASS_OUTSIDE) {
                // 08.55: a translated frame on top does not mean translated code
                // runs: the old path may run its rest or a call it handed over.
                ++region_phase[key >> 24 & 15][running ? 0 : in_block ? 1 : 2];
                if (klass == REGION_CLASS_NATIVE && !running)
                    key = (key & UINT32_C(0x0fffffff))
                        | (uint32_t)(in_block ? REGION_CLASS_OLD : REGION_CLASS_OLD_HOOK) << 28;
                else if (klass != REGION_CLASS_NATIVE && !in_block && !running)
                    key = (key & UINT32_C(0x0fffffff)) | (uint32_t)REGION_CLASS_OLD_HOOK << 28;
            }
            ++region_sample_net;
            region_sample_count(region_samples, REGION_SAMPLE_BUCKETS, key, &region_sample_missed);
            for (unsigned t = 0; t < 2; ++t) {
                const uint32_t tree = atomic_load_explicit(&sampled_tree[t], memory_order_relaxed);
                if (tree) region_sample_count(region_trees, REGION_TREE_BUCKETS, tree, &region_tree_missed);
            }
            continue;
        }
        const uint32_t packed = atomic_load_explicit(&sampled_function, memory_order_relaxed);
        const uint32_t pc = packed & ~sample_later_bit;
        if (!pc) continue;
        const unsigned window = (packed & sample_later_bit) != 0;
        ++sample_net[window];
        const unsigned first = (pc >> 4 ^ pc >> 12) % TICK_SAMPLE_BUCKETS;
        for (unsigned i = 0; i < TICK_SAMPLE_BUCKETS; ++i) {
            const unsigned index = (first + i) % TICK_SAMPLE_BUCKETS;
            if (!tick_samples[window][index].pc || tick_samples[window][index].pc == pc) {
                tick_samples[window][index].pc = pc;
                ++tick_samples[window][index].hits;
                break;
            }
            if (i + 1 == TICK_SAMPLE_BUCKETS) ++sample_missed[window];
        }
    }
    return 0;
}

uint32_t race_tick_outside_phase(uint32_t phase)
{
    if (!outside_detail || race_tick_scene_tail_producer()) return RACE_OUTSIDE_HOST;
    return atomic_exchange_explicit(&outside_phase, phase, memory_order_relaxed);
}

uint32_t race_tick_outside_enter(uint32_t phase, const char *name)
{
    if (!outside_detail || race_tick_scene_tail_producer()) return RACE_OUTSIDE_HOST;
    const unsigned kind = phase >> 16 & 15;
    if (kind >= 1 && kind <= 3) {
        const unsigned bit = (kind - 1) * 65536 + (phase & 0xffff);
        if (!(outside_named[bit / 8] & 1u << (bit % 8))) {
            outside_named[bit / 8] |= (uint8_t)(1u << (bit % 8));
            fprintf(report, "outside_name code=%06" PRIx32 " name=%s\n", phase, name ? name : "?");
        }
    }
    return atomic_exchange_explicit(&outside_phase, phase, memory_order_relaxed);
}

static void start_tick_sampler(FILE *log)
{
    core1_thread = sceKernelGetThreadId();
#if RACE_READ_COUNTS
    race_read_count_owner[0] = race_view_tls_key();
#endif
    menu_sampling = race_drive_menu_sampled();
    region_sampled = race_drive_region_sampled() || menu_sampling;
    // 09.40: marker menu-outside also details the time outside the regions in the race (with region-sampled).
    outside_detail = region_sampled && race_drive_menu_outside() && unicorn_vita_sample_guest_pc;
    load_profile_on = outside_detail && race_drive_load_sampled();
    if (load_profile_on) unicorn_vita_exact_jit = 1;
    if (region_sampled) fprintf(log, "menu_outside=%s\n", outside_detail ? "enabled" : race_drive_menu_outside() ? "no_guest_pc" : "off");
    if (!race_drive_boonta_tick_sampled() && !region_sampled) return;
    if (region_sampled) fputs("region_sampler=enabled\n", log);
    tick_sampler = sceKernelCreateThread("RacerTickSampler", sample_tick_functions, sceKernelGetThreadCurrentPriority(),
        16 * 1024, 0, 0x80000, NULL);
    const int status = tick_sampler < 0 ? tick_sampler : sceKernelStartThread(tick_sampler, 0, NULL);
    if (status < 0 && tick_sampler >= 0) {
        sceKernelDeleteThread(tick_sampler);
        tick_sampler = -1;
    }
    fprintf(log, "tick_sampler_start=%d\n", status);
    // The start of the game as well: without a key the sampler takes nothing before the first region.
    if (load_profile_on) publish_region_value(region_sample_key(0, REGION_CLASS_OUTSIDE), 0, 0);
}

static void finish_tick_sampler(void)
{
    if (tick_sampler < 0) return;
    atomic_store_explicit(&stop_tick_sampler, true, memory_order_relaxed);
    sceKernelWaitThreadEnd(tick_sampler, NULL, NULL);
    sceKernelDeleteThread(tick_sampler);
    tick_sampler = -1;
    fprintf(report, "tick_sampler_done core=%d affinity=0x%08" PRIx32 "\n",
        sampler_info.currentCpuId, (uint32_t)sampler_info.currentCpuAffinityMask);
    if (region_sampled) {
        unsigned keys = 0, trees = 0;
        for (unsigned i = 0; i < REGION_SAMPLE_BUCKETS; ++i) keys += region_samples[i].key != 0;
        for (unsigned i = 0; i < REGION_TREE_BUCKETS; ++i) trees += region_trees[i].key != 0;
        fprintf(report, "region_sample_summary samples=%u dropped=%u tree_dropped=%u keys=%u trees=%u runs=%u\n",
            region_sample_net, region_sample_missed, region_tree_missed, keys, trees, region_sample_runs);
        if (outside_detail) core1_report(true);
        for (unsigned r = 0; r < 16; ++r)
            if (region_phase[r][0] | region_phase[r][1] | region_phase[r][2])
                fprintf(report, "region_phase region=%u native=%u block=%u other=%u\n",
                    r, region_phase[r][0], region_phase[r][1], region_phase[r][2]);
        for (unsigned i = 0; i < REGION_SAMPLE_BUCKETS; ++i)
            if (region_samples[i].key)
                fprintf(report, "region_sample key=%08" PRIx32 " hits=%u\n", region_samples[i].key, region_samples[i].hits);
        for (unsigned i = 0; i < REGION_TREE_BUCKETS; ++i)
            if (region_trees[i].key)
                fprintf(report, "region_tree key=%08" PRIx32 " hits=%u\n", region_trees[i].key, region_trees[i].hits);
        fflush(report);
        return;
    }
    for (unsigned w = 0; w < 2; ++w) {
        fprintf(report, "tick_sample_window window=%s ticks=%u elapsed_us=%" PRIu64 " samples=%u dropped=%u\n",
            tick_cost_windows[w], sample_ticks[w], sample_tick_us[w], sample_net[w], sample_missed[w]);
        for (unsigned i = 0; i < TICK_SAMPLE_BUCKETS; ++i) {
            if (!tick_samples[w][i].pc) continue;
            fprintf(report, "tick_sample window=%s pc=%08" PRIx32 " hits=%u\n",
                tick_cost_windows[w], tick_samples[w][i].pc, tick_samples[w][i].hits);
        }
    }
}

static void publish_tick_function(uint32_t pc)
{
    atomic_store_explicit(&sampled_function, pc | (sample_window ? sample_later_bit : 0), memory_order_relaxed);
}

// Current function of the execution after a call or return.
static void publish_sample(const RaceArmExecution *execution)
{
    const uint32_t *stack = sample_stack_of(execution);
    if (region_sampled) publish_region_depth(stack, execution->call_depth);
    else publish_tick_function(stack[execution->call_depth]);
}

void race_tick_region_sampling_finished(void)
{
    if (!region_sampled || region_sampling_done) return;
    region_sampling_done = true;
    tick_sampling = false;
    publish_region_value(0, 0, 0);
    finish_tick_sampler();
}

static unsigned vector_length_checked, vector_length_native, vector_length_fallback;
static bool vector_length_failed;
static bool pod_deform_failed, profile_connection_mesh, omit_connection_mesh;
static bool profile_race_hud, omit_race_hud, native_race_hud, race_hud_sprite_group;
static bool audit_hud_output, omit_hud_output, screen_hud_draw;
static bool audit_hud_geometry, omit_hud_geometry, native_hud_glyphs, cached_hud_sprites;
static bool native_hud_text_packet;
static bool recording_hud_sprite, sprite_inline_memory;
#if VITA_GOG_RACE_PLAY
static struct {
    bool off, failed, pending;
    unsigned load, load_checks, since, compared;
    uint32_t stack, out;
    int found;
    float points[HUD_SPLINE_SAMPLE_LIMIT][2];
} minimap;  // 11.68, see run_minimap_points
static struct {
    bool off, failed, pending;
    unsigned load, load_checks, since, compared, pictures, drawn, refused, first;
    MinimapDots dots;
} minimap_dots;  // 11.71, see run_minimap_dots
static struct {
    bool off, failed, pending, timing;
    unsigned load, load_checks, since, compared, declined, own_calls, old_calls;
    int32_t screen;
    uint32_t stack;
    uint8_t *kept;  // while a comparison runs: the pieces before the call, behind them as this code left them
    uint64_t began, own_us, old_us;
} animation;  // 11.96, see run_model_animations
#endif
static unsigned hud_map_checked;
static bool hud_map_rejected;
enum { HUD_SPRITE_LIMIT = 400, HUD_SPRITE_WORDS = 8, HUD_SPRITE_FLAGS = 5, SPRITE_VISIBLE = 0x20 };
static struct {
    bool projected[HUD_SPRITE_LIMIT];
    unsigned load;
    uint32_t saved[HUD_SPRITE_LIMIT];
    uint32_t *flags;
    unsigned count;
} hud_probe_sprites;
typedef struct {
    uint64_t start, elapsed;
    unsigned count;
} InitialTickCheck;

static struct {
    InitialTickCheck spline;
    bool enabled;
} initial_checks;

static void start_initial_tick_check(InitialTickCheck *span)
{
    if (initial_checks.enabled) span->start = sceKernelGetSystemTimeWide();
}

static void finish_initial_tick_check(InitialTickCheck *span)
{
    if (!span->start) return;
    span->elapsed += sceKernelGetSystemTimeWide() - span->start;
    span->start = 0;
    ++span->count;
}

static unsigned pod_deform_verified, pod_deform_calls;
static bool pod_normal_failed;
static unsigned pod_normal_verified, pod_normal_calls;
enum {
    HUD_MAP_LIMIT = 20, HUD_MAP_POSITIONS = 0x00e9a4a0, HUD_MAP_VALUES = 0x00e9a840,
    HUD_SCORE_ARRAY = 0x00e28960, HUD_SCORE_STRIDE = 0x88, HUD_SCORE_ACTOR = 0x84,
    HUD_SCORE_PLACE = 0x5c, HUD_ACTOR_POSITION = 0x50, HUD_LOCAL_SCORE_2 = 0x00e27820,
    HUD_LOCAL_COUNT = 0x0050ca18,
};
typedef struct {
    uint32_t used;
    uint32_t position[HUD_MAP_LIMIT][3];
    int32_t value[HUD_MAP_LIMIT];
} HudMapBatch;
static const Shared *draw_page;
static bool direct_draw_page = true, port_paths_benchmark, draw_page_mismatch;
static unsigned draw_page_verified, draw_reads, draw_fallback_reads, draw_samples;
static uint64_t draw_sample_us;
static unsigned list_locals_checked, list_kernel_calls, list_kernel_batches;
static uint64_t list_kernel_us;
static bool mesh_reads_benchmark, mapped_mesh_reads, projection_benchmark, mesh_projection;
static bool mesh_pipeline_benchmark, mesh_pipeline_enabled, static_track_benchmark, retained_model_frame;
enum { QUEUE_MESH = 0x0044cdc1, DRAW_NODE = 0x0044d7c0, DRAW_NODE_RETURN = 0x0044dad4, DRAW_MESH = 0x0048f210, MESH_EMPTY_END = 0x0048f27a,
    FLUSH_OPAQUE = 0x0048dce0, FLUSH_ALPHA = 0x0048dd80,
    TRACK_ROOT_REF = 0x00e287ec, POD_ROOT = 0x00e27800, LOCAL_SCORE_REF = 0x00e2899c,
    SCORE_POD = 0x84, POD_PARTS = 0x344, POD_LOD_BODY = 0x348, POD_LOD_SELECTOR = 0x34c };

typedef enum { MESH_OTHER, MESH_TRACK, MESH_OPPONENT, MESH_PLAYER, MESH_GROUP_COUNT } MeshGroup;
#if VITA_GOG_WORLD_CULL
static const WorldCategory world_groups[MESH_GROUP_COUNT] = {
    [MESH_OTHER] = WORLD_EFFECT, [MESH_TRACK] = WORLD_TRACK,
    [MESH_OPPONENT] = WORLD_OPPONENT, [MESH_PLAYER] = WORLD_PLAYER,
};
#endif
typedef struct {
    uint64_t us;
    unsigned calls, triangles;
} MeshProfileCount;
typedef struct {
    MeshProfileCount group[MESH_GROUP_COUNT], decision[TRACK_DECISION_COUNT];
    unsigned incomplete, invalid_cache, track_roots, pod_roots, player_roots, unattributed, attribution_errors;
    unsigned track_returns, pod_returns, player_returns;
    bool used;
} MeshProfileFrame;

static MeshProfileFrame mesh_profile_frames[RACE_TRACK_GPU_FRAMES];
static MeshProfileFrame *mesh_profile;
static bool mesh_attribution;
// 09.44 diagnostic (marker scene-counters), see scene_counter_dispatch.
static bool scene_counters;
static void scene_counter_close(void);
static MeshProfileFrame late_mesh_profile;
static unsigned late_mesh_frames;
static struct {
    uint64_t last_mesh_wall, scene_cpu, first_mesh_cpu, submitted_cpu;
    int32_t screen;
} scene_phase;
static uint32_t retained_track_leaf;

enum { MESH_INVERSE = 0x00492680, MESH_INVERSE_RETURN = 0x0048f2fd, INVERSE_SLOTS = 128, INVERSE_WAYS = 4, INVERSE_CHECKS = 128 };
typedef struct {
    uint32_t model[12], result[12], scratch[3];
    uint16_t control, entry_status, exit_status;
    unsigned frame;
    bool valid;
} MeshInverse;
static MeshInverse inverse_cache[INVERSE_SLOTS];
static struct {
    MeshInverse *entry;
    uint32_t stack, output, input;
    uint32_t flags;
    bool expect_hit;
} inverse_pending;
static bool inverse_enabled, inverse_failed;
static unsigned inverse_checked, inverse_hits, inverse_misses, inverse_same_frame, inverse_frame;
enum { MESH_PLACEMENTS = 2048, HANGAR_POD_HEADER = 0x00e2993c };
static struct {
    uint32_t model, leaf;
    MeshGroup group;
} mesh_placements[MESH_PLACEMENTS];
static struct {
    uint32_t track, player, lod_body, lod_selector, track_stack, pod_stack, player_stack;
    bool active;
    unsigned cache_begin[2], triangles;
    uint64_t began;
    uint32_t placement;
    MeshGroup group;
    StaticTrackDecision decision;
} mesh_sample;
static uint32_t track_leaf, track_leaf_stack, current_mesh_leaf;
static uint64_t mesh_eligibility_us;
static bool native_mesh_benchmark, native_mesh_transform, wide_mesh_benchmark, wide_mesh_transform, direct_draw_stream;
static unsigned draw_stream_vertices, draw_stream_indices;
enum { SPLINE_ENTRY = 0x0044ed80, SPLINE_CHECKS = 64, SPLINE_CHECK_EVERY = 8192 };
typedef struct {
    SplineMatrixCall call;
    bool active;
} SplineShadow;

static unsigned spline_mode, spline_variant;
static unsigned spline_native_calls, spline_rejected_calls, spline_segment_calls;
static unsigned spline_checked[5][2];
static bool spline_failed[5][2], spline_fast, spline_measured, spline_racing;
static struct {
    bool old;
    unsigned native, compared, rejected, since, timed;
    uint64_t own_us, translated_us;  // of the first calls of each race
} spline_bridge;  // 11.72, see bridge_spline_call
static bool initial_tick_preflight;
static unsigned prerelease_spline_load;
static uint64_t spline_native_us;
static unsigned mesh_pipeline_attempts, mesh_pipeline_completed;
static uint64_t mesh_transform_us;
static bool format_benchmark, format_native, format_failed, format_text_failed, format_text_buffer;
static unsigned format_text_checked;
static uint32_t format_text_result;
static unsigned format_checked;
enum { FORMAT_STACK_BYTES = 1024, FORMAT_OUTPUT_BYTES = 96, FORMAT_CHECKS = 16 };
static struct {
    uint32_t stack, output;
    bool active, failed;
} format_guard;
static unsigned group_checks, group_records_count, groups_measured, batched_blocks;
static uint64_t group_elapsed_us;
enum { MESH_GROUP_START = 0x0044ca00, GROUP_RECORDS = 0x0044caf7, GROUP_RECORDS_END = 0x0044cbd4,
    SCENE_MODEL_QUEUE_DONE = 0x0044ddf3, SCENE_DRAIN_MODELS = 0x00490c80 };
bool race_tick_inline_memory;
RaceTickMemory race_tick_image_memory, race_tick_stack_memory, race_tick_vehicle_memory, race_tick_heap_memory;
bool race_tick_heap_inline;
unsigned race_tick_heap_checks;
static bool heap_benchmark, heap_check_failed;
#if VITA_GOG_COLLISION_LIVE
static bool direct_tick_collision;
#endif
enum { HANGAR_SPLASH = 1, HANGAR_RACER = 9, HANGAR_PLANET = 12, HANGAR_SELECTION = 0x00e295d0 };
static int32_t hangar_screen = -1;
static uint32_t retained_planet_selection = UINT32_MAX;
static bool native_pod_model_frame, retained_planet_frame;
static unsigned hangar_frames, hangar_mesh_calibration_frames;
// Point 9 diagnostic (08.84): region hook calls and activations per menu frame after a race.
static unsigned menu_hook_calls[RACE_REGION_OUTER_ALPHA + 1], menu_hook_active[RACE_REGION_OUTER_ALPHA + 1],
    menu_hook_stack[RACE_REGION_OUTER_ALPHA + 1];
// Point 9 diagnostic (08.85/08.87): ARM-to-guest calls still to trace (race transition, first vehicle menu after a race).
static unsigned transition_bridges;
static uint64_t hangar_presented;
static unsigned fallback_meshes, lod_switches, play_frames;
static bool dispatch_code_map;
static void init_dispatch_code_bits(void);
#endif
#if VITA_GOG_HUD_CAPTURE
static bool capture_arm;

const char *race_tick_hud_capture_mode(void)
{
    return capture_arm ? "arm" : "x86";
}
#endif
#if VITA_GOG_RACE_SCENE
static unsigned scene_completed, previous_batches, previous_triangles;
static unsigned scene_transforms, scene_meshes;
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
enum { SCENE_BRANCH_CHECKS = 64 };
typedef struct {
    CPU expected;
    uint32_t argument_words[3], children;
    unsigned skipped;
    bool pending, set_children, set_arguments, linked_before;
} SceneBranchCheck;
static SceneBranchCheck scene_branch_check;
static bool scene_branch_native, scene_branch_failed, scene_branch_replay_disabled;
static unsigned scene_branch_verified[2], scene_branch_calls, scene_branch_skipped;
enum { SCENE_BRANCH_TIMES = 256 };
typedef struct {
    uint64_t scene, root, root_return, drain, drain_return, end;
    unsigned race_frame, frame, native_calls, skipped;
} SceneBranchTiming;
static SceneBranchTiming scene_branch_times[SCENE_BRANCH_TIMES];
static unsigned scene_branch_times_count;
static bool scene_branch_trace;
#endif
#endif
#if VITA_GOG_RACE_HUD
static unsigned hud_completed;
#endif
#if VITA_GOG_RACE_LIST
static unsigned lists_completed, list_packs, list_host_calls, list_pack_resumes;
static uint64_t worker_host_calls;  // race_worker_host_call
static bool list_pack_bridge, list_pack_stopped;
#endif
#if VITA_GOG_RACE_PLAY
static unsigned list_pack_checked, lifted_list_packs;
static bool list_pack_mismatch;
#endif
static BridgeSite bridge_sites[BRIDGE_SITES];
static void report_bridges(void);
static const uint8_t tick_call[] = {0xe8, 0x8a, 0x0f, 0xfe, 0xff};
static Shared shared[REGIONS], *cached[ADDRESS_CACHE];
#if VITA_GOG_RACE_PLAY
static Shared *scene_cached[ADDRESS_CACHE];
#endif
#if VITA_GOG_RACE_FLOW
bool race_tick_flow_fast;
bool race_tick_chain_calls;
bool race_tick_track_record_dispatch;

void race_tick_set_track_record_dispatch(bool enabled)
{
    race_tick_track_record_dispatch = enabled;
}

static const Shared *flow_image, *flow_stack;
static uint32_t flow_stack_base;
#endif
#if VITA_GOG_RACE_PLAY
static bool menu_material_x86;
// 11.34 (main list step 3): daAlloc runs translated wherever the dispatcher reaches it (load islands, menus, race). Until 11.33
// only the hangar preview did; elsewhere every call went through a Unicorn bridge, 254 µs each (Spice Mine Run 11.32: 23,877
// calls, 6.1 s, nearly all in the mesh load). Marker alloc-x86: the old bridge outside the preview.
static bool alloc_x86;
static bool hangar_texture_fallback;  // 11.36: marker hangar-texture-fallback = workshop texture loads in Unicorn as until 11.35
static uint32_t menu_material, menu_material_textures, menu_material_surface, menu_material_vtable;
#endif

static void fail_guest_access(uint32_t address, size_t size, uc_err error, bool write)
{
    arm_execution()->failed_address = address;
    arm_execution()->failed_size = size;
    arm_execution()->failed_error = error;
    arm_execution()->failed_write = write;
    longjmp(arm_execution()->failure, 1);
}

uint32_t g_image_delta;

static bool contains(const Shared *entry, uint32_t address, size_t length)
{
    const uint32_t offset = address - entry->start;
    return offset < entry->size && length <= entry->size - offset;
}

#if VITA_GOG_RACE_PLAY
static SceneMaterialWord *scene_material_word(uint32_t address)
{
    const unsigned mask = SCENE_MATERIAL_WORDS - 1;
    unsigned slot = ((address >> 2) ^ (address >> 16)) & mask;
    for (unsigned attempt = 0; attempt < SCENE_MATERIAL_WORDS; ++attempt, slot = (slot + 1) & mask) {
        SceneMaterialWord *word = &scene_dispatch.material_words[slot];
        if (!word->guest || word->guest == address) return word;
    }
    return NULL;
}
#endif

static void *resolve(uint32_t address, size_t length, bool write)
{
    RACE_READ_COUNT(RACE_COUNT_RESOLVE);
#if VITA_GOG_RACE_PLAY
    if (__builtin_expect(frame_image_tracking, false)) {
        if (scene_dispatch.image_job && arm_execution() == &view_execution) return image_at(address, length, write);
        if (write) frame_image_note_tick(address, length);
    }
#else
    (void)write;
#endif
#if VITA_GOG_RACE_PLAY
    if (__builtin_expect(race_tick_scene_scratch_live, false)) {
        void *scene = race_tick_scene_scratch_at(address, length);
        if (scene) return scene;
        if (length == sizeof(uint32_t) && race_tick_scene_tail_producer()
            && address >= scene_dispatch.first_material_word && address <= scene_dispatch.last_material_word) {
            const SceneMaterialWord *word = scene_material_word(address);
            if (word && word->guest == address) return (void *)&word->value;
        }
    }
    if (atomic_load_explicit(&race_tick_view_stack_active, memory_order_relaxed) && flow_stack
        && contains(flow_stack, address, length)) {
        void *private = race_tick_view_stack_at(address, length);
        if (private) return private;
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (draw_page && contains(draw_page, address, length)) {
        return direct_draw_page ? draw_page->bytes + (address - draw_page->start) : NULL;
    }
#endif
#if VITA_GOG_RACE_FLOW
    if (race_tick_flow_fast) {
        const Shared *entry = address >= flow_stack_base ? flow_stack : flow_image;
        if (entry && contains(entry, address, length)) {
            return entry->bytes + (address - entry->start);
        }
    }
#endif
    const uint32_t index = ((address >> 12) ^ (address >> 20)) % ADDRESS_CACHE;
    Shared **cache = cached;
#if VITA_GOG_RACE_PLAY
    if (race_tick_scene_tail_producer()) cache = scene_cached;
#endif
    Shared *entry = cache[index];
    if (entry && contains(entry, address, length)) {
        return entry->bytes + (address - entry->start);
    }
    for (unsigned i = 0; i < shared_count; ++i) {
        if (contains(&shared[i], address, length)) {
            cache[index] = &shared[i];
            return shared[i].bytes + (address - shared[i].start);
        }
    }
    return NULL;
}

// Most callers write through the pointer; reads with a value go through race_tick_read.
static void *at(uint32_t address, size_t length)
{
    return resolve(address, length, true);
}

// Only for reading. A range from at() counts as written: its pages go over to CPU2 for the next picture (frame_image.c).
static const void *look(uint32_t address, size_t length)
{
    return resolve(address, length, false);
}

#if VITA_GOG_RACE_PLAY
// CPU2 while it builds a whole picture: its image of the changing memory, its own stack window, and the live memory for
// everything that does not change in a race.
static void *image_at(uint32_t address, size_t length, bool write)
{
    if (flow_stack && contains(flow_stack, address, length)) return race_tick_view_stack_at(address, length);
    void *image = view_image(address, length);
    if (image) {
        if (write) frame_image_note_scene(address, length);
        return image;
    }
    if (frame_image_page(address) >= 0 || (length && frame_image_page(address + (uint32_t)length - 1) >= 0)) {
        ++scene_dispatch.image_crossings;
        return NULL;
    }
    if (draw_page && contains(draw_page, address, length))
        return direct_draw_page ? draw_page->bytes + (address - draw_page->start) : NULL;
    // The heap grows in pieces that follow each other in host memory: an array may cross them (0x626c0000 on Boonta).
    const RaceTickMemory *heap = &race_tick_heap_memory;
    const bool in_heap = heap->bytes && length <= heap->size && address - heap->start <= heap->size - length;
    Shared **cached_entry = &scene_cached[((address >> 12) ^ (address >> 20)) % ADDRESS_CACHE];
    Shared *entry = *cached_entry;
    for (unsigned i = 0; !in_heap && !(entry && contains(entry, address, length)); ++i) {
        if (i == shared_count) return win32_draw_surface_bytes(address, length);
        entry = &shared[i];
    }
    if (!in_heap) *cached_entry = entry;
    if (write) {
        uintptr_t *page = &race_native_worker_page[address >> 12];
        if (!(*page & 1) && (*page & 2)) {
            *page &= ~(uintptr_t)2;
            if (scene_dispatch.image_live_writes++ < 32)
                fprintf(report, "frame_image_live_write address=%08" PRIx32 " bytes=%u\n", address, (unsigned)length);
        }
    }
    return in_heap ? heap->bytes + (address - heap->start) : entry->bytes + (address - entry->start);
}
#endif

#if RACE_READ_COUNTS
unsigned race_read_counts[3][RACE_COUNTS];
uintptr_t race_read_count_owner[2] = {1, 1};
#endif

#if VITA_GOG_RACE_PLAY
static RaceMemoryProfile memory_profile;
static bool profile_memory;

void race_tick_enable_memory_profile(void)
{
    profile_memory = true;
}

RaceMemoryProfile race_tick_memory_profile(void)
{
    return memory_profile;
}

bool race_tick_direct_draw_stream(void)
{
    return direct_draw_stream;
}

void race_tick_note_direct_draw_stream(bool indices)
{
    ++draw_stream_vertices;
    draw_stream_indices += indices;
}

const void *race_tick_mapped_read_call(uint32_t address, size_t length)
{
    RACE_READ_COUNT(RACE_COUNT_MAPPED_READ);
    race_view_memory_access(address, length, false);
    return resolve(address, length, false);
}

// Inclusive range [*lo, *hi] around address shrunk so that it avoids [start, start + size).
static void span_avoid(uint32_t address, uint32_t *lo, uint32_t *hi, uint32_t start, uint32_t size)
{
    if (!size) return;
    const uint32_t end = start + size - 1;
    if (end < *lo || start > *hi) return;
    if (start > address) *hi = start - 1;
    else if (end < address) *lo = end + 1;
    else *lo = *hi = address;  // the read itself is inside: callers only get here for ranges outside the avoided one
}

// 11.16 (point 61, mesh_face_batch.c): race_tick_mapped_read for hot readers on CPU2 that read many small pieces of one area. Also
// gives the guest range [*first, *last] around the read in which every read resolves the same way as this one in image_at (one
// piece of host memory at the same offset; no stack window, draw page, image crossing or other region inside), so the caller may
// resolve further reads there itself until its picture job ends. Elsewhere, or with the memory counter on, just the read itself.
const void *race_tick_mapped_span(uint32_t address, size_t length, uint32_t *first, uint32_t *last)
{
    const void *mapped = race_tick_mapped_read(address, length);
    *first = address;
    *last = address + (uint32_t)length - 1;
    if (!mapped || !length || race_view_memory_enabled || !frame_image_tracking || frame_image_tracing() || !scene_dispatch.image_job
        || arm_execution() != &view_execution || (flow_stack && contains(flow_stack, address, length)))
        return mapped;
    enum { DATA = FRAME_IMAGE_DATA_START, DATA_BYTES = FRAME_IMAGE_DATA_END - FRAME_IMAGE_DATA_START };
    uint32_t lo, hi;
    if (frame_image_pointer(address, length)) {
        // The image: data section or heap window, each one piece of the image.
        if (address - DATA < DATA_BYTES) {
            lo = DATA;
            hi = DATA + DATA_BYTES - 1;
        } else {
            lo = FRAME_IMAGE_HEAP_START;
            hi = FRAME_IMAGE_HEAP_START + FRAME_IMAGE_HEAP_BYTES - 1;
        }
        frame_image_open_span(address, &lo, &hi);  // a read of a closed page has to come here
    } else {
        // Live memory behind the image, as image_at finds it: the heap, else the first region that holds the read.
        if (draw_page && contains(draw_page, address, length)) return mapped;
        const RaceTickMemory *heap = &race_tick_heap_memory;
        const bool in_heap = heap->bytes && length <= heap->size && address - heap->start <= heap->size - length;
        const Shared *entry = NULL;
        if (in_heap) {
            if ((const uint8_t *)mapped != heap->bytes + (address - heap->start)) return mapped;
            lo = heap->start;
            hi = heap->start + heap->size - 1;
        } else {
            for (unsigned i = 0; i < shared_count && !entry; ++i)
                if (contains(&shared[i], address, length)) entry = &shared[i];
            if (!entry || (const uint8_t *)mapped != entry->bytes + (address - entry->start)) return mapped;
            lo = entry->start;
            hi = entry->start + entry->size - 1;
            // A region found later must not take over parts of the span: earlier regions and the heap win there.
            for (unsigned i = 0; i < shared_count; ++i)
                if (&shared[i] != entry) span_avoid(address, &lo, &hi, shared[i].start, shared[i].size);
            if (heap->bytes) span_avoid(address, &lo, &hi, heap->start, heap->size);
        }
        span_avoid(address, &lo, &hi, DATA, DATA_BYTES);
        span_avoid(address, &lo, &hi, FRAME_IMAGE_HEAP_START, FRAME_IMAGE_HEAP_BYTES);
        if (draw_page) span_avoid(address, &lo, &hi, draw_page->start, draw_page->size);
    }
    if (flow_stack) span_avoid(address, &lo, &hi, flow_stack->start, flow_stack->size);
    if (address < lo || address + (uint32_t)length - 1 > hi) return mapped;
    *first = lo;
    *last = hi;
    return mapped;
}

bool race_tick_is_guest(const uc_engine *uc)
{
    return uc == guest;
}

void *race_tick_mapped_write(uint32_t address, size_t length)
{
    RACE_READ_COUNT(RACE_COUNT_MAPPED_WRITE);
    if (!race_tick_scene_tail_check_store(address, length)) return NULL;
    race_view_memory_access(address, length, true);
    return at(address, length);
}

void *race_tick_mapped_stack(uint32_t address, size_t length)
{
    if (!flow_stack || !contains(flow_stack, address, length)) return NULL;
    if (atomic_load_explicit(&race_tick_view_stack_active, memory_order_relaxed)) {
        void *private = race_tick_view_stack_at(address, length);
        if (private) return private;
    }
    return flow_stack->bytes + (address - flow_stack->start);
}
#endif

#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
static void *scene_arena_resolve(uint32_t address, size_t bytes)
{
    // Heap commits are mapped to Unicorn in multiple regions backed by the
    // same contiguous host allocation. Model queues span several commits.
    const RaceTickMemory *heap = &race_tick_heap_memory;
    const uint32_t offset = address - heap->start;
    if (heap->bytes && bytes <= heap->size && offset <= heap->size - bytes)
        return heap->bytes + offset;
    return at(address, bytes);
}

static bool bind_scene_arena(unsigned index, uint32_t address)
{
    SceneArena *arena = &scene_arenas[index];
    if (arena->guest != address) scene_hints_dirty = true;
    arena->guest = address;
    arena->live = scene_arena_resolve(address, arena->bytes);
    if (arena->live && !arena->scratch) arena->scratch = malloc(arena->bytes);
    if (!arena->live || !arena->scratch) return false;
    memset(arena->used, 0, (arena->bytes + SCENE_SCRATCH_BLOCK - 1) / SCENE_SCRATCH_BLOCK);
    return true;
}

static void bind_scene_hints(void)
{
    if (!scene_hints_dirty && scene_hint_first == scene_arenas_first && scene_hint_limit == scene_arenas_active) return;
    memset(scene_address_hints, 0, sizeof(scene_address_hints));
    for (unsigned index = scene_arenas_first; index < scene_arenas_active; ++index) {
        const SceneArena *arena = &scene_arenas[index];
        const uint32_t first = arena->guest >> 12;
        const uint32_t last = (arena->guest + arena->bytes - 1) >> 12;
        for (uint32_t page = first; page <= last; ++page)
            scene_address_hints[scene_address_hint(page << 12)] |= UINT32_C(1) << index;
    }
    scene_hint_first = scene_arenas_first;
    scene_hint_limit = scene_arenas_active;
    scene_hints_dirty = false;
}

static const uint32_t scene_face_addresses[] = {
    0x006930c8, 0x00af30d8, 0x00deb0e8, 0x005330c0, 0x006830c8,
    0x009630d0, 0x00a530d8, 0x005430c8, 0x008730d0, 0x007d30d0, 0x006930d0,
    0x004c98b4, 0x0052e610, 0x0052e628, 0x00a530d0, 0x00af30d8 + 4, 0x00b6b0e8, 0x00af30e8, 0x005430c0,
};

static bool begin_scene_tail_arena(void)
{
    enum { OPAQUE = 0x006930c8, ALPHA = 0x00af30d8, STREAM_CURSORS = 0x00deb0f0 };
    const uint32_t *opaque = look(OPAQUE, 4), *alpha = look(ALPHA, 4), *cursors = look(STREAM_CURSORS, 24);
    if (!opaque || !alpha || !cursors || !*opaque || *opaque > 1024 || *alpha > 1024) return false;
    const unsigned counts[] = {*opaque, *alpha};
    const unsigned strides[] = {12, 8, 16, 12, 8, 16};
    unsigned stream_bytes[6];
    for (unsigned index = 0; index < 6; ++index) {
        if (cursors[index] > SCENE_PROC_VERTICES) return false;
        stream_bytes[index] = cursors[index] * strides[index];
    }

    scene_arenas_active = sizeof(scene_arenas) / sizeof(*scene_arenas);
    scene_arenas_first = SCENE_ROOT_ARENAS;
    for (unsigned index = scene_arenas_first; index < scene_arenas_active; ++index)
        if (!bind_scene_arena(index, scene_face_addresses[index - SCENE_ROOT_ARENAS])) return false;
    bind_scene_hints();
    scene_arena_worker_only = true;
    scene_arena_restore_inline = race_tick_inline_memory;
    race_tick_scene_scratch_live = scene_arena_lists_pending = true;

    // The game clears the live counts and stream cursors after releasing
    // this frame. Freeze their current values before the worker appends HUD.
    for (unsigned index = SCENE_ROOT_ARENAS; index < SCENE_FIRST_FACE_ARRAY; ++index) {
        const SceneArena *arena = &scene_arenas[index];
        if (!scene_owned_address(arena->guest, arena->bytes, NULL)) return false;
    }

    for (unsigned group = 0; group < 2; ++group) {
        const unsigned face_index = SCENE_FIRST_FACE_ARRAY + group;
        const uint8_t *faces = counts[group]
            ? scene_owned_address(scene_arenas[face_index].guest, counts[group] * 64, NULL) : NULL;
        if (counts[group] && !faces) return false;
        for (unsigned face = 0; face < counts[group]; ++face) {
            uint32_t records[7];
            memcpy(records, faces + face * 64, sizeof(records));
            const unsigned corners = records[2];
            if (corners < 3 || corners > 80) return false;
            for (unsigned channel = 0; channel < 3; ++channel) {
                const unsigned stream = group * 3 + channel;
                const SceneArena *array = &scene_arenas[SCENE_FIRST_FACE_ARRAY + 2 + stream];
                const uint32_t offset = records[4 + channel] - array->guest;
                const unsigned need = corners * strides[stream];
                if (need > array->bytes || offset > array->bytes - need || offset % strides[stream]) return false;
                const unsigned end = offset + need;
                // Unlit colors can share a slot beyond the RGBA cursor.
                if (end > stream_bytes[stream]) stream_bytes[stream] = end;
            }
        }
        // FaceEntry addresses are still the original offsets. Copy only
        // the occupied prefix of each position, UV and color stream.
        for (unsigned channel = 0; channel < 3; ++channel) {
            const unsigned stream = group * 3 + channel;
            const SceneArena *array = &scene_arenas[SCENE_FIRST_FACE_ARRAY + 2 + stream];
            if (stream_bytes[stream] && !scene_owned_address(array->guest, stream_bytes[stream], NULL))
                return false;
        }
    }
    return true;
}

static void begin_scene_arena(const CPU *cpu)
{
    enum {
        QUEUE_INSTANCE = 0x0050c6b0,
        QUEUE_CONSUMER = 0x0050c6b4,
        CLIP_MESH_ENTRY = 0x00e37bf0,
        MATRIX_RING = 0x00e37c00,
        ROOT_STATE = 0x0050c6b8,
        CAMERA_STACK = 0x00e37480,
    };
    const uint32_t producer = rd32(QUEUE_INSTANCE);
    const uint32_t consumer = rd32(QUEUE_CONSUMER);
    const uint32_t clip = rd32(CLIP_MESH_ENTRY);
    if (!at(producer, scene_arenas[0].bytes) || !at(consumer, scene_arenas[1].bytes)
        || !at(clip, 8) || rd32(consumer) != 1 || rd32(consumer + 4) != producer
        || rd32(producer + 0x74) != 1) {
        ++scene_arena_refused;
        return;
    }

    if (scene_arena_count < SCENE_ARENA_TIMINGS) {
        scene_arena_timing = &scene_arena_timings[scene_arena_count++];
        *scene_arena_timing = (SceneArenaTiming){
            .race_frame = race_tick_boonta_frame(), .frame = render_thread_last_frame() + 1,
            .load = race_drive_load_count(), .root = rd32(cpu->ebp + 0x168),
            .queue = rd32(producer + 0x78), .begin = sceKernelGetSystemTimeWide(),
            .replay_arm = scene_arena_replay_arm, .replay_frame = boonta_replayed_frame,
        };
    }

    if (!scene_arena_enabled || (scene_arena_compare && scene_arena_replay_arm < 2)
        || (scene_arena_mode == 2 && !race_view_serial_active())) return;
    const uint64_t began = sceKernelGetSystemTimeWide();
    const uint32_t roots[] = {producer, consumer, rd32(producer + 0x78), rd32(clip + 4),
        MATRIX_RING, cpu->ebp, ROOT_STATE, CAMERA_STACK};
    _Static_assert(sizeof(roots) / sizeof(*roots) == SCENE_ROOT_ARENAS, "scene root bindings");
    _Static_assert(sizeof(roots) + sizeof(scene_face_addresses) == sizeof(scene_arenas) / sizeof(*scene_arenas) * sizeof(uint32_t),
        "scene scratch memory bindings");
    scene_face_lists_initially_empty = rd32(0x006930c8) == 0 && rd32(0x00af30d8) == 0;
    scene_arenas_first = 0;
    scene_arenas_active = scene_arena_faces ? SCENE_FACE_ARENAS : SCENE_ROOT_ARENAS;
    if (scene_dispatch.tail_requested) scene_arenas_active = sizeof(scene_arenas) / sizeof(*scene_arenas);
    _Static_assert(sizeof(scene_arenas) / sizeof(*scene_arenas) < 32, "one address hint mask");
#if VITA_GOG_SCENE_BLOCK_PAGES
    if (scene_arena_fast) memset(race_scene_scalar_bindings, 0, sizeof(race_scene_scalar_bindings));
#endif
    for (unsigned index = 0; index < scene_arenas_active; ++index) {
        const uint32_t address = index < SCENE_ROOT_ARENAS ? roots[index] : scene_face_addresses[index - SCENE_ROOT_ARENAS];
        if (!bind_scene_arena(index, address)) {
            if (scene_arena_timing) {
                scene_arena_timing->refused_arena = index + 1;
                scene_arena_timing->refused_address = address;
            }
            ++scene_arena_refused;
            return;
        }
    }
    bind_scene_hints();
    const uint64_t binding_end = sceKernelGetSystemTimeWide();
    const bool model_ready = !scene_model_enabled
        || race_scene_model_begin(rd32(cpu->ebp + 0x168), race_drive_load_count(), scene_arena_resolve);
    if (scene_arena_timing) {
        scene_arena_timing->capture_us = sceKernelGetSystemTimeWide() - began;
        scene_arena_timing->bind_us = binding_end - began;
        scene_arena_timing->model_us = scene_arena_timing->capture_us - scene_arena_timing->bind_us;
        if (!model_ready) scene_arena_timing->model = race_scene_model_stats();
    }
    if (!model_ready) {
        ++scene_arena_refused;
        // The serialized arm can still safely test its private queue while
        // the unsupported subtree uses live guest data on the same core.
    }
    scene_arena_worker_only = arm_execution() == &view_execution;
    scene_arena_restore_inline = race_tick_inline_memory;
    race_tick_inline_memory = false;
    race_tick_scene_scratch_live = true;
    if (scene_arena_timing) scene_arena_timing->private = 1;
    scene_arena_lists_pending = !boonta_replayed_frame && rd32(0x004b5c40) == 0
        && ((scene_arena_view_lists && race_view_serial_active() && scene_arena_mode == 2)
            || (scene_dispatch.tail_requested && scene_dispatch.running && scene_dispatch.viewport_tail));
    // Freeze changing camera/viewport inputs at the producer boundary,
    // before original traversal stores any new queue or matrix entries.
    race_tick_scene_scratch_at(cpu->ebp, 0x16c);
    race_tick_scene_scratch_at(ROOT_STATE, 0x5c);
    race_tick_scene_scratch_at(CAMERA_STACK, 0x770);
}

static void record_scene_queue(void)
{
    SceneArenaTiming *sample = scene_arena_timing;
    if (!sample) return;
    sample->producer_done = sceKernelGetSystemTimeWide();
    const uint32_t producer = rd32(0x0050c6b0);
    const unsigned entries = rd32(producer + 0x74);
    if (entries > SCENE_MODEL_QUEUE_BYTES / SCENE_MODEL_RECORD_BYTES) return;
    sample->entries = entries;
    uint32_t signature = 2166136261u;
    for (unsigned i = 0; i < entries; ++i) {
        const uint32_t entry = sample->queue + i * SCENE_MODEL_RECORD_BYTES;
        // The link order and original model/record numbers, excluding
        // uninitialized holes and addresses unrelated to the queue.
        signature = (signature ^ rd32(entry + 0x80)) * 16777619u;
        signature = (signature ^ rd32(entry + 0x90)) * 16777619u;
        signature = (signature ^ rd32(entry + 0x94)) * 16777619u;
        signature = (signature ^ rd32(entry + 0x98)) * 16777619u;
    }
    sample->order = signature;
}
#endif

#if VITA_GOG_VERIFY_VIEWPORT_MEMORY
static bool verify_viewport;
static unsigned verified_reads, verified_writes, operand_mismatches;

void race_tick_verify_operand(uint32_t address, const void *host, size_t bytes, bool write)
{
    if (!verify_viewport) {
        return;
    }
    if (write) {
        ++verified_writes;
    } else {
        ++verified_reads;
    }
    if (at(address, bytes) != host) {
        ++operand_mismatches;
    }
}
#endif

void race_tick_read(uint32_t address, void *out, size_t bytes)
{
    RACE_READ_COUNT(RACE_COUNT_READ);
#if VITA_GOG_RACE_PLAY
    race_view_memory_access(address, bytes, false);
    const bool private_scene = race_tick_scene_tail_producer();
    const bool draw_read = !private_scene && draw_page && contains(draw_page, address, bytes);
    const bool sample = port_paths_benchmark && draw_read && (++draw_reads & 15u) == 1;
    const uint64_t began = sample ? sceKernelGetProcessTimeWide() : 0;
#endif
    const void *host = resolve(address, bytes, false);
#if VITA_GOG_RACE_PLAY
    if (!host && profile_memory) {
        ++memory_profile.reads;
        memory_profile.read_bytes += bytes;
        memory_profile.last_read = address;
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (!host && private_scene) race_tick_scene_scratch_bridge(address);
#endif
    const uc_err read_error = host ? UC_ERR_OK : uc_mem_read(guest, address, out, bytes);
    if (host) {
        memcpy(out, host, bytes);
    } else if (read_error != UC_ERR_OK) {
#if VITA_GOG_RACE_PLAY
        if (!private_scene && format_guard.active) {
            format_guard.failed = true;
            memset(out, 0, bytes);
            return;
        }
#endif
        fail_guest_access(address, bytes, read_error, false);
    }
#if VITA_GOG_RACE_PLAY
    if (port_paths_benchmark && draw_read) {
        draw_fallback_reads += host == NULL;
        if (sample) {
            draw_sample_us += sceKernelGetProcessTimeWide() - began;
            ++draw_samples;
        }
    }
    enum { DRAW_PAGE_CHECKS = 64 };
    if (draw_read && host && draw_page_verified < DRAW_PAGE_CHECKS && bytes <= 8) {
        uint8_t reference[8];
        const uc_err checked = uc_mem_read(guest, address, reference, bytes);
        const bool read = checked == UC_ERR_OK;
        draw_page_mismatch = !read || memcmp(out, reference, bytes) != 0;
        if (draw_page_mismatch || ++draw_page_verified == DRAW_PAGE_CHECKS) {
            fprintf(report, "draw_page_verify=%s checked=%u\n", draw_page_mismatch ? "FAIL" : "PASS", draw_page_verified);
        }
        if (draw_page_mismatch) {
            direct_draw_page = false;
            if (!read) {
                fail_guest_access(address, bytes, checked, false);
            }
            memcpy(out, reference, bytes);
        }
    }
#endif
}

void race_tick_write(uint32_t address, const void *in, size_t bytes)
{
    RACE_READ_COUNT(RACE_COUNT_WRITE);
#if VITA_GOG_RACE_PLAY
    // 11.46: before anything notes the page (frame_image.c). The recording of a HUD sprite needs every write.
    if (__builtin_expect(frame_image_tracking, false) && !recording_hud_sprite && !format_guard.active
        && frame_image_same_value(address, in, bytes, scene_dispatch.image_job && arm_execution() == &view_execution)) return;
    if (!race_tick_scene_tail_check_store(address, bytes)) return;
    race_view_memory_access(address, bytes, true);
    if (recording_hud_sprite) hud_sprite_cache_write(address, bytes);
    if (!race_tick_scene_tail_producer() && format_guard.active) {
        const uint32_t stack_offset = address - format_guard.stack;
        const uint32_t output_offset = address - format_guard.output;
        if ((stack_offset >= FORMAT_STACK_BYTES || bytes > FORMAT_STACK_BYTES - stack_offset)
            && (output_offset >= FORMAT_OUTPUT_BYTES || bytes > FORMAT_OUTPUT_BYTES - output_offset)) {
            format_guard.failed = true;
            return;
        }
    }
#endif
    void *host = at(address, bytes);
#if VITA_GOG_RACE_PLAY
    if (!host && profile_memory) {
        ++memory_profile.writes;
        memory_profile.write_bytes += bytes;
        memory_profile.last_write = address;
    }
#endif
    if (host) {
        memcpy(host, in, bytes);
    } else {
        const uc_err error = uc_mem_write(guest, address, in, bytes);
        if (error != UC_ERR_OK) fail_guest_access(address, bytes, error, true);
    }
}

void race_tick_share(uc_engine *uc, uint32_t address, void *memory, size_t size, uint32_t stack_base)
{
    guest = uc;
    if (shared_count < REGIONS) {
#if VITA_GOG_RACE_FLOW
        flow_image = &shared[shared_count];
        flow_stack_base = stack_base;
#if VITA_GOG_RACE_PLAY
        race_tick_image_memory = (RaceTickMemory){address, size, memory};
#endif
#else
        (void)stack_base;
#endif
        shared[shared_count++] = (Shared){address, size, memory, false};
    }
}

bool race_tick_shared_memory(unsigned index, uint32_t *start, uint32_t *size, const uint8_t **bytes)
{
    if (index >= shared_count) return false;
    *start = shared[index].start;
    *size = shared[index].size;
    *bytes = shared[index].bytes;
    return true;
}

uc_err race_tick_map(uc_engine *uc, uint32_t address, size_t size, uint32_t permissions)
{
    if (shared_count == REGIONS || !(permissions & UC_PROT_WRITE)) {
        return uc_mem_map(uc, address, size, permissions);
    }
    uint8_t *memory = memalign(4096, size);
    if (!memory) {
        return UC_ERR_NOMEM;
    }
    memset(memory, 0, size);
    const uc_err result = uc_mem_map_ptr(uc, address, size, permissions, memory);
    if (result == UC_ERR_OK) {
#if VITA_GOG_RACE_FLOW
        if (address == flow_stack_base) {
            flow_stack = &shared[shared_count];
#if VITA_GOG_RACE_PLAY
            race_tick_stack_memory = (RaceTickMemory){address, size, memory};
#endif
        }
#endif
        shared[shared_count++] = (Shared){address, size, memory, true};
    } else {
        free(memory);
    }
    return result;
}

#if VITA_GOG_RACE_PLAY
uc_err race_tick_map_heap(uc_engine *uc, uint32_t base, uint32_t capacity, uint32_t start, uint32_t end)
{
    const uint32_t access = UC_PROT_READ | UC_PROT_WRITE;
    if (start > end || end > capacity) return UC_ERR_ARG;
    if (end == start) return UC_ERR_OK;
    if (shared_count == REGIONS) return race_tick_map(uc, base + start, end - start, access);
    if (!start && !race_tick_heap_memory.bytes) {
        uint8_t *arena = memalign(4096, capacity);
        if (arena) {
            race_tick_heap_memory = (RaceTickMemory){base, 0, arena};
            race_tick_heap_checks = 128;
        }
    }
    if (!race_tick_heap_memory.bytes || start != race_tick_heap_memory.size) {
        return race_tick_map(uc, base + start, end - start, access);
    }
    uint8_t *memory = race_tick_heap_memory.bytes + start;
    const size_t length = end - start;
    memset(memory, 0, length);
    const uc_err result = uc_mem_map_ptr(uc, base + start, length, access, memory);
    if (result == UC_ERR_OK) {
        shared[shared_count++] = (Shared){base + start, length, memory, false};
        race_tick_heap_memory.size = end;
        return result;
    }
    return race_tick_map(uc, base + start, length, access);
}

bool race_tick_verify_heap(uint32_t address, const void *host, size_t bytes)
{
    uint8_t reference[8];
    if (bytes > sizeof(reference)) return false;
    if (uc_mem_read(guest, address, reference, bytes) != UC_ERR_OK || memcmp(host, reference, bytes)) {
        heap_check_failed = true;
        race_tick_heap_inline = false;
        fputs("race_heap_verify=FAIL\n", report);
        return false;
    }
    if (!--race_tick_heap_checks) fputs("race_heap_verify=PASS reads=128\n", report);
    return true;
}

uc_err race_tick_map_draw_page(uc_engine *uc, uint32_t address, size_t bytes)
{
    const unsigned index = shared_count;
    const uc_err result = race_tick_map(uc, address, bytes, UC_PROT_READ | UC_PROT_WRITE);
    if (result == UC_ERR_OK && shared_count > index) draw_page = &shared[index];
    return result;
}
#endif

#if VITA_GOG_NATIVE && VITA_GOG_RACE_PLAY
// 11.50: a translation leaves already before a call whose return address is a special one (generator: NX_LEAVE), and the callee ran block
// by block although it has a translation: in the race tick swrSpline_CollectNearbyPoints with 0.3 to 1.2 ms per picture. Now the loop
// starts it, as CPU2 does since 09.80. The C of both addresses sees them as before: the call is here, the return comes back to the loop.
// Only in the tick. Marker tick-callee-blocks: as until 11.49.
static bool callee_blocks;
static struct {
    uint32_t address;
    unsigned calls;
} callee_starts[16];
static unsigned callee_dropped;

static bool callee_entry(uint32_t address)
{
    return native_tick_region && !callee_blocks && race_native_is_entry(address);
}

static void count_callee(uint32_t address)
{
    enum { PLACES = sizeof(callee_starts) / sizeof(*callee_starts) };
    unsigned i = 0;
    while (i < PLACES && callee_starts[i].calls && callee_starts[i].address != address) ++i;
    if (i == PLACES) {
        ++callee_dropped;
        return;
    }
    callee_starts[i].address = address;
    ++callee_starts[i].calls;
}

static void report_callees(void)
{
    fprintf(report, "tick_callees blocks=%u dropped=%u", callee_blocks, callee_dropped);
    for (unsigned i = 0; i < sizeof(callee_starts) / sizeof(*callee_starts) && callee_starts[i].calls; ++i)
        fprintf(report, " %06" PRIx32 "=%u", callee_starts[i].address, callee_starts[i].calls);
    fputc('\n', report);
}
#endif

void race_tick_close(void)
{
#if VITA_GOG_RACE_PLAY
#if VITA_GOG_NATIVE
    spline_hits_close();
#endif
    close_scene_dispatch();
    texture_watch_report(report);
    finish_scene_arena(false);
    race_scene_model_close();
    for (unsigned i = 0; i < sizeof(scene_arenas) / sizeof(*scene_arenas); ++i) {
        free(scene_arenas[i].scratch);
        scene_arenas[i].scratch = NULL;
    }
#endif
    for (unsigned i = 0; i < shared_count; ++i) {
        if (shared[i].owned) {
            free(shared[i].bytes);
        }
    }
    shared_count = 0;
    memset(cached, 0, sizeof(cached));
#if VITA_GOG_RACE_PLAY
    memset(scene_cached, 0, sizeof(scene_cached));
#endif
#if VITA_GOG_RACE_FLOW
    flow_image = flow_stack = NULL;
    race_tick_flow_fast = false;
#endif
#if VITA_GOG_RACE_PLAY
    if (race_drive_vector_length_trial()) {
        fprintf(report, "vector_length_summary native=%u checked=%u fallback=%u failed=%u\n",
            vector_length_native, vector_length_checked, vector_length_fallback, vector_length_failed);
    }
    if (scene_counters) scene_counter_close();
    finish_tick_sampler();
    if (race_drive_boonta_tick_profile() && !tick_cost_report_written) race_tick_cost_report();
#if VITA_GOG_NATIVE
    report_callees();
#endif
    if (race_drive_boonta_native_connection()) {
        fprintf(report, "tick_connection_summary normal=%u checked=%u failed=%u templates=%u"
            " template_checks=%u template_failed=%u\n", pod_normal_calls, pod_normal_verified, pod_normal_failed,
            pod_deform_calls, pod_deform_verified, pod_deform_failed);
    }
    if (linked_contact_calls) fprintf(report, "ground_contact_link calls=%u blocks=%u\n",
        linked_contact_calls, linked_contact_blocks);
    if (boonta_occlusion.calls) {
        fprintf(report, "boonta_occlusion_summary calls=%u blocks=%u bridges=%u elapsed_us=%" PRIu64 " bridge_us=%" PRIu64 "\n",
            boonta_occlusion.calls, boonta_occlusion.blocks, boonta_occlusion.bridges,
            boonta_occlusion.elapsed_us, boonta_occlusion.bridge_us);
    }
    if (race_drive_mesh_diagnostics()) report_bridges();
#if VITA_GOG_WORLD_CULL
#if VITA_GOG_RACE_PLAY
    if (scene_arena_capture) {
        fprintf(report, "race_scene_arena_summary mode=%u model=%u samples=%u refused=%u\n",
            scene_arena_mode, scene_model_enabled, scene_arena_count, scene_arena_refused);
        for (unsigned i = 0; i < scene_arena_count; ++i) {
            const SceneArenaTiming *t = &scene_arena_timings[i];
            fprintf(report, "race_scene_arena mode=%u private=%u race_frame=%u frame=%u load=%u"
                " replay_arm=%u replay_frame=%u root=%08" PRIx32 " entries=%u order=%08" PRIx32 " bridge=%08" PRIx32
                " input_bytes=%" PRIu32 " output_bytes=%" PRIu32 " drain_blocks=%" PRIu32 " drain_reads=%" PRIu32
                " begin_us=%" PRIu64 " root_us=%" PRIu64 " producer_us=%" PRIu64
                " drain_us=%" PRIu64 " drain_end_us=%" PRIu64 " end_us=%" PRIu64
                " capture_us=%" PRIu64 " bind_us=%" PRIu64 " model_us=%" PRIu64 " refused_arena=%u refused_address=%08" PRIx32
                " nodes=%u edges=%u groups=%u builds=%u meshes=%u converted=%u raw=%u converted_faces=%u rejected=%08" PRIx32
                " rejected_kind=%u rejected_detail=%08" PRIx32 " model_input=%u model_compared=%u model_published=%u\n",
                scene_arena_mode, t->private, t->race_frame, t->frame, t->load, t->replay_arm, t->replay_frame, t->root, t->entries, t->order, t->bridge,
                t->input_bytes, t->output_bytes, t->drain_blocks, t->drain_reads,
                t->begin, t->root_begin, t->producer_done, t->drain_begin, t->drain_end, t->end,
                t->capture_us, t->bind_us, t->model_us, t->refused_arena, t->refused_address, t->model.nodes, t->model.edges, t->model.groups, t->model.builds,
                t->model.meshes, t->model.converted, t->model.raw, t->model.faces, t->model.rejected_address,
                t->model.rejected_kind, t->model.rejected_detail, t->model.input_bytes, t->model.compared_bytes,
                t->model.published_bytes);
        }
    }
#endif
    if (scene_branch_native)
        fprintf(report, "scene_branch_summary calls=%u skipped_children=%u checked_draw=%u checked_finish=%u failed=%u\n",
            scene_branch_calls, scene_branch_skipped, scene_branch_verified[0], scene_branch_verified[1], scene_branch_failed);
    for (unsigned i = 0; i < scene_branch_times_count; ++i) {
        const SceneBranchTiming *t = &scene_branch_times[i];
        if (!t->root || !t->root_return || !t->drain || !t->drain_return || !t->end) continue;
        fprintf(report, "scene_branch_timing race_frame=%u frame=%u swap=%u setup_us=%" PRIu64
            " traversal_us=%" PRIu64 " after_root_us=%" PRIu64 " drain_us=%" PRIu64
            " end_us=%" PRIu64 " native_calls=%u skipped=%u\n",
            t->race_frame, t->frame, render_thread_frame_swap(t->frame), t->root - t->scene,
            t->root_return - t->root, t->drain - t->root_return, t->drain_return - t->drain,
            t->end - t->drain_return, t->native_calls, t->skipped);
    }
#endif
    free(race_tick_heap_memory.bytes);
    race_tick_heap_memory = (RaceTickMemory){0};
    race_tick_image_memory = race_tick_stack_memory = race_tick_vehicle_memory = (RaceTickMemory){0};
    race_tick_heap_inline = false;
    draw_page = NULL;
    race_tick_inline_memory = false;
#endif
#if VITA_GOG_NATIVE
    native_page_count = ~0u;  // the next translation rebuilds the page tables (native_pages extends them otherwise)
    native_page_draw = NULL;
    surface_memory_count = method_page_count = 0;
#endif
}

bool race_tick_vehicle_return(const CPU *c, unsigned entry_depth)
{
    RaceArmExecution *const execution = arm_execution();
    if (execution->call_depth <= entry_depth || c->eip != execution->return_address[execution->call_depth - 1]) return false;
#if VITA_GOG_RACE_PLAY
    if (tick_functions) tick_function_finish(execution->call_depth, sceKernelGetSystemTimeWide());
#endif
    --execution->call_depth;
#if VITA_GOG_RACE_PLAY
    if (tick_sampling) publish_sample(execution);
#endif
    return true;
}

#if VITA_GOG_NATIVE
static bool native_eligible(const RaceArmExecution *execution);
#if VITA_GOG_RACE_PLAY
static bool worker_eligible(void);
#endif
static unsigned native_block_reason(const RaceArmExecution *execution);
static void native_pages(void);

// After a native call or resume handed over: an old call is tracked like any
// call of the old path (and may itself enter a translation).
static void native_handed_over(CPU *c, RaceNativeResult result)
{
    if (result == RACE_NATIVE_OLD_CALL) race_tick_call(c, c->eip);
}

// Fibers belong to the game thread. The scene worker (view_execution) runs old
// code in parallel and must neither stop at nor resume their awaits.
static inline bool native_due(const RaceArmExecution *execution, const CPU *c)
{
    if (execution == &game_execution) return race_native_resume_due(c->eip, c->esp);
#if VITA_GOG_RACE_PLAY
    // 09.65: CPU2 has its own set of translations and fibers (race_native_worker.c).
    if (execution == &view_execution) return race_native_worker_due(c->eip, c->esp);
#endif
    return false;
}

// The dispatcher's main loop reached the await of the innermost waiting fiber.
static void native_resume_from_loop(RaceArmExecution *execution, CPU *c)
{
    // The await ends a tracked call: an old call of the translation, or the
    // call of a translation with a special entry.
    if (execution->call_depth && c->eip == execution->return_address[execution->call_depth - 1]
        && c->esp > execution->return_stack[execution->call_depth - 1]) {
#if VITA_GOG_RACE_PLAY
        if (tick_functions) tick_function_finish(execution->call_depth, sceKernelGetSystemTimeWide());
#endif
        --execution->call_depth;
    }
#if VITA_GOG_RACE_PLAY
    if (execution == &view_execution) {
        race_native_worker_host = true;
        const RaceNativeResult result = race_native_worker_resume();
        native_handed_over(c, result);
        race_native_worker_host = false;
        return;
    }
#endif
    native_pages();
#if VITA_GOG_RACE_PLAY
    if (tick_sampling && region_sampled) {
        uint32_t *stack = sample_stack_of(execution);
        stack[execution->call_depth + 1] = region_sample_key(race_native_fiber_entry(), REGION_CLASS_NATIVE);
        publish_region_depth(stack, execution->call_depth + 1);
    }
#endif
    race_native_fiber_host = true;
    const RaceNativeResult result = race_native_resume();
#if VITA_GOG_RACE_PLAY
    if (tick_sampling) publish_sample(execution);
#endif
    native_handed_over(c, result);
    race_native_fiber_host = false;
}
#endif

void race_tick_call(CPU *c, uint32_t target)
{
    RaceArmExecution *const execution = arm_execution();
    if (execution->call_depth == CALL_DEPTH) {
        execution->failed_address = target;
        longjmp(execution->failure, 2);
    }
#if VITA_GOG_RACE_PLAY
    unsigned sample_class = REGION_CLASS_OLD;
    const bool region_call = tick_sampling && region_sampled;
#endif
#if VITA_GOG_NATIVE && VITA_GOG_RACE_PLAY
    if (execution == &view_execution && race_native_is_entry(target) && worker_eligible()) {
        const RaceNativeResult ran = race_native_worker_call(c, target, &execution->x87_sticky, &execution->x87_control);
        if (ran != RACE_NATIVE_NOT_RUN) {
            native_handed_over(c, ran);
            return;
        }
    }
#endif
#if VITA_GOG_NATIVE
    if (race_native_mode != RACE_NATIVE_OFF && race_native_is_entry(target) && native_eligible(execution)) {
        native_pages();
        if (race_native_mode == RACE_NATIVE_SHADOW) {
            race_native_shadow_begin(c, target, execution->call_depth, execution->x87_sticky, execution->x87_control);
        } else if (race_native_frame_on) {
#if VITA_GOG_RACE_PLAY
            if (region_call) {
                uint32_t *stack = sample_stack_of(execution);
                stack[execution->call_depth + 1] = region_sample_key(target, REGION_CLASS_NATIVE);
                publish_region_depth(stack, execution->call_depth + 1);
            }
            const RaceNativeResult ran = race_native_call(c, target, &execution->x87_sticky, &execution->x87_control);
            if (region_call) publish_sample(execution);
#else
            const RaceNativeResult ran = race_native_call(c, target, &execution->x87_sticky, &execution->x87_control);
#endif
            if (ran != RACE_NATIVE_NOT_RUN) {
                native_handed_over(c, ran);
                return;
            }
        } else {
            race_native_old_call(target, execution->call_depth);
        }
#if VITA_GOG_RACE_PLAY
        sample_class = REGION_CLASS_ELIGIBLE_OLD;
#endif
    }
#if VITA_GOG_RACE_PLAY
    else if (region_call && race_native_is_entry(target)) {
        const unsigned reason = native_block_reason(execution);
        sample_class = reason ? reason : REGION_CLASS_ELIGIBLE_OLD;
    }
#endif
#endif
    execution->return_stack[execution->call_depth] = c->esp;
    execution->return_address[execution->call_depth++] = rd32(c->esp);
#if VITA_GOG_RACE_PLAY
    if (tick_sampling) {
        sample_stack_of(execution)[execution->call_depth] = region_call ? region_sample_key(target, sample_class) : target;
        publish_sample(execution);
    }
    if (tick_functions) tick_function_stack[execution->call_depth] = (TickFunctionSpan){
        .pc = target, .start = sceKernelGetSystemTimeWide()
    };
#endif
    c->eip = target;
}

uint16_t race_tick_status(const CPU *c)
{
    return arm_execution()->x87_sticky | (c->fpu_sw & FP_COMPARE) | (c->fpu_top << 11);
}

static const int registers[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX,
    UC_X86_REG_ESP, UC_X86_REG_EBP, UC_X86_REG_ESI, UC_X86_REG_EDI, UC_X86_REG_EFLAGS,
    UC_X86_REG_FPSW, UC_X86_REG_FPTAG};

static bool transfer(CPU *c, bool to_guest)
{
    RaceArmExecution *const execution = arm_execution();
    uint16_t status = race_tick_status(c), tags = 0;
    uint32_t flags = execution->guest_flags | (eflags_pack(c) & FLAGS);
    void *values[] = {&c->eax, &c->ecx, &c->edx, &c->ebx, &c->esp, &c->ebp,
        &c->esi, &c->edi, &flags, &status, &tags};
    if (to_guest) {
        for (unsigned i = 0; i < 8; ++i) {
            if (!(c->fpu_valid & (1u << i))) {
                tags |= 3u << (2 * i);
                continue;
            }
            const double value = c->st[i];
            Float80 reg = {.exponent = signbit(value) ? 0x8000 : 0};
            if (isfinite(value) && value != 0) {
                int exponent;
                const double mantissa = frexp(fabs(value), &exponent);
                reg.mantissa = (uint64_t)ldexp(mantissa, 64);
                reg.exponent |= exponent + 16382;
            } else if (!isfinite(value)) {
                reg.exponent |= 0x7fff;
                reg.mantissa = isnan(value) ? UINT64_C(0xc000000000000000) : UINT64_C(0x8000000000000000);
            }
            if (uc_reg_write(guest, UC_X86_REG_FP0 + i, &reg) != UC_ERR_OK) {
                return false;
            }
        }
        return uc_reg_write_batch(guest, registers, values, sizeof(registers) / sizeof(*registers)) == UC_ERR_OK;
    }
    if (uc_reg_read_batch(guest, registers, values, sizeof(registers) / sizeof(*registers)) != UC_ERR_OK
        || uc_reg_read(guest, UC_X86_REG_FPCW, &execution->x87_control) != UC_ERR_OK) {
        return false;
    }
    execution->guest_flags = flags & ~FLAGS;
    eflags_unpack(c, flags);
    execution->x87_sticky = status & ~(FP_TOP | FP_COMPARE);
    c->fpu_sw = status & FP_COMPARE;
    c->fpu_top = (status & FP_TOP) >> 11;
    c->fpu_valid = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (((tags >> (2 * i)) & 3) == 3) {
            continue;
        }
        Float80 reg = {0};
        if (uc_reg_read(guest, UC_X86_REG_FP0 + i, &reg) != UC_ERR_OK) {
            return false;
        }
        const unsigned exponent = reg.exponent & 0x7fff;
        double value = exponent == 0x7fff
            ? ((reg.mantissa << 1) ? NAN : INFINITY)
            : ldexp((double)reg.mantissa, (int)exponent - 16446);
        c->st[i] = reg.exponent & 0x8000 ? -value : value;
        c->fpu_valid |= 1u << i;
    }
    return true;
}

static bool ftol_result(const CPU *c, int64_t *result)
{
    const double value = c->st[c->fpu_top];
    // Unicorn's FWAIT only raises a pending x87 exception when CR0.NE is set.
    if (!(c->fpu_valid & (1u << c->fpu_top)) || (x87_native_exceptions && (arm_execution()->x87_sticky & FP_EXCEPTION_PENDING))
        || !(value >= -0x1p63 && value < 0x1p63)) {
        return false;
    }
    *result = (int64_t)value;
    return true;
}

static void run_ftol(CPU *c, int64_t result)
{
    // Reproduce the CRT's scratch writes, integer flags and x87 pop. The
    // temporary rounding mode applies only to the conversion, then is restored.
    const uint16_t chop = arm_execution()->x87_control | FP_ROUND_TO_ZERO;
    const uint64_t bits = (uint64_t)result;
    wr32(c->esp - 4, c->ebp);
    wr16(c->esp - 6, arm_execution()->x87_control);
    wr16(c->esp - 8, chop);
    race_tick_write(c->esp - 16, &bits, sizeof(bits));
    flags_logicz(c, chop >> 8, 1);
    c->eax = bits;
    c->edx = bits >> 32;
    fpop(c);
    race_tick_ret(c, 0);
}

bool race_tick_divide(CPU *c, uint32_t divisor, unsigned bits, bool signed_division)
{
    RaceArmExecution *execution = arm_execution();
    if (!execution->div_native || !race_tick_integer_divide(c, divisor, bits, signed_division)) {
        return false;
    }
    ++execution->divisions;
    return true;
}

static void record_bridge(RaceRegion region, uint32_t pc, uint64_t elapsed)
{
    const unsigned index = (pc ^ (pc >> 7)) % BRIDGE_SITES;
    for (unsigned i = 0; i < BRIDGE_SITES; ++i) {
        BridgeSite *site = &bridge_sites[(index + i) % BRIDGE_SITES];
        if (!site->calls || (site->pc == pc && site->region == region)) {
            site->pc = pc;
            site->region = region;
            site->calls++;
            site->native_interval_calls += arm_execution()->div_native;
            site->elapsed += elapsed;
            return;
        }
    }
}

// 11.39: control bits of the float unit (FZ 0x01000000, DN 0x02000000, rounding 0x00c00000) of the threads that run translated game
// code. The comparison of x86 and ARM on the Mac runs both variants and has to know which one the Vita uses.
static uint32_t scene_worker_fpscr = UINT32_MAX;

static inline uint32_t fpscr_control(void)
{
    uint32_t value;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(value));
    return value & UINT32_C(0x07ff0000);
}

// Until 11.43 the bridges of the load islands and of the occlusion test stood as "tick" in the protocol.
const char *race_tick_region_name(unsigned region)
{
    static const char *const names[] = {[RACE_REGION_NONE] = "none", [RACE_REGION_TICK] = "tick", [RACE_REGION_SCENE] = "scene",
        [RACE_REGION_HUD] = "hud", [RACE_REGION_LIST] = "list", [RACE_REGION_MENU_ANIMATION] = "animation",
        [RACE_REGION_MENU_PRELUDE] = "menu_prelude", [RACE_REGION_MENU_TREE] = "menu_tree",
        [RACE_REGION_HUD_OCCLUSION] = "occlusion", [RACE_REGION_OUTER_OPAQUE] = "outer_opaque",
        [RACE_REGION_OUTER_ALPHA] = "outer_alpha", [RACE_REGION_LOAD] = "load"};
    return region < sizeof(names) / sizeof(*names) && names[region] ? names[region] : "?";
}

#if VITA_GOG_RACE_PLAY
static RaceRegion region_now;  // of the game thread, for the ledger of the emulator (unicorn_ledger.c)
unsigned race_tick_region_now(void)
{
    return region_now;
}
#endif

static void report_bridges(void)
{
#if VITA_GOG_RACE_PLAY
    fprintf(report, "race_fpscr game=%08" PRIx32 " cpu2=%08" PRIx32 "\n", fpscr_control(), scene_worker_fpscr);
    if (menu_host_calls[RACE_MENU_HOST_FILE_READ] + menu_host_calls[RACE_MENU_HOST_DRAW])
        fprintf(report, "race_tick_menu_host reads=%u heap=%u files=%u draw=%u surface_slabs=%u\n", menu_host_calls[RACE_MENU_HOST_FILE_READ],
            menu_host_calls[RACE_MENU_HOST_HEAP], menu_host_calls[RACE_MENU_HOST_FILE], menu_host_calls[RACE_MENU_HOST_DRAW],
            surface_memory_count);
#endif
    for (unsigned i = 0; i < BRIDGE_SITES; ++i) {
        const BridgeSite *site = &bridge_sites[i];
        if (site->calls) {
            fprintf(report, "race_tick_bridge_site pc=%08" PRIx32 " calls=%u div_arm_window=%u elapsed_us=%" PRIu64
                " region=%s\n", site->pc, site->calls, site->native_interval_calls, site->elapsed, race_tick_region_name(site->region));
        }
    }
}

#if VITA_GOG_RACE_PLAY
static void set_retained_model_frame(bool driving)
{
    const bool racer = !driving && hangar_native && hangar_screen == HANGAR_RACER;
    const bool native_preview = racer && race_drive_racer_model();
    retained_planet_frame = !driving && hangar_native && hangar_screen == HANGAR_PLANET && race_drive_planet_model();
    retained_model_frame = driving
        ? scene_native && ((!boonta_reference_pod && race_drive_retained_models()) || race_drive_retained_track())
        : retained_planet_frame || native_preview || (racer && race_drive_retained_models() && !race_drive_retained_player_only());
    native_pod_model_frame = retained_model_frame && (race_drive_native_models() || native_preview);
    const RetainedModelScene scene = driving ? RETAINED_RACE
        : retained_planet_frame ? RETAINED_PLANET : RETAINED_RACER;
    static_track_set_model_frame(retained_model_frame, scene);
}
#endif

#if VITA_GOG_RACE_PLAY
static bool menu_fast_path, menu_direct_timer, menu_update_explicit, menu_paths_all;
static bool menu_screens_all;  // the scene after a race (17) and the winner scene (16) as well (default since 11.02)
static bool button_text_original;  // 11.03, marker menu-button-text-original (Punkt 51, see button_text_move)
static void button_text_hook(uc_engine *uc, uint64_t address, uint32_t size, void *user);
#if VITA_GOG_MENU_WIDGETS
static bool menu_render_widgets;
bool race_tick_widget_step(CPU *cpu);
#endif

static bool menu_paths_allowed(void)
{
    return menu_fast_path && (menu_update_explicit || menu_paths_all || hangar_screen == HANGAR_SPLASH || hangar_screen == HANGAR_RACER);
}
#endif

#if VITA_GOG_RACE_PLAY
// ---- 10.35: stage B in the menus --------------------------------------------------
static bool menu_image_entered(void)
{
    return frame_image_tracking && menu_image.context;
}

// 17. Dezember (Punkt 30): queueing a mesh (0x44cdd9) raises its open placements (+0x84) and its placements in this picture
// (+0x86); rdModel3_DrawMesh lowers the first at its end (0x48f6d8) and clears the second once none is left (0x48f6ee). From the
// second placement on it turns its face selection round (0x48f64b, for the mirrored engine). A mesh the port draws itself never got
// there: both counters kept growing, and as soon as the original drew that mesh again (pod in parts, fallback of a pod) it showed
// the inside. Same counting here for every skipped draw. Marker mesh-placement-leak: as until 10.89, also for lost pictures (12.04).
static bool mesh_placement_leak;
static struct { unsigned balanced, turned, empty; } skipped_meshes;

static unsigned lost_placements;  // forget_queued_meshes, for the log
static void forget_queued_meshes(void);
static void mesh_list_open(void);
static void finish_skipped_mesh(uint32_t mesh)
{
    enum { OPEN_PLACEMENTS = 0x84, PICTURE_PLACEMENTS = 0x86 };
    if (mesh_placement_leak || !mesh) return;
    const uint16_t open = rd16(mesh + OPEN_PLACEMENTS);
    if (rd16(mesh + PICTURE_PLACEMENTS) > 1) ++skipped_meshes.turned;
    if (open) wr16(mesh + OPEN_PLACEMENTS, (uint16_t)(open - 1));
    else ++skipped_meshes.empty;
    if (open <= 1) wr16(mesh + PICTURE_PLACEMENTS, 0);
    ++skipped_meshes.balanced;
}

// The scene of a menu has no course. The world renderer stays out of it, also with the course of the last race still selected
// (its per-scene state, e.g. the partial pods, would belong to that race). The dispatcher and the direct hooks ask the same.
static bool scene_world(void)
{
#if VITA_GOG_WORLD_CULL
    return world_renderer_requested() && !menu_race && !(hangar_native && !armed);
#else
    return false;
#endif
}

// Game thread: before the game allocates or frees memory, loads a texture or reads a file, and before the flags CPU2 reads change.
// CPU2 finishes its menu picture first (gog_start.c join_parallel_scene, as before a Direct3D call). After a load the image no longer
// matches the memory: it is left, and the next MENU_IMAGE_HOLD pictures are drawn on CPU1 (the full copy at the next start costs
// ≈ 86 ms, frame_image_summary enter_us of 10.26). False: the join failed and the game must stop, as in gog_start.c.
static bool menu_memory_event(unsigned kind, uint32_t pc, uint32_t caller)
{
    const bool running = race_tick_scene_tail_running() && menu_image.job;
    const uint64_t began = sceKernelGetSystemTimeWide();
    const bool joined = !running || race_tick_join_parallel(scene_dispatch.user);
    const uint64_t waited = sceKernelGetSystemTimeWide() - began;
    if (kind != MENU_WAIT_SWITCH) {
        // A page that loads or frees again and again soon after each enter (≈ 86 ms each) waits longer every time.
        if (menu_image_entered() && menu_image.since_enter < 30 && menu_image.quick < 4) ++menu_image.quick;
        frame_image_leave();
        menu_image.hold = MENU_IMAGE_HOLD << menu_image.quick;
    }
    ++menu_image.waits[kind];
    menu_image.wait_us += waited;
    if (menu_image.wait_lines < MENU_WAIT_LINES || !joined) {
        ++menu_image.wait_lines;
        fprintf(report, "menu_image_wait screen=%" PRId32 " kind=%s pc=%08" PRIx32 " caller=%08" PRIx32 " cpu2=%u joined=%u"
            " wait_us=%" PRIu64 "\n", hangar_screen, menu_wait_names[kind], pc, caller, running, joined, waited);
    }
    return joined;
}

// Unicorn: the entries of the allocators, the asset buffer, the texture loader and the file reads (menu_memory_sites). Translated
// calls of daAlloc and std3D_AllocSystemTexture leave to the dispatcher (special addresses) and come to menu_memory_event there.
static void stop_for_menu_memory(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)size;
    if (!menu_image_entered()) return;
    uint32_t stack = 0, caller = 0;
    if (uc_reg_read(uc, UC_X86_REG_ESP, &stack) == UC_ERR_OK) uc_mem_read(uc, stack, &caller, sizeof(caller));
    if (!menu_memory_event((unsigned)(uintptr_t)user, (uint32_t)address, caller)) uc_emu_stop(uc);
}

static bool install_menu_memory_hooks(uc_engine *uc)
{
    for (unsigned i = 0; i < sizeof(menu_memory_sites) / sizeof(*menu_memory_sites); ++i) {
        uint8_t code[sizeof(menu_memory_sites[i].code)];
        uc_hook hook;
        if (uc_mem_read(uc, menu_memory_sites[i].entry, code, sizeof(code)) != UC_ERR_OK
            || memcmp(code, menu_memory_sites[i].code, sizeof(code))
            || uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_menu_memory, (void *)(uintptr_t)menu_memory_sites[i].kind,
                menu_memory_sites[i].entry, menu_memory_sites[i].entry) != UC_ERR_OK) {
            fprintf(report, "menu_image_hooks=FAIL entry=%08" PRIx32 "\n", menu_memory_sites[i].entry);
            return false;
        }
    }
    return true;
}

// 11.86: during a picture of a race CPU2 writes into the game's memory (frame_image_store_early). It has to be done before the course is
// torn down or loaded and before the image is left. Only the load (45b290) and the teardown (45dd80) refill that memory: the one event that
// makes the course again ("Begn", 463a50) comes from the load alone (45b53e). The load waits in its own hook as well (race_drive.c
// on_race_load), the teardown ran beside CPU2 until 11.85. Costs at most one picture per course. False: the join failed and the game must stop.
static unsigned course_joins;
static bool finish_race_picture(void)
{
    if (!race_tick_scene_tail_running() || !scene_dispatch.image_job || menu_image.job) return true;
    ++course_joins;
    return race_tick_join_parallel(scene_dispatch.user);
}

// Unicorn: a teardown the emulator reaches by itself. From the tick the dispatcher has waited already (race_tick_run).
static void stop_for_teardown(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)address;
    (void)size;
    (void)user;
    if (!finish_race_picture()) uc_emu_stop(uc);
}

static bool install_teardown_hook(uc_engine *uc)
{
    static const uint8_t original[] = {0x83, 0xec, 0x40, 0x53, 0x56, 0x57, 0xe8, 0x75};
    uint8_t code[sizeof(original)];
    uc_hook hook;
    if (uc_mem_read(uc, RACE_TEARDOWN, code, sizeof(code)) == UC_ERR_OK && !memcmp(code, original, sizeof(code))
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_teardown, NULL, RACE_TEARDOWN, RACE_TEARDOWN) == UC_ERR_OK) return true;
    fputs("teardown_hook=FAIL\n", report);
    return false;
}

// The player moves in the menu: the next input may change the page and load or free at once. CPU2 finishes its picture before the
// input and the menu tick start (race_tick_scene_overlaps). Buttons, or a stick away from the centre.
static bool menu_input_active(void)
{
    SceCtrlData pad;
    if (sceCtrlPeekBufferPositive(0, &pad, 1) <= 0) return true;
    const int lx = pad.lx - 128, ly = pad.ly - 128, rx = pad.rx - 128, ry = pad.ry - 128;
    return (pad.buttons & 0xffffu) || lx * lx + ly * ly > 40 * 40 || rx * rx + ry * ry > 40 * 40;
}

bool race_tick_menu_host_allowed(void)
{
    return !direct_host_off && !menu_host_emulated;
}

// 11.37: regions of a menu (or a load) in which the game thread calls DirectDraw without the emulator (race_tick_direct_menu_host).
static bool menu_host_region(RaceRegion region)
{
    if (region == RACE_REGION_LOAD) return true;
    return (!armed || menu_race) && (region == RACE_REGION_TICK || region == RACE_REGION_MENU_PRELUDE
        || region == RACE_REGION_HUD || region == RACE_REGION_LIST);
}

// Menu paths that draw models natively (vehicle preview, planet hologram) keep the menu on CPU1: same conditions as
// set_retained_model_frame with the menu paths.
static bool menu_native_models(int32_t screen)
{
    // 10.57: also the screens with menu models (world_renderer_menu_models_screen); the trial of 10.48 always chose CPU1
    // there and cost 4–8 s of pictures at 141–183 ms per visit.
#if VITA_GOG_WORLD_CULL
    if (world_renderer_menu_models_screen(screen)) return true;
#endif
    return (screen == HANGAR_RACER && (race_drive_racer_model() || race_drive_racer_direct() || race_drive_retained_models()))
        || (screen == HANGAR_PLANET && race_drive_planet_model());
}

// Why the next picture of this menu stays on CPU1. NULL: CPU2 may build it.
static const char *menu_image_blocked(int32_t screen, bool preview)
{
    if (menu_image_off) return "marker";
    if (!menu_image_hooked) return "hooks";
    if (!preview) return "no_menu";
    if (!scene_dispatch.image_requested || scene_dispatch.image_disabled) return "image_off";
#if VITA_GOG_NATIVE
    if (!worker_native || race_native_mode != RACE_NATIVE_ON) return "translations";
#endif
    if (menu_native_models(screen)) return "native_models";
#if VITA_GOG_RACE_LIST
    if (face_pack_hangar_lists_failed()) return "list_check_failed";
    if (!face_pack_hangar_lists_ready()) return "list_check";
#else
    return "list_check";
#endif
    if (race_drive_benchmark() || race_drive_mesh_diagnostics() || scene_counters || race_drive_boonta_world() != BOONTA_WORLD_OFF
#if VITA_GOG_WORLD_CULL
        || world_cull_tracing()
#endif
        ) return "diagnosis";
    if (rd32(MAIN_MENU_DIALOG_MODE) == MAIN_MENU_QUIT_DIALOG) return "quit_dialog";
    if (menu_image.hold) return "hold";
    if (menu_image.trial == 1) return "trial_serial";
    if (menu_image.trial == 2 && menu_image.serial_faster) return "serial_faster";
    return NULL;
}

// race_tick_present: the paths of the next picture. They change only while CPU2 draws no menu picture with the present ones.
static bool menu_image_switch(bool racing)
{
    const bool wanted = !racing && menu_race_wanted && !menu_image.hold && (menu_race || !arm_execution()->running);
    if (wanted != menu_race && race_tick_scene_tail_running() && menu_image.job
        && !menu_memory_event(MENU_WAIT_SWITCH, 0, 0)) uc_emu_stop(guest);
    menu_race = wanted;
    return menu_race;
}

// rdModel_AddMeshGroupToScene converts a mesh at its first sight (0x44cd1d compares the record at node+0x30 with "aes", 0x44cd8b
// calls rdModel_ConvertSwrModelMesh) and takes the memory from the game's heap and pools. CPU2 never converts: the menu picture stops
// before (BOUNDED_MESH, ahead of every conversion), the next one on CPU1 converts the mesh.
static void menu_image_conversion(uint32_t node)
{
    if (!menu_image.job || arm_execution() != &view_execution) return;
    const uint32_t record = rd32(node + 0x30);
    if (record && (rd32(record) & UINT32_C(0xffffff)) == UINT32_C(0x736561)) return;
    ++menu_image_conversions;
    race_tick_scene_scratch_bridge(BOUNDED_MESH);
}

// Counters of the image at the last menu report or the last race picture: the menu lines count only their own.
static FrameImageCounters menu_image_counted;

static void report_menu_image(void)
{
    if (!menu_image.pictures && !menu_image.waits[MENU_WAIT_SWITCH]) return;
    FrameImageCounters image;
    frame_image_counters(&image);
    const FrameImageCounters reported = menu_image_counted;
    const unsigned serial = menu_image.pictures - menu_image.cpu2;
    fprintf(report, "menu_image_screen screen=%" PRId32 " pictures=%u cpu2=%u serial=%u cpu2_us=%" PRIu64 " serial_us=%" PRIu64
        " stops=%u cold=%u conversions=%u gates=%u gate=%s enters=%u enter_us=%" PRIu64 " wait_us=%" PRIu64
        " rng_mismatch=%u missed=%" PRIu64 " conflicts=%" PRIu64 " waits=", hangar_screen, menu_image.pictures, menu_image.cpu2,
        serial, menu_image.cpu2 ? menu_image.cpu2_us / menu_image.cpu2 : 0, serial ? menu_image.serial_us / serial : 0,
        menu_image.stops, menu_image.cold, menu_image.conversions, menu_image.gates, menu_image.gate ? menu_image.gate : "none",
        menu_image.enters, menu_image.enters ? menu_image.enter_us / menu_image.enters : 0, menu_image.wait_us,
        menu_image.rng_mismatch, image.missed - reported.missed, image.conflicts - reported.conflicts);
    for (unsigned i = 0; i < MENU_WAIT_KINDS; ++i) fprintf(report, "%s%s:%u", i ? "," : "", menu_wait_names[i], menu_image.waits[i]);
    uint32_t conflicts[4];
    const unsigned count = frame_image_recent_conflicts(conflicts, 4);
    fputs(" conflict_words=", report);
    for (unsigned i = 0; i < count; ++i) fprintf(report, "%s%08" PRIx32, i ? "," : "", conflicts[i]);
    fputc('\n', report);
    menu_image_counted = image;
    menu_image.pictures = menu_image.cpu2 = menu_image.stops = menu_image.cold = menu_image.conversions = menu_image.gates = 0;
    menu_image.enters = menu_image.rng_mismatch = 0;
    menu_image.cpu2_us = menu_image.serial_us = menu_image.wait_us = menu_image.enter_us = 0;
    memset(menu_image.waits, 0, sizeof(menu_image.waits));
    menu_image.gate = NULL;
}
#endif

#if VITA_GOG_NATIVE
// 11.59: one line for the picture a loading pass ran in: menus with every page that brings models, and each race.
static void report_base_colors(bool race)
{
    if (!race_base_counts[0]) return;
    fprintf(report, "base_colors_pass at=%s screen=%" PRId32 " load=%u converted=%u colored=%u\n", race ? "race" : "menu", hangar_screen,
        race_drive_load_count(), race_base_counts[0], race_base_counts[1]);
    race_base_counts[0] = race_base_counts[1] = 0;
}
#endif

void race_tick_present(bool driving, unsigned frame)
{
#if VITA_GOG_NATIVE
    report_base_colors(driving);
#endif
#if VITA_GOG_RACE_PLAY
    unicorn_ledger_picture(driving);
#if RACE_READ_COUNTS
    // 11.33 diagnostic build: the counts so far, every 128 presented frames (kern1-zuordnung.py takes the differences).
    static unsigned presented;
    if (++presented % 128 == 0) {
        fprintf(report, "read_counts presented=%u racing=%u screen=%" PRId32 " pictures=%u at_us=%" PRIu64, presented, driving,
            hangar_screen, image_pace.pictures, sceKernelGetSystemTimeWide());
        static const char *const owners[] = {"game", "cpu2", "other"};
        for (unsigned t = 0; t < 3; ++t) {
            fprintf(report, " %s=", owners[t]);
            for (unsigned k = 0; k < RACE_COUNTS; ++k) fprintf(report, "%s%u", k ? "," : "", race_read_counts[t][k]);
        }
        fputc('\n', report);
    }
#endif
    // 11.33: a menu session ends without a race (Racer is closed from outside): the Kern 1 table every 15 s.
    if (menu_sampling && outside_detail && core1_open && !region_sampling_done && !load_profile_on) {
        const uint64_t now = sceKernelGetSystemTimeWide();
        if (now - core1_dumped_us > 15000000) {
            core1_dumped_us = now;
            core1_report(false);
        }
    }
    // 10.35: a menu picture on the paths of the race (menu_race). The flags CPU2 reads change only while it draws no menu picture.
    const bool racing = driving;
    const bool menu_before = menu_race;
    const bool menu = menu_image_switch(racing);
    driving |= menu;
#endif
    const bool enable = driving && !disabled && frame >= INITIAL_REFERENCE;
    const unsigned scene_interval = (frame - INITIAL_REFERENCE) % 4;
    const bool test_interval = scene_interval == 1 || scene_interval == 2;
    scene_native = VITA_GOG_RACE_SCENE && enable && (VITA_GOG_RACE_HUD || test_interval);
    hud_native = VITA_GOG_RACE_HUD && enable && (VITA_GOG_RACE_LIST || test_interval);
    list_native = VITA_GOG_RACE_LIST && enable && (VITA_GOG_RACE_FLOW || test_interval);
#if VITA_GOG_RACE_FLOW
    race_tick_flow_fast = enable && test_interval;
    race_tick_chain_calls = false;
#endif
#if VITA_GOG_RACE_PLAY
    const bool benchmark = race_drive_benchmark();
    const bool play_paths = !benchmark || race_drive_benchmark_play();
    const bool viewport_benchmark = race_drive_benchmark_viewport_memory();
    const bool list_benchmark = race_drive_benchmark_list_pack();
    mesh_benchmark = race_drive_benchmark_mesh_inputs();
    group_benchmark = race_drive_benchmark_mesh_groups();
    dispatch_benchmark = race_drive_benchmark_dispatch();
    const bool audio_benchmark = race_drive_benchmark_audio();
    const bool pod_lod_benchmark = race_drive_benchmark_pod_lod();
    const bool pod_prep_benchmark = race_drive_benchmark_pod_prep();
    list_memory_benchmark = race_drive_benchmark_list_memory();
    static_track_benchmark = race_drive_benchmark_static_track();
    direct_list_operands = play_paths || static_track_benchmark || (list_memory_benchmark && test_interval);
    mesh_reads_benchmark = race_drive_benchmark_mesh_reads();
    projection_benchmark = race_drive_benchmark_projection();
    mesh_pipeline_benchmark = race_drive_benchmark_mesh_pipeline();
    format_benchmark = race_drive_benchmark_format();
    const bool fixed_paths = play_paths || dispatch_benchmark || audio_benchmark || mesh_reads_benchmark;
    const bool play = driving && !disabled;
#if VITA_GOG_COLLISION_LIVE
    direct_tick_collision = play && !menu && play_paths && !race_drive_collision_reference();
#endif
    scene_native = hud_native = list_native = race_tick_flow_fast = benchmark ? enable : play;
    mesh_pipeline_enabled = scene_native && (play_paths || static_track_benchmark || (mesh_pipeline_benchmark && test_interval));
    ++inverse_frame;
    inverse_enabled = !race_drive_matrix_pair() || test_interval;
    mesh_native = scene_native;
    prelude_native = scene_native && !prelude_off;
    port_paths_benchmark = race_drive_benchmark_port_paths();
    vehicle_benchmark = race_drive_benchmark_vehicle();
    vehicle_frame = frame + 1;
    const unsigned block = frame / 4;
    const bool position_block = block == 2 || block == 5 || block == 11;
    link_vehicle = vehicle_benchmark && !race_drive_vehicle_original() && (test_interval != position_block);
    linked_vehicle_test = race_drive_linked_vehicle_test();
    link_vehicle |= enable && (linked_vehicle_test == LINKED_VEHICLE_POSES_ARM
        || (linked_vehicle_test == LINKED_VEHICLE_PAIR && test_interval));
    direct_draw_page = !draw_page_mismatch && (!port_paths_benchmark || !enable || test_interval);
    pod_lod_distance = play_paths || list_memory_benchmark || port_paths_benchmark || vehicle_benchmark || mesh_pipeline_benchmark
        || static_track_benchmark || (pod_lod_benchmark && test_interval)
        ? POD_LOD_MINIMUM_DISTANCE : POD_LOD_PREVIOUS_DISTANCE;
    if (play_paths && !race_drive_pod_lod_reference()) {
        pod_lod_distance = race_drive_pod_lod_threshold();
    }
    direct_operands = fixed_paths || viewport_benchmark || list_benchmark || mesh_benchmark || group_benchmark || test_interval;
    direct_viewport_operands = fixed_paths || list_benchmark || mesh_benchmark || group_benchmark || (viewport_benchmark && test_interval);
    lift_list_pack = fixed_paths || mesh_benchmark || group_benchmark || (list_benchmark && test_interval);
    direct_mesh_inputs = fixed_paths || group_benchmark || (mesh_benchmark && test_interval);
    native_group_records = fixed_paths || (group_benchmark && test_interval);
    batch_dispatch = play_paths || audio_benchmark || mesh_reads_benchmark || (dispatch_benchmark && test_interval);
    mapped_mesh_reads = play_paths || audio_benchmark || (mesh_reads_benchmark && test_interval);
    mesh_projection = projection_benchmark && test_interval;
    format_native = play_paths || pod_lod_benchmark || list_memory_benchmark || port_paths_benchmark
        || vehicle_benchmark || mesh_pipeline_benchmark || static_track_benchmark || (format_benchmark && test_interval);
    static_track_set_frame(scene_native && !menu && static_track_benchmark, test_interval);
    set_retained_model_frame(racing);
    const unsigned profile_phase = (frame - INITIAL_REFERENCE) / 4 % 4;
    // Both distances and both transformers occur on each renderer in a four-frame block.
    const bool comparison_interval = ((scene_interval ^ profile_phase) & 1) != 0;
    if (pod_prep_benchmark) {
        pod_lod_distance = comparison_interval ? POD_LOD_NEAR_DISTANCE : POD_LOD_MINIMUM_DISTANCE;
    }
    if (race_drive_benchmark_pod_near()) {
        pod_lod_distance = comparison_interval ? POD_LOD_CLOSE_DISTANCE : POD_LOD_MINIMUM_DISTANCE;
    }
    earlier_pod_lod = scene_native && !menu && pod_lod_distance < POD_LOD_ORIGINAL_DISTANCE;
    if (racing && (!spline_racing || frame == 1)) {
        fprintf(report, "race_pod_lod distance=%" PRId32 " override=%u\n", pod_lod_distance, earlier_pod_lod);
    }
    native_mesh_benchmark = race_drive_benchmark_native_mesh();
    wide_mesh_benchmark = race_drive_benchmark_wide_mesh();
    native_mesh_transform = play_paths || wide_mesh_benchmark || (native_mesh_benchmark && comparison_interval);
    wide_mesh_transform = wide_mesh_benchmark ? comparison_interval : play_paths;
    race_tick_chain_calls = enable && race_drive_chain_benchmark() == 1 && test_interval;
    direct_draw_stream = race_drive_benchmark_draw_stream() && comparison_interval;
    heap_benchmark = race_drive_benchmark_heap();
    race_tick_heap_inline = play && (heap_benchmark ? test_interval : play_paths)
        && !heap_check_failed && race_tick_heap_memory.size;
    if (play && !menu && !spline_racing && prerelease_spline_load != race_drive_load_count()) {
        memset(spline_checked, 0, sizeof(spline_checked));
        memset(spline_failed, 0, sizeof(spline_failed));
    }
#if VITA_GOG_NATIVE
    static unsigned walked_load;
    if (play && !menu && walked_load != race_drive_load_count()) {
        walked_load = race_drive_load_count();
        tree_walk_race();
    }
#endif
    spline_racing = play && !menu;
    spline_mode = race_drive_spline_benchmark();
    spline_measured = spline_mode != 0;
    spline_fast = (play && !menu && play_paths && !spline_mode)
        || (enable && !menu && ((spline_mode == 1 && test_interval) || spline_mode >= 3));
    spline_variant = !spline_mode ? 4 : spline_mode == 6 ? 3 + test_interval
        : spline_mode == 5 ? 2 + test_interval : spline_mode == 4 ? 1 + test_interval
        : spline_mode == 3 && test_interval;
    const unsigned mesh_frame = benchmark ? frame : play_frames;
    const bool world_attribution =
#if VITA_GOG_WORLD_CULL
        world_renderer_attribution_requested();
#else
        false;
#endif
    mesh_profile = scene_native && !menu && mesh_frame < RACE_TRACK_GPU_FRAMES
        && (world_attribution || race_drive_mesh_diagnostics()
            || (race_drive_benchmark_mesh_profile() && (profile_phase == 0 || profile_phase == 3)))
        ? &mesh_profile_frames[mesh_frame] : NULL;
    if (mesh_profile) *mesh_profile = (MeshProfileFrame){.used = true};
    if (scene_native && (world_attribution || race_drive_mesh_diagnostics()) && race_drive_late_mesh_window()) {
        mesh_profile = &late_mesh_profile;
        ++late_mesh_frames;
    }
    mesh_attribution = mesh_profile || native_pod_model_frame
#if VITA_GOG_WORLD_CULL
        || (scene_native && !menu && world_renderer_placed_requested())
#endif
        || (scene_native && !menu && (race_drive_retained_track()
            || (retained_model_frame && mesh_frame < RACE_TRACK_GPU_FRAMES)));
    const bool arm = scene_native;
#else
    const bool arm = enable;
#endif
#if VITA_GOG_HUD_CAPTURE
    hud_native = enable && capture_arm;
#endif
#if VITA_GOG_RACE_PLAY
    // race_tick_armed keeps its meaning for the evaluations: a race picture, not a menu on the paths of the race.
    const bool race_arm = arm && !menu, race_armed = armed && !menu_before;
    armed = arm;
    if (race_arm != race_armed) {
        fprintf(report, "race_tick_armed=%u\n", race_arm);
        if (!race_arm) {
            report_bridges();
            play_frames = 0;
        }
    }
#else
    if (arm != armed) {
        armed = arm;
        fprintf(report, "race_tick_armed=%u\n", armed);
        if (!armed) report_bridges();
    }
#endif
}

#if VITA_GOG_RACE_PLAY
void race_tick_hangar_suspend(void)
{
    unicorn_ledger_load();
    first_menu_pending = race_drive_first_menu();
    hangar_native = false;
    hangar_tick = false;
    face_pack_hangar(false, false);
    mesh_transform_hangar(false);
    mesh_face_batch_hangar(false);
}

bool race_tick_menu_tick_active(void)
{
    return hangar_tick;
}

// 10.27: time and meshes of the viewport region on this screen, [1] direct. Printed when the screen changes and every 256 pictures.
static struct {
    unsigned pictures, transforms, meshes;
    uint64_t us;
} menu_direct_sums[2];

// 11.43: the blocks the emulator translated since its code cache (16 MB) was empty; an upper bound if it was emptied in between. A race
// adds a few hundred, a load 4000 to 7000, a session of start, race and way back about 17000. From the limit on a transition empties the
// cache as until 11.42, so that it does not fill up in the middle of a race (jit_full in the protocol counts that).
enum { CODE_CACHE_BLOCKS = 18000 };
static struct {
    uint32_t base, last, flushes;
} code_cache;

static uint32_t code_cache_blocks(void)
{
    return unicorn_vita_profile.translate.calls
        - (unicorn_vita_profile.cache_flushes != code_cache.flushes ? code_cache.last : code_cache.base);
}

// at=load: the first picture of a load; at=menu (15 Dec): a menu picture after islands ran, e.g. a page change or the way back.
static void report_islands(unsigned load, const char *at, int32_t screen)
{
    // The results of the spline rays, to compare a load with and without the marker load-islands-off.
    enum { SPLINE_TABLES = 0x00e22a60, SPLINE_TABLES_END = 0x00e259a0 };
    static uint8_t tables[SPLINE_TABLES_END - SPLINE_TABLES];
    uint32_t hash = UINT32_C(2166136261);
    if (uc_mem_read(guest, SPLINE_TABLES, tables, sizeof(tables)) == UC_ERR_OK)
        for (unsigned i = 0; i < sizeof(tables); ++i) hash = (hash ^ tables[i]) * UINT32_C(16777619);
    load_paths_report();
    fprintf(report, "load_island load=%u at=%s screen=%" PRId32, load, at, screen);
    for (unsigned i = 0; i < LOAD_SITES; ++i) {
        const char *const name = load_sites[i].name;
        fprintf(report, " %s=%u %s_us=%" PRIu64 " %s_blocks=%u %s_bridges=%u", name, load_sums[i].calls, name, load_sums[i].us,
            name, load_sums[i].blocks, name, load_sums[i].bridges);
    }
    fprintf(report, " refused=%u emulated=%u spline_hash=%08" PRIx32 " block_reasons=", load_refused, load_emulated, hash);
    for (unsigned i = 0; i < 16; ++i) if (load_block_reasons[i]) fprintf(report, "%u:%u,", i, load_block_reasons[i]);
    // Per island in the order of load_sites; 15 Dec: emulated calls and their time, stale fibers, page tables rebuilt/extended.
    for (unsigned i = 0; i < LOAD_SITES; ++i)
        fprintf(report, "%s%u/%u/%u/%u", i ? "," : " skips=", load_skips[i][0], load_skips[i][1], load_skips[i][2], load_skips[i][3]);
    for (unsigned i = 0; i < LOAD_SITES; ++i) fprintf(report, "%s%u", i ? "/" : " site_emulated=", load_sums[i].emulated);
    for (unsigned i = 0; i < LOAD_SITES; ++i) fprintf(report, "%s%" PRIu64, i ? "/" : " site_emulated_us=", load_sums[i].emulated_us);
    // 11.45: x86 blocks in the code cache of the emulator now and the number at which the next race transition empties it.
    fprintf(report, " stale=%u page_tables=%u/%u page_us=%" PRIu64 " jit_blocks=%" PRIu32 "/%u jit_flushes=%" PRIu32 "\n", load_stale,
        native_page_rebuilds, native_page_adds, native_page_us, code_cache_blocks(), (unsigned)CODE_CACHE_BLOCKS,
        unicorn_vita_profile.cache_flushes);
    memset(load_skips, 0, sizeof(load_skips));
    memset(load_block_reasons, 0, sizeof(load_block_reasons));
    memset(load_sums, 0, sizeof(load_sums));
    load_refused = load_emulated = load_stale = native_page_rebuilds = native_page_adds = 0;
    native_page_us = 0;
}

void race_tick_load_report(unsigned load)
{
    report_islands(load, "load", hangar_screen);
    load_reported_load = load;
}

static bool islands_ran(void)
{
    for (unsigned i = 0; i < LOAD_SITES; ++i) {
        if (load_sums[i].calls || load_sums[i].emulated) return true;
        for (unsigned kind = 0; kind < 4; ++kind) if (load_skips[i][kind]) return true;
    }
    return load_refused != 0;
}

static void report_menu_direct(void)
{
    if (menu_direct_sums[0].pictures + menu_direct_sums[1].pictures)
        fprintf(report, "menu_direct_time screen=%" PRId32 " direct=%u us=%" PRIu64 " transforms=%u meshes=%u"
            " old=%u old_us=%" PRIu64 " old_transforms=%u old_meshes=%u\n", hangar_screen,
            menu_direct_sums[1].pictures, menu_direct_sums[1].us, menu_direct_sums[1].transforms, menu_direct_sums[1].meshes,
            menu_direct_sums[0].pictures, menu_direct_sums[0].us, menu_direct_sums[0].transforms, menu_direct_sums[0].meshes);
    memset(menu_direct_sums, 0, sizeof(menu_direct_sums));
}

// 11.83 (Punkt 79): where the game is, for the textures CPU2 missed (texture_watch.c).
static TextureWatchMoment texture_watch_now(void)
{
    const unsigned race = race_tick_boonta_frame();
    const bool before = !race && race_drive_before_start();
    return (TextureWatchMoment){race ? TEXTURE_WATCH_RACE : before ? TEXTURE_WATCH_BEFORE_START : TEXTURE_WATCH_MENU,
        race_drive_load_count(), race ? race : before ? race_drive_prestart_pictures() : 0, race ? race_drive_race_progress() : 0,
        race ? race_drive_race_lap() : 0};
}

bool race_tick_hangar_present(int32_t screen, bool race)
{
    first_menu_pending = false;
#if VITA_GOG_NATIVE
    spline_hits_picture(race);
#endif
    texture_watch_shown();
    enum { SPLASH = 1, MAIN_MENU = 3, SELECT_VEHICLE = 9, SELECT_PLANET = 12,
        SELECT_TRACK = 13, SELECT_VEHICLE_INTRO = 18 };
    // 15 Dec: islands outside a load (a menu page change, the way back after a race) come with the next menu picture.
    if (!race && load_reported_load == race_drive_load_count() && islands_ran()) report_islands(load_reported_load, "menu", screen);
    // The flat picture of a main menu page stays for a few frames after the screen number has changed.
    // 17. Dezember (Punkt 13 f, user): a fixed count of 12 pictures kept the strips black while the middle already showed the hangar.
    // Now each picture decides: black as long as it draws the flat page over the whole 4:3 area (win32_draw.c).
    static unsigned after_splash;
    after_splash = screen == SPLASH ? 40 : after_splash ? after_splash - 1 : 0;
    win32_draw_flat_page(race || !after_splash ? FLAT_PAGE_OFF : screen == SPLASH ? FLAT_PAGE_ALWAYS : FLAT_PAGE_WATCH);
    if (screen != hangar_screen) {
        // 10.35: another page: CPU2 finishes the picture of the old one before anything of the menu changes.
        if (race_tick_scene_tail_running() && menu_image.job && !menu_memory_event(MENU_WAIT_SWITCH, 0, 0)) uc_emu_stop(guest);
        const bool planet_changed = race_drive_planet_model() && (screen == HANGAR_PLANET || hangar_screen == HANGAR_PLANET);
        const bool racer_changed = race_drive_racer_model() && (screen == HANGAR_RACER || hangar_screen == HANGAR_RACER);
        if (planet_changed || racer_changed) {
            static_track_reset_meshes();
            retained_planet_selection = UINT32_MAX;
        }
#if VITA_GOG_MESH_GROUP_WORKER
        mesh_group_reset_topology();
#endif
        report_menu_direct();
        report_menu_image();
        fprintf(report, "hangar_screen=%" PRId32 "\n", screen);
        hangar_screen = screen;
        hangar_frames = 0;
        menu_image.hold = MENU_IMAGE_HOLD;  // 10.35: a new page loads, CPU2 waits for calm pictures
        menu_image.quick = 0;
        menu_image.presented = 0;
        menu_image.trial = menu_image.trial_warm = 0;  // 10.48: a new trial for this visit
        menu_image.trial_n[0] = menu_image.trial_n[1] = 0;
        menu_image.trial_us[0] = menu_image.trial_us[1] = 0;
        menu_image.serial_faster = false;
    }
    // 10.35: time of the picture just shown, by the core that built it (menu_image_screen).
    const uint64_t menu_presented = sceKernelGetSystemTimeWide();
    if (menu_image.presented && !race) {
        const uint64_t picture_us = menu_presented - menu_image.presented;
        ++menu_image.pictures;
        if (menu_image.frame_cpu2) {
            ++menu_image.cpu2;
            menu_image.cpu2_us += picture_us;
        } else menu_image.serial_us += picture_us;
        // 10.48: the trial counts the pictures of its core only, calm ones (no hold) after a few warm-up pictures.
        const unsigned core = menu_image.trial == 0 ? 1 : 0;
        if (menu_image.trial < 2 && menu_image.frame_cpu2 == (core == 1) && !menu_image.hold
            && ++menu_image.trial_warm > MENU_TRIAL_WARM) {
            menu_image.trial_us[core] += picture_us;
            if (++menu_image.trial_n[core] == MENU_TRIAL_PICTURES) {
                menu_image.trial_warm = 0;
                if (++menu_image.trial == 2) {
                    const uint64_t serial_us = menu_image.trial_us[0] / MENU_TRIAL_PICTURES;
                    const uint64_t cpu2_us = menu_image.trial_us[1] / MENU_TRIAL_PICTURES;
                    menu_image.serial_faster = cpu2_us * 100 > serial_us * MENU_TRIAL_CPU2_PERCENT;
                    fprintf(report, "menu_image_trial screen=%" PRId32 " cpu2_us=%" PRIu64 " serial_us=%" PRIu64
                        " choice=%s\n", screen, cpu2_us, serial_us, menu_image.serial_faster ? "serial" : "cpu2");
                }
            }
        }
        if (menu_image.pictures == 256) report_menu_image();
    }
    menu_image.presented = race ? 0 : menu_presented;
    menu_image.frame_cpu2 = false;
    if (menu_image.hold) --menu_image.hold;
    ++menu_image.since_enter;
    const bool other_menus = race_drive_menu_renderer()
        && (screen == SPLASH || screen == MAIN_MENU || screen == SELECT_PLANET || screen == SELECT_TRACK
            // 10.24: junkyard, results, parts shop and vehicle upgrades ran emulated (0.6 to 3 pictures per second).
            || screen == 4 || screen == 5 || screen == 7 || screen == 8
            || (menu_screens_all && (screen == 16 || screen == 17)));
    const bool preview = !race && (!armed || menu_race) && !disabled && !hangar_disabled
        && (screen == SELECT_VEHICLE || screen == SELECT_VEHICLE_INTRO || other_menus);
    // 10.35: stage B for the next picture? The menu paths below give way to the race paths then (menu_image_switch).
    const char *const menu_blocked = menu_image_blocked(screen, preview);
    menu_race_wanted = !menu_blocked;
    // On only between two regions (a loading screen presents from the middle of the tick), off at any time.
    const bool menu_next = menu_race_wanted && !race && (menu_race || !arm_execution()->running);
    // The flags below are read by CPU2 while it draws (hangar_native, the face lists, the mesh kernels): before they change, CPU2
    // finishes its menu picture. We are behind the flip of gog_start.c, outside every region.
    if (menu_next != menu_race && race_tick_scene_tail_running() && menu_image.job
        && !menu_memory_event(MENU_WAIT_SWITCH, 0, 0)) uc_emu_stop(guest);
    if (preview && (menu_blocked != menu_image.reason || screen != menu_image.shown_screen)) {
        menu_image.reason = menu_blocked;
        menu_image.shown_screen = screen;
        fprintf(report, "menu_image_state screen=%" PRId32 " cpu2=%u reason=%s\n", screen, !menu_blocked,
            menu_blocked ? menu_blocked : "none");
    }
    const bool pack_benchmark = race_drive_benchmark_port_paths();
    const bool load_benchmark = race_drive_benchmark_preview_load();
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (preview && race_drive_benchmark() && hangar_frames) {
        fprintf(report, "hangar_frame=%u screen=%" PRId32 " mode=%s elapsed_us=%" PRIu64 " pack=%s\n",
            hangar_frames, screen, hangar_native ? "arm" : "x86", now - hangar_presented,
            hangar_pack_direct ? "arm" : "reference");
        if (load_benchmark && screen == SELECT_VEHICLE && (hangar_frames == 2 || hangar_frames == 6)) {
            fflush(report);
        }
    }
    const bool test_interval = hangar_frames % 4 == 1 || hangar_frames % 4 == 2;
    hangar_native = preview && !menu_next && (!race_drive_benchmark() || pack_benchmark || load_benchmark || test_interval);
    hangar_pack_direct = !race_drive_benchmark() || load_benchmark || (pack_benchmark && test_interval);
    // The face lists of a menu picture on CPU2 keep the menu's checked packer (face_pack_hangar_lists_ready).
    face_pack_hangar((hangar_native || menu_next) && (!race_drive_benchmark() || pack_benchmark || load_benchmark), hangar_pack_direct);
    const bool use_mesh = preview && !menu_next && race_drive_menu_renderer();
    mesh_transform_hangar(use_mesh);
    mesh_face_batch_hangar(use_mesh);
    if (use_mesh && hangar_mesh_calibration_frames < 4 && (screen == SELECT_VEHICLE || screen == SELECT_VEHICLE_INTRO)
        && (!mesh_transform_preview_check_complete() || !mesh_face_batch_preview_check_complete())) {
        // Use the original scene to check both kernels before the ARM viewport takes over.
        ++hangar_mesh_calibration_frames;
        hangar_native = false;
    }
    hangar_tick = hangar_native && (race_drive_menu_tick_play() || (race_drive_menu_tick_trial() && test_interval));
    static int32_t menu_state_screen = -1;
    static unsigned menu_state_frames;
    if (screen != menu_state_screen) {
        menu_state_screen = screen;
        menu_state_frames = 0;
        // 08.87: compare the first menu prelude runs in the vehicle menu with and without postrace-fast.
        if (screen == 9 && !race && race_drive_load_count() >= 2 && race_drive_transition_trace()) transition_bridges = 60;
    }
    if (!race && race_drive_load_count() >= 2 && (menu_state_frames < 3 || menu_state_frames % 64 == 0)) {
        // Calls / stack rejections / activations since the previous menu frame: tick, scene, HUD, list, menu animation,
        // menu prelude, menu tree.
        fprintf(report, "menu_state screen=%" PRId32 " frame=%u race=%u armed=%u disabled=%u hangar_disabled=%u preview=%u"
            " native=%u running=%u calls=%u/%u/%u/%u/%u/%u/%u stack=%u/%u active=%u/%u/%u/%u/%u/%u/%u\n", screen,
            menu_state_frames, race, armed, disabled, hangar_disabled, preview, hangar_native, arm_execution()->running,
            menu_hook_calls[RACE_REGION_TICK], menu_hook_calls[RACE_REGION_SCENE], menu_hook_calls[RACE_REGION_HUD],
            menu_hook_calls[RACE_REGION_LIST], menu_hook_calls[RACE_REGION_MENU_ANIMATION],
            menu_hook_calls[RACE_REGION_MENU_PRELUDE], menu_hook_calls[RACE_REGION_MENU_TREE],
            menu_hook_stack[RACE_REGION_HUD], menu_hook_stack[RACE_REGION_LIST],
            menu_hook_active[RACE_REGION_TICK], menu_hook_active[RACE_REGION_SCENE], menu_hook_active[RACE_REGION_HUD],
            menu_hook_active[RACE_REGION_LIST], menu_hook_active[RACE_REGION_MENU_ANIMATION],
            menu_hook_active[RACE_REGION_MENU_PRELUDE], menu_hook_active[RACE_REGION_MENU_TREE]);
    }
    ++menu_state_frames;
    memset(menu_hook_calls, 0, sizeof(menu_hook_calls));
    memset(menu_hook_stack, 0, sizeof(menu_hook_stack));
    memset(menu_hook_active, 0, sizeof(menu_hook_active));
    // Scripted menus present through this path before the first driving tick.
    if (!armed) {
        set_retained_model_frame(false);
        mesh_attribution = native_pod_model_frame;
    }
    if (preview) {
        ++hangar_frames;
        hangar_presented = now;
    } else {
        hangar_frames = 0;
    }
    return preview && screen == SELECT_VEHICLE && race_drive_benchmark()
        && hangar_frames <= (pack_benchmark ? 32u : load_benchmark ? 8u : 12u);
}
#endif

#if VITA_GOG_RACE_PLAY
static bool hud_occlusion_entry(uc_engine *uc)
{
#if VITA_GOG_FRAME_GAP
    if (frame_gap_running()) return false;  // 11.41: the gap runs the test itself
#endif
    if (!armed || menu_race || !race_tick_flow_fast || arm_execution()->running || !race_drive_boonta_live_enabled()) return false;
    // 11.41: on every course; until 11.40 (now marker race-occlusion-off) only on Boonta Training or with race-occlusion-arm.
    if (hud_occlusion_off && !hud_occlusion_arm) {
        uint32_t venue[2];
        if (uc_mem_read(uc, BOONTA_PLANET, venue, sizeof(venue)) != UC_ERR_OK || venue[0] || venue[1]) return false;
    }
    uint32_t stack, caller;
    return uc_reg_read(uc, UC_X86_REG_ESP, &stack) == UC_ERR_OK
        && uc_mem_read(uc, stack, &caller, sizeof(caller)) == UC_ERR_OK && caller == HUD_OCCLUSION_END;
}
#endif

#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
static void stop_for_scene_outer_list(uc_engine *uc, uint64_t pc, uint32_t size, void *unused)
{
    (void)size;
    (void)unused;
    const unsigned frame = race_tick_boonta_frame();
    const bool alpha = pc == 0x0048dd80;
    const bool original = alpha ? scene_dispatch.original_alpha_pending : scene_dispatch.original_outer_pending;
    const bool live_lists = !alpha && scene_dispatch.stock_prefix && !scene_dispatch.hud_requested
        && frame >= 9 && frame < 128;
    if ((!scene_arena_lists_pending && !scene_dispatch.skip_outer && !original && !live_lists)
        || arm_execution()->running
        || (!race_view_serial_active() && !scene_dispatch.tail_requested)) return;
    const uint32_t expected = alpha ? SCENE_ALPHA_RETURN : SCENE_OPAQUE_RETURN;
    uint32_t stack, caller;
    if (uc_reg_read(uc, UC_X86_REG_ESP, &stack) != UC_ERR_OK
        || uc_mem_read(uc, stack, &caller, sizeof(caller)) != UC_ERR_OK || caller != expected) {
        race_tick_scene_scratch_bridge((uint32_t)pc);
        return;
    }
    if (uc_emu_stop(uc) == UC_ERR_OK) {
        if (alpha) scene_dispatch.original_alpha_pending = false;
        arm_execution()->pending = alpha ? RACE_REGION_OUTER_ALPHA : RACE_REGION_OUTER_OPAQUE;
    }
}
#endif

#if VITA_GOG_RACE_PLAY
// 11.43: the first menu picture after a load (the start, the way back after a race). The paths of the menu went on with the first
// presented picture; until then the emulator drew the scene and ran one more tick, 1.7 s on the way back and 2.7 s at the start, most of
// it for translating code that runs once. No check needs this picture as its reference. So the first viewport call of the menu counts
// as a presented picture. Marker first-menu-emulated: as until 11.42.
static void first_menu_picture(uc_engine *uc)
{
    const int32_t screen = race_drive_first_menu_screen(uc);
    if (screen <= 0) return;
    race_tick_hangar_present(screen, false);
    fprintf(report, "first_menu_picture screen=%" PRId32 " load=%u native=%u\n", screen, race_drive_load_count(), hangar_native);
}
#endif

#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
// 11.79 (Punkt 78): the texts of a menu page do not outlive it (menu_text.h). Both places lie in stop_for_tick, which runs in every
// picture. 11.75 looked after the native tick only: the first pictures of a new scene still run in the emulator.
static bool menu_text_read(uint32_t address, void *out, size_t bytes)
{
    const void *const data = race_tick_mapped_read(address, bytes);
    if (!data) return uc_mem_read(guest, address, out, bytes) == UC_ERR_OK;
    memcpy(out, data, bytes);
    return true;
}

static bool menu_text_write(uint32_t address, const void *in, size_t bytes)
{
    race_tick_write(address, in, bytes);
    return true;
}

static const MenuTextHost menu_text_host = {menu_text_read, menu_text_write};
static MenuTextPicture menu_text = {.drawn = -1};
static bool menu_text_original;

static void menu_page_texts(uc_engine *uc, bool drawing)
{
    static unsigned lines;
    if (!drawing) {
        if (!armed && !race_drive_boonta_frame()) menu_text_begin(&menu_text, &menu_text_host, race_drive_menu_screen(uc));
        else menu_text.open = false;
        return;
    }
    if (!menu_text.open) return;
    const int32_t screen = race_drive_menu_screen(uc);
    const unsigned old = menu_text_outdated(&menu_text, &menu_text_host, screen);
    if (!old) return;
    if (lines++ < 32)
        fprintf(report, "menu_page_texts screen=%" PRId32 ">%" PRId32 " reason=%s old=%u all=%u dropped=%u\n", menu_text.before, screen,
            menu_text.before != screen ? "scene" : "buttons", old, menu_text.all, menu_text_original ? 0 : old);
    if (!menu_text_original) menu_text_drop(&menu_text_host, old);
}
#endif

static void stop_for_tick(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)size;
    (void)user;
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
    if ((address == TICK_START || address == HUD_START) && !arm_execution()->running) menu_page_texts(uc, address == HUD_START);
#endif
    const RaceRegion region = address == LIST_START ? RACE_REGION_LIST : address == HUD_START ? RACE_REGION_HUD
        : address == SCENE_START ? RACE_REGION_SCENE : address == MENU_ANIMATION ? RACE_REGION_MENU_ANIMATION
        : address == MENU_PRELUDE ? RACE_REGION_MENU_PRELUDE : address == MENU_TREE ? RACE_REGION_MENU_TREE
        : address == HUD_OCCLUSION ? RACE_REGION_HUD_OCCLUSION : RACE_REGION_TICK;
    ++menu_hook_calls[region];
    const bool enabled = region == RACE_REGION_LIST ? list_native : region == RACE_REGION_HUD ? hud_native
        : region == RACE_REGION_SCENE ? scene_native : region == RACE_REGION_MENU_PRELUDE ? prelude_native
        : region == RACE_REGION_TICK;
    bool activate = armed && enabled;
#if VITA_GOG_RACE_PLAY
    const bool prerelease = !armed && !arm_execution()->running && !disabled && address == TICK_START
        && race_drive_take_prerelease_tick();
    activate |= prerelease;
#endif
#if VITA_GOG_RACE_PLAY
    if (region == RACE_REGION_HUD) race_tick_handoff_mark(HANDOFF_HUD);
    if (region == RACE_REGION_HUD && first_menu_pending && !armed && !disabled && !arm_execution()->running) first_menu_picture(uc);
    if (region == RACE_REGION_HUD_OCCLUSION) activate = !disabled && hud_occlusion_entry(uc);
    activate |= hangar_native && (region == RACE_REGION_HUD
        || (race_drive_menu_renderer() && (region == RACE_REGION_MENU_ANIMATION || region == RACE_REGION_LIST)));
    activate |= hangar_tick && region == RACE_REGION_TICK;
    if ((region == RACE_REGION_MENU_PRELUDE || region == RACE_REGION_MENU_TREE)
        && hangar_native && !armed && menu_paths_allowed()) activate = true;
    if (region == RACE_REGION_TICK && !arm_execution()->running) race_drive_count_sector_tick();
    if (activate && hangar_native && !armed && race_drive_menu_renderer()) {
        const uint32_t expected = region == RACE_REGION_HUD ? HUD_END
            : region == RACE_REGION_MENU_ANIMATION ? MENU_ANIMATION_RETURN : 0;
        uint32_t stack, ret;
        if (expected && (uc_reg_read(uc, UC_X86_REG_ESP, &stack) != UC_ERR_OK
                || uc_mem_read(uc, stack, &ret, sizeof(ret)) != UC_ERR_OK || ret != expected)) {
            ++menu_hook_stack[region];
            return;
        }
        if (region == RACE_REGION_LIST && (uc_reg_read(uc, UC_X86_REG_ESP, &stack) != UC_ERR_OK
                || uc_mem_read(uc, stack, &ret, sizeof(ret)) != UC_ERR_OK
                || (ret != LIST_RETURN_OPAQUE && ret != LIST_RETURN_ALPHA))) {
            ++menu_hook_stack[region];
            return;
        }
    }
#endif
    if (activate && !disabled && !arm_execution()->running && uc_emu_stop(uc) == UC_ERR_OK) {
#if VITA_GOG_RACE_PLAY
        initial_tick_preflight = prerelease;
#endif
        arm_execution()->pending = region;
        ++menu_hook_active[region];
    }
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
    else if (!arm_execution()->running && region == RACE_REGION_SCENE) {
        uint32_t stack, viewport = 0;
        if (uc_reg_read(uc, UC_X86_REG_ESP, &stack) == UC_ERR_OK)
            uc_mem_read(uc, stack + 8, &viewport, sizeof(viewport));
        race_drive_world_view(uc, viewport);
    }
#endif
}

#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
// Only where the emulator runs the game itself: a call inside a region is translated already, and a bridge of a region has to stay
// in the emulator. In an unknown x87 or direction flag state the call runs emulated, without switching anything else off.
static void stop_for_load(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)size;
    (void)user;
    unsigned site = 0;
    while (load_sites[site].entry != address) ++site;
    if (load_sites[site].tick) {
        if (!load_ticks) return;
        if (address == LOAD_TICK_VIEWS) --load_ticks;  // the last part of a tick
    }
    // The shadow check runs the old path as well: the spline rays and the model loader would exceed its block limit there, and reading
    // a file twice moves its position. Only the meshes and their normals run in it.
    if (disabled || arm_execution()->running
        || (race_native_mode == RACE_NATIVE_SHADOW ? address != LOAD_MESH && address != LOAD_NORMALS : !race_native_frame_on)) {
        // 10.31: which of these kept the island emulated (10.30: spline and mesh never stopped on the Vita).
        // 15 Dec: the island's own region at its own entry is the emulated call of that island, not another region.
        const bool own = load_region && load_sites[load_site].entry == address;
        ++load_skips[site][disabled ? 0 : !arm_execution()->running ? 3 : own ? 2 : 1];
        return;
    }
    uint16_t control;
    uint32_t flags;
    if (race_tick_scene_tail_running() || uc_reg_read(uc, UC_X86_REG_FPCW, &control) != UC_ERR_OK || (control & 0x0f00) != 0x0200
        || uc_reg_read(uc, UC_X86_REG_EFLAGS, &flags) != UC_ERR_OK || (flags & 0x400)) {
        ++load_refused;
        return;
    }
    if (uc_emu_stop(uc) != UC_ERR_OK) return;
    load_site = site;
    if (address == LOAD_SPAWN) load_ticks = LOAD_TICKS;
    arm_execution()->pending = RACE_REGION_LOAD;
}

static bool install_load_islands(uc_engine *uc)
{
    load_paths_start(report);
    spline_hits_open(report);
    for (unsigned i = 0; i < LOAD_SITES; ++i) {
        if ((load_sites[i].entry == LOAD_MODEL || load_sites[i].entry == LOAD_SPRITE) && !race_drive_load_models()) continue;
        if (load_sites[i].entry == LOAD_TGA && !race_drive_load_tga()) continue;
        if (load_sites[i].entry == LOAD_SCENE && !race_drive_load_scene()) continue;
        if (load_sites[i].entry == LOAD_FREE && !race_drive_load_free()) continue;
        if (load_sites[i].entry == LOAD_SETTINGS && !race_drive_load_settings()) continue;
        if ((load_sites[i].entry == LOAD_SPAWN || load_sites[i].tick) && !race_drive_load_tick()) continue;
        uint8_t code[sizeof(load_sites[i].code)];
        uc_hook hook;
        if (uc_mem_read(uc, load_sites[i].entry, code, sizeof(code)) != UC_ERR_OK || memcmp(code, load_sites[i].code, sizeof(code))
            || uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_load, NULL, load_sites[i].entry, load_sites[i].entry) != UC_ERR_OK)
            return false;
    }
    return true;
}
#endif

#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
// 11.74: the model of a course and its line, for the stored answers of the rays (spline_hits.h).
typedef struct {
    uint32_t entry, stack, argument;
    bool known;
} LoadCall;

static LoadCall load_call_begin(uint32_t entry)
{
    LoadCall call = {.entry = entry, .known = entry == LOAD_MODEL || entry == LOAD_SPLINE};
    if (!call.known) return call;
    call.known = uc_reg_read(guest, UC_X86_REG_ESP, &call.stack) == UC_ERR_OK
        && uc_mem_read(guest, call.stack + 4, &call.argument, sizeof(call.argument)) == UC_ERR_OK;
    if (call.known && entry == LOAD_SPLINE) spline_hits_start(guest, call.stack);
    return call;
}

// True: a stored answer was wrong and its changes are taken back. The course line starts over, now calculated.
static bool load_call_end(const LoadCall *call, bool done)
{
    if (call->entry == LOAD_SPLINE) {
        if (!spline_hits_finish(done)) return false;
        uc_reg_write(guest, UC_X86_REG_ESP, &call->stack);
        uc_reg_write(guest, UC_X86_REG_EIP, &call->entry);
        return true;
    }
    uint32_t header;
    if (done && uc_reg_read(guest, UC_X86_REG_EAX, &header) == UC_ERR_OK) spline_hits_model_loaded(guest, call->argument, header);
    return false;
}
#endif

#if VITA_GOG_RACE_LIST
static void stop_after_list_pack(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)address;
    (void)size;
    (void)user;
    if (list_pack_bridge && uc_emu_stop(uc) == UC_ERR_OK) {
        list_pack_stopped = true;
    }
}

bool race_tick_list_pack_stopped(uint32_t pc)
{
    return list_pack_stopped && pc == LIST_SUBMIT;
}
#endif

static bool guest_menu_exited;
// Point 9 diagnostic (08.85): trace the first ARM-to-guest calls after a race transition.

bool race_tick_trace_bridge(void)
{
    if (!transition_bridges) return false;
    --transition_bridges;
    return true;
}

void race_tick_note_menu_exit(void)
{
    guest_menu_exited = true;
}

RaceRegion race_tick_pending(void)
{
    const RaceRegion stopped = arm_execution()->pending;
    arm_execution()->pending = RACE_REGION_NONE;
    return stopped;
}

#if VITA_GOG_RACE_PLAY
bool race_tick_course_built(void)
{
#if VITA_GOG_NATIVE
    return load_sites[load_site].entry == LOAD_SCENE && race_drive_before_start() && race_drive_load_count() >= 2;
#else
    return false;
#endif
}

void race_tick_set_pending(RaceRegion region)
{
    arm_execution()->pending = region;
}
#endif

bool race_tick_install(uc_engine *uc, FILE *log)
{
    uc_hook hook;
    uint8_t actual[sizeof(tick_call)];
    uint32_t cr0 = 0;
    guest = uc;
    report = log;
#if VITA_GOG_RACE_PLAY
    hud_occlusion_arm = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-occlusion-arm.txt") >= 0;
    prelude_off = sceIoRemove("ux0:/data/SW_RACER/race-prelude-off.txt") >= 0;
    alloc_x86 = sceIoRemove("ux0:/data/SW_RACER/alloc-x86.txt") >= 0;
    mapped_read_old = sceIoRemove("ux0:/data/SW_RACER/mapped-read-old.txt") >= 0;
    fprintf(report, "race_mapped_read=%s\n", mapped_read_old ? "call" : "inline");
    fprintf(report, "race_alloc=%s\n", alloc_x86 ? "x86" : "translated");
    hangar_texture_fallback = sceIoRemove("ux0:/data/SW_RACER/hangar-texture-fallback.txt") >= 0;
    fprintf(report, "race_hangar_textures=%s\n", hangar_texture_fallback ? "x86" : "translated");
    fprintf(report, "race_prelude=%s\n", prelude_off ? "x86" : "translated");
    // 09.44 diagnostic: old-path meshes, reasons and port-path times of the race scene (scene_counter_dispatch).
    scene_counters = sceIoRemove("ux0:/data/SW_RACER/scene-counters.txt") >= 0;
    mesh_list_open();
    mesh_placement_leak = sceIoRemove("ux0:/data/SW_RACER/mesh-placement-leak.txt") >= 0;
    fprintf(report, "mesh_placements=%s\n", mesh_placement_leak ? "leak" : "balanced");
    fprintf(report, "scene_counters=%s\n", scene_counters ? "on" : "off");
#if VITA_GOG_WORLD_CULL
    world_renderer_count_old_reasons(scene_counters);
#endif
    hud_occlusion_off = sceIoRemove("ux0:/data/SW_RACER/race-occlusion-off.txt") >= 0;
    fprintf(log, "hud_occlusion_path=%s\n", hud_occlusion_off && !hud_occlusion_arm ? "boonta" : "all");
    audit_hud_output = gog_headless_benchmark && gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-hud-output-audit.txt") >= 0;
    omit_hud_output = audit_hud_output && sceIoRemove("ux0:/data/SW_RACER/race-hud-output-off.txt") >= 0;
    if (audit_hud_output) fprintf(log, "race_hud_output=%s\n", omit_hud_output ? "omit" : "original");
    audit_hud_geometry = gog_headless_benchmark && gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-hud-viewport-audit.txt") >= 0;
    omit_hud_geometry = audit_hud_geometry && sceIoRemove("ux0:/data/SW_RACER/race-hud-viewport-off.txt") >= 0;
    menu_material_x86 = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/menu-material-x86.txt") >= 0;
    native_hud_glyphs = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-hud-glyphs.txt") >= 0;
    native_hud_text_packet = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-hud-text-packet.txt") >= 0;
    native_hud_glyphs |= native_hud_text_packet;
    const bool native_hud_cpu1_lists = native_hud_text_packet
        && sceIoRemove("ux0:/data/SW_RACER/race-hud-text-cpu1-lists.txt") >= 0;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    face_list_hud_text_packets(native_hud_text_packet && !native_hud_cpu1_lists);
#endif
    if (native_hud_text_packet) fprintf(log, "race_hud_text_packet=%s\n",
        native_hud_cpu1_lists ? "native_glyphs_original_list_assignment" : "native_glyphs_ordered_screen_lists");
    cached_hud_sprites = native_hud_glyphs && sceIoRemove("ux0:/data/SW_RACER/race-hud-sprite-packets.txt") >= 0;
    if (audit_hud_geometry) fprintf(log, "race_hud_viewport=%s\n", omit_hud_geometry ? "omit" : "original");
    native_race_hud = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-hud-native.txt") >= 0;
    if (native_race_hud) fputs("race_hud_native=active\n", log);
#if VITA_GOG_RACE_PLAY
    minimap.off = sceIoRemove("ux0:/data/SW_RACER/minimap-points-old.txt") >= 0;
    spline_bridge.old = sceIoRemove("ux0:/data/SW_RACER/spline-bridge-old.txt") >= 0;
    fprintf(log, "race_spline_bridge=%s\n", spline_bridge.old ? "discarded" : "compared");
#if VITA_GOG_NATIVE
    tree_walk_start(log, sceIoRemove("ux0:/data/SW_RACER/tree-walk-old.txt") >= 0);
#endif
    minimap_dots.off = sceIoRemove("ux0:/data/SW_RACER/minimap-dots-old.txt") >= 0;
    fprintf(log, "minimap_points=%s\nminimap_dots=%s\n", minimap.off ? "original" : "kept", minimap_dots.off ? "original" : "own");
    animation.off = sceIoRemove("ux0:/data/SW_RACER/model-animation-old.txt") >= 0;
    fprintf(log, "model_animation=%s\n", animation.off ? "original" : "own");
#endif
#if VITA_GOG_NATIVE
    race_native_fail = native_fail;
    race_native_start(log, 0);
#if VITA_GOG_RACE_PLAY
    callee_blocks = sceIoRemove("ux0:/data/SW_RACER/tick-callee-blocks.txt") >= 0;
#endif
#endif
    if (gog_headless_benchmark) {
        profile_race_hud = sceIoRemove("ux0:/data/SW_RACER/race-hud-audit.txt") >= 0;
        omit_race_hud = profile_race_hud && sceIoRemove("ux0:/data/SW_RACER/race-hud-off.txt") >= 0;
        if (profile_race_hud) fprintf(log, "race_hud_trial=%s\n", omit_race_hud ? "omit_screen_hud" : "original");
        profile_connection_mesh = sceIoRemove("ux0:/data/SW_RACER/connection-mesh-audit.txt") >= 0;
        omit_connection_mesh = profile_connection_mesh
            && sceIoRemove("ux0:/data/SW_RACER/connection-mesh-off.txt") >= 0;
        if (profile_connection_mesh) fprintf(log, "connection_mesh_trial=%s\n",
            omit_connection_mesh ? "omit_visual_deformation" : "original");
    }
#endif
#if VITA_GOG_HUD_CAPTURE
    FILE *mode = fopen("ux0:/data/SW_RACER/hud-compare-mode.txt", "rb");
    if (mode) {
        capture_arm = fgetc(mode) == 'a';
        fclose(mode);
    }
    fprintf(log, "hud_capture_mode=%s\n", race_tick_hud_capture_mode());
#endif
    bool ready = uc_mem_read(uc, TICK_START, actual, sizeof(actual)) == UC_ERR_OK
        && !memcmp(actual, tick_call, sizeof(actual))
        && uc_reg_read(uc, UC_X86_REG_CR0, &cr0) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_tick, NULL, TICK_START, TICK_START) == UC_ERR_OK;
#if VITA_GOG_RACE_SCENE
    const uint8_t scene_entry[] = {0x8b, 0x44, 0x24, 0x04};
    ready = ready && uc_mem_read(uc, SCENE_START, actual, sizeof(scene_entry)) == UC_ERR_OK
        && !memcmp(actual, scene_entry, sizeof(scene_entry))
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_tick, NULL, SCENE_START, SCENE_START) == UC_ERR_OK;
#endif
#if VITA_GOG_RACE_PLAY
    if (race_drive_menu_renderer()) {
        const uint8_t animation_entry[] = {0xa1, 0xec, 0xb5, 0x50, 0x00};
        ready = ready && uc_mem_read(uc, MENU_ANIMATION, actual, sizeof(animation_entry)) == UC_ERR_OK
            && !memcmp(actual, animation_entry, sizeof(animation_entry))
            && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_tick, NULL, MENU_ANIMATION, MENU_ANIMATION) == UC_ERR_OK;
    }
#if VITA_GOG_MENU_WIDGETS
    {
        // 11.03 (Punkt 51): button texts on the original dispatcher's path as well (see button_text_move).
        static const struct { uint32_t site; uint8_t code[3]; } text_sites[] = {{0x00417540, {0x56, 0x8b, 0x74}}};
        unsigned hooked = 0;
        for (unsigned i = 0; i < sizeof(text_sites) / sizeof(*text_sites); ++i) {
            uint8_t code[3];
            if (uc_mem_read(uc, text_sites[i].site, code, sizeof(code)) == UC_ERR_OK && !memcmp(code, text_sites[i].code, sizeof(code))
                && uc_hook_add(uc, &hook, UC_HOOK_CODE, button_text_hook, NULL, text_sites[i].site, text_sites[i].site) == UC_ERR_OK)
                ++hooked;
        }
        fprintf(log, "menu_button_text_hooks=%u\n", hooked);
    }
#endif
    sceIoRemove("ux0:/data/SW_RACER/dispatch-code-map.txt");
    dispatch_code_map = sceIoRemove("ux0:/data/SW_RACER/dispatch-code-reference.txt") < 0;
    if (dispatch_code_map) {
        init_dispatch_code_bits();
        fputs("dispatch_code_map=enabled\n", log);
    }
#if VITA_GOG_WORLD_CULL
    scene_branch_native = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/scene-branch-native.txt") >= 0;
    if (scene_branch_native) fputs("scene_branch_selection=native_visibility\n", log);
    scene_dispatch.tail_serial = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-finish-serial.txt") >= 0;
    const bool tail_combined = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-finish-parallel.txt") >= 0;
    scene_dispatch.world_requested = gog_isolated_saves
        && sceIoRemove(scene_early_world_marker) >= 0;
    scene_dispatch.native_world_mesh = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-native-world-mesh.txt") >= 0 && scene_dispatch.world_requested;
    scene_dispatch.hud_requested = (gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-early-hud.txt") >= 0) || scene_dispatch.world_requested;
    scene_material_audit = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-verify-texture.txt") >= 0;
    if (scene_material_audit) fputs("race_scene_material_audit=enabled\n", log);
    if (gog_diagnostics) texture_watch_open(look, texture_watch_now);
    scene_dispatch.native_hud_map = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-native-map.txt") >= 0;
    scene_dispatch.native_hud_text = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-native-text.txt") >= 0;
    const bool stock_serial = gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-stock-prefix-serial.txt") >= 0;
    scene_dispatch.stock_prefix = (gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-stock-prefix.txt") >= 0) || stock_serial;
    scene_dispatch.tail_serial |= stock_serial;
    scene_dispatch.validate_hud_materials = gog_isolated_saves
        && (scene_dispatch.stock_prefix || scene_dispatch.world_requested) && scene_dispatch.hud_requested
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-validate-hud-materials.txt") >= 0;
    scene_dispatch.force_original_hud_list = scene_dispatch.validate_hud_materials
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-force-original-hud-list.txt") >= 0;
    if (scene_dispatch.validate_hud_materials) fputs("race_scene_hud_material_validation=enabled\n", log);
    if (race_tick_scene_parallel_requested()) {
        // Point 11 (09.61): CPU2 draws HUD and final lists of frame N while CPU1 already runs the input and tick of frame N+1.
        scene_dispatch.hud_requested = scene_dispatch.stock_prefix = true;
        scene_dispatch.native_hud_map = scene_dispatch.native_hud_text = true;
        scene_dispatch.validate_hud_materials = scene_dispatch.force_original_hud_list = false;
        scene_dispatch.drop_cold = true;
    }
    direct_host_off = sceIoRemove("ux0:/data/SW_RACER/race-host-emulated.txt") >= 0;
    menu_host_emulated = sceIoRemove("ux0:/data/SW_RACER/menu-host-emulated.txt") >= 0;
    if (scene_dispatch.image_requested) {
        scene_dispatch.image_disabled = !frame_image_open(log);
        image_check_requested = sceIoRemove("ux0:/data/SW_RACER/scene-parallel-check.txt") >= 0;
        worker_direct_off = sceIoRemove("ux0:/data/SW_RACER/scene-parallel-dispatch.txt") >= 0;  // scene tree through the dispatcher
        scene_walk_old = sceIoRemove("ux0:/data/SW_RACER/scene-walk-old.txt") >= 0;  // scene tree of CPU2 as translations, until 11.54
        scene_group_old = sceIoRemove("ux0:/data/SW_RACER/scene-group-old.txt") >= 0;  // its mesh groups as translations, until 11.60
        fprintf(report, "scene_walk=%s\nscene_groups=%s\n", scene_walk_old ? "translated" : "c",
            scene_walk_old || scene_group_old ? "translated" : "c");
        group_matrix_old = sceIoRemove("ux0:/data/SW_RACER/group-matrix-old.txt") >= 0;
        fprintf(report, "group_matrix=%s\n", group_matrix_old ? "image" : "both");
        worker_draw_off = sceIoRemove("ux0:/data/SW_RACER/worker-draw-dispatch.txt") >= 0;
        worker_colors_off = sceIoRemove("ux0:/data/SW_RACER/worker-colors-old.txt") >= 0;
        worker_light_off = sceIoRemove("ux0:/data/SW_RACER/worker-light-old.txt") >= 0;
        node_counters = sceIoRemove("ux0:/data/SW_RACER/scene-node-counters.txt") >= 0;
        image_pace.early = sceIoRemove("ux0:/data/SW_RACER/scene-parallel-early.txt") >= 0;  // comparison without the late start
        // The picture is either whole on CPU2 or whole on CPU1: no handoff at the HUD.
        scene_dispatch.hud_requested = scene_dispatch.native_hud_map = scene_dispatch.native_hud_text = false;
    }
    fprintf(log, "scene_parallel=%s\n", scene_dispatch.image_requested ? "picture" : scene_dispatch.drop_cold ? "hud_lists" : "off");
    scene_dispatch.long_hud = gog_isolated_saves && scene_dispatch.stock_prefix && scene_dispatch.hud_requested
        && !scene_dispatch.world_requested && sceIoRemove("ux0:/data/SW_RACER/race-scene-long-hud.txt") >= 0;
    if (scene_dispatch.long_hud) fputs("race_scene_long_hud=isolated\n", log);
    scene_dispatch.long_hud |= scene_dispatch.drop_cold && !scene_dispatch.world_requested;
    const bool tail_preset = scene_dispatch.tail_serial || tail_combined || scene_dispatch.hud_requested || scene_dispatch.stock_prefix;
    const bool shadow_prefix = tail_preset && !scene_dispatch.stock_prefix;
    scene_arena_enabled = (gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-scene-arena.txt") >= 0)
        || shadow_prefix;
    scene_arena_mode = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-scene-arena-view.txt") >= 0 ? 2 : 0;
    scene_arena_enabled |= scene_arena_mode == 2;
    scene_arena_capture = scene_arena_enabled || (gog_isolated_saves
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-arena-trace.txt") >= 0);
    if (!scene_arena_mode && scene_arena_enabled) scene_arena_mode = 1;
    scene_model_enabled = (scene_arena_enabled && sceIoRemove("ux0:/data/SW_RACER/race-scene-model.txt") >= 0) || shadow_prefix;
    scene_arena_faces = (scene_arena_enabled && sceIoRemove("ux0:/data/SW_RACER/race-scene-private-faces.txt") >= 0) || tail_preset;
    scene_arena_fast = (scene_arena_enabled && sceIoRemove("ux0:/data/SW_RACER/race-scene-direct-pages.txt") >= 0) || tail_preset;
    scene_arena_view_lists = scene_arena_faces && scene_arena_mode == 2
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-view-lists.txt") >= 0;
    if (scene_arena_capture)
        fprintf(log, "race_scene_arena_mode=%u model=%u faces=%u direct_pages=%u\n",
            scene_arena_mode, scene_model_enabled, scene_arena_faces, scene_arena_fast);
    if ((gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/race-scene-dispatch.txt") >= 0) || tail_preset) {
        scene_dispatch.enabled = start_scene_dispatch();
        scene_dispatch.private_stack = scene_dispatch.enabled
            && (sceIoRemove("ux0:/data/SW_RACER/race-scene-stack.txt") >= 0 || tail_preset);
        scene_dispatch.viewport_tail = scene_dispatch.enabled
            && (sceIoRemove("ux0:/data/SW_RACER/race-scene-viewport-tail.txt") >= 0 || tail_preset);
        scene_dispatch.capture_draws = scene_dispatch.enabled
            && (sceIoRemove("ux0:/data/SW_RACER/race-scene-draw-span.txt") >= 0 || tail_preset);
        scene_dispatch.reserve_draws = scene_dispatch.capture_draws
            && (sceIoRemove("ux0:/data/SW_RACER/race-scene-reserve-draws.txt") >= 0 || tail_preset);
        scene_dispatch.tail_requested = scene_dispatch.reserve_draws && scene_dispatch.viewport_tail && scene_arena_faces
            && (sceIoRemove("ux0:/data/SW_RACER/race-scene-parallel-tail.txt") >= 0 || tail_preset);
        fprintf(log, "race_scene_dispatch=%s draw_span=%u reserve=%u viewport_tail=%u owner=%s\n",
            scene_dispatch.enabled ? "cpu2" : "original", scene_dispatch.capture_draws,
            scene_dispatch.reserve_draws, scene_dispatch.viewport_tail,
            scene_dispatch.fast_owner ? "arm_thread_pointer" : "vita_thread_id");
    }
    scene_arena_compare = scene_arena_enabled && scene_dispatch.enabled
        && sceIoRemove("ux0:/data/SW_RACER/race-scene-compare.txt") >= 0;
    scene_branch_trace = gog_isolated_saves && sceIoRemove("ux0:/data/SW_RACER/scene-branch-trace.txt") >= 0;
#endif
    menu_update_explicit = sceIoRemove("ux0:/data/SW_RACER/menu-update-path.txt") >= 0;
    // 10.12: translated prelude and widgets on every menu page, not only main and racer (5 to 6 ms per picture). Marker menu-paths-main.
    menu_paths_all = sceIoRemove("ux0:/data/SW_RACER/menu-paths-main.txt") < 0;
    // 11.02 (Punkte 27 und 43, user's choice of 18. Dezember): the scenes 16 and 17 take the fast menu path by default
    // (10.93: 17 from 1.9 to 18.6 pictures per second, 16 from 3.6 to 23.0). Marker menu-all-screens-off for the old way.
    sceIoRemove("ux0:/data/SW_RACER/menu-all-screens.txt");
    menu_screens_all = sceIoRemove("ux0:/data/SW_RACER/menu-all-screens-off.txt") < 0;
    menu_text_original = sceIoRemove("ux0:/data/SW_RACER/menu-page-texts-original.txt") >= 0;
    button_text_original = sceIoRemove("ux0:/data/SW_RACER/menu-button-text-original.txt") >= 0;
    fprintf(log, "menu_button_text=%s\n", button_text_original ? "original" : "centred");
    fprintf(log, "menu_screens_all=%u\n", menu_screens_all);
    menu_direct_off = sceIoRemove("ux0:/data/SW_RACER/menu-direct-off.txt") >= 0;
    menu_direct_check = sceIoRemove("ux0:/data/SW_RACER/menu-direct-check.txt") >= 0;
    fprintf(log, "menu_direct=%s\n", menu_direct_off ? "off" : menu_direct_check ? "check" : "on");
    // 10.35: stage B in the menus (menu_image_switch). 10.60: only with marker menu-image; 10.58 lost menu inputs after a race
    // (planet choice: eight presses of RIGHT without effect; shop sequence 7, 8, 7 instead of 7, 8, 4). Without it the menus run
    // as until 10.34; the old marker menu-image-off is removed so that a leftover file changes nothing.
    sceIoRemove("ux0:/data/SW_RACER/menu-image-off.txt");
    menu_image_off = sceIoRemove("ux0:/data/SW_RACER/menu-image.txt") < 0;
    const bool original_callbacks = sceIoRemove("ux0:/data/SW_RACER/menu-callback-reference.txt") >= 0;
    const bool timer_requested = sceIoRemove("ux0:/data/SW_RACER/menu-direct-timer.txt") >= 0;
    bool default_menu = false;
#if VITA_GOG_MENU_WIDGETS
    default_menu = !menu_update_explicit;
    const bool widget_render_requested = sceIoRemove("ux0:/data/SW_RACER/menu-render-widgets.txt") >= 0;
    menu_render_widgets = widget_render_requested || default_menu;
#endif
    menu_fast_path = race_drive_menu_renderer() && !original_callbacks && (default_menu || menu_update_explicit);
    menu_direct_timer = timer_requested || default_menu;
    if (menu_fast_path) {
        if (!menu_update_explicit) fprintf(log, "menu_callback_scope=%s\n", menu_paths_all ? "all" : "main_and_racer");
        if (menu_direct_timer) fputs("menu_direct_timer=arm\n", log);
        const uint8_t prelude[] = {0xe8, 0x39, 0x18, 0xfe, 0xff};
        const uint8_t tree[] = {0xa1, 0xa0, 0x87, 0x4d, 0x00};
        ready = ready && uc_mem_read(uc, MENU_PRELUDE, actual, sizeof(prelude)) == UC_ERR_OK
            && !memcmp(actual, prelude, sizeof(prelude))
            && uc_mem_read(uc, MENU_TREE, actual, sizeof(tree)) == UC_ERR_OK
            && !memcmp(actual, tree, sizeof(tree))
            && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_tick, NULL, MENU_PRELUDE, MENU_PRELUDE) == UC_ERR_OK
            && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_tick, NULL, MENU_TREE, MENU_TREE) == UC_ERR_OK;
        fputs("menu_update_path=arm\n", log);
    }
#if VITA_GOG_MENU_WIDGETS
    if (menu_fast_path && menu_render_widgets) fputs("menu_widget_path=render_only\n", log);
#endif
    const uint8_t occlusion_entry[] = {0x83, 0xec, 0x30, 0x53, 0x55, 0x56};
    uint8_t occlusion_code[sizeof(occlusion_entry)];
    ready = ready && uc_mem_read(uc, HUD_OCCLUSION, occlusion_code, sizeof(occlusion_code)) == UC_ERR_OK
        && !memcmp(occlusion_code, occlusion_entry, sizeof(occlusion_entry))
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_tick, NULL, HUD_OCCLUSION, HUD_OCCLUSION) == UC_ERR_OK;
    const uint8_t lod_compare[] = {0x83, 0xbe, 0x98, 0x19, 0x00, 0x00, 0x64, 0x7e, 0x10};
    uint8_t lod_code[sizeof(lod_compare)];
    ready = ready && uc_mem_read(uc, POD_LOD_COMPARE, lod_code, sizeof(lod_code)) == UC_ERR_OK
        && !memcmp(lod_code, lod_compare, sizeof(lod_code));
#endif
#if VITA_GOG_RACE_HUD
    const uint8_t hud_entry[] = {0x51, 0xa1, 0, 0xc6, 0x50};
    ready = ready && uc_mem_read(uc, HUD_START, actual, sizeof(hud_entry)) == UC_ERR_OK
        && !memcmp(actual, hud_entry, sizeof(hud_entry))
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_tick, NULL, HUD_START, HUD_START) == UC_ERR_OK;
#endif
#if VITA_GOG_RACE_LIST
#if VITA_GOG_RACE_PLAY
    if (scene_arena_view_lists || scene_dispatch.tail_requested)
        ready = ready && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_scene_outer_list, NULL,
            0x0048dce0, 0x0048dce0) == UC_ERR_OK
            && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_scene_outer_list, NULL,
                0x0048dd80, 0x0048dd80) == UC_ERR_OK;
#endif
    const uint8_t list_entry[] = {0x55, 0x8b, 0xec}, list_submit[] = {0x8b, 0x45, 0x0c};
    ready = ready && uc_mem_read(uc, LIST_START, actual, sizeof(list_entry)) == UC_ERR_OK
        && !memcmp(actual, list_entry, sizeof(list_entry))
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_for_tick, NULL, LIST_START, LIST_START) == UC_ERR_OK
        && uc_mem_read(uc, LIST_SUBMIT, actual, sizeof(list_submit)) == UC_ERR_OK
        && !memcmp(actual, list_submit, sizeof(list_submit))
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, stop_after_list_pack, NULL, LIST_SUBMIT, LIST_SUBMIT) == UC_ERR_OK;
#endif
    x87_native_exceptions = (cr0 & CR0_NATIVE_EXCEPTIONS) != 0;
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
    if (ready && race_drive_load_islands()) ready = install_load_islands(uc);
#endif
#if VITA_GOG_RACE_PLAY
    // Without its hooks stage B stays out of the menus; the rest of the port does not depend on them.
    menu_image_hooked = ready && !menu_image_off && scene_dispatch.image_requested && !scene_dispatch.image_disabled
        && install_menu_memory_hooks(uc);
    // Without the hook CPU2 keeps the pointers of the groups to its image, as until 11.85.
    if (ready && scene_dispatch.image_requested && !scene_dispatch.image_disabled && !group_matrix_old && !install_teardown_hook(uc)) {
        group_matrix_old = true;
        fputs("group_matrix=image reason=hook\n", report);
    }
    fprintf(log, "menu_image=%s hold=%u\n", menu_image_off ? "off" : menu_image_hooked ? "on" : "unavailable", MENU_IMAGE_HOLD);
#endif
#if VITA_GOG_RACE_PLAY
    if (ready) start_tick_sampler(log);
#endif
    fprintf(log, "race_tick_setup=%s\n", ready ? "ready" : "invalid");
    return ready;
}

#if VITA_GOG_RACE_SCENE
#if VITA_GOG_RACE_PLAY
enum { GROUP_RECORD_BYTES = 0x124, GROUP_RECORD_MAX = 256, VERIFY_GROUP_RECORDS = 8 };
typedef uint32_t MeshGroupRecord[GROUP_RECORD_BYTES / sizeof(uint32_t)];

static bool ranges_overlap(uint32_t a, size_t a_size, uint32_t b, size_t b_size)
{
    return (uint64_t)a < (uint64_t)b + b_size && (uint64_t)b < (uint64_t)a + a_size;
}

enum { POD_CONNECTION_VISUAL = 0x00481c30, POD_CONNECTION_TWIST_TABLE_READY = 0x0050ccc8,
    POD_NORMAL = 0x0048eb60, POD_NORMAL_RESUME = 0x00481c17, POD_NORMAL_CHECKS = 256 };

typedef struct {
    CPU expected;
    float value[3];
    uint32_t output;
    bool pending;
} PodNormalCheck;

static bool normalize_pod_normal(float vector[3])
{
    const double x = vector[0], y = vector[1], z = vector[2];
    const double sum = x*x + (y*y + z*z);
    if (sum == 0) return true;
    if (sum < 0x1p-126 || sum > FLT_MAX) return false;
    const float squared = sum;
    const float magnitude = sqrt((double)squared);
    const double reciprocal = 1.0 / magnitude;
    for (unsigned component = 0; component < 3; ++component) {
        vector[component] = (double)vector[component] * reciprocal;
    }
    return true;
}

static bool calculate_pod_normal(const float points[3][3], float normal[3], uint16_t *status)
{
    float u[3], v[3];
    for (unsigned axis = 0; axis < 3; ++axis) {
        for (unsigned point = 0; point < 3; ++point) {
            const float value = fabsf(points[point][axis]);
            if (!(value <= 0x1p20f && (value == 0 || value >= 0x1p-28f))) return false;
        }
        u[axis] = (double)points[1][axis] - points[0][axis];
        v[axis] = (double)points[2][axis] - points[0][axis];
    }
    if (!normalize_pod_normal(u) || !normalize_pod_normal(v)) return false;
    normal[0] = (double)u[1]*v[2] - (double)u[2]*v[1];
    normal[1] = (double)u[2]*v[0] - (double)u[0]*v[2];
    normal[2] = (double)u[0]*v[1] - (double)u[1]*v[0];
    if (!normalize_pod_normal(normal)) return false;
    const float epsilon = 1e-6f;
    const float az = fabsf(normal[2]);
    *status = az < epsilon ? 0x0100 : az == epsilon ? 0x4000 : 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (fabsf(normal[axis]) < epsilon) normal[axis] = 0.0f;
    }
    return true;
}

static void write_pod_normal_registers(CPU *cpu, uint32_t output, uint16_t status)
{
    cpu->fpu_sw = status;
    cpu->eax = ((cpu->esp - 12) & UINT32_C(0xffff0000)) | race_tick_status(cpu);
    cpu->ecx = output;
    flags_add(cpu, cpu->esp - 24, 24, 4);
    race_tick_ret(cpu, 0);
}

static bool run_pod_normal(CPU *cpu, PodNormalCheck *check)
{
    if (check->pending || cpu->fpu_valid || cpu->fpu_top || pod_normal_failed || cpu->esp < 64
        || (arm_execution()->x87_control & 0x0f00) != 0x0200 || (x87_native_exceptions && (arm_execution()->x87_sticky & FP_EXCEPTION_PENDING))) return false;
    uint32_t args[5];
    const void *stack = race_tick_mapped_read(cpu->esp, sizeof(args));
    if (!stack) return false;
    memcpy(args, stack, sizeof(args));
    if (args[0] != POD_NORMAL_RESUME || !args[1]
        || ranges_overlap(args[1], sizeof(check->value), cpu->esp - 64, 64 + sizeof(args))) return false;
    float points[3][3];
    for (unsigned point = 0; point < 3; ++point) {
        const void *source = race_tick_mapped_read(args[2 + point], sizeof(points[point]));
        if (!source || !args[2 + point]) return false;
        memcpy(points[point], source, sizeof(points[point]));
    }
    void *output = race_tick_mapped_write(args[1], sizeof(check->value));
    if (!output) return false;
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if ((fpscr & 0x00c00000) || rd32(0x004af784) || rd32(0x004af92c)
        || rd32(0x004af938) != UINT32_C(0x3f800000)) return false;
    uint16_t status;
    if (!calculate_pod_normal(points, check->value, &status)) return false;

    if (pod_normal_verified < POD_NORMAL_CHECKS) {
        check->expected = *cpu;
        check->output = args[1];
        write_pod_normal_registers(&check->expected, args[1], status);
        check->pending = true;
        return false;
    }
    memcpy(output, check->value, sizeof(check->value));
    write_pod_normal_registers(cpu, args[1], status);
    ++pod_normal_calls;
    return true;
}

static void verify_pod_normal(CPU *cpu, PodNormalCheck *check)
{
    CPU *expected = &check->expected;
    if (cpu->eip != expected->eip || cpu->esp != expected->esp) return;
    check->pending = false;
    const void *output = race_tick_mapped_read(check->output, sizeof(check->value));
    const bool matching_output = output && !memcmp(output, check->value, sizeof(check->value));
    const bool matching_cpu = cpu->eax == expected->eax && cpu->ebx == expected->ebx
        && cpu->ecx == expected->ecx && cpu->edx == expected->edx && cpu->esi == expected->esi
        && cpu->edi == expected->edi && cpu->ebp == expected->ebp && cpu->fpu_sw == expected->fpu_sw
        && cpu->fpu_valid == expected->fpu_valid && cpu->fpu_top == expected->fpu_top
        && !((eflags_pack(cpu) ^ eflags_pack(expected)) & FLAGS);
    pod_normal_failed = !matching_output || !matching_cpu;
    if (pod_normal_failed || ++pod_normal_verified == POD_NORMAL_CHECKS) {
        fprintf(report, "pod_normal_verify=%s checks=%u values=%u cpu=%u status=%04x/%04x eax=%08" PRIx32 "/%08" PRIx32 "\n",
            pod_normal_failed ? "FAIL" : "PASS", pod_normal_verified, matching_output, matching_cpu,
            cpu->fpu_sw, expected->fpu_sw, cpu->eax, expected->eax);
    }
}

enum {
    POD_DEFORM_COPY = 0x00481dc0, POD_DEFORM_COPY_END = 0x00481e42,
    POD_DEFORM_VERTICES = 0x004c7c30, POD_DEFORM_COLORS = 0x004c7c78,
    POD_DEFORM_COUNTER = 0x30, POD_DEFORM_BLOCKS = 8, POD_DEFORM_CHECKS = 128,
};

typedef struct {
    uint8_t vertices[2][36], colors[2][48];
} PodDeformTemplate;

typedef struct {
    CPU expected;
    PodDeformTemplate data;
    uint32_t vertices, colors, counter;
    bool pending;
} PodDeformCheck;



static void pod_deform_copy_regs(CPU *cpu, const PodDeformCheck *check)
{
    cpu->ebx = check->colors + POD_DEFORM_BLOCKS * sizeof(check->data.colors[0]);
    cpu->ecx = check->vertices + POD_DEFORM_BLOCKS * sizeof(check->data.vertices[0]);
    cpu->eax = cpu->ebx + sizeof(check->data.colors[1]);
    cpu->edx = cpu->ecx + sizeof(check->data.vertices[1]);
    cpu->esi = cpu->edi = 0;
    memcpy(&cpu->ebp, check->data.colors[1] + sizeof(check->data.colors[1]) - sizeof(cpu->ebp),
        sizeof(cpu->ebp));
    flags_add(cpu, cpu->eax - 4, 4, 4);
    flags_decs(cpu, 1, 4);
    cpu->eip = POD_DEFORM_COPY_END;
}

static bool run_pod_deform_copy(CPU *cpu, PodDeformCheck *check)
{
    const size_t color_bytes = (POD_DEFORM_BLOCKS + 1) * sizeof(check->data.colors[0]);
    const size_t vertex_bytes = (POD_DEFORM_BLOCKS + 1) * sizeof(check->data.vertices[0]);
    if (check->pending || pod_deform_failed
        || cpu->esp > UINT32_MAX - POD_DEFORM_COUNTER - 4 || cpu->ebx > UINT32_MAX - color_bytes
        || cpu->ecx > UINT32_MAX - vertex_bytes || cpu->esi + cpu->ecx != POD_DEFORM_VERTICES
        || cpu->edi + cpu->ebx != POD_DEFORM_COLORS) return false;

    const uint32_t counter = cpu->esp + POD_DEFORM_COUNTER;
    if (rd32(counter) != POD_DEFORM_BLOCKS || ranges_overlap(cpu->ecx, vertex_bytes, cpu->ebx, color_bytes)
        || ranges_overlap(cpu->ecx, vertex_bytes, POD_DEFORM_VERTICES, sizeof(check->data))
        || ranges_overlap(cpu->ebx, color_bytes, POD_DEFORM_VERTICES, sizeof(check->data))
        || ranges_overlap(cpu->ecx, vertex_bytes, counter, 4) || ranges_overlap(cpu->ebx, color_bytes, counter, 4)) {
        return false;
    }

    uint8_t *vertices = race_tick_mapped_write(cpu->ecx, vertex_bytes);
    uint8_t *colors = race_tick_mapped_write(cpu->ebx, color_bytes);
    const void *data = race_tick_mapped_read(POD_DEFORM_VERTICES, sizeof(check->data));
    if (!vertices || !colors || !data) return false;
    memcpy(&check->data, data, sizeof(check->data));
    check->colors = cpu->ebx;
    check->vertices = cpu->ecx;
    check->counter = counter;
    if (pod_deform_verified < POD_DEFORM_CHECKS) {
        check->expected = *cpu;
        pod_deform_copy_regs(&check->expected, check);
        check->pending = true;
        return false;
    }
    for (unsigned i = 0; i <= POD_DEFORM_BLOCKS; ++i) {
        const unsigned tail = i == POD_DEFORM_BLOCKS;
        memcpy(vertices + i * sizeof(check->data.vertices[0]), check->data.vertices[tail],
            sizeof(check->data.vertices[0]));
        memcpy(colors + i * sizeof(check->data.colors[0]), check->data.colors[tail],
            sizeof(check->data.colors[0]));
    }
    wr32(counter, 0);
    pod_deform_copy_regs(cpu, check);
    ++pod_deform_calls;
    return true;
}

static void note_scene_deformation(uint32_t address, unsigned bytes)
{
    const unsigned load = race_drive_load_count();
    if (scene_dispatch.deform_load != load) {
        scene_dispatch.deform_load = load;
        scene_dispatch.deform_count = 0;
        scene_dispatch.deform_overflow = false;
    }
    if (!address || address > UINT32_MAX - bytes) {
        scene_dispatch.deform_overflow = true;
        return;
    }
    for (unsigned i = 0; i < scene_dispatch.deform_count; ++i)
        if (scene_dispatch.deform[i].guest == address && scene_dispatch.deform[i].bytes == bytes) return;
    if (scene_dispatch.deform_count == VIEW_DEFORM_SPANS) {
        scene_dispatch.deform_overflow = true;
        return;
    }
    const unsigned next = scene_dispatch.deform_count++;
    scene_dispatch.deform[next].guest = address;
    scene_dispatch.deform[next].bytes = bytes;
}

static void verify_pod_deform_copy(CPU *cpu, PodDeformCheck *check)
{
    CPU *expected = &check->expected;
    if (cpu->eip != POD_DEFORM_COPY_END || cpu->esp != expected->esp) return;
    check->pending = false;
    const size_t vertex_step = sizeof(check->data.vertices[0]);
    const size_t color_step = sizeof(check->data.colors[0]);
    const uint8_t *vertices = race_tick_mapped_read(check->vertices, (POD_DEFORM_BLOCKS + 1) * vertex_step);
    const uint8_t *colors = race_tick_mapped_read(check->colors, (POD_DEFORM_BLOCKS + 1) * color_step);
    bool same_memory = vertices && colors && rd32(check->counter) == 0;
    for (unsigned i = 0; same_memory && i <= POD_DEFORM_BLOCKS; ++i) {
        const unsigned tail = i == POD_DEFORM_BLOCKS;
        same_memory = !memcmp(vertices + i * vertex_step, check->data.vertices[tail], vertex_step)
            && !memcmp(colors + i * color_step, check->data.colors[tail], color_step);
    }
    const bool same_regs = cpu->eax == expected->eax && cpu->ebx == expected->ebx && cpu->ecx == expected->ecx
        && cpu->edx == expected->edx && cpu->esi == expected->esi && cpu->edi == expected->edi && cpu->ebp == expected->ebp
        && cpu->fpu_top == expected->fpu_top && cpu->fpu_valid == expected->fpu_valid && cpu->fpu_sw == expected->fpu_sw
        && !memcmp(cpu->st, expected->st, sizeof(cpu->st))
        && !((eflags_pack(cpu) ^ eflags_pack(expected)) & FLAGS);
    pod_deform_failed = !same_memory || !same_regs;
    if (pod_deform_failed || ++pod_deform_verified == POD_DEFORM_CHECKS) {
        fprintf(report, "pod_deform_copy_verify=%s calls=%u memory=%u registers=%u\n",
            pod_deform_failed ? "FAIL" : "PASS", pod_deform_verified, same_memory, same_regs);
    }
}

static void fill_group_records(CPU *cpu, MeshGroupRecord *records, unsigned count,
    const uint32_t matrix[12], const uint32_t attributes[2], uint32_t root_records)
{
    for (unsigned i = 0; i < count; ++i) {
        uint32_t *record = records[i];
        record[0x00 / 4] = attributes[0];
        record[0x04 / 4] = attributes[1];
        record[0x80 / 4] = cpu->edx + i;
        record[0x84 / 4] = 1;
        record[0x88 / 4] = UINT32_MAX;
        record[0x8c / 4] = root_records;
        record[0x90 / 4] = 0;
        record[0x94 / 4] = 0;
        record[0x98 / 4] = i + 1 < count ? cpu->eax + (i + 1) * GROUP_RECORD_BYTES : 0;
        memcpy(record + 0xc0 / 4, matrix, 12 * sizeof(*matrix));
        record[0xf0 / 4] = 0;
    }
    cpu->eax += count * GROUP_RECORD_BYTES;
    cpu->edx = cpu->esi;
    cpu->ebx = matrix[11];
    flags_sub(cpu, cpu->edx, cpu->esi, 4);
    cpu->eip = GROUP_RECORDS_END;
}

static bool run_group_records(CPU *cpu, bool *error)
{
    if (cpu->eip != GROUP_RECORDS || !native_group_records || group_records_failed
        || !cpu->eax || !cpu->ecx || ((cpu->eax | cpu->ecx) & 3)
        || cpu->ebp || cpu->edx >= cpu->esi || cpu->esi > INT32_MAX || cpu->edi != cpu->esi - 1) {
        return false;
    }
    const unsigned count = cpu->esi - cpu->edx;
    const size_t bytes = count * sizeof(MeshGroupRecord);
    const uint32_t attributes_addr = 0x004c3c18, model_addr = 0x0050c6b0;
    const uint32_t root = rd32(model_addr);
    if (count > GROUP_RECORD_MAX || root > UINT32_MAX - 0x78 || cpu->eax > UINT32_MAX - bytes
        || ranges_overlap(cpu->eax, bytes, cpu->ecx, 48) || ranges_overlap(cpu->eax, bytes, attributes_addr, 8)
        || ranges_overlap(cpu->eax, bytes, model_addr, 4) || ranges_overlap(cpu->eax, bytes, root + 0x78, 4)) {
        return false;
    }
    MeshGroupRecord *records = at(cpu->eax, bytes);
    const uint32_t *matrix = look(cpu->ecx, 48);
    const uint32_t *attributes = look(attributes_addr, 8);
    const uint32_t *root_records = look(root + 0x78, 4);
    if (!records || !matrix || !attributes || !root_records || !root || (root & 3)) {
        return false;
    }
    if (group_checks < VERIFY_GROUP_RECORDS) {
        static MeshGroupRecord before[GROUP_RECORD_MAX], expected[GROUP_RECORD_MAX];
        CPU arm = *cpu;
        memcpy(before, records, bytes);
        fill_group_records(&arm, records, count, matrix, attributes, *root_records);
        memcpy(expected, records, bytes);
        memcpy(records, before, bytes);
        unsigned blocks = 0;
        while (cpu->eip >= GROUP_RECORDS && cpu->eip < GROUP_RECORDS_END && blocks++ < 8192
            && step_block(cpu)) {
        }
        if (cpu->eip != GROUP_RECORDS_END) {
            fprintf(report, "mesh_group_records_error pc=%08" PRIx32 "\n", cpu->eip);
            *error = true;
            return true;
        }
        const bool same = cpu->eax == arm.eax && cpu->edx == arm.edx && cpu->ebx == arm.ebx
            && !((eflags_pack(cpu) ^ eflags_pack(&arm)) & FLAGS) && !memcmp(records, expected, bytes);
        group_records_failed = !same;
        if (!same || ++group_checks == VERIFY_GROUP_RECORDS) {
            fprintf(report, "mesh_group_records_verify=%s checks=%u records=%u\n",
                same ? "PASS" : "FAIL", group_checks, count);
        }
        return true;
    }
    fill_group_records(cpu, records, count, matrix, attributes, *root_records);
    group_records_count += count;
    return true;
}

static bool run_pod_lod(CPU *cpu)
{
    enum { POD_FLAGS = 0x60, POD_LOD_DISTANCE = 0x1998, AI_RACING = 0x82,
        POD_FLAGS_MASK = 0xef, SELECTOR = 0x5065, SELECTOR_COUNT = 0x14, SELECTOR_CHILDREN = 0x18 };
    if (!earlier_pod_lod || cpu->eip != POD_LOD_COMPARE) {
        return false;
    }
    const uint32_t flags = rd32(cpu->esi + POD_FLAGS);
    const int32_t distance = rd32(cpu->esi + POD_LOD_DISTANCE);
    if ((flags & POD_FLAGS_MASK) != AI_RACING || distance <= pod_lod_distance || distance > POD_LOD_ORIGINAL_DISTANCE
        || rd32(cpu->eax) != SELECTOR || rd32(cpu->eax + SELECTOR_COUNT) < 2) {
        return false;
    }
    const uint32_t children = rd32(cpu->eax + SELECTOR_CHILDREN);
    if (!children || !rd32(children + 4)) {
        return false;
    }
    // Use the original render selector. The distance shared by physics and AI stays intact.
    flags_sub(cpu, distance, POD_LOD_ORIGINAL_DISTANCE, 4);
    cpu->eip = POD_LOD_FAR;
    ++lod_switches;
    return true;
}
#endif

static bool run_mesh_transform(CPU *cpu, uint16_t status, MeshTransformView *view)
{
    WORKER_SCOPE(WORKER_IN_TRANSFORM);
#if VITA_GOG_RACE_PLAY
    const uint64_t started = (mesh_pipeline_benchmark || native_mesh_benchmark || wide_mesh_benchmark) ? sceKernelGetSystemTimeWide() : 0;
#endif
    MeshTransformCall call = {.call = cpu->eip, .stack = cpu->esp, .frame = cpu->ebp,
        .source = cpu->edi, .points = cpu->ebx, .status = status};
#if VITA_GOG_RACE_PLAY
    call.native_affine = native_mesh_transform;
    call.native_wide_affine = wide_mesh_transform;
#endif
    const bool ready = mesh_transform_recompiled(guest, &call, view);
#if VITA_GOG_RACE_PLAY
    if (started) mesh_transform_us += sceKernelGetSystemTimeWide() - started;
#endif
    if (!ready) return false;
    push32(cpu, call.call + 5);
    cpu->eax = call.result;
    cpu->ecx = call.source_end;
    cpu->edx = call.output_end;
    cpu->eip = call.resume;
    cpu->fpu_sw = status & FP_COMPARE;
    ++scene_transforms;
    return true;
}

static bool run_mesh_faces(CPU *cpu, uint16_t status, const MeshTransformView *view)
{
    WORKER_SCOPE(WORKER_IN_FACES);
#if VITA_GOG_RACE_PLAY
    const bool view_inputs = direct_mesh_inputs;
    const bool measure_mesh = mesh_benchmark || mesh_reads_benchmark || projection_benchmark || mesh_pipeline_benchmark;
    const bool projection = mesh_projection;
    const bool map_reads = mapped_mesh_reads;
#else
    const bool view_inputs = false;
    const bool measure_mesh = false, map_reads = false, projection = false;
#endif
    if (!mesh_face_batch_recompiled(guest, cpu->edi, cpu->edx, cpu->ebp, &status, view_inputs, map_reads,
            projection, measure_mesh, view)) {
        return false;
    }
    cpu->eip = MESH_FACE_DONE;
    cpu->fpu_sw = status & FP_COMPARE;
    ++scene_meshes;
    return true;
}

#if VITA_GOG_RACE_PLAY
void race_tick_track_generation(void)
{
#if VITA_GOG_MESH_GROUP_WORKER
    mesh_group_reset_topology();
#endif
    retained_track_leaf = 0;
    scene_dispatch.original_outer_pending = scene_dispatch.original_alpha_pending = false;
}

static uint32_t preview_pod_root, preview_pod_stack;

static void mesh_profile_scene_begin(bool preview)
{
    track_leaf = track_leaf_stack = current_mesh_leaf = 0;
    // Scene slot 15 holds the header table. Its first entry is the displayed Pod's root node.
    const uint32_t header = preview && native_pod_model_frame ? rd32(HANGAR_POD_HEADER) : 0;
    const uint32_t *root = header ? race_tick_mapped_read(header, sizeof(*root)) : NULL;
    const uint32_t preview_root = root ? *root : 0;
    if (preview && race_drive_mesh_diagnostics() && preview_pod_root != preview_root) {
        fprintf(report, "retained_preview_source header=%08" PRIx32 " root=%08" PRIx32 "\n",
            header, preview_root);
    }
    preview_pod_root = preview_root;
    preview_pod_stack = 0;
    memset(&mesh_sample, 0, sizeof(mesh_sample));
    memset(mesh_placements, 0, sizeof(mesh_placements));
    mesh_sample.track = rd32(TRACK_ROOT_REF);
    const uint32_t score = rd32(LOCAL_SCORE_REF);
    const uint32_t pod = score ? rd32(score + SCORE_POD) : 0;
    if (pod) {
        const uint32_t parts = rd32(pod + POD_PARTS);
        mesh_sample.player = parts ? rd32(parts) : 0;
        mesh_sample.lod_body = rd32(pod + POD_LOD_BODY);
        mesh_sample.lod_selector = rd32(pod + POD_LOD_SELECTOR);
    }
}

static void mesh_profile_cache(unsigned cache, bool flushing)
{
    static const uint32_t counts[] = {0x006930c8, 0x00af30d8};
    static const uint32_t entries[] = {0x005330c0, 0x006830c8};
    const unsigned first = mesh_sample.cache_begin[cache], count = rd32(counts[cache]);
    if (count < first || count > 1024) {
        ++mesh_profile->invalid_cache;
        return;
    }
    // Each committed proc-face stores the clipped vertex count at offset 8.
    for (unsigned i = first; i < count; ++i) {
        const unsigned vertices = rd32(entries[cache] + i * 0x40 + 8);
        if (vertices >= 3) mesh_sample.triangles += vertices - 2;
    }
    if (flushing) mesh_sample.cache_begin[cache] = 0;
}

static void mesh_profile_add(MeshProfileCount *count, uint64_t us)
{
    count->us += us;
    count->triangles += mesh_sample.triangles;
    ++count->calls;
}

// The traversal builds hierarchy records first. DrawMesh later receives the
// matrix at record + 0xc0, which identifies this placement even for shared meshes.
static unsigned mesh_profile_placement(uint32_t model)
{
    unsigned slot = ((model >> 2) * UINT32_C(2654435761)) >> 21;
    for (unsigned i = 0; i < MESH_PLACEMENTS; ++i) {
        if (!mesh_placements[slot].model || mesh_placements[slot].model == model) return slot;
        slot = (slot + 1) % MESH_PLACEMENTS;
    }
    if (mesh_profile) ++mesh_profile->attribution_errors;
    return MESH_PLACEMENTS;
}

static void mesh_profile_queue(uint32_t model)
{
    const unsigned slot = mesh_profile_placement(model);
    if (slot == MESH_PLACEMENTS) return;
    const MeshGroup group = mesh_sample.player_stack || preview_pod_stack ? MESH_PLAYER
        : mesh_sample.pod_stack ? MESH_OPPONENT
        : mesh_sample.track_stack ? MESH_TRACK : MESH_OTHER;
    const uint32_t leaf = group == MESH_TRACK ? track_leaf : 0;
    if (mesh_placements[slot].model && (mesh_placements[slot].group != group || mesh_placements[slot].leaf != leaf)) {
        mesh_placements[slot].group = MESH_OTHER;
        mesh_placements[slot].leaf = 0;
        if (mesh_profile) ++mesh_profile->attribution_errors;
        return;
    }
    mesh_placements[slot].model = model;
    mesh_placements[slot].group = group;
    mesh_placements[slot].leaf = leaf;
}

static MeshGroup mesh_profile_group(uint32_t model)
{
    const unsigned slot = mesh_profile_placement(model);
    current_mesh_leaf = 0;
    if (slot < MESH_PLACEMENTS && model && mesh_placements[slot].model == model) {
        current_mesh_leaf = mesh_placements[slot].leaf;
        return mesh_placements[slot].group;
    }
    if (mesh_profile) ++mesh_profile->unattributed;
    return MESH_OTHER;
}

static void decode_model_node(uint32_t node)
{
    const unsigned count = rd32(node + 0x14);
    if (!count || count > 32) return;
    const uint32_t *children = race_tick_mapped_read(rd32(node + 0x18), count * sizeof(*children));
    if (!children) return;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t child = children[i];
        if (child && race_tick_mapped_read(child, 0x40) && !(rd32(child + 0x3c) >> 16))
            static_track_decode_model(guest, rd32(child + 0x30), true);
    }
}

static void mesh_profile_dispatch(const CPU *cpu)
{
    const uint32_t sp = cpu->esp;
    // Generated blocks can return and enter another mesh without exposing
    // the caller's restored stack to this dispatcher. Stop at the guest epilogue.
    if (mesh_sample.active && (cpu->eip == MESH_FACE_DONE || cpu->eip == MESH_EMPTY_END)) {
        if (mesh_profile) {
            const uint64_t elapsed = sceKernelGetProcessTimeWide() - mesh_sample.began;
            const uint64_t us = elapsed > mesh_eligibility_us ? elapsed - mesh_eligibility_us : 0;
            mesh_profile_cache(0, false);
            mesh_profile_cache(1, false);
            mesh_profile_add(&mesh_profile->group[mesh_sample.group], us);
            if (mesh_sample.group == MESH_TRACK) mesh_profile_add(&mesh_profile->decision[mesh_sample.decision], us);
        }
        mesh_sample.active = false;
    }
    switch (cpu->eip) {
        case DRAW_NODE: {
            const uint32_t node = rd32(sp + 4);
            if ((node == mesh_sample.track || mesh_sample.track_stack) && node && rd32(node) == 0x3064) {
                const uint32_t children = rd32(node + 0x14);
                if (children >= 2 && children <= 16 && !(rd32(node + 0x10) & 5)) {
                    track_leaf = node;
                    track_leaf_stack = sp;
                }
            }
            if (node == mesh_sample.track) {
                mesh_sample.track_stack = sp;
                if (mesh_profile) ++mesh_profile->track_roots;
            } else if (node == POD_ROOT) {
                mesh_sample.pod_stack = sp;
                if (mesh_profile) ++mesh_profile->pod_roots;
            } else if (mesh_sample.pod_stack && !mesh_sample.player_stack && (node == mesh_sample.player
                    || node == mesh_sample.lod_body || node == mesh_sample.lod_selector)) {
                mesh_sample.player_stack = sp;
                if (mesh_profile) ++mesh_profile->player_roots;
            }
            if (node && node == preview_pod_root) preview_pod_stack = sp;
            if (native_pod_model_frame && (mesh_sample.player_stack || preview_pod_stack)
                && node && race_tick_mapped_read(node, 0x1c) && rd32(node) == 0x3064) decode_model_node(node);
            break;
        }
        case DRAW_NODE_RETURN:
            if (sp == preview_pod_stack) preview_pod_stack = 0;
            if (sp == track_leaf_stack) track_leaf = track_leaf_stack = 0;
            if (sp == mesh_sample.track_stack) {
                mesh_sample.track_stack = 0;
                if (mesh_profile) ++mesh_profile->track_returns;
            }
            if (sp == mesh_sample.pod_stack) {
                mesh_sample.pod_stack = 0;
                if (mesh_profile) ++mesh_profile->pod_returns;
            }
            if (sp == mesh_sample.player_stack) {
                mesh_sample.player_stack = 0;
                if (mesh_profile) ++mesh_profile->player_returns;
            }
            break;
        case QUEUE_MESH:
            if (mesh_attribution || scene_counters) mesh_profile_queue(cpu->ebx + 0x38);
#if VITA_GOG_MESH_GROUP_WORKER
            if ((mesh_sample.pod_stack || mesh_group_whole_scene()) && mesh_group_race_requested())
                mesh_group_race_queue(guest, cpu->esi, cpu->ebx + 0x38, mesh_sample.player_stack != 0);
#endif
            if (native_pod_model_frame && (mesh_sample.player_stack || preview_pod_stack))
                static_track_decode_model(guest, cpu->esi, true);
            break;
        case DRAW_MESH:
            mesh_sample.placement = rd32(sp + 8);
            mesh_sample.group = mesh_profile_group(mesh_sample.placement);
            if (mesh_profile) {
                if (mesh_sample.active) ++mesh_profile->incomplete;
                mesh_sample.cache_begin[0] = rd32(0x006930c8);
                mesh_sample.cache_begin[1] = rd32(0x00af30d8);
                mesh_sample.triangles = 0;
                mesh_sample.decision = TRACK_NO_TRANSFORM;
                mesh_eligibility_us = 0;
                mesh_sample.began = sceKernelGetProcessTimeWide();
            }
            mesh_sample.active = true;
            break;
        case FLUSH_OPAQUE:
        case FLUSH_ALPHA:
            if (mesh_profile && mesh_sample.active) mesh_profile_cache(cpu->eip == FLUSH_ALPHA, true);
            break;
    }
}

void race_tick_mesh_profile_report(void)
{
    if (inverse_hits || inverse_misses) {
        fprintf(report, "mesh_inverse_summary hits=%u misses=%u same_frame=%u checked=%u failed=%u\n",
            inverse_hits, inverse_misses, inverse_same_frame, inverse_checked, inverse_failed);
    }
    static const char *const groups[] = {"other", "track", "opponent", "player"};
    if (late_mesh_frames) {
        for (unsigned g = 0; g < MESH_GROUP_COUNT; ++g) {
            const MeshProfileCount *n = &late_mesh_profile.group[g];
            fprintf(report, "mesh_late_group group=%s frames=%u calls=%u cpu_us=%" PRIu64 " triangles=%u\n",
                groups[g], late_mesh_frames, n->calls, n->us, n->triangles);
        }
        for (unsigned d = 0; d < TRACK_DECISION_COUNT; ++d) {
            const MeshProfileCount *n = &late_mesh_profile.decision[d];
            if (n->calls) fprintf(report, "mesh_late_decision first=%s frames=%u calls=%u cpu_us=%" PRIu64 "\n",
                static_track_decision_name(d), late_mesh_frames, n->calls, n->us);
        }
    }
    for (unsigned i = 0; i < RACE_TRACK_GPU_FRAMES; ++i) {
        const MeshProfileFrame *frame = &mesh_profile_frames[i];
        if (!frame->used) continue;
        fprintf(report, "mesh_profile_frame=%u incomplete=%u invalid_cache=%u track_roots=%u pod_roots=%u player_roots=%u"
            " unattributed=%u attribution_errors=%u track_returns=%u pod_returns=%u player_returns=%u\n",
            i + 1, frame->incomplete, frame->invalid_cache, frame->track_roots, frame->pod_roots,
            frame->player_roots, frame->unattributed, frame->attribution_errors,
            frame->track_returns, frame->pod_returns, frame->player_returns);
        for (unsigned g = 0; g < MESH_GROUP_COUNT; ++g) {
            const MeshProfileCount *n = &frame->group[g];
            fprintf(report, "mesh_profile_group frame=%u group=%s calls=%u cpu_us=%" PRIu64 " triangles=%u\n",
                i + 1, groups[g], n->calls, n->us, n->triangles);
        }
        for (unsigned d = 0; d < TRACK_DECISION_COUNT; ++d) {
            const MeshProfileCount *n = &frame->decision[d];
            if (n->calls) fprintf(report, "mesh_profile_decision frame=%u first=%s calls=%u cpu_us=%" PRIu64 " triangles=%u\n",
                i + 1, static_track_decision_name(d), n->calls, n->us, n->triangles);
        }
    }
}

// 09.44 diagnostic (marker scene-counters): meshes of the race scene on the old rdModel3_DrawMesh path per category,
// track meshes per WorldOldReason (world_renderer.c), original scene nodes and mesh groups, hand-overs of the
// translated code during the scene, old faces handed to the face lists, and the time in the port paths
// (run_mesh_pipeline, world_renderer_stage_subtrees, pod walk, pod light). Counted on the thread that runs the scene
// dispatcher (the game thread; with the CPU2 scene dispatch markers the counts may be incomplete) for scenes of race
// frame 9 on whose race frame advanced, i.e. not before the start or after the finish. Summed at the frame's present
// and written per load when the race frames stop (cumulative, the last block of a load counts) and at close.
// Without the marker only the flag is tested.
enum { SCENE_COUNTER_MESHES = 4096, SCENE_COUNTER_IDLE_FRAMES = 30, SCENE_COUNTER_FIRST_FRAME = 9 };
typedef struct {
    uint64_t meshes[MESH_GROUP_COUNT], faces[MESH_GROUP_COUNT], vertices[MESH_GROUP_COUNT];
    uint64_t reason_meshes[WORLD_OLD_REASON_COUNT], reason_faces[WORLD_OLD_REASON_COUNT];
    uint64_t nodes, native_nodes, groups, native_groups, subtree_calls, subtree_adopted, handovers;
    uint64_t opaque_faces, alpha_faces, pipeline_calls, pipeline_us, subtree_us;
    uint64_t pod_walks, pod_walk_us, pod_light_us;
} SceneCounts;
typedef struct {
    uint32_t mesh, reasons, material_flags, render_mode, wrap, cels, draws;
    uint64_t faces;
    uint8_t groups;
} SceneCounterMesh;
enum { SCENE_COUNTER_TOP = 16 };
static SceneCounts scene_frame_counts, scene_race_counts;
static SceneCounterMesh scene_counter_meshes[SCENE_COUNTER_MESHES];
static struct {
    unsigned distinct[WORLD_OLD_REASON_COUNT], group_distinct[MESH_GROUP_COUNT], used, overflow;
    uint64_t distinct_faces[WORLD_OLD_REASON_COUNT], group_distinct_faces[MESH_GROUP_COUNT];
} scene_distinct;
static struct {
    unsigned frames, load, last_race_frame, idle;
    uint64_t handover_start, pod_walk_us, pod_light_us;
    unsigned pod_walks;
    bool counting, counted, reported;
} scene_counter;

// Side-effect free lookup in the placement table filled by mesh_profile_queue().
static MeshGroup mesh_profile_peek(uint32_t model)
{
    unsigned slot = ((model >> 2) * UINT32_C(2654435761)) >> 21;
    for (unsigned i = 0; model && i < MESH_PLACEMENTS; ++i, slot = (slot + 1) % MESH_PLACEMENTS) {
        if (!mesh_placements[slot].model) break;
        if (mesh_placements[slot].model == model) return mesh_placements[slot].group;
    }
    return MESH_OTHER;
}

// Distinct meshes of the load per category and per reason, with their face counts.
static void scene_counter_note_mesh(uint32_t mesh, MeshGroup group, unsigned reason, unsigned faces)
{
    unsigned slot = ((mesh >> 2) * UINT32_C(2654435761)) >> 20;
    for (unsigned probe = 0; mesh && probe < SCENE_COUNTER_MESHES;
            ++probe, slot = (slot + 1) & (SCENE_COUNTER_MESHES - 1)) {
        SceneCounterMesh *entry = &scene_counter_meshes[slot];
        if (entry->mesh && entry->mesh != mesh) continue;
        if (!entry->mesh) {
            if (scene_distinct.used >= SCENE_COUNTER_MESHES * 3 / 4) break;
            ++scene_distinct.used;
            entry->mesh = mesh;
            // N64 material of a track mesh (opaque track: render mode 0xc8112038); zero for the other categories.
#if VITA_GOG_WORLD_CULL
            (void)world_renderer_old_material(mesh, &entry->render_mode, &entry->material_flags, &entry->wrap, &entry->cels);
#endif
        }
        ++entry->draws;
        entry->faces += faces;
        if (!(entry->groups & 1u << group)) {
            entry->groups |= (uint8_t)(1u << group);
            ++scene_distinct.group_distinct[group];
            scene_distinct.group_distinct_faces[group] += faces;
        }
        if (reason < WORLD_OLD_REASON_COUNT && !(entry->reasons & UINT32_C(1) << reason)) {
            entry->reasons |= UINT32_C(1) << reason;
            ++scene_distinct.distinct[reason];
            scene_distinct.distinct_faces[reason] += faces;
        }
        return;
    }
    ++scene_distinct.overflow;
}

static void scene_counter_report(void)
{
    if (!scene_counter.frames) return;
    const double n = scene_counter.frames;
    const SceneCounts *c = &scene_race_counts;
#if VITA_GOG_WORLD_CULL
    const bool renderer = world_renderer_requested();
#else
    const bool renderer = false;
#endif
    fprintf(report, "scene_counter_summary load=%u frames=%u renderer=%s nodes=%.2f native_nodes=%.2f groups=%.2f"
        " native_groups=%.2f subtree_calls=%.2f subtrees_adopted=%.2f handovers=%.2f list_opaque_faces=%.1f"
        " list_alpha_faces=%.1f distinct_overflow=%u\n", scene_counter.load, scene_counter.frames,
        renderer ? "requested" : "off", c->nodes / n, c->native_nodes / n, c->groups / n, c->native_groups / n,
        c->subtree_calls / n, c->subtree_adopted / n, c->handovers / n, c->opaque_faces / n, c->alpha_faces / n,
        scene_distinct.overflow);
    static const char *const categories[MESH_GROUP_COUNT] = {"other", "track", "opponent", "player"};
    for (unsigned g = 0; g < MESH_GROUP_COUNT; ++g) {
        fprintf(report, "scene_counter_old load=%u category=%s meshes=%.2f faces=%.1f vertices=%.1f distinct=%u"
            " distinct_faces=%" PRIu64 "\n", scene_counter.load, categories[g], c->meshes[g] / n, c->faces[g] / n,
            c->vertices[g] / n, scene_distinct.group_distinct[g], scene_distinct.group_distinct_faces[g]);
    }
    for (unsigned r = 0; r < WORLD_OLD_REASON_COUNT; ++r) {
        if (!c->reason_meshes[r]) continue;
        fprintf(report, "scene_counter_reason load=%u reason=%s meshes=%.2f faces=%.1f distinct=%u distinct_faces=%" PRIu64
            "\n", scene_counter.load, world_renderer_old_reason_name(r), c->reason_meshes[r] / n, c->reason_faces[r] / n,
            scene_distinct.distinct[r], scene_distinct.distinct_faces[r]);
    }
    fprintf(report, "scene_counter_time load=%u mesh_pipeline_us=%.1f mesh_pipeline_calls=%.2f stage_subtrees_us=%.1f"
        " pod_walk_us=%.1f pod_walks=%.2f pod_light_us=%.1f\n", scene_counter.load, c->pipeline_us / n,
        c->pipeline_calls / n, c->subtree_us / n, c->pod_walk_us / n, c->pod_walks / n, c->pod_light_us / n);
    // 09.57: the largest remaining old meshes without the player's pod, by faces over the race.
    uint64_t below = UINT64_MAX;
    unsigned below_slot = 0;
    for (unsigned k = 0; k < SCENE_COUNTER_TOP; ++k) {
        const SceneCounterMesh *top = NULL;
        for (unsigned i = 0; i < SCENE_COUNTER_MESHES; ++i) {
            const SceneCounterMesh *entry = &scene_counter_meshes[i];
            if (!entry->mesh || !(entry->groups & ~(1u << MESH_PLAYER)) || entry->faces > below
                || (entry->faces == below && i <= below_slot)) continue;
            if (!top || entry->faces > top->faces) top = entry;
        }
        if (!top || !top->faces) break;
        below = top->faces;
        below_slot = (unsigned)(top - scene_counter_meshes);
        fprintf(report, "scene_counter_top load=%u rank=%u mesh=%08" PRIx32 " groups=%x reasons=%08" PRIx32
            " faces=%.1f draws=%.2f mode=%08" PRIx32 " flags=%08" PRIx32 " wrap=%08" PRIx32 " cels=%" PRIu32 "\n",
            scene_counter.load, k + 1, top->mesh, top->groups, top->reasons, (double)top->faces / n, top->draws / n,
            top->render_mode, top->material_flags, top->wrap, top->cels);
    }
    // Old track faces per frame by render mode, distinct meshes; order of first use in the table.
    for (unsigned i = 0; i < SCENE_COUNTER_MESHES; ++i) {
        const SceneCounterMesh *first = &scene_counter_meshes[i];
        if (!first->mesh || !(first->groups & 1u << MESH_TRACK)) continue;
        bool seen = false;
        for (unsigned j = 0; j < i && !seen; ++j)
            seen = scene_counter_meshes[j].mesh && (scene_counter_meshes[j].groups & 1u << MESH_TRACK)
                && scene_counter_meshes[j].render_mode == first->render_mode;
        if (seen) continue;
        uint64_t faces = 0, draws = 0;
        unsigned meshes = 0;
        for (unsigned j = i; j < SCENE_COUNTER_MESHES; ++j) {
            const SceneCounterMesh *entry = &scene_counter_meshes[j];
            if (!entry->mesh || !(entry->groups & 1u << MESH_TRACK) || entry->render_mode != first->render_mode) continue;
            faces += entry->faces;
            draws += entry->draws;
            ++meshes;
        }
        fprintf(report, "scene_counter_mode load=%u mode=%08" PRIx32 " distinct=%u draws=%.2f faces=%.1f\n",
            scene_counter.load, first->render_mode, meshes, draws / n, faces / n);
    }
}

// SCENE_START of the race scene (HUD region): decides whether this scene counts.
static void scene_counter_scene_begin(void)
{
    const unsigned race_frame = race_drive_boonta_frame();
    scene_counter.counting = armed && race_frame >= SCENE_COUNTER_FIRST_FRAME && race_frame != scene_counter.last_race_frame;
    scene_counter.last_race_frame = race_frame;
    if (!scene_counter.counting) return;
    const unsigned load = race_drive_load_count();
    if (load != scene_counter.load) {
        if (!scene_counter.reported) scene_counter_report();
        memset(&scene_race_counts, 0, sizeof(scene_race_counts));
        memset(scene_counter_meshes, 0, sizeof(scene_counter_meshes));
        memset(&scene_distinct, 0, sizeof(scene_distinct));
        scene_counter.frames = scene_counter.idle = 0;
        scene_counter.reported = false;
        scene_counter.load = load;
    }
#if VITA_GOG_NATIVE
    scene_counter.handover_start = race_native_handover_total();
#endif
#if VITA_GOG_WORLD_CULL
    world_renderer_scene_counter_times(&scene_counter.pod_walk_us, &scene_counter.pod_walks, &scene_counter.pod_light_us);
#endif
}

static void scene_counter_scene_end(void)
{
    if (!scene_counter.counting) return;
    scene_counter.counting = false;
    scene_counter.counted = true;
    SceneCounts *c = &scene_frame_counts;
    // The viewport consumes the remaining lists after the scene returns.
    c->opaque_faces += rd32(0x006930c8);
    c->alpha_faces += rd32(0x00af30d8);
#if VITA_GOG_NATIVE
    c->handovers += race_native_handover_total() - scene_counter.handover_start;
#endif
#if VITA_GOG_WORLD_CULL
    uint64_t walk_us, light_us;
    unsigned walks;
    world_renderer_scene_counter_times(&walk_us, &walks, &light_us);
    c->pod_walk_us += walk_us - scene_counter.pod_walk_us;
    c->pod_walks += walks - scene_counter.pod_walks;
    c->pod_light_us += light_us - scene_counter.pod_light_us;
#endif
}

// Every dispatched block of the race scene after the native skips of this loop iteration.
static void scene_counter_dispatch(const CPU *cpu)
{
    if (!scene_counter.counting) return;
    SceneCounts *c = &scene_frame_counts;
    switch (cpu->eip) {
        case DRAW_NODE:
            ++c->nodes;
            // fall through
        case DRAW_NODE_RETURN:
        case QUEUE_MESH:
            // Category of the queued meshes: the dispatcher calls mesh_profile_dispatch already in these cases.
            if (mesh_attribution) break;
#if VITA_GOG_MESH_GROUP_WORKER
            if (mesh_group_race_requested()) break;
#endif
            mesh_profile_dispatch(cpu);
            break;
        case BOUNDED_GROUP:
            ++c->groups;
            break;
        case DRAW_MESH: {
            const uint32_t mesh = rd32(cpu->esp + 4);
            const MeshGroup group = mesh_profile_peek(rd32(cpu->esp + 8));
            const unsigned faces = mesh ? rd32(mesh + 0x7c) : 0, vertices = mesh ? rd32(mesh + 0x74) : 0;
            ++c->meshes[group];
            c->faces[group] += faces;
            c->vertices[group] += vertices;
            unsigned reason = WORLD_OLD_REASON_COUNT;
#if VITA_GOG_WORLD_CULL
            if (group == MESH_TRACK && mesh) {
                reason = world_renderer_old_reason(mesh);
                ++c->reason_meshes[reason];
                c->reason_faces[reason] += faces;
            }
#endif
            scene_counter_note_mesh(mesh, group, reason, faces);
            break;
        }
        case FLUSH_OPAQUE:
            c->opaque_faces += rd32(0x006930c8);
            break;
        case FLUSH_ALPHA:
            c->alpha_faces += rd32(0x00af30d8);
            break;
    }
}

static void scene_counter_close(void)
{
    if (!scene_counter.reported) scene_counter_report();
    scene_counter.reported = true;
}

static void scene_counter_pipeline(uint64_t started)
{
    if (!scene_counter.counting) return;
    scene_frame_counts.pipeline_us += sceKernelGetSystemTimeWide() - started;
    ++scene_frame_counts.pipeline_calls;
}

// Present of a frame (game thread): adds a counted scene to the load and writes the load after the race frames stopped.
static void scene_counter_present(void)
{
    if (scene_counter.counted) {
        uint64_t *sum = (uint64_t *)&scene_race_counts;
        const uint64_t *add = (const uint64_t *)&scene_frame_counts;
        for (unsigned i = 0; i < sizeof(SceneCounts) / sizeof(uint64_t); ++i) sum[i] += add[i];
        ++scene_counter.frames;
        scene_counter.idle = 0;
        scene_counter.reported = false;
    } else if (scene_counter.frames && !scene_counter.reported && ++scene_counter.idle >= SCENE_COUNTER_IDLE_FRAMES) {
        scene_counter_report();
        scene_counter.reported = true;
    }
    memset(&scene_frame_counts, 0, sizeof(scene_frame_counts));
    scene_counter.counted = scene_counter.counting = false;
}

static bool run_cached_inverse(CPU *cpu)
{
    if (inverse_pending.entry && cpu->eip == MESH_INVERSE_RETURN && cpu->esp == inverse_pending.stack + 4) {
        MeshInverse *entry = inverse_pending.entry;
        void *out = at(inverse_pending.output, sizeof(entry->result));
        const uint32_t *stack = look(inverse_pending.stack - 4, 4 * sizeof(*stack));
        const bool state = out && stack && cpu->eax == inverse_pending.input
            && cpu->ecx == stack[0] && cpu->edx == entry->model[9] && !cpu->fpu_valid && !cpu->fpu_top
            && !((eflags_pack(cpu) ^ inverse_pending.flags) & FLAGS);
        if (!state || (inverse_pending.expect_hit && (memcmp(out, entry->result, sizeof(entry->result))
                || stack[0] != entry->scratch[0] || stack[2] != entry->scratch[1] || stack[3] != entry->scratch[2]
                || race_tick_status(cpu) != entry->exit_status))) {
            inverse_failed = true;
            fprintf(report, "mesh_inverse_verify=FAIL checked=%u state=%u\n", inverse_checked, state);
        } else if (inverse_pending.expect_hit) {
            if (++inverse_checked == INVERSE_CHECKS) fprintf(report, "mesh_inverse_verify=PASS checked=%u\n", inverse_checked);
        } else {
            memcpy(entry->result, out, sizeof(entry->result));
            entry->scratch[0] = stack[0];
            entry->scratch[1] = stack[2];
            entry->scratch[2] = stack[3];
            entry->exit_status = race_tick_status(cpu);
            entry->frame = inverse_frame;
            entry->valid = true;
        }
        inverse_pending.entry = NULL;
        return false;
    }
    if (inverse_failed || inverse_pending.entry || cpu->eip != MESH_INVERSE
        || cpu->fpu_valid || cpu->fpu_top || (cpu->esp & 3) || cpu->esp < 4) return false;
    const uint32_t *stack = look(cpu->esp - 4, 4 * sizeof(*stack));
    if (!stack || stack[1] != MESH_INVERSE_RETURN || (stack[2] & 3) || (stack[3] & 3)
        || stack[2] != cpu->ebp - 0x40 || stack[3] != cpu->esi
        || ranges_overlap(stack[2], 48, stack[3], 48)
        || ranges_overlap(stack[2], 48, cpu->esp - 4, 16)
        || ranges_overlap(stack[3], 48, cpu->esp - 4, 16)) return false;
    const uint32_t input = stack[3], output = stack[2];
    const uint32_t *model = look(input, 48);
    void *out = at(output, 48);
    if (!model || !out) return false;
    const uint32_t hash = (model[0] ^ model[4] ^ model[8] ^ model[9] ^ model[11]) * UINT32_C(2654435761);
    const unsigned start = (hash >> 27) * INVERSE_WAYS;
    MeshInverse *entry = NULL, *oldest = &inverse_cache[start];
    const uint16_t status = race_tick_status(cpu);
    for (unsigned i = 0; i < INVERSE_WAYS; ++i) {
        MeshInverse *candidate = &inverse_cache[start + i];
        if (candidate->valid && candidate->control == arm_execution()->x87_control && candidate->entry_status == status
            && !memcmp(candidate->model, model, sizeof(candidate->model))) {
            entry = candidate;
            break;
        }
        if (!candidate->valid || candidate->frame < oldest->frame) oldest = candidate;
    }
    if (entry) {
        ++inverse_hits;
        inverse_same_frame += entry->frame == inverse_frame;
        if (inverse_enabled && inverse_checked >= INVERSE_CHECKS) {
            memcpy(out, entry->result, sizeof(entry->result));
            wr32(cpu->esp - 4, entry->scratch[0]);
            wr32(cpu->esp + 4, entry->scratch[1]);
            wr32(cpu->esp + 8, entry->scratch[2]);
            cpu->eax = input;
            cpu->ecx = entry->scratch[0];
            cpu->edx = entry->model[9];
            cpu->fpu_sw = entry->exit_status & FP_COMPARE;
            race_tick_ret(cpu, 0);
            entry->frame = inverse_frame;
            return true;
        }
    } else {
        ++inverse_misses;
        oldest->valid = false;
        memcpy(oldest->model, model, sizeof(oldest->model));
        oldest->control = arm_execution()->x87_control;
        oldest->entry_status = status;
    }
    inverse_pending.entry = entry ? entry : oldest;
    inverse_pending.stack = cpu->esp;
    inverse_pending.input = input;
    inverse_pending.output = output;
    inverse_pending.flags = eflags_pack(cpu);
    inverse_pending.expect_hit = entry != NULL;
    if (entry) entry->frame = inverse_frame;
    return false;
}

static bool mesh_setup_pc(uint32_t pc)
{
    return (pc >= TRANSFORM_PRIMARY_DONE && pc < MESH_FACE_LOOP && pc != TRANSFORM_SECONDARY)
        || (pc >= MESH_INVERSE && pc < 0x0049280b)
        || (pc >= 0x00493200 && pc < 0x00493270);
}

static bool model_light_pc(uint32_t pc)
{
    return (pc >= 0x00490550 && pc < 0x0049074e) // Per-vertex diffuse colors.
        || (pc >= 0x00492440 && pc < 0x004924b0) // Light vector normalization.
        || (pc >= 0x00493190 && pc < 0x00493200); // Light vector into model space.
}

static void run_mesh_setup(CPU *cpu, bool retained)
{
    WORKER_SCOPE(WORKER_IN_SETUP);
    // Keep the original setup of lighting, streams, and the model origin.
    const unsigned entry_depth = arm_execution()->call_depth;
    const unsigned limit = retained ? 4096 : 96;
    for (unsigned blocks = 0; blocks < limit; ++blocks) {
        if (!mesh_setup_pc(cpu->eip) && !(retained && model_light_pc(cpu->eip))) break;
        if (arm_execution()->call_depth > entry_depth && cpu->eip == arm_execution()->return_address[arm_execution()->call_depth - 1]) {
            --arm_execution()->call_depth;
#if VITA_GOG_RACE_PLAY
            // 08.55: otherwise the samples after the last setup call (face
            // preparation in C) count for that callee (TransformPoint34).
            if (tick_sampling) publish_sample(arm_execution());
#endif
        }
        if ((cpu->eip == MESH_INVERSE || (cpu->eip == MESH_INVERSE_RETURN && inverse_pending.entry))
            && run_cached_inverse(cpu)) continue;
        if (!step_block(cpu)) break;
    }
    inverse_pending.entry = NULL;
}

static bool run_world_lit_mesh(CPU *cpu)
{
    WORKER_SCOPE(WORKER_IN_LIT);
#if VITA_GOG_WORLD_CULL
    world_renderer_pod_light_probe(cpu->ebp);
    if (!mesh_attribution || !mesh_sample.active || cpu->fpu_valid || cpu->fpu_top
        || (int32_t)rd32(cpu->ebp + 0x14) > 0) return false;
    const uint32_t mesh = rd32(cpu->ebp + 8);
    // The original lighting loop reuses the model argument slot as its light index.
    const unsigned faces = world_renderer_place_lit(world_groups[mesh_sample.group], mesh, mesh_sample.placement);
    if (!faces) return false;
    cpu->edx = mesh;
    cpu->eip = MESH_FACE_DONE;
    wr32(0x00ecc470, rd32(0x00ecc470) + faces);
    return true;
#else
    (void)cpu;
    return false;
#endif
}

static bool run_mesh_pipeline(CPU *cpu, uint16_t status, bool finish_faces)
{
    const uint64_t counted = scene_counters ? sceKernelGetSystemTimeWide() : 0;
    MeshTransformView view;
    if (!run_mesh_transform(cpu, status, &view)) {
        if (counted) scene_counter_pipeline(counted);
        return false;
    }
    ++mesh_pipeline_attempts;
    run_mesh_setup(cpu, false);
    if (finish_faces && cpu->eip == MESH_FACE_LOOP && !cpu->fpu_valid
        && (run_world_lit_mesh(cpu) || run_mesh_faces(cpu, race_tick_status(cpu), &view))) {
        ++mesh_pipeline_completed;
    }
    if (counted) scene_counter_pipeline(counted);
    // The transform also published the guest scratch for the original path.
    // If setup or face preparation yielded, the dispatcher resumes at this PC.
    return true;
}

static bool run_retained_model(CPU *cpu, unsigned track_handle)
{
    if (cpu->fpu_top || (!track_handle && !static_track_model_visible(guest))) return false;
    const CPU entry = *cpu;
    const unsigned entry_depth = arm_execution()->call_depth;
    uint32_t transform_args[3], mesh_args[2];
    race_tick_read(entry.esp, transform_args, sizeof(transform_args));
    race_tick_read(entry.ebp + 12, mesh_args, sizeof(mesh_args));

    // Primary transform has three prepared arguments. Its successor drops four.
    cpu->esp -= 4;
    cpu->eip = TRANSFORM_PRIMARY_DONE;
    const uint64_t setup_started = static_track_model_setup_start();
    run_mesh_setup(cpu, true);
    static_track_model_setup_end(setup_started);
    const bool lighting_ready = cpu->eip == MESH_FACE_LOOP && !cpu->fpu_valid;
    if (lighting_ready) {
        const unsigned faces = track_handle ? world_renderer_track_draw_submit(track_handle) : static_track_model_faces(guest);
        if (faces && (track_handle || static_track_model_enqueue(rd32(0x006930c8), mesh_args[0]))) {
            cpu->edx = rd32(cpu->ebp + 8);
            cpu->eip = MESH_FACE_DONE;
            wr32(0x00ecc470, rd32(0x00ecc470) + faces);
            static_track_model_transform(true, false);
            return true;
        }
    }
    for (unsigned i = 0; i < 3; ++i) wr32(entry.esp + i * 4, transform_args[i]);
    if (lighting_ready && arm_execution()->call_depth == entry_depth) {
        // Restore the point scratch using the checked transform. Retain the current
        // face-loop CPU state, model-space origin, light colors, and stream setup.
        CPU transform = entry;
        if (run_mesh_transform(&transform, race_tick_status(&transform), NULL)) {
            static_track_model_transform(false, true);
            return true;
        }
    }
    static unsigned setup_exits;
    if (!lighting_ready && race_drive_mesh_diagnostics() && setup_exits++ < 12) {
        fprintf(report, "retained_model_setup_exit pc=%08" PRIx32 " fpu=%u depth=%u/%u\n",
            cpu->eip, (unsigned)cpu->fpu_valid, arm_execution()->call_depth, entry_depth);
    }
    // Repeat setup on fallback. Lighting can overwrite the temporary mesh arguments.
    *cpu = entry;
    arm_execution()->call_depth = entry_depth;
    for (unsigned i = 0; i < 2; ++i) wr32(entry.ebp + 12 + i * 4, mesh_args[i]);
    static_track_model_transform(false, false);
    return false;
}
#endif

static bool run_scene_kernel(CPU *cpu, bool finish_faces)
{
#if !VITA_GOG_RACE_PLAY
    (void)finish_faces;
#endif
    if (cpu->fpu_valid || (arm_execution()->x87_control & 0x0f00) != 0x0200) return false;

    switch (cpu->eip) {
        case SCENE_CULL: {
            uint16_t status = race_tick_status(cpu);
            uint32_t args[3];
            race_tick_read(cpu->esp, args, sizeof(args));
#if VITA_GOG_RACE_PLAY
            if (hangar_native && race_drive_menu_renderer()) {
                WorldCullPreview preview;
                const WorldCullPreviewMode mode = world_cull_preview(guest, args, cpu->eax, status, &preview);
                if (mode == CULL_PREVIEW_NATIVE) {
                    cpu->eax = preview.eax;
                    race_tick_ret(cpu, 0);
                    cpu->fpu_sw = preview.status & FP_COMPARE;
                    return true;
                }
                if (mode == CULL_PREVIEW_VERIFY) {
                    const uint32_t stack = cpu->esp;
                    for (unsigned blocks = 0; blocks < 96 && cpu->eip >= SCENE_CULL && cpu->eip < 0x0044c9c3; ++blocks) {
                        if (!step_block(cpu)) break;
                    }
                    world_cull_preview_verify(&preview, cpu->eax, race_tick_status(cpu),
                        cpu->eip == args[0] && cpu->esp == stack + 4 && !cpu->fpu_valid);
                    return cpu->eip == args[0];
                }
            }
#endif
            if (!world_cull_recompiled(guest, args, &cpu->eax, &status)) return false;
            race_tick_ret(cpu, 0);
            cpu->fpu_sw = status & FP_COMPARE;
            return true;
        }
        case TRANSFORM_PRIMARY:
#if VITA_GOG_RACE_PLAY
            if (static_track_benchmark) {
                const uint32_t mesh = rd32(cpu->ebp + 8);
                const StaticTrackResult result = static_track_mesh(guest, mesh, rd32(cpu->ebp + 12),
                    (int32_t)rd32(cpu->ebp + 0x14), rd32(0x006930c8) != 0, STATIC_TRACK_LEGACY);
                if (mesh_profile && mesh_sample.active) {
                    mesh_sample.decision = result.decision;
                    mesh_sample.triangles += result.triangles;
                }
                if (result.faces) {
                    // Leave the original mesh epilogue in charge of its reference count and stack.
                    cpu->esp += 12;
                    cpu->edx = mesh;
                    cpu->eip = MESH_FACE_DONE;
                    wr32(0x00ecc470, rd32(0x00ecc470) + result.faces);
                    return true;
                }
            }
            // A secondary vertex stream would overwrite the camera-space scratch array.
            if (mesh_pipeline_enabled && (int32_t)rd32(cpu->ebp + 0x14) <= 0) {
                return run_mesh_pipeline(cpu, race_tick_status(cpu), finish_faces);
            }
#endif
            return run_mesh_transform(cpu, race_tick_status(cpu), NULL);
        case TRANSFORM_SECONDARY:
            return run_mesh_transform(cpu, race_tick_status(cpu), NULL);
        case MESH_FACE_LOOP:
#if VITA_GOG_RACE_PLAY
            if (run_world_lit_mesh(cpu)) return true;
#endif
            return run_mesh_faces(cpu, race_tick_status(cpu), NULL);
        default:
            return false;
    }
}

#if VITA_GOG_RACE_PLAY
static uint64_t read_thread_clock(void)
{
    SceKernelThreadInfo thread = {.size = sizeof(thread)};
    return sceKernelGetThreadInfo(sceKernelGetThreadId(), &thread) >= 0 ? thread.runClocks : 0;
}

static uint64_t current_thread_cpu(void)
{
    static bool checked, usable;
    if (!checked) {
        checked = true;
        const uint64_t before = read_thread_clock(), began = sceKernelGetSystemTimeWide();
        while (sceKernelGetSystemTimeWide() - began < 4000) { }
        const uint64_t busy = read_thread_clock();
        sceKernelDelayThread(4000);
        const uint64_t idle = read_thread_clock();
        usable = busy > before && idle >= busy && idle - busy < (busy - before) / 4;
        fprintf(report, "thread_clock_calibration thread=%d busy_us=4000 idle_us=4000"
            " before=%" PRIu64 " after_busy=%" PRIu64 " after_idle=%" PRIu64 " valid=%u\n",
            sceKernelGetThreadId(), before, busy, idle, usable);
    }
    return usable ? read_thread_clock() : 0;
}
#endif

void race_tick_scene_present(unsigned batches, unsigned triangles)
{
    bool log_frame = armed && !menu_race;
#if VITA_GOG_RACE_PLAY
    if (scene_counters) scene_counter_present();
    if (scene_phase.last_mesh_wall) {
        const uint64_t wall = sceKernelGetProcessTimeWide();
        const uint64_t cpu = current_thread_cpu();
        const bool valid = scene_phase.scene_cpu && scene_phase.first_mesh_cpu > scene_phase.scene_cpu
            && scene_phase.submitted_cpu >= scene_phase.first_mesh_cpu && cpu >= scene_phase.submitted_cpu;
        fprintf(report, "native_scene_present screen=%" PRId32 " after_last_mesh_us=%" PRIu64 " cpu_valid=%u"
            " before_first_mesh_ticks=%" PRIu64 " mesh_queue_ticks=%" PRIu64 " after_mesh_queue_ticks=%" PRIu64 "\n",
            scene_phase.screen, wall - scene_phase.last_mesh_wall, valid,
            valid ? scene_phase.first_mesh_cpu - scene_phase.scene_cpu : 0,
            valid ? scene_phase.submitted_cpu - scene_phase.first_mesh_cpu : 0,
            valid ? cpu - scene_phase.submitted_cpu : 0);
        scene_phase.last_mesh_wall = 0;
    }
    static_track_report(report);
    if (hangar_native && race_drive_benchmark_preview_load()) {
        fprintf(report, "hangar_geometry batches=%u triangles=%u\n", batches - previous_batches, triangles - previous_triangles);
    }
    if (armed && !menu_race && (!race_drive_benchmark() || race_drive_auto_lap())) {
        log_frame = ++play_frames == 1 || play_frames % 60 == 0;
        if (log_frame) {
            fprintf(report, "race_play_frame=%u\n", play_frames);
        }
    }
#endif
#if VITA_GOG_RACE_PLAY
    log_frame = log_frame && !race_drive_quiet_frame();
#endif
    if (log_frame) {
#if VITA_GOG_RACE_FLOW
#if VITA_GOG_RACE_PLAY
        if (mesh_pipeline_benchmark) {
            fprintf(report, "mesh_pipeline_frame mode=%s attempts=%u complete=%u transform_us=%" PRIu64 "\n",
                mesh_pipeline_enabled ? "fused" : "reference", mesh_pipeline_attempts, mesh_pipeline_completed,
                mesh_transform_us);
        }
        if (mesh_reads_benchmark) {
            fprintf(report, "mesh_read_frame mode=%s\n", mapped_mesh_reads ? "mapped" : "reference");
        }
        if (dispatch_benchmark) {
            fprintf(report, "race_dispatch_frame mode=%s batched=%u\n", batch_dispatch ? "batch" : "reference", batched_blocks);
        }
        if (group_benchmark) {
            fprintf(report, "mesh_group_frame mode=%s calls=%u elapsed_us=%" PRIu64 " records=%u checked=%u\n",
                native_group_records ? "arm" : "reference", groups_measured, group_elapsed_us, group_records_count, group_checks);
        }
        if (port_paths_benchmark) {
            fprintf(report, "draw_page_frame mode=%s reads=%u fallbacks=%u samples=%u sample_us=%" PRIu64 "\n",
                direct_draw_page ? "direct" : "reference", draw_reads, draw_fallback_reads, draw_samples, draw_sample_us);
        }
        if (list_memory_benchmark) {
            fprintf(report, "face_list_memory mode=%s calls=%u batches=%u kernel_us=%" PRIu64 "\n",
                direct_list_operands ? "direct" : "reference", list_kernel_calls, list_kernel_batches, list_kernel_us);
        }
        if (race_drive_chain_benchmark()) {
            fprintf(report, "race_chain_frame mode=%s\n", race_tick_chain_calls ? "extended" : "reference");
        }
        if (race_drive_benchmark_draw_stream()) {
            fprintf(report, "draw_stream_frame mode=%s vertices=%u indices=%u\n",
                direct_draw_stream ? "mapped" : "copy", draw_stream_vertices, draw_stream_indices);
        }
        if (native_mesh_benchmark || wide_mesh_benchmark) {
            fprintf(report, "native_mesh_frame mode=%s transform_us=%" PRIu64 "\n",
                (wide_mesh_benchmark ? wide_mesh_transform : native_mesh_transform) ? "direct" : "lifted",
                mesh_transform_us);
        }
        if (race_drive_benchmark_pod_lod() || race_drive_benchmark_pod_prep() || race_drive_benchmark_pod_near()) {
            fprintf(report, "pod_lod_frame distance=%" PRId32 "\n", pod_lod_distance);
        }
        if (heap_benchmark) {
            fprintf(report, "race_heap_frame mode=%s bytes=%" PRIu32 " check_remaining=%u\n",
                race_tick_heap_inline ? "contiguous" : "reference", race_tick_heap_memory.size, race_tick_heap_checks);
        }
        if (spline_measured) {
            fprintf(report, "race_spline_frame mode=%s native=%u segment=%u rejected=%u candidate_us=%" PRIu64
                " verified=%u/%u\n", spline_variant == 4 ? "segment" : spline_variant == 3 ? "matrix" : spline_variant == 2 ? "curve"
                    : spline_variant ? "mapped" : spline_fast ? "direct" : "reference",
                spline_native_calls, spline_segment_calls, spline_rejected_calls, spline_native_us,
                spline_checked[spline_variant][0], spline_checked[spline_variant][1]);
        }
        fprintf(report, "race_flow_frame mode=lod sim_memory=%s viewport_memory=%s mesh_inputs=%s fallback_meshes=%u lod_switches=%u\n",
            direct_operands ? "direct" : "reference", direct_viewport_operands ? "direct" : "reference",
            direct_mesh_inputs ? "direct" : "copy", fallback_meshes, lod_switches);
#else
        fprintf(report, "race_flow_frame mode=%s\n", race_tick_flow_fast ? "linked" : "reference");
#endif
#endif
        fprintf(report, "race_scene_frame mode=%s completed=%u batches=%u triangles=%u\n",
            scene_native ? "arm" : "x86", scene_completed, batches - previous_batches, triangles - previous_triangles);
#if VITA_GOG_RACE_HUD
        fprintf(report, "race_hud_frame mode=%s completed=%u\n", hud_native ? "arm" : "x86", hud_completed);
#endif
#if VITA_GOG_RACE_LIST
        fprintf(report, "race_list_frame mode=%s completed=%u packs=%u host_calls=%u pack_resumes=%u\n",
            list_native ? "arm" : "x86", lists_completed, list_packs, list_host_calls, list_pack_resumes);
#if VITA_GOG_RACE_PLAY
        fprintf(report, "race_list_fallback mode=%s lifted=%u checked=%u\n",
            lift_list_pack ? "arm" : "x86", lifted_list_packs, list_pack_checked);
#endif
#endif
    }
#if VITA_GOG_RACE_PLAY
    fallback_meshes = lod_switches = lifted_list_packs = group_records_count = groups_measured = 0;
    group_elapsed_us = 0;
    batched_blocks = 0;
    list_kernel_calls = list_kernel_batches = 0;
    list_kernel_us = 0;
    draw_reads = draw_fallback_reads = draw_samples = 0;
    draw_sample_us = 0;
    mesh_pipeline_attempts = mesh_pipeline_completed = 0;
    mesh_transform_us = 0;
    draw_stream_vertices = draw_stream_indices = 0;
    spline_native_calls = spline_rejected_calls = spline_segment_calls = 0;
    spline_native_us = 0;
#endif
    previous_batches = batches;
    previous_triangles = triangles;
    scene_completed = 0;
#if VITA_GOG_RACE_HUD
    hud_completed = 0;
#endif
#if VITA_GOG_RACE_LIST
    lists_completed = list_packs = list_host_calls = list_pack_resumes = 0;
#endif
}
#endif

#if VITA_GOG_RACE_LIST
static bool run_list_kernel(CPU *cpu)
{
#if VITA_GOG_RACE_PLAY
    if (cpu->eip == LIST_PACK)
        wide_view_hud_faces_drawing(arm_execution() == &view_execution ? WIDE_HUD_WORKER : WIDE_HUD_GAME, cpu->esi);
#endif
    if (cpu->eip != LIST_PACK || cpu->fpu_valid || (arm_execution()->x87_control & 0x0f00) != 0x0200) {
        return false;
    }
    FaceListState state = {.frame = cpu->ebp, .face = cpu->esi, .near_bits = cpu->edx,
        .vertex_count = cpu->ecx, .index_count = cpu->edi, .status = race_tick_status(cpu)};
#if VITA_GOG_RACE_PLAY
    const uint64_t began = list_memory_benchmark ? sceKernelGetProcessTimeWide() : 0;
    state.private_output = race_tick_scene_tail_producer();
    if (state.private_output && cpu->ebp >= FACE_LIST_STACK_PREFIX) {
        state.mapped_locals = race_tick_mapped_stack(cpu->ebp - FACE_LIST_STACK_PREFIX, FACE_LIST_STACK_BYTES);
        if (!state.mapped_locals) return false;
    }
    if (!state.private_output && (direct_list_operands || list_memory_benchmark) && !list_locals_mismatch && !(cpu->ebp & 3)
        && cpu->ebp >= FACE_LIST_STACK_PREFIX
        && cpu->ebp - FACE_LIST_STACK_PREFIX >= race_tick_stack_memory.start) {
        const uint32_t address = cpu->ebp - FACE_LIST_STACK_PREFIX;
        uint32_t *locals = race_tick_mapped_stack(address, FACE_LIST_STACK_BYTES);
        enum { CHECKS = 64 };
        if (locals && list_locals_checked < CHECKS) {
            uint32_t copied[FACE_LIST_STACK_BYTES / sizeof(uint32_t)];
            list_locals_mismatch = uc_mem_read(guest, address, copied, sizeof(copied)) != UC_ERR_OK
                || memcmp(locals, copied, sizeof(copied)) != 0;
            if (list_locals_mismatch || ++list_locals_checked == CHECKS) {
                fprintf(report, "face_list_locals_verify=%s checked=%u\n",
                    list_locals_mismatch ? "FAIL" : "PASS", list_locals_checked);
            }
        }
        if (direct_list_operands && !list_locals_mismatch && list_locals_checked == CHECKS) {
            state.mapped_locals = locals;
        }
    }
#endif
    const bool packed = face_list_recompiled(guest, &state);
#if VITA_GOG_RACE_PLAY
    if (list_memory_benchmark) {
        list_kernel_us += sceKernelGetProcessTimeWide() - began;
        ++list_kernel_calls;
        list_kernel_batches += packed;
    }
#endif
    if (!packed) {
        return false;
    }
    cpu->esi = state.face;
    cpu->ecx = state.vertex_count;
    cpu->edi = state.index_count;
    cpu->fpu_sw = state.status & FP_COMPARE;
    cpu->eip = LIST_SUBMIT;
    ++list_packs;
    return true;
}

static bool run_list_draw(CPU *cpu, RaceTickDraw draw, void *user)
{
    uint32_t result;
    unsigned argument_bytes;
    if (cpu->eip < 0x50002000 || !draw(guest, user, cpu->eip, cpu->esp, &result, &argument_bytes)) {
        return false;
    }
    cpu->eax = result;
    race_tick_ret(cpu, argument_bytes);
    ++list_host_calls;
    return true;
}

static bool list_return_address(uint32_t address)
{
    return address == LIST_RETURN_OPAQUE || address == LIST_RETURN_ALPHA;
}
#endif

#if VITA_GOG_RACE_PLAY
enum {
    LIST_PACK_CHECKS = 8, LIST_PACK_STACK_BYTES = 0x68,
    LIST_PACK_TRIANGLE = 0x0048e492, LIST_PACK_TRIANGLE_END = 0x0048e4bb,
    LIST_VERTEX_COUNT = 0x00a530d0, LIST_VERTEX_BUFFER = 0x00b6b0e8,
    LIST_INDEX_BUFFER = 0x00af30e8, LIST_BUFFER_VERTICES = 8192, LIST_BUFFER_INDICES = LIST_BUFFER_VERTICES * 3,
};

static const uint32_t list_pack_globals[] = {LIST_VERTEX_COUNT, 0x005430c0, 0x005430c4, 0x00af30dc};

typedef struct {
    uint32_t stack[LIST_PACK_STACK_BYTES / 4], globals[sizeof(list_pack_globals) / sizeof(list_pack_globals[0])];
    uint8_t vertices[LIST_BUFFER_VERTICES][32];
    uint16_t indices[LIST_BUFFER_INDICES];
} ListPackSnapshot;

static ListPackSnapshot list_pack_before, list_pack_expected, list_pack_actual;

static void list_pack_snapshot(ListPackSnapshot *snapshot, uint32_t frame)
{
    race_tick_read(frame - LIST_PACK_STACK_BYTES, snapshot->stack, sizeof(snapshot->stack));
    for (unsigned i = 0; i < sizeof(list_pack_globals) / sizeof(list_pack_globals[0]); ++i) {
        race_tick_read(list_pack_globals[i], &snapshot->globals[i], sizeof(snapshot->globals[i]));
    }
    race_tick_read(LIST_VERTEX_BUFFER, snapshot->vertices, sizeof(snapshot->vertices));
    race_tick_read(LIST_INDEX_BUFFER, snapshot->indices, sizeof(snapshot->indices));
}

static void list_pack_restore(const ListPackSnapshot *snapshot, uint32_t frame)
{
    race_tick_write(frame - LIST_PACK_STACK_BYTES, snapshot->stack, sizeof(snapshot->stack));
    for (unsigned i = 0; i < sizeof(list_pack_globals) / sizeof(list_pack_globals[0]); ++i) {
        race_tick_write(list_pack_globals[i], &snapshot->globals[i], sizeof(snapshot->globals[i]));
    }
    race_tick_write(LIST_VERTEX_BUFFER, snapshot->vertices, sizeof(snapshot->vertices));
    race_tick_write(LIST_INDEX_BUFFER, snapshot->indices, sizeof(snapshot->indices));
}

static bool run_lifted_list_pack(CPU *cpu, unsigned *blocks)
{
    const bool parallel = race_tick_scene_tail_producer();
    const bool saved_inline_memory = parallel ? false : race_tick_inline_memory;
    if (!parallel)
        race_tick_inline_memory = !atomic_load_explicit(&race_tick_view_stack_active, memory_order_relaxed)
            && !race_view_memory_sampling();
    for (; *blocks < MAX_BLOCKS; ++*blocks) {
        const uint32_t pc = cpu->eip;
        if (!((pc >= LIST_PACK && pc < LIST_SUBMIT)
                || (pc >= LIST_PACK_TRIANGLE && pc < LIST_PACK_TRIANGLE_END))
            || !(
#if VITA_GOG_SCENE_BLOCK_PAGES
                parallel ? race_scene_step(cpu) :
#endif
                race_tick_step(cpu))) {
            break;
        }
    }
    if (!parallel) race_tick_inline_memory = saved_inline_memory;
    return cpu->eip == LIST_SUBMIT;
}

static void verify_list_pack(const CPU *expected, const CPU *actual, bool complete)
{
    list_pack_snapshot(&list_pack_actual, actual->ebp);
    const bool state = complete && expected->esi == actual->esi && expected->edi == actual->edi
        && expected->ecx == actual->ecx && expected->ebp == actual->ebp && expected->esp == actual->esp
        && expected->fpu_valid == actual->fpu_valid && expected->fpu_top == actual->fpu_top
        && !((expected->fpu_sw ^ actual->fpu_sw) & FP_COMPARE)
        && !memcmp(list_pack_expected.globals, list_pack_actual.globals, sizeof(list_pack_expected.globals))
        && list_pack_expected.stack[(LIST_PACK_STACK_BYTES - 0x28) / 4]
            == list_pack_actual.stack[(LIST_PACK_STACK_BYTES - 0x28) / 4]
        && list_pack_expected.stack[(LIST_PACK_STACK_BYTES - 0x1c) / 4]
            == list_pack_actual.stack[(LIST_PACK_STACK_BYTES - 0x1c) / 4];
    const bool vertices = actual->ecx <= LIST_BUFFER_VERTICES
        && !memcmp(list_pack_expected.vertices, list_pack_actual.vertices, actual->ecx * sizeof(list_pack_actual.vertices[0]));
    const bool indices = actual->edi <= LIST_BUFFER_INDICES
        && !memcmp(list_pack_expected.indices, list_pack_actual.indices, actual->edi * sizeof(list_pack_actual.indices[0]));
    list_pack_mismatch = !state || !vertices || !indices;
    if (list_pack_mismatch) {
        fprintf(report, "lifted_list_pack_values vertices=%u/%u indices=%u/%u status=%04x/%04x tags=%02x/%02x\n",
            expected->ecx, actual->ecx, expected->edi, actual->edi,
            expected->fpu_sw, actual->fpu_sw, expected->fpu_valid, actual->fpu_valid);
        if (!vertices && actual->ecx <= LIST_BUFFER_VERTICES) {
            for (unsigned i = 0; i < actual->ecx; ++i) {
                if (memcmp(list_pack_expected.vertices[i], list_pack_actual.vertices[i], sizeof(list_pack_actual.vertices[i]))) {
                    uint32_t lifted[8], reference[8];
                    memcpy(lifted, list_pack_expected.vertices[i], sizeof(lifted));
                    memcpy(reference, list_pack_actual.vertices[i], sizeof(reference));
                    for (unsigned word = 0; word < 8; ++word) {
                        if (lifted[word] != reference[word]) {
                            fprintf(report, "lifted_list_pack_vertex index=%u word=%u actual=%08" PRIx32
                                " reference=%08" PRIx32 "\n", i, word, lifted[word], reference[word]);
                        }
                    }
                    break;
                }
            }
        }
    }
    if (list_pack_mismatch || ++list_pack_checked == LIST_PACK_CHECKS) {
        fprintf(report, "lifted_list_pack_verify=%s checked=%u state=%u vertices=%u indices=%u pc=%08" PRIx32 "\n",
            list_pack_mismatch ? "fail" : "pass", list_pack_checked, state, vertices, indices, expected->eip);
    }
}
#endif

#if VITA_GOG_RACE_PLAY
enum { FLOAT_FORMAT_STRING_RETURN = 0x004a1e03, FLOAT_FORMAT_STREAM_RETURN = 0x004a62a2, FORMAT_BLOCKS = 4096 };

static bool run_float_format(CPU *cpu, RaceTickBridge bridge, void *user, bool *error)
{
    if (format_failed || cpu->fpu_valid || arm_execution()->call_depth > CALL_DEPTH - 16
        || (!format_native && format_checked >= FORMAT_CHECKS)) return false;

    const uint32_t sp = cpu->esp;
    uint32_t args[6];
    race_tick_read(sp, args, sizeof(args));
    const uint32_t output = args[2], return_pc = args[0];
    if ((return_pc != FLOAT_FORMAT_STRING_RETURN && return_pc != FLOAT_FORMAT_STREAM_RETURN)
        || args[3] != 'f' || args[4] != 0 || sp < FORMAT_STACK_BYTES
        || output < sp || output - sp < sizeof(args)
        || sp - FORMAT_STACK_BYTES < race_tick_stack_memory.start || output < race_tick_stack_memory.start
        || !race_tick_scalar_address(sp - FORMAT_STACK_BYTES, FORMAT_STACK_BYTES)
        || !race_tick_scalar_address(output, FORMAT_OUTPUT_BYTES)) return false;
    uint64_t input;
    race_tick_read(args[1], &input, sizeof(input));
    const unsigned exponent = (input >> 52) & 2047;
    const bool zero = (input & UINT64_C(0x7fffffffffffffff)) == 0;
    if (!zero && (exponent < 943 || exponent > 1103)) return false;

    // 09.84: whole numbers ("%.0f", the speed display) in C. The CRT works on 17 digits, which tell every double from the next half,
    // so it rounds exactly like this. The first 64 texts and results are compared with the CRT code below (1.9 ms per call).
    enum { TEXT_CHECKS = 64 };
    char text[24] = {0};
    unsigned text_bytes = 0;
    double value;
    memcpy(&value, &input, sizeof(value));
    if (value >= 0 && !(input >> 63) && value < 1e15) {
        uint64_t whole = (uint64_t)value;
        if (value - (double)whole >= 0.5) ++whole;
        char digits[20];
        unsigned count = 0;
        do digits[count++] = (char)('0' + whole % 10); while (whole /= 10);
        while (count) text[text_bytes++] = digits[--count];
        text[text_bytes++] = 0;
    }
    if (text_bytes && format_text_checked == TEXT_CHECKS && !format_text_failed) {
        race_tick_write(output, text, text_bytes);
        cpu->eax = format_text_buffer ? output : format_text_result;
        race_tick_ret(cpu, 0);
        return true;
    }

    uint8_t stack_before[FORMAT_STACK_BYTES], output_before[FORMAT_OUTPUT_BYTES], output_expected[FORMAT_OUTPUT_BYTES];
    const uint32_t stack = sp - FORMAT_STACK_BYTES;
    race_tick_read(stack, stack_before, sizeof(stack_before));
    race_tick_read(output, output_before, sizeof(output_before));
    CPU trial = *cpu;
    const unsigned entry_depth = arm_execution()->call_depth;
    const bool saved_inline = race_tick_inline_memory;
    format_guard.stack = stack;
    format_guard.output = output;
    format_guard.active = true;
    format_guard.failed = false;
    race_tick_inline_memory = false;

    TickFunctions *profile = tick_functions;
    const bool sampling = tick_sampling;
    tick_functions = NULL;
    tick_sampling = false;
    const uint64_t start = sceKernelGetProcessTimeWide();
    for (unsigned blocks = 0; blocks < FORMAT_BLOCKS && !format_guard.failed && trial.eip != return_pc; ++blocks) {
        if (arm_execution()->call_depth > entry_depth && trial.eip == arm_execution()->return_address[arm_execution()->call_depth - 1]) --arm_execution()->call_depth;
        if (!step_block(&trial)) break;
    }
    const uint64_t native_us = sceKernelGetProcessTimeWide() - start;

    tick_functions = profile;
    tick_sampling = sampling;
    format_guard.active = false;
    race_tick_inline_memory = saved_inline;
    arm_execution()->call_depth = entry_depth;
    const bool complete = !format_guard.failed && trial.eip == return_pc && trial.esp == sp + 4
        && trial.ebx == cpu->ebx && trial.esi == cpu->esi && trial.edi == cpu->edi && trial.ebp == cpu->ebp
        && !trial.fpu_valid;
    if (complete && format_checked >= FORMAT_CHECKS) {
        if (text_bytes && !format_text_failed && format_text_checked < TEXT_CHECKS) {
            char actual[sizeof(text)];
            race_tick_read(output, actual, text_bytes);
            // The CRT returns a status or the buffer itself.
            if (!format_text_checked) {
                format_text_buffer = trial.eax == output;
                format_text_result = trial.eax;
            }
            format_text_failed = memcmp(actual, text, text_bytes) || trial.eax != (format_text_buffer ? output : format_text_result);
            if (format_text_failed || ++format_text_checked == TEXT_CHECKS)
                fprintf(report, "race_float_text_verify=%s checked=%u text=%s actual=%.*s result=%08" PRIx32 "\n",
                    format_text_failed ? "FAIL" : "PASS", format_text_checked, text, (int)text_bytes - 1, actual, trial.eax);
        }
        *cpu = trial;
        if (format_benchmark) fprintf(report, "race_float_format mode=arm elapsed_us=%" PRIu64 "\n", native_us);
        return true;
    }
    if (complete) race_tick_read(output, output_expected, sizeof(output_expected));
    race_tick_write(stack, stack_before, sizeof(stack_before));
    race_tick_write(output, output_before, sizeof(output_before));
    if (!complete) {
        static unsigned noted;
        if (format_benchmark && noted < 4) {
            ++noted;
            fprintf(report, "race_float_format_fallback pc=%08" PRIx32 " guard=%u format=%c precision=%u\n",
                trial.eip, format_guard.failed, (int)args[3], args[4]);
        }
        return false;
    }

    const uint64_t reference_started = sceKernelGetProcessTimeWide();
    if (!transfer(cpu, true) || !bridge(guest, user, FLOAT_FORMAT, return_pc) || !transfer(cpu, false)) {
        *error = true;
        return true;
    }
    cpu->eip = return_pc;
    const uint64_t reference_us = sceKernelGetProcessTimeWide() - reference_started;
    uint8_t actual[FORMAT_OUTPUT_BYTES];
    race_tick_read(output, actual, sizeof(actual));
    format_failed = memcmp(output_expected, actual, sizeof(actual)) != 0
        || trial.esp != cpu->esp || trial.ebx != cpu->ebx || trial.edi != cpu->edi || trial.esi != cpu->esi
        || trial.ebp != cpu->ebp || trial.fpu_valid != cpu->fpu_valid || race_tick_status(&trial) != race_tick_status(cpu);
    if (format_benchmark || format_failed || format_checked + 1 == FORMAT_CHECKS) {
        fprintf(report, "race_float_format_verify=%s checked=%u format=%c precision=%u arm_us=%" PRIu64
            " unicorn_us=%" PRIu64 "\n", format_failed ? "FAIL" : "PASS", format_checked + 1,
            (int)args[3], args[4], native_us, reference_us);
    }
    if (!format_failed) ++format_checked;
    return true;
}

void race_tick_cost_report(void)
{
    tick_cost_report_written = true;
    for (unsigned w = 0; w < sizeof(tick_function_windows) / sizeof(*tick_function_windows); ++w) {
        const TickFunctions *window = &tick_function_windows[w];
        if (!window->ticks) continue;
        fprintf(report, "tick_functions window=%s ticks=%u unfinished=%u elapsed_us=%" PRIu64
            " overflow_us=%" PRIu64 "\n", tick_cost_windows[w], window->ticks,
            window->unfinished, window->elapsed, window->overflow);
        for (unsigned i = 0; i < TICK_FUNCTION_BUCKETS; ++i) {
            const TickFunction *function = &window->functions[i];
            if (!function->pc) continue;
            fprintf(report, "tick_function window=%s pc=%08" PRIx32 " calls=%u inclusive_us=%" PRIu64
                " exclusive_us=%" PRIu64 " bridge_us=%" PRIu64 "\n", tick_cost_windows[w], function->pc,
                function->cost.calls, function->cost.inclusive, function->cost.exclusive, function->bridge);
        }
    }
    for (unsigned w = 0; w < sizeof(tick_costs) / sizeof(*tick_costs); ++w) {
        const TickCosts *window = &tick_costs[w];
        if (!window->ticks) continue;
        const char *name = tick_cost_windows[w];
        fprintf(report, "tick_cost_window=%s ticks=%u incomplete=%u nesting_overflow=%u elapsed_us=%" PRIu64 "\n",
            name, window->ticks, window->incomplete, window->nesting_overflow, window->elapsed);
        for (unsigned i = 0; i < TICK_COST_SITES; ++i) {
            const TickCost *cost = &window->sites[i];
            fprintf(report, "tick_cost window=%s function=%s calls=%u inclusive_us=%" PRIu64
                " exclusive_us=%" PRIu64 "\n",
                name, tick_cost_sites[i].name, cost->calls, cost->inclusive, cost->exclusive);
        }
    }
}

static unsigned tick_cost_site(uint32_t pc)
{
    switch (pc) {
        case VEHICLE_CONTROL: return 0;
        case VEHICLE_PHYSICS: return 1;
        case GROUND_CONTACT: return 2;
        case 0x004772f0: return 3;
        case 0x0044acb0: return 4;
        case 0x0046b430: return 5;
        case 0x0046af20: return 6;
        case 0x0044ed80: return 7;
        case 0x0047ffb0: return 8;
        case 0x0046ecd0: return 9;
        case 0x0042f8c0: return 10;
        case 0x004439f0: return 11;
        case 0x00481c30: return 12;
        case 0x00470610: return 13;
        case 0x00471760: return 14;
        case 0x00472a50: return 15;
        default: return TICK_COST_SITES;
    }
}

static void tick_cost_sample(const CPU *cpu, TickCosts *cost, TickSpan spans[TICK_COST_DEPTH], unsigned *count)
{
    if (*count && cpu->eip == spans[*count - 1].resume && cpu->esp == spans[*count - 1].stack + 4) {
        const TickSpan span = spans[--*count];
        const uint64_t us = sceKernelGetProcessTimeWide() - span.began;
        TickCost *site = &cost->sites[span.site];
        site->inclusive += us;
        site->exclusive += us - span.children;
        ++site->calls;
        if (*count) spans[*count - 1].children += us;
    }
    const unsigned site = tick_cost_site(cpu->eip);
    if (site == TICK_COST_SITES || !arm_execution()->call_depth || rd32(cpu->esp) != arm_execution()->return_address[arm_execution()->call_depth - 1]) return;
    if (*count == TICK_COST_DEPTH) {
        ++cost->nesting_overflow;
        return;
    }
    spans[(*count)++] = (TickSpan){.began = sceKernelGetProcessTimeWide(), .resume = arm_execution()->return_address[arm_execution()->call_depth - 1],
        .stack = cpu->esp, .site = site};
}

static bool prepare_race_hud_map(uint32_t judge, HudMapBatch *batch)
{
    if (!race_tick_mapped_read(judge, 0x1c0) || (rd32(judge + 8) & 0x2f) != 1) return false;
    const unsigned count = rd32(judge + 0x1bc);
    const uint32_t scores = rd32(HUD_SCORE_ARRAY);
    const uint32_t local1 = rd32(LOCAL_SCORE_REF), local2 = rd32(HUD_LOCAL_SCORE_2);
    const unsigned local_count = rd32(HUD_LOCAL_COUNT);
    if (!count || count > HUD_MAP_LIMIT || (local_count != 1 && local_count != 2)
        || !race_tick_mapped_read(scores, count * HUD_SCORE_STRIDE)) return false;

    batch->used = 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t score = scores + i * HUD_SCORE_STRIDE;
        const uint32_t actor = rd32(score + HUD_SCORE_ACTOR);
        if (!actor || !race_tick_mapped_read(actor, 0x68)) return false;
        const unsigned id = rd16(actor + 4);
        if (id >= HUD_MAP_LIMIT) return false;
        const int16_t place = rd16(score + HUD_SCORE_PLACE);
        const bool local = score == local1 || score == local2;
        int32_t value = -9999;
        if (!(rd32(actor + 0x60) & 0x5000) && !(rd32(actor + 0x64) & 0x02000000)
            && place > 0 && (!local || local_count == 2)) value = local ? -place : place;
        memcpy(batch->position[id], race_tick_mapped_read(actor + HUD_ACTOR_POSITION, 12), 12);
        batch->value[id] = value;
        batch->used |= UINT32_C(1) << id;
    }
    return true;
}

static bool use_race_hud_map(const HudMapBatch *batch, bool compare)
{
    uint32_t (*positions)[3] = race_tick_mapped_write(HUD_MAP_POSITIONS, sizeof(batch->position));
    int32_t *values = race_tick_mapped_write(HUD_MAP_VALUES, sizeof(batch->value));
    if (!positions || !values) return false;
    for (uint32_t remaining = batch->used; remaining; remaining &= remaining - 1) {
        const unsigned id = __builtin_ctz(remaining);
        if (compare) {
            if (values[id] != batch->value[id] || memcmp(positions[id], batch->position[id], 12))
                return false;
        } else {
            values[id] = batch->value[id];
            memcpy(positions[id], batch->position[id], 12);
        }
    }
    return true;
}

#if VITA_GOG_RACE_PLAY
// 11.68: the points of the course line on the minimap from minimap_points.c in place of swrSpline_CollectNearbyPoints. The first
// MINIMAP_CHECKS pictures of every race, and one in MINIMAP_CHECK_EVERY later, run the original as well and compare the points.
// Marker minimap-points-old: the original in every picture, as until 11.67.
enum { MINIMAP_CHECKS = 8, MINIMAP_CHECK_EVERY = 1024 };

// True: done, the call has returned.
static bool run_minimap_points(CPU *cpu)
{
    minimap.pending = false;
    if (minimap.off || minimap.failed || cpu->fpu_valid || cpu->fpu_top || (arm_execution()->x87_control & 0x0f00) != 0x0200
        || (x87_native_exceptions && (arm_execution()->x87_sticky & FP_EXCEPTION_PENDING))) return false;
    const uint32_t *args = race_tick_mapped_stack(cpu->esp, 7 * sizeof(*args));
    if (!args || args[0] != HUD_SPLINE_SAMPLE_RETURN || args[4] != HUD_SPLINE_SAMPLE_LIMIT) return false;
    const uint32_t *line = race_tick_mapped_read(args[1], 4 * sizeof(*line));
    const float *centre = race_tick_mapped_read(args[2], sizeof(float[2]));
    void *out = race_tick_mapped_stack(args[5], sizeof(minimap.points));
    if (!line || !centre || !out || (line[0] & 0xffff) != 1 || line[1] - 1 >= MINIMAP_NODES) return false;
    const MinimapLine course = {
        .nodes = race_tick_mapped_read(line[3], line[1] * sizeof(*course.nodes)), .count = line[1],
        // Three tables per line type (point, direction, curvature), type 0 first.
        .basis = race_tick_mapped_read(HUD_SPLINE_BASIS + 3 * MINIMAP_BASIS_BYTES, MINIMAP_BASIS_BYTES), .cut = rd32(HUD_SPLINE_MODE),
    };
    if (!course.nodes || !course.basis) return false;
    float range, density;
    memcpy(&range, args + 3, sizeof(range));
    memcpy(&density, args + 6, sizeof(density));
    if (minimap.load != race_drive_load_count()) {
        minimap.load = race_drive_load_count();
        minimap.load_checks = 0;
    }
    const bool compare = minimap.load_checks < MINIMAP_CHECKS || ++minimap.since >= MINIMAP_CHECK_EVERY;
    minimap.found = minimap_points_collect(&course, centre, range, density, HUD_SPLINE_SAMPLE_LIMIT, compare ? minimap.points : out);
    if (minimap_counts.stale) {
        fprintf(report, "minimap_points_verify=FAIL reason=stale load=%u pictures=%u\n", minimap.load, minimap_counts.pictures);
        minimap.failed = true;
        return false;
    }
    if (minimap.found < 0) return false;
    if (compare) {
        minimap.pending = true;
        minimap.stack = cpu->esp + 4;
        minimap.out = args[5];
        return false;
    }
    cpu->eax = (uint32_t)minimap.found;
    race_tick_ret(cpu, 0);
    return true;
}

// The original has returned from the same call.
static void check_minimap_points(const CPU *cpu)
{
    minimap.pending = false;
    minimap.since = 0;
    const unsigned stored = minimap.found > HUD_SPLINE_SAMPLE_LIMIT ? HUD_SPLINE_SAMPLE_LIMIT : (unsigned)minimap.found;
    const void *points = stored ? race_tick_mapped_stack(minimap.out, stored * sizeof(*minimap.points)) : NULL;
    ++minimap.compared;
    minimap.failed = cpu->eax != (uint32_t)minimap.found
        || (stored && (!points || memcmp(points, minimap.points, stored * sizeof(*minimap.points))));
    if (minimap.failed || ++minimap.load_checks == MINIMAP_CHECKS)
        fprintf(report, "minimap_points_verify=%s load=%u checked=%u points=%d original=%" PRIu32 "\n", minimap.failed ? "FAIL" : "PASS",
            minimap.load, minimap.load_checks, minimap.found, cpu->eax);
}

// 11.96: the moving parts of all models from model_animation.c in place of swrModel_UpdateAnimations, in the menus and in the race. The
// first ANIMATION_CHECKS pictures of every load and menu screen, and one in ANIMATION_CHECK_EVERY later, run the original as well and
// compare every byte. Marker model-animation-old: the original in every picture, as until 11.95.
enum { ANIMATION_CHECKS = 8, ANIMATION_CHECK_EVERY = 1024, ANIMATION_LIST = 0xe9edc0, ANIMATION_COUNT = 0x50b5ec,
    ANIMATION_SPEED = 0x4b7fa8, ANIMATION_STEP = 0xe22a40, ANIMATION_REPORT = 1024 };

// The heap of the game grows in pieces that follow each other in host memory: what crosses two of them is still in one piece.
const void *model_animation_read(uint32_t address, size_t bytes)
{
    const void *const data = race_tick_mapped_read(address, bytes);
#if VITA_GOG_WORLD_CULL
    if (!data) return scene_arena_resolve(address, bytes);
#endif
    return data;
}

void *model_animation_write(uint32_t address, size_t bytes)
{
    void *const data = race_tick_mapped_write(address, bytes);  // notes the pages in any case
#if VITA_GOG_WORLD_CULL
    if (!data) return scene_arena_resolve(address, bytes);
#endif
    return data;
}

static void model_animation_report(void)
{
    const ModelAnimationCounts *const c = &model_animation_counts;
    fprintf(report, "model_animations=%s screen=%" PRId32 " calls=%u updated=%u turned=%u declined=%u slow_sines=%u compared=%u"
        " own_calls=%u own_us=%" PRIu64 " old_calls=%u old_us=%" PRIu64 "\n",
        animation.off ? "original" : animation.failed ? "failed" : "own", hangar_screen, c->calls, c->updated, c->turned,
        animation.declined, c->slow, animation.compared, animation.own_calls,
        animation.own_us, animation.old_calls, animation.old_us);
}

// The pieces of the call one behind the other: into `kept`, or back from there. Returns their size; kept NULL: only that.
static size_t copy_animation_pieces(uint8_t *kept, bool back)
{
    size_t at = 0;
    for (unsigned i = 0; i < model_animations_pieces(); ++i) {
        size_t bytes;
        void *const piece = model_animations_piece(i, &bytes);
        if (!piece) continue;
        if (kept) memcpy(back ? piece : kept + at, back ? kept + at : piece, bytes);
        at += bytes;
    }
    return at;
}

// True: done, the call has returned.
static bool run_model_animations(CPU *cpu)
{
    if (animation.pending) {  // the call before did not come back to its place
        free(animation.kept);
        animation.kept = NULL;
        animation.pending = false;
    }
    animation.timing = false;
    const uint32_t *const stack = race_tick_mapped_stack(cpu->esp, sizeof(*stack));
    if (!stack || *stack != MENU_ANIMATION_RETURN) return false;
    animation.stack = cpu->esp + 4;
    animation.began = diagnostic_clock();
    if (animation.off || animation.failed || cpu->fpu_valid || cpu->fpu_top || (arm_execution()->x87_control & 0x0f00) != 0x0200
        || (x87_native_exceptions && (arm_execution()->x87_sticky & FP_EXCEPTION_PENDING))) {
        animation.timing = animation.began != 0;
        return false;
    }
    ModelAnimations all = {.count = rd32(ANIMATION_COUNT),
        .list = race_tick_mapped_read(ANIMATION_LIST, MODEL_ANIMATIONS * sizeof(*all.list))};
    const void *const step = race_tick_mapped_read(ANIMATION_STEP, sizeof(all.step));
    const void *const speed = race_tick_mapped_read(ANIMATION_SPEED, sizeof(all.speed));
    if (all.list && step && speed) {
        memcpy(&all.step, step, sizeof(all.step));
        memcpy(&all.speed, speed, sizeof(all.speed));
    }
    if (!all.list || !step || !speed || !model_animations_prepare(&all)) {
        ++animation.declined;
        animation.timing = animation.began != 0;
        return false;
    }
    if (animation.load != race_drive_load_count() || animation.screen != hangar_screen) {
        animation.load = race_drive_load_count();
        animation.screen = hangar_screen;
        animation.load_checks = 0;
    }
    if (animation.load_checks < ANIMATION_CHECKS || ++animation.since >= ANIMATION_CHECK_EVERY) {
        const size_t bytes = copy_animation_pieces(NULL, false);
        if (!bytes || !(animation.kept = malloc(2 * bytes))) return false;
        copy_animation_pieces(animation.kept, false);
        model_animations_run();
        copy_animation_pieces(animation.kept + bytes, false);
        copy_animation_pieces(animation.kept, true);
        animation.pending = true;
        return false;
    }
    model_animations_run();
    if (animation.began) {
        ++animation.own_calls;
        animation.own_us += diagnostic_clock() - animation.began;
        if (!(animation.own_calls % ANIMATION_REPORT)) model_animation_report();
    }
    cpu->eax = all.count;
    race_tick_ret(cpu, 0);
    return true;
}

// The original has returned from the same call.
static void check_model_animations(void)
{
    if (animation.timing) {
        animation.timing = false;
        animation.old_us += diagnostic_clock() - animation.began;
        if (!(++animation.old_calls % ANIMATION_REPORT)) model_animation_report();
    }
    if (!animation.pending) return;
    animation.pending = false;
    animation.since = 0;
    ++animation.compared;
    const uint8_t *own = animation.kept + copy_animation_pieces(NULL, false);
    int wrong = -1;
    for (unsigned i = 0; i < model_animations_pieces() && wrong < 0; ++i) {
        size_t bytes;
        const void *const piece = model_animations_piece(i, &bytes);
        if (!piece) continue;
        if (memcmp(piece, own, bytes)) wrong = (int)i;
        own += bytes;
    }
    free(animation.kept);
    animation.kept = NULL;
    animation.failed = wrong >= 0;
    if (animation.failed || ++animation.load_checks == ANIMATION_CHECKS)
        fprintf(report, "model_animation_verify=%s load=%u screen=%" PRId32 " checked=%u pieces=%u wrong=%d\n",
            animation.failed ? "FAIL" : "PASS", animation.load, hangar_screen, animation.load_checks, model_animations_pieces(), wrong);
}

// 11.71: the dots of the minimap from minimap_dots_course and minimap_dots_add in place of 0x45f9f6 to 0x45fdf1, on all courses and in
// both map sizes. Until 11.70 that part ran in the old translation, behind the call of the points. Compared as the points are.
// Marker minimap-dots-old: the original in every picture.
static bool prepare_minimap_dots(const CPU *cpu)
{
    enum { VIEW = 0x18, CENTRE = 0x48, POINTS = 0x60, JUDGE = 0x654, FRAME = JUDGE + 4 };  // the function's own stack
    enum { AXIS = 0xa4, START = 0xd4, SCALE = 0x124, SMALL_SCALE = 2, RACERS = 0x1bc, JUDGE_BYTES = 0x1c0 };
    enum { FLAGS_AT = 8, IN_USE = 1, HIDDEN = 2, COURSE = 0, START_LINE = 1, OPPONENT = 2, OPPONENT_LARGE = 3, PLAYER = 4 };
    MinimapDots *const dots = &minimap_dots.dots;
    const uint8_t *frame = race_tick_mapped_stack(cpu->esp + 6 * sizeof(uint32_t), FRAME);  // behind the arguments of the call
    if (!frame) return false;
    uint32_t judge;
    memcpy(&judge, frame + JUDGE, sizeof(judge));
    const uint32_t scores = rd32(HUD_SCORE_ARRAY), local = rd32(LOCAL_SCORE_REF);
    if (!race_tick_mapped_read(judge, JUDGE_BYTES)) return false;
    const int32_t sampled = (int32_t)cpu->eax, listed = (int32_t)rd32(judge + RACERS);
    const unsigned samples = sampled < 0 ? 0 : sampled > HUD_SPLINE_SAMPLE_LIMIT ? HUD_SPLINE_SAMPLE_LIMIT : (unsigned)sampled;
    const unsigned racers = listed < 0 ? 0 : (unsigned)listed;
    minimap_dots.first = dots->count = rd32(MINIMAP_DOT_COUNT);
    if (dots->count > MINIMAP_DOTS || racers > HUD_MAP_LIMIT || (racers && !race_tick_mapped_read(scores, racers * HUD_SCORE_STRIDE))
        || (local && !race_tick_mapped_read(local, HUD_SCORE_STRIDE))) return false;
    MinimapView view;
    memcpy(&view, frame + VIEW, offsetof(MinimapView, centre));
    memcpy(view.centre, frame + CENTRE, sizeof(view.centre));
    if (!minimap_dots_course(dots, &view, (const void *)(frame + POINTS), samples)) return false;

    const float *axis = race_tick_mapped_read(judge + AXIS, sizeof(float[2]));
    const float *start = race_tick_mapped_read(judge + START, sizeof(float[2]));
    for (int i = 0; i < 4; ++i) {
        const double t = (i - 1.5) * view.range * 0.05f;
        if (!minimap_dots_add(dots, &view, START_LINE, t * axis[0] + start[0] - view.centre[0], t * axis[1] + start[1] - view.centre[1],
            true)) return false;
    }
    const unsigned opponent = rd32(judge + SCALE) == SMALL_SCALE ? OPPONENT : OPPONENT_LARGE;
    for (unsigned i = 0; i <= racers; ++i) {
        const bool player = i == racers;
        const uint32_t score = player ? local : scores + i * HUD_SCORE_STRIDE;
        if (player ? !score : score == local) continue;
        const uint32_t flags = rd32(score + FLAGS_AT);
        if (!(flags & IN_USE) || (!player && (flags & HIDDEN))) continue;
        const float *at = race_tick_mapped_read(rd32(score + HUD_SCORE_ACTOR) + HUD_ACTOR_POSITION, sizeof(float[2]));
        if (!at || !minimap_dots_add(dots, &view, player ? PLAYER : opponent, (double)at[0] - view.centre[0],
            (double)at[1] - view.centre[1], false)) return false;
    }
    return true;
}

static void *minimap_dot_places(void **kinds, unsigned added)
{
    *kinds = race_tick_mapped_write(HUD_DOT_TYPE + minimap_dots.first, added);
    return race_tick_mapped_write(HUD_DOT_POSITION + minimap_dots.first * sizeof(*minimap_dots.dots.at),
        added * sizeof(*minimap_dots.dots.at));
}

// True: the dots are set, the game goes on behind them.
static bool run_minimap_dots(CPU *cpu)
{
    minimap_dots.pending = false;
    if (minimap_dots.off || minimap_dots.failed || cpu->fpu_valid || cpu->fpu_top || (arm_execution()->x87_control & 0x0f00) != 0x0200
        || (x87_native_exceptions && (arm_execution()->x87_sticky & FP_EXCEPTION_PENDING))) return false;
    const MinimapDots *const dots = &minimap_dots.dots;
    if (!prepare_minimap_dots(cpu)) {
        ++minimap_dots.refused;
        return false;
    }
    if (minimap_dots.load != race_drive_load_count()) {
        minimap_dots.load = race_drive_load_count();
        minimap_dots.load_checks = 0;
    }
    if (minimap_dots.load_checks < MINIMAP_CHECKS || ++minimap_dots.since >= MINIMAP_CHECK_EVERY) {
        minimap_dots.pending = true;
        return false;
    }
    const unsigned added = dots->count - minimap_dots.first;
    if (added) {
        void *kinds, *places = minimap_dot_places(&kinds, added);
        if (!places || !kinds) return false;
        memcpy(places, dots->at + minimap_dots.first, added * sizeof(*dots->at));
        memcpy(kinds, dots->kind + minimap_dots.first, added);
        wr32(MINIMAP_DOT_COUNT, dots->count);
    }
    ++minimap_dots.pictures;
    minimap_dots.drawn += added;
    cpu->esp += 6 * sizeof(uint32_t);
    cpu->eip = HUD_SUMMARY_FADE;
    return true;
}

// The original has returned from the race HUD of the same picture.
static void check_minimap_dots(void)
{
    const MinimapDots *const dots = &minimap_dots.dots;
    const unsigned added = dots->count - minimap_dots.first;
    void *kinds = NULL, *places = added ? minimap_dot_places(&kinds, added) : NULL;
    minimap_dots.pending = false;
    minimap_dots.since = 0;
    ++minimap_dots.compared;
    minimap_dots.failed = rd32(MINIMAP_DOT_COUNT) != dots->count
        || (added && (!places || !kinds || memcmp(places, dots->at + minimap_dots.first, added * sizeof(*dots->at))
            || memcmp(kinds, dots->kind + minimap_dots.first, added)));
    if (minimap_dots.failed || ++minimap_dots.load_checks == MINIMAP_CHECKS)
        fprintf(report, "minimap_dots_verify=%s load=%u checked=%u dots=%u original=%" PRIu32 "\n", minimap_dots.failed ? "FAIL" : "PASS",
            minimap_dots.load, minimap_dots.load_checks, dots->count, rd32(MINIMAP_DOT_COUNT));
}

static void spline_bridge_report(void)
{
    fprintf(report, "race_spline_bridge=%s native=%u compared=%u rejected=%u timed=%u own_us=%" PRIu64 " translated_us=%" PRIu64 "\n",
        spline_bridge.old ? "discarded" : "own", spline_bridge.native, spline_bridge.compared, spline_bridge.rejected,
        spline_bridge.timed, spline_bridge.own_us, spline_bridge.translated_us);
}

static void minimap_report(void)
{
    const MinimapCounts *c = &minimap_counts;
    fprintf(report, "minimap_dots=%s pictures=%u dots=%u refused=%u compared=%u\n", minimap_dots.off ? "original"
        : minimap_dots.failed ? "failed" : "own", minimap_dots.pictures, minimap_dots.drawn, minimap_dots.refused, minimap_dots.compared);
    fprintf(report, "minimap_points=%s pictures=%u points=%u pieces=%u built=%u checked=%u stale=%u refused=%u compared=%u\n",
        minimap.off ? "original" : minimap.failed ? "failed" : "kept", c->pictures, c->points, c->pieces, c->built, c->checked, c->stale,
        c->refused, minimap.compared);
}
#else
static void model_animation_report(void) {}
static void minimap_report(void) {}
static void spline_bridge_report(void) {}
#endif

static unsigned select_race_hud_sprites(CPU *cpu)
{
    const unsigned count = rd32(SPRITE_COUNT), first = cpu->esi + 1;
    if (!first || first >= count || count > HUD_SPRITE_LIMIT || (cpu->ebx != 1 && cpu->ebx != 2 && cpu->ebx != 0x800)
        || cpu->edi != SPRITE_ARRAY + cpu->esi * HUD_SPRITE_WORDS * sizeof(uint32_t)) return 0;
    const uint32_t (*sprites)[HUD_SPRITE_WORDS] = race_tick_mapped_read(SPRITE_ARRAY, count * sizeof(*sprites));
    if (!sprites) return 0;

    const unsigned visible = SPRITE_VISIBLE | cpu->ebx;
    unsigned next = first;
    while (next < count && (sprites[next][HUD_SPRITE_FLAGS] & visible) != visible) ++next;
    // The original return block advances both cursors and tests the end.
    cpu->esi = next - 1;
    cpu->edi = SPRITE_ARRAY + cpu->esi * sizeof(*sprites);
    return next - first;
}

// What the original left behind for a call that spline_matrix_recompiled has calculated before, without status word and flags.
static bool spline_call_differs(const CPU *cpu, const SplineMatrixCall *expected)
{
    const void *cursor = race_tick_mapped_read(expected->params[1], sizeof(expected->cursor));
    const void *matrix = race_tick_mapped_read(expected->params[2], sizeof(expected->matrix));
    return !cursor || !matrix || memcmp(cursor, expected->cursor, sizeof(expected->cursor))
        || memcmp(matrix, expected->matrix, sizeof(expected->matrix))
        || cpu->eax != expected->eax || cpu->ecx != expected->ecx || cpu->edx != expected->edx;
}

static void verify_spline_call(CPU *cpu, SplineShadow *shadow)
{
    const SplineMatrixCall *expected = &shadow->call;
    if (!shadow->active || cpu->eip != expected->params[0] || cpu->esp != expected->stack + 4) return;
    shadow->active = false;
    const unsigned path = expected->path, variant = expected->variant;
    spline_failed[variant][path] = spline_call_differs(cpu, expected)
        || race_tick_status(cpu) != expected->status || cpu->fpu_valid
        || ((eflags_pack(cpu) ^ expected->flags) & FLAGS);
    finish_initial_tick_check(&initial_checks.spline);
    if (spline_failed[variant][path] || ++spline_checked[variant][path] == SPLINE_CHECKS) {
        fprintf(report, "race_spline_verify=%s path=%u variant=%u calls=%u\n",
            spline_failed[variant][path] ? "FAIL" : "PASS", path, variant, spline_checked[variant][path]);
    }
}

typedef struct {
    CPU result;
    uint32_t stack, scratch[7];
    bool checking;
} VectorLengthShadow;

static void verify_vector_length(CPU *cpu, VectorLengthShadow *shadow)
{
    CPU *wanted = &shadow->result;
    if (!shadow->checking || cpu->eip != wanted->eip || cpu->esp != wanted->esp) return;
    shadow->checking = false;
    const void *scratch = race_tick_mapped_stack(shadow->stack - 20, sizeof(shadow->scratch));
    const bool output = cpu->fpu_valid == wanted->fpu_valid && cpu->fpu_top == wanted->fpu_top
        && cpu->st[cpu->fpu_top] == wanted->st[wanted->fpu_top] && cpu->fpu_sw == wanted->fpu_sw;
    const bool registers = cpu->eax == wanted->eax && cpu->edx == wanted->edx && cpu->ecx == wanted->ecx
        && cpu->ebx == wanted->ebx && cpu->ebp == wanted->ebp && cpu->esi == wanted->esi && cpu->edi == wanted->edi
        && !((eflags_pack(cpu) ^ eflags_pack(wanted)) & FLAGS);
    const bool stores = scratch && !memcmp(scratch, shadow->scratch, sizeof(shadow->scratch));
    if (!(output && registers && stores)) {
        vector_length_failed = true;
        fprintf(report, "vector_length_verify=FAIL checked=%u value=%u registers=%u stack=%u\n",
            vector_length_checked, output, registers, stores);
    } else if (++vector_length_checked == VECTOR_LENGTH_CHECKS) {
        fprintf(report, "vector_length_verify=PASS checked=%u\n", vector_length_checked);
    }
}

static bool run_vector_length(CPU *cpu, VectorLengthShadow *shadow)
{
    if (shadow->checking || cpu->fpu_valid || (arm_execution()->x87_control & 0x0f00) != 0x0200
        || (x87_native_exceptions && (arm_execution()->x87_sticky & FP_EXCEPTION_PENDING))) return false;
    const uint32_t sp = cpu->esp;
    const uint32_t *call = race_tick_mapped_stack(sp, 2 * sizeof(*call));
    if (!call || sp < 32 || (sp & 3) || (call[1] >= sp - 31 && call[1] < sp + 8)) return false;
    uint32_t *stack = race_tick_mapped_stack(sp - 20, sizeof(shadow->scratch));
    const void *stream = race_tick_mapped_read(call[1], sizeof(float[3]));
    if (!stack || !stream) return false;
    float point[3];
    memcpy(point, stream, sizeof(point));
    for (unsigned i = 0; i < 3; ++i) {
        const float absolute = fabsf(point[i]);
        if (absolute != 0 && !(absolute >= 0x1p-30f && absolute <= 0x1p20f)) return false;
    }
    const double x = point[0], y = point[1], z = point[2];
    const float squared = (float)((y * y + z * z) + x * x);
    const float length = (float)sqrt((double)squared);
    uint32_t y_bits, z_bits;
    memcpy(&y_bits, &point[1], sizeof(y_bits));
    memcpy(&z_bits, &point[2], sizeof(z_bits));

    // This reproduces both cdecl functions, including their writes below ESP and their original caller scratch.
    shadow->stack = sp;
    shadow->scratch[1] = cpu->ebp;
    shadow->scratch[2] = VECTOR_LENGTH + 0x3c; // Return from the x87 square-root wrapper.
    shadow->scratch[4] = z_bits;
    shadow->scratch[5] = call[0];
    shadow->scratch[6] = y_bits;
    memcpy(&shadow->scratch[0], &length, sizeof(length));
    memcpy(&shadow->scratch[3], &squared, sizeof(squared));

    CPU *result = &shadow->result;
    *result = *cpu;
    result->eip = call[0];
    result->eax = call[1];
    result->edx = result->ecx = z_bits;
    result->esp = sp + 4;
    flags_add32(result, sp - 8, 4);
    fpush(result, length);
    if (vector_length_checked < VECTOR_LENGTH_CHECKS) {
        shadow->checking = true;
        return false;
    }
    memcpy(stack, shadow->scratch, sizeof(shadow->scratch));
    *cpu = *result;
    ++vector_length_native;
    return true;
}

static bool run_spline_call(CPU *cpu, SplineShadow *shadow)
{
    if (shadow->active || cpu->fpu_valid || cpu->fpu_top || (arm_execution()->x87_control & 0x0f00) != 0x0200) return false;
    const uint64_t started = spline_measured ? sceKernelGetSystemTimeWide() : 0;
    SplineMatrixCall *candidate = &shadow->call;
    *candidate = (SplineMatrixCall){.stack = cpu->esp, .status = race_tick_status(cpu),
        .flags = eflags_pack(cpu), .variant = spline_variant};
    const bool prepared = spline_matrix_recompiled(guest, candidate);
    if (started) spline_native_us += sceKernelGetSystemTimeWide() - started;
    if (!prepared || spline_failed[spline_variant][candidate->path]) {
        ++spline_rejected_calls;
        return false;
    }
    if (spline_checked[spline_variant][candidate->path] < SPLINE_CHECKS) {
        start_initial_tick_check(&initial_checks.spline);
        shadow->active = true;
        return false;
    }
    if (!spline_fast) return false;

    void *cursor = race_tick_mapped_write(candidate->params[1], sizeof(candidate->cursor));
    void *matrix = race_tick_mapped_write(candidate->params[2], sizeof(candidate->matrix));
    if (!cursor || !matrix) {
        ++spline_rejected_calls;
        return false;
    }
    memcpy(cursor, candidate->cursor, sizeof(candidate->cursor));
    memcpy(matrix, candidate->matrix, sizeof(candidate->matrix));
    cpu->eax = candidate->eax;
    cpu->ecx = candidate->ecx;
    cpu->edx = candidate->edx;
    cpu->fpu_sw = candidate->status & FP_COMPARE;
    eflags_unpack(cpu, candidate->flags);
    race_tick_ret(cpu, 0);
    ++spline_native_calls;
    spline_segment_calls += candidate->used_segment;
    return true;
}

// These addresses have host work before the generated block runs.
// Keep them external to generated same-page links as well.
#define DISPATCH_FIXED_SITES(SITE) \
    SITE(FTOL) \
    SITE(FLOAT_FORMAT) \
    SITE(PREVIEW_ALLOC) \
    SITE(VEHICLE_CONTROL) \
    SITE(VEHICLE_PHYSICS) \
    SITE(LOAD_SYSTEM_TEXTURE) \
    SITE(RACE_TEARDOWN) \
    SITE(GOG_RACE_LOAD) \
    SITE(MESH_GROUP_START) \
    SITE(BOUNDED_GROUP) \
    SITE(GROUP_RECORDS_END) \
    SITE(TRACK_RECORD_DRAW) \
    SITE(TRACK_BRANCH_CHILDREN) \
    SITE(TRACK_BRANCH_CHILD_RETURN) \
    SITE(BOUNDED_MESH) \
    SITE(GROUP_RECORDS) \
    SITE(POD_CONNECTION_VISUAL) \
    SITE(POD_NORMAL) \
    SITE(POD_NORMAL_RESUME) \
    SITE(POD_DEFORM_COPY) \
    SITE(POD_DEFORM_COPY_END) \
    SITE(POD_LOD_COMPARE) \
    SITE(PLAYER_CONTROL) \
    SITE(SPLINE_ENTRY) \
    SITE(SCENE_START) \
    SITE(SCENE_END) \
    SITE(DRAW_SPRITE_PASS) \
    SITE(HUD_SPRITE_DRAW_RETURN) \
    SITE(MINIMAP_UPDATE_RETURN) \
    SITE(PROJECT_VIEWPORT_SPRITES) \
    SITE(PROJECT_VIEWPORT_RETURN) \
    SITE(SPRITE_SET_VISIBLE) \
    SITE(HUD_SPRITES_RETURN) \
    SITE(TOP_SPRITES_RETURN) \
    SITE(DRAW_HUD_TEXT) \
    SITE(DRAW_TOP_TEXT) \
    SITE(DRAW_MINIMAP_DOTS) \
    SITE(GENERATE_RACE_HUD) \
    SITE(GENERATE_RACE_HUD_RETURN) \
    SITE(RESET_MAP_POSITION) \
    SITE(HUD_TIMER_LAYOUT_RETURN) \
    SITE(SCENE_CULL) \
    SITE(MENU_TREE) \
    SITE(MENU_DEFAULT_CALLBACK) \
    SITE(MENU_PRELUDE) \
    SITE(MENU_SHUTDOWN) \
    SITE(QUEUE_MESH) \
    SITE(DRAW_NODE) \
    SITE(DRAW_NODE_RETURN) \
    SITE(DRAW_MESH) \
    SITE(MESH_EMPTY_END) \
    SITE(MESH_FACE_DONE) \
    SITE(FLUSH_OPAQUE) \
    SITE(FLUSH_ALPHA) \
    SITE(TRANSFORM_PRIMARY) \
    SITE(TRANSFORM_SECONDARY) \
    SITE(MESH_FACE_LOOP) \
    SITE(HUD_HANDOFF) \
    SITE(VIEW_POSITION_WRITE) \
    SITE(LIST_START) \
    SITE(LIST_PACK) \
    SITE(LIST_RETURN_OPAQUE) \
    SITE(LIST_RETURN_ALPHA) \
    LOAD_PATHS_SITES(SITE)

enum { DISPATCH_CODE_BEGIN = 0x00400000, DISPATCH_CODE_END = 0x004b0000 };
static uint8_t dispatch_code_bits[(DISPATCH_CODE_END - DISPATCH_CODE_BEGIN) / 8];

static void set_dispatch_site(uint32_t address)
{
    const unsigned offset = address - DISPATCH_CODE_BEGIN;
    dispatch_code_bits[offset >> 3] |= 1u << (offset & 7);
}

static void init_dispatch_code_bits(void)
{
#define SET_DISPATCH_SITE(pc) \
    _Static_assert((uint32_t)(pc) >= DISPATCH_CODE_BEGIN && (uint32_t)(pc) < DISPATCH_CODE_END, "Host dispatch boundary"); \
    set_dispatch_site(pc);
    DISPATCH_FIXED_SITES(SET_DISPATCH_SITE)
#if VITA_GOG_COLLISION_LIVE
    SET_DISPATCH_SITE(COLLISION_TICK_ENTRY)
#endif
#undef SET_DISPATCH_SITE
}

bool race_tick_hud_output_audit(void)
{
    return audit_hud_output;
}

bool race_tick_hud_output_omit(void)
{
    return omit_hud_output;
}

bool race_tick_screen_hud_draw(void)
{
    return screen_hud_draw;
}

// Diagnostic (flicker watch, traced scenes only).
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
#define TRACE_SCENE_EVENT(kind, a, b, c) do { \
        if (world_cull_tracing()) world_cull_trace_event(kind, a, b, c); \
    } while (0)
#else
#define TRACE_SCENE_EVENT(kind, a, b, c) ((void)0)
#endif

#if VITA_GOG_WORLD_CULL
static bool prepare_scene_branch(const CPU *cpu, unsigned children, unsigned first, SceneBranchCheck *job)
{
    enum { VIEWPORT = 0x00e67c04, CHILD_PTR = 0x18, MASKS = 0x158,
        VISIBILITY_FLAGS = 4, FIRST_FLAGS_RETURN = 0x0044d8a9, SECOND_FLAGS_RETURN = 0x0044d8ba };
    if (!children || children > 512 || first > children || cpu->esp < 16
        || !cpu->edi || cpu->edi > UINT32_MAX - CHILD_PTR || (cpu->esp & 3)) return false;
    const uint32_t *array = race_tick_mapped_read(cpu->edi + CHILD_PTR, sizeof(*array));
    const uint32_t *viewport = race_tick_mapped_read(VIEWPORT, sizeof(*viewport));
    if (!array || !viewport || !*array || !*viewport || *viewport > UINT32_MAX - MASKS - 8) return false;
    const uint32_t *nodes = race_tick_mapped_read(*array, children * sizeof(*nodes));
    const uint32_t *masks = race_tick_mapped_read(*viewport + MASKS, 2 * sizeof(*masks));
    if (!nodes || !masks) return false;

    const uint32_t exact = masks[0], any = masks[1];
    const uint32_t stack = cpu->esp + 4; // Both original entry blocks pop one caller argument.
    *job = (SceneBranchCheck){.expected = *cpu, .children = children,
        .set_children = cpu->eip == TRACK_BRANCH_CHILDREN};
    CPU *next = &job->expected;
    next->esp = stack;
    unsigned index = first;
    for (; index < children; ++index) {
        const uint32_t node = nodes[index];
        next->edx = *array;
        next->esi = node;
        if (!node) continue;
        if (node > UINT32_MAX - VISIBILITY_FLAGS) return false;
        const uint32_t *flags = race_tick_mapped_read(node + VISIBILITY_FLAGS, sizeof(*flags));
        if (!flags) return false;
        next->ebx = exact;
        next->ecx = node;
        job->set_arguments = true;
        job->argument_words[0] = FIRST_FLAGS_RETURN;
        job->argument_words[1] = node;
        job->argument_words[2] = 2;
        if ((*flags & exact) != exact) continue;
        next->ecx = *viewport;
        job->argument_words[0] = SECOND_FLAGS_RETURN;
        if (!(*flags & any)) continue;
        next->eax = *flags;
        // The original restores the two arguments with ADD ESP, 8 before
        // TEST. The lifted TEST preserves the auxiliary flag from that ADD.
        flags_add(next, stack - 8, 8, 4);
        flags_logicz(next, *flags & any, 4);
        break;
    }
    next->ebp = index;
    job->skipped = index - first;
    if (index < children) next->eip = TRACK_BRANCH_DRAW_CHILD;
    else {
        next->eax = children;
        next->eip = TRACK_BRANCH_FINISH;
        flags_sub(next, index, children, 4);
    }
    return true;
}

bool race_tick_scene_arena_compare(void)
{
#if VITA_GOG_RACE_PLAY
    return scene_arena_compare;
#else
    return false;
#endif
}

void race_tick_scene_arena_replay(unsigned arm)
{
#if VITA_GOG_RACE_PLAY
    scene_arena_replay_arm = arm;
#else
    (void)arm;
#endif
}

bool race_tick_scene_branch_enabled(void)
{
    return scene_branch_native && !scene_branch_replay_disabled;
}

void race_tick_scene_branch_replay(bool enabled)
{
    scene_branch_replay_disabled = !enabled;
}

static bool run_scene_branch(CPU *cpu, unsigned children, unsigned first)
{
    if (scene_branch_failed || scene_branch_check.pending) return false;
    SceneBranchCheck job;
    if (!prepare_scene_branch(cpu, children, first, &job)) return false;
    uint32_t *bound = job.set_children
        ? race_tick_mapped_stack(job.expected.esp + 0x48, sizeof(*bound)) : NULL;
    uint32_t *args = job.set_arguments
        ? race_tick_mapped_stack(job.expected.esp - sizeof(job.argument_words), sizeof(job.argument_words)) : NULL;
    if ((job.set_children && !bound) || (job.set_arguments && !args)) return false;
    const unsigned finish = job.expected.eip == TRACK_BRANCH_FINISH;
    if (scene_branch_verified[finish] < SCENE_BRANCH_CHECKS) {
        job.pending = true;
        // The original generated block can link across the observation PC.
        // Keep links off only while this reference fragment is executing.
        job.linked_before = race_tick_flow_fast;
        race_tick_flow_fast = false;
        scene_branch_check = job;
        return false;
    }
    if (bound) *bound = children;
    if (args) memcpy(args, job.argument_words, sizeof(job.argument_words));
    *cpu = job.expected;
    ++scene_branch_calls;
    scene_branch_skipped += job.skipped;
    return true;
}

static void verify_scene_branch(CPU *cpu)
{
    SceneBranchCheck *job = &scene_branch_check;
    if (!job->pending || (cpu->eip != TRACK_BRANCH_DRAW_CHILD && cpu->eip != TRACK_BRANCH_FINISH)
        || cpu->esp != job->expected.esp) return;
    job->pending = false;
    race_tick_flow_fast = job->linked_before;
    CPU *expected = &job->expected;
    const unsigned finish = expected->eip == TRACK_BRANCH_FINISH;
    const uint32_t *bound = race_tick_mapped_stack(expected->esp + 0x48, sizeof(*bound));
    const uint32_t *args = job->set_arguments
        ? race_tick_mapped_stack(expected->esp - sizeof(job->argument_words), sizeof(job->argument_words)) : NULL;
    const bool memory = bound && *bound == job->children
        && (!job->set_arguments || (args && !memcmp(args, job->argument_words, sizeof(job->argument_words))));
    const bool registers = cpu->eip == expected->eip && cpu->eax == expected->eax && cpu->ecx == expected->ecx
        && cpu->edx == expected->edx && cpu->ebx == expected->ebx && cpu->ebp == expected->ebp
        && cpu->esi == expected->esi && cpu->edi == expected->edi
        && !((eflags_pack(cpu) ^ eflags_pack(expected)) & FLAGS)
        && cpu->fpu_valid == expected->fpu_valid && cpu->fpu_top == expected->fpu_top
        && cpu->fpu_sw == expected->fpu_sw && !memcmp(cpu->st, expected->st, sizeof(cpu->st));
    scene_branch_failed = !registers || !memory;
    if (scene_branch_failed) {
        fprintf(report, "scene_branch_first_difference actual_expected"
            " eax=%08" PRIx32 "/%08" PRIx32 " ecx=%08" PRIx32 "/%08" PRIx32
            " edx=%08" PRIx32 "/%08" PRIx32 " ebx=%08" PRIx32 "/%08" PRIx32
            " esi=%08" PRIx32 "/%08" PRIx32 " edi=%08" PRIx32 "/%08" PRIx32
            " ebp=%08" PRIx32 "/%08" PRIx32 " flags=%08" PRIx32 "/%08" PRIx32 "\n",
            cpu->eax, expected->eax, cpu->ecx, expected->ecx, cpu->edx, expected->edx, cpu->ebx, expected->ebx,
            cpu->esi, expected->esi, cpu->edi, expected->edi, cpu->ebp, expected->ebp,
            eflags_pack(cpu), eflags_pack(expected));
    }
    if (scene_branch_failed || ++scene_branch_verified[finish] == SCENE_BRANCH_CHECKS)
        fprintf(report, "scene_branch_verify=%s finish=%u checked=%u registers=%u memory=%u pc=%08" PRIx32 "\n",
            scene_branch_failed ? "FAIL" : "PASS", finish, scene_branch_verified[finish], registers, memory, cpu->eip);
}
#endif

static bool dispatch_boundary(uint32_t pc)
{
#if VITA_GOG_WORLD_CULL
    if (scene_branch_check.pending && (pc == TRACK_BRANCH_DRAW_CHILD || pc == TRACK_BRANCH_FINISH)) return true;
    if (scene_branch_trace && (pc == SCENE_ROOT_RETURN || pc == SCENE_DRAIN_MODELS || pc == SCENE_MODEL_QUEUE_DONE)) return true;
#if VITA_GOG_RACE_PLAY
    if (scene_arena_capture && armed && (pc == 0x0044dd4e || pc == SCENE_ROOT_RETURN
        || pc == SCENE_DRAIN_MODELS || pc == SCENE_MODEL_QUEUE_DONE)) return true;
#endif
#endif
    if (pc == 0x431ef0) return true;  // no leading zeros: see special_addresses in generate_native_functions.py
    if ((audit_hud_output || audit_hud_geometry || native_hud_glyphs)
        && (pc == HUD_SPRITE_DRAW || pc == HUD_TEXT_RETURN || pc == TOP_TEXT_RETURN))
        return true;
    if (native_hud_glyphs && menu_quad_glyph_boundary(pc)) return true;
    if ((pc == HUD_TEXT_RETURN || pc == TOP_TEXT_RETURN) && render_thread_producer_sample()) return true;
#if VITA_GOG_RACE_PLAY
    if (pc == HUD_SPLINE_SAMPLE) return !minimap.off;
    if (pc == HUD_SPLINE_SAMPLE_RETURN && (minimap.pending || !minimap_dots.off)) return true;
    if (pc == MENU_ANIMATION) return !animation.off || gog_diagnostics;  // test runs also time the original
    if (pc == MENU_ANIMATION_RETURN && (animation.pending || animation.timing)) return true;
#endif
#if VITA_GOG_RACE_FLOW && VITA_GOG_WORLD_CULL
    // The ordered record consumer shares its PC with the optional mesh worker.
    if (pc == TRACK_RECORD_DRAW && race_tick_track_record_dispatch) return true;
#endif
#if VITA_GOG_MESH_GROUP_WORKER
    if (pc == MESH_GROUP_ENTRY || pc == MESH_GROUP_RETURN) return mesh_group_dispatch_enabled();
#if VITA_GOG_RACE_PLAY
    if (pc == SCENE_DRAIN_MODELS) return mesh_group_race_requested();
#endif
#endif
    if (pc == VECTOR_LENGTH) return race_drive_vector_length_trial() && !vector_length_failed;
    if (pc == SCENE_MODEL_QUEUE_DONE)
        return race_drive_mesh_diagnostics() || world_renderer_track_root_packets_enabled();
    if (pc == MENU_QUAD_ENTRY || pc == MENU_QUAD_RETURN) return menu_quad_arm_boundary(pc);
    if (pc >= 0x50002000) {
        return true;
    }
#if VITA_GOG_COLLISION_LIVE
    if (pc == COLLISION_TICK_ENTRY && race_drive_legacy_collision_dispatch()) {
        return race_drive_ground_contact_trial();
    }
#endif
    if (dispatch_code_map) {
        if (pc == GROUND_CONTACT) return race_drive_ground_contact_trial();
        const unsigned offset = pc - DISPATCH_CODE_BEGIN;
        return offset < DISPATCH_CODE_END - DISPATCH_CODE_BEGIN
            && (dispatch_code_bits[offset >> 3] & (1u << (offset & 7)));
    }
    switch (pc) {
#if VITA_GOG_COLLISION_LIVE
        case COLLISION_TICK_ENTRY:
            return true;
#endif
        case GROUND_CONTACT:
            return race_drive_ground_contact_trial();
#define DISPATCH_CASE(pc) case pc:
        DISPATCH_FIXED_SITES(DISPATCH_CASE)
#undef DISPATCH_CASE
            return true;
        default:
            return false;
    }
}
#undef DISPATCH_FIXED_SITES
#endif

typedef struct {
    uint32_t caller, return_stack;
    unsigned blocks;
} MenuWidgetDispatch;

// 11.03 (Punkt 51, user's wish of 18. Dezember; the PC shows the same): the button procedure 0x415ca0 draws its text for message
// 9 at 0x415e02 centred in the button's rectangle (+0x24 x1, +0x28 y1, +0x2c x2, +0x30 y2; 0x417540 with alignment 0x40000).
// For the Back buttons (skin 0x01000000 at +0x4f0: yellow arrow and blue bar, 0x411170) that centres "Back" on arrow and bar
// together: 18 points left of the bar's middle and 3 too high (Vita photo 10.96, 02-piloten). "OK" in its circle (skin 0x200000,
// ok_button.tga) sits 2 points to the right and 1 too high. The pictures of a button are kept in layers with their own screen
// rectangles (+0x74 per 0x38), rebuilt from the button's rectangle at every highlight change (0x418cb0 from 0x417320 ff.), so only
// the text moves. Two ways, whichever the menu takes (11.07 found the profile page's draws only at the second):
// - the menu dispatcher enters the procedure for message 9: the button's rectangle moves until the text is drawn (0x415e76) or the
//   procedure returns, the next menu region's end takes a leftover move back;
// - the text draw 0x417540 is entered from the procedure (return 0x415e76, the button still in ESI): its rectangle argument is the
//   procedure's local copy, which moves alone.
// Marker menu-button-text-original: as the original.
static struct { uint32_t element; int32_t dx, dy; } button_text;

static bool button_text_offset(uint32_t element, int32_t *dx, int32_t *dy)
{
    enum { SKIN = 0x4f0, BACK_SKIN = 0x01000000, OTHER_SKINS = 0x00e00000, OK_SKIN = 0x00200000 };
    if (button_text_original || !element) return false;
    const uint32_t skin = rd32(element + SKIN);
    if ((skin & BACK_SKIN) && !(skin & OTHER_SKINS)) {
        *dx = 18;
        *dy = 3;
    } else if (skin & OK_SKIN) {
        *dx = -2;
        *dy = 1;
    } else {
        return false;
    }
    return true;
}

static void button_text_move(uint32_t element, int sign)
{
    enum { RECT = 0x24 };
    if (sign > 0) {
        if (button_text.element || !button_text_offset(element, &button_text.dx, &button_text.dy)) return;
        button_text.element = element;
    } else if (!button_text.element) {
        return;
    }
    for (unsigned k = 0; k < 4; ++k) {
        const uint32_t at = button_text.element + RECT + 4 * k;
        wr32(at, rd32(at) + (uint32_t)(sign * ((k & 1) ? button_text.dy : button_text.dx)));
    }
    if (sign < 0) button_text.element = 0;
}

// At the entry of 0x417540 (stack: return, font, text, rectangle, …).
static void button_text_draw(uint32_t esp, uint32_t element)
{
    enum { BUTTON_TEXT_RETURN = 0x00415e76 };
    int32_t dx, dy;
    if (rd32(esp) != BUTTON_TEXT_RETURN || element == button_text.element || !button_text_offset(element, &dx, &dy)) return;
    const uint32_t rect = rd32(esp + 12);
    for (unsigned k = 0; k < 4; ++k) wr32(rect + 4 * k, rd32(rect + 4 * k) + (uint32_t)((k & 1) ? dy : dx));
}

static void button_text_hook(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)address;
    (void)size;
    (void)user;
    uint32_t esp = 0, element = 0;
    if (uc_reg_read(uc, UC_X86_REG_ESP, &esp) == UC_ERR_OK && uc_reg_read(uc, UC_X86_REG_ESI, &element) == UC_ERR_OK)
        button_text_draw(esp, element);
}

#if VITA_GOG_RACE_PLAY
enum {
    SCENE_CACHE_TOUCH = 0x0048ace0, SCENE_CACHE_TOUCH_RETURN = 0x0048e613,
    SCENE_TEXTURE_CACHED = 0x80, SCENE_TEXTURE_FRAME = 0x88,
};

static bool queue_scene_texture_touch(CPU *cpu)
{
    if (!scene_dispatch.tail_job || cpu->eip != SCENE_CACHE_TOUCH) return false;
    const uint32_t texture = rd32(cpu->esp + 4);
    if (rd32(cpu->esp) != SCENE_CACHE_TOUCH_RETURN || !texture
        || !rd32(texture + SCENE_TEXTURE_CACHED) || scene_dispatch.texture_count >= SCENE_TEXTURE_UPDATES) {
        race_tick_scene_scratch_bridge(cpu->eip);
        return false;
    }
    scene_dispatch.texture_updates[scene_dispatch.texture_count++] = texture;
    race_tick_ret(cpu, 0);
    return true;
}
#endif

#if VITA_GOG_RACE_PLAY
static void *native_world_mesh_read(uint32_t address, size_t bytes)
{
    RaceSceneHud *hud = &scene_dispatch.hud;
    void *captured = race_scene_hud_at(hud, address, bytes, NULL);
    if (captured) return captured;
    for (unsigned index = 0; index < hud->count; ++index) {
        const RaceSceneHudSpan *span = &hud->spans[index];
        if ((uint64_t)address + bytes > span->guest && (uint64_t)span->guest + span->bytes > address)
            return NULL;
    }
    return at(address, bytes);
}

static void *native_world_mesh_write(uint32_t address, size_t bytes)
{
    return race_scene_model_at(address, bytes, NULL);
}

static bool native_world_mesh_step(CPU *cpu, const RaceArmExecution *execution)
{
    unsigned count;
    const uint32_t caller = rd32(cpu->esp);
    const uint32_t mesh = rd32(cpu->esp + 4);
    if (cpu->eip == RACE_SCENE_MESH_MATERIAL && caller == RACE_SCENE_MESH_MATERIAL_RETURN) {
        if (race_scene_world_mesh_material(mesh, rd32(0x00e996a4), native_world_mesh_read, native_world_mesh_write, &count)) {
            ++scene_dispatch.native_world_materials;
            scene_dispatch.native_world_faces += count;
            race_tick_ret(cpu, 0);
            return true;
        }
        ++scene_dispatch.native_world_declined;
    } else if (cpu->eip == RACE_SCENE_MESH_COLORS && caller == RACE_SCENE_MESH_COLORS_RETURN
        && !cpu->fpu_valid && !cpu->fpu_top && (execution->x87_control & 0x0f00) == 0x0200) {
        if (race_scene_world_mesh_colors(mesh, rd32(cpu->esp + 8), native_world_mesh_read, native_world_mesh_write, &count)) {
            ++scene_dispatch.native_world_colors;
            scene_dispatch.native_world_vertices += count;
            race_tick_ret(cpu, 0);
            return true;
        }
        ++scene_dispatch.native_world_declined;
    }
    return false;
}

// swrText_DrawString called by swrText_RenderString: the native text of the HUD markers. The dispatcher and CPU2's direct way
// (race_worker_enter, 10.67) use the same conditions.
static bool native_hud_text_step(CPU *cpu, const RaceArmExecution *execution)
{
    if (!scene_dispatch.native_hud_text || !scene_dispatch.native_hud_admitted
        || cpu->eip != 0x0042e150 || cpu->fpu_valid || cpu->fpu_top
        || (execution->x87_control & 0x0c00) || rd32(cpu->esp) != 0x0042ed5e) return false;
    RaceSceneHudTextResult text;
    if (race_scene_hud_native_text(&scene_dispatch.hud, race_tick_scene_scratch_at,
            rd32(cpu->esp + 4), rd32(cpu->esp + 8), (int16_t)rd32(cpu->esp + 12), &text)) {
        cpu->eax = text.eax;
        race_tick_ret(cpu, 0);
        ++scene_dispatch.native_hud_strings;
        scene_dispatch.native_world_strings += scene_dispatch.world_job;
        scene_dispatch.native_hud_glyphs += text.quads;
        return true;
    }
    ++scene_dispatch.native_hud_text_fallbacks;
    return false;
}

static bool native_world_hud_input(void)
{
    enum { CAMERA = 0x00df7f2c, CAMERA_CLIP = 0x48, OPAQUE = 0x006930c8, ALPHA = 0x00af30d8,
        CURSORS = 0x00deb0f0, MATERIAL = 0x0052e628 };
    const uint32_t *camera = race_tick_scene_scratch_at(CAMERA, sizeof(*camera));
    const uint32_t *opaque = race_tick_scene_scratch_at(OPAQUE, sizeof(*opaque));
    const uint32_t *alpha = race_tick_scene_scratch_at(ALPHA, sizeof(*alpha));
    const uint32_t *cursors = race_tick_scene_scratch_at(CURSORS, 6 * sizeof(*cursors));
    if (!camera || !*camera || *camera > UINT32_MAX - CAMERA_CLIP || !opaque || !alpha || !cursors
        || *opaque > SCENE_FACE_CACHE_BYTES / 0x40 || *alpha > SCENE_FACE_CACHE_BYTES / 0x40
        || !race_tick_scene_scratch_at(MATERIAL, sizeof(uint32_t))) return false;
    for (unsigned index = 0; index < 6; ++index)
        if (cursors[index] > SCENE_PROC_VERTICES) return false;
    const uint32_t *clip = race_tick_scene_scratch_at(*camera + CAMERA_CLIP, sizeof(*clip));
    if (!clip || !*clip || *clip > UINT32_MAX - sizeof(float)) return false;
    const float *near_plane = race_tick_scene_scratch_at(*clip + sizeof(float), sizeof(*near_plane));
    const RaceSceneHud *hud = &scene_dispatch.hud;
    return near_plane && (hud->map.available || hud->text.font_count)
        && (!hud->map.available || *near_plane == hud->map.near_plane)
        && (!hud->text.font_count || *near_plane == hud->text.near_plane);
}
#endif

#if VITA_GOG_RACE_PLAY
// Diagnostic: the last dispatcher steps of CPU2 before a picture stopped (printed for the first stops at the end of the race).
enum { IMAGE_TRACE = 64, IMAGE_TRACES = 4 };
typedef struct {
    uint32_t eip, esp;
} ImageStep;
static ImageStep image_trace[IMAGE_TRACE], image_traces[IMAGE_TRACES][IMAGE_TRACE];
static unsigned image_trace_at, image_trace_count;

// Registers, the arguments of rdModel3_DrawMesh (0x48f210) and the queue record behind them at the last call.
static uint32_t image_mesh[10], image_meshes[IMAGE_TRACES][10];
static uint32_t image_record[0x124 / 4], image_records[IMAGE_TRACES][0x124 / 4];

static void note_image_mesh(const CPU *cpu)
{
    const uint32_t *stack = race_tick_view_stack_at(cpu->esp, 6 * sizeof(*stack));
    if (!stack) return;
    image_mesh[0] = stack[0];
    for (unsigned i = 1; i < 5; ++i) image_mesh[i] = stack[i];
    image_mesh[5] = cpu->ebx;
    image_mesh[6] = cpu->esi;
    image_mesh[7] = cpu->edi;
    image_mesh[8] = cpu->ebp;
    const void *record = cpu->ebx ? resolve(cpu->ebx, sizeof(image_record), false) : NULL;
    image_mesh[9] = record != NULL;
    if (record) memcpy(image_record, record, sizeof(image_record));
}

// Both cores would start together, but the tick needs about half the time of the picture: the game thread then waits with a
// finished tick whose input is getting old. It rather waits first. The estimate is careful (shortest picture, longest tick part
// of the last four) because a tick that ends too late costs frame time.
static void pace_game_thread(void)
{
    const uint64_t now = sceKernelGetSystemTimeWide();
    image_pace.released = now;
    if (image_pace.early || image_pace.filled < PACE_FRAMES) return;
    uint32_t scene = UINT32_MAX, other = 0;
    for (unsigned i = 0; i < PACE_FRAMES; ++i) {
        if (image_pace.scene[i] < scene) scene = image_pace.scene[i];
        if (image_pace.other[i] > other) other = image_pace.other[i];
    }
    if (scene <= other + PACE_MARGIN_US) return;
    uint32_t delay = scene - other - PACE_MARGIN_US;
    if (delay > PACE_MOST_US) delay = PACE_MOST_US;
    core1_wait = CORE1_WAIT_PACE;
    sceKernelDelayThread(delay);
    core1_wait = 0;
    image_pace.released = sceKernelGetSystemTimeWide();
    image_pace.delay_us += image_pace.released - now;
}

void race_tick_handoff_mark(HandoffMark mark)
{
    if (handoff.on) handoff.at[mark] = sceKernelGetSystemTimeWide();
}

static void note_handoff_join(uint64_t arrived, uint64_t joined)
{
    if (handoff.copied && scene_dispatch.began > handoff.copied) {
        handoff.start_us += scene_dispatch.began - handoff.copied;
        ++handoff.starts;
    }
    handoff.copied = 0;
    handoff.on = ++handoff.joins % HANDOFF_EVERY == 0 && armed && !menu_race && scene_dispatch.okay;
    if (!handoff.on) return;
    memset(handoff.at, 0, sizeof(handoff.at));
    handoff.at[HANDOFF_JOINED] = joined;
    const bool late = scene_dispatch.ended > arrived;
    handoff.late += late;
    handoff.sums[HANDOFF_JOINED] += joined - (late ? scene_dispatch.ended : arrived);
}

// The game thread starts the copy at `now`. A mark that did not come (no depth lock without a sun) takes the time of the one before.
static void note_handoff_copy(uint64_t now)
{
    handoff.at[HANDOFF_COPY] = now;
    for (unsigned i = HANDOFF_JOINED + 1; i < HANDOFF_MARKS; ++i) {
        if (handoff.at[i] < handoff.at[i - 1]) handoff.at[i] = handoff.at[i - 1];
        handoff.sums[i] += handoff.at[i] - handoff.at[i - 1];
    }
    const uint64_t all = now - handoff.at[HANDOFF_JOINED];
    handoff.all += all;
    if (all > handoff.most) handoff.most = all;
    ++handoff.pictures;
}

static void report_handoff(void)
{
    static const char *const names[HANDOFF_MARKS] = {"wake", "changes", "touches", "fill", "lock", "hud", "region", "gates"};
    const uint64_t n = handoff.pictures ? handoff.pictures : 1;
    fprintf(report, "frame_image_gap pictures=%u late=%u", handoff.pictures, handoff.late);
    for (unsigned i = 0; i < HANDOFF_MARKS; ++i) fprintf(report, " %s_us=%" PRIu64, names[i], handoff.sums[i] / n);
    fprintf(report, " all_us=%" PRIu64 " most_us=%" PRIu64 " start_us=%" PRIu64 "\n", handoff.all / n, handoff.most,
        handoff.start_us / (handoff.starts ? handoff.starts : 1));
}

static void note_image_pace(uint64_t arrived, uint64_t joined)
{
    note_handoff_join(arrived, joined);
    if (!scene_dispatch.okay || !scene_dispatch.tail_view_done || !scene_dispatch.tail_opaque_done) {
        image_pace.filled = 0;
        image_pace.last_end = 0;
        return;
    }
    const uint32_t other = (uint32_t)(arrived - image_pace.released);
    image_pace.scene[image_pace.at] = (uint32_t)(scene_dispatch.ended - scene_dispatch.began);
    image_pace.other[image_pace.at] = other;
    image_pace.at = (image_pace.at + 1) % PACE_FRAMES;
    if (image_pace.filled < PACE_FRAMES) ++image_pace.filled;
    if (image_pace.last_end && scene_dispatch.began > image_pace.last_end) {
        image_pace.gap_us += scene_dispatch.began - image_pace.last_end;
        ++image_pace.gaps;
    }
    image_pace.last_end = scene_dispatch.ended;
    image_pace.wait_us += joined - arrived;
    image_pace.late += arrived > scene_dispatch.ended;
    image_pace.other_us += other;
    image_pace.capture_us += scene_dispatch.tail_capture_us;
    image_pace.view_us += scene_dispatch.tail_view_done - scene_dispatch.began;
    image_pace.opaque_us += scene_dispatch.tail_opaque_done - scene_dispatch.tail_view_done;
    image_pace.rest_us += scene_dispatch.ended - scene_dispatch.tail_opaque_done;
    ++image_pace.pictures;
}

static void report_image_pace(void)
{
    const uint64_t n = image_pace.pictures ? image_pace.pictures : 1;
    fprintf(report, "frame_image_pace pictures=%u late_start=%u view_us=%" PRIu64 " opaque_us=%" PRIu64 " rest_us=%" PRIu64
        " gap_us=%" PRIu64 " capture_us=%" PRIu64 " other_us=%" PRIu64 " wait_us=%" PRIu64 " delay_us=%" PRIu64 " late=%u\n",
        image_pace.pictures, !image_pace.early, image_pace.view_us / n, image_pace.opaque_us / n, image_pace.rest_us / n,
        image_pace.gap_us / (image_pace.gaps ? image_pace.gaps : 1), image_pace.capture_us / n, image_pace.other_us / n,
        image_pace.wait_us / n, image_pace.delay_us / n, image_pace.late);
}

static void save_image_trace(void)
{
    if (image_trace_count == IMAGE_TRACES) return;
    memcpy(image_meshes[image_trace_count], image_mesh, sizeof(image_mesh));
    memcpy(image_records[image_trace_count], image_record, sizeof(image_record));
    for (unsigned i = 0; i < IMAGE_TRACE; ++i)
        image_traces[image_trace_count][i] = image_trace[(image_trace_at + i) % IMAGE_TRACE];
    ++image_trace_count;
}

static void report_image_traces(void)
{
    for (unsigned n = 0; n < image_trace_count; ++n) {
        fprintf(report, "frame_image_trace stop=%u", n);
        for (unsigned i = 0; i < IMAGE_TRACE; ++i)
            fprintf(report, " %" PRIx32 ":%" PRIx32, image_traces[n][i].eip, image_traces[n][i].esp & 0xffff);
        fprintf(report, "\nframe_image_mesh stop=%u", n);
        for (unsigned i = 0; i < 10; ++i) fprintf(report, " %08" PRIx32, image_meshes[n][i]);
        fprintf(report, "\nframe_image_record stop=%u", n);
        for (unsigned i = 0; i < 0x124 / 4; ++i) fprintf(report, " %" PRIx32, image_records[n][i]);
        fputc('\n', report);
    }
}
#endif

static bool step_region(CPU *cpu, MenuWidgetDispatch *widgets, const RaceArmExecution *execution)
{
#if VITA_GOG_RACE_PLAY
    if (execution == &view_execution && scene_dispatch.image_job) {
        image_trace[image_trace_at] = (ImageStep){cpu->eip, cpu->esp};
        image_trace_at = (image_trace_at + 1) % IMAGE_TRACE;
        if (cpu->eip == DRAW_MESH) note_image_mesh(cpu);
    }
#endif
#if VITA_GOG_MENU_WIDGETS
    if (cpu->eip == 0x00417540) button_text_draw(cpu->esp, cpu->esi);
    if (widgets) {
        enum { UI_BUTTON_PROC = 0x00415ca0, UI_RENDER_MESSAGE = 9, UI_BUTTON_TEXT_DRAWN = 0x00415e76 };
        const bool returned = cpu->eip == widgets->caller && cpu->esp == widgets->return_stack;
        if (returned || cpu->eip == UI_BUTTON_TEXT_DRAWN) button_text_move(0, -1);
        if (returned) widgets->caller = 0;
        if (!widgets->caller && cpu->eip == UI_BUTTON_PROC && rd32(cpu->esp + 8) == UI_RENDER_MESSAGE) {
            widgets->caller = rd32(cpu->esp);
            widgets->return_stack = cpu->esp + 4;
            button_text_move(0, -1);
            button_text_move(rd32(cpu->esp + 4), 1);
        }
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (execution == &view_execution && scene_dispatch.image_job && cpu->eip == HUD_PAUSE_STATE_QUERY) {
        cpu->eax = rd32(HUD_PAUSE_STATE);
        race_tick_ret(cpu, 0);
        return true;
    }
    if (execution == &view_execution && scene_dispatch.hud_job) {
        if (scene_dispatch.world_job && scene_dispatch.native_world_mesh
            && (cpu->eip == RACE_SCENE_MESH_MATERIAL || cpu->eip == RACE_SCENE_MESH_COLORS)
            && native_world_mesh_step(cpu, execution)) return true;
        if (cpu->eip == HUD_HANDOFF && scene_dispatch.world_job
            && (scene_dispatch.native_hud_map || scene_dispatch.native_hud_text)) {
            scene_dispatch.native_hud_admitted = native_world_hud_input();
            scene_dispatch.native_world_hud_admitted += scene_dispatch.native_hud_admitted;
        }
        // Batched dispatch can reach these routines without returning to the outer loop.
        if (cpu->eip == HUD_PAUSE_STATE_QUERY) {
            cpu->eax = rd32(HUD_PAUSE_STATE);
            race_tick_ret(cpu, 0);
            return true;
        }
        if (scene_dispatch.native_hud_map && scene_dispatch.native_hud_admitted
            && cpu->eip == DRAW_MINIMAP_DOTS && !cpu->fpu_valid && !cpu->fpu_top
            && !(execution->x87_control & 0x0c00) && rd32(cpu->esp) == 0x004502a1) {
            RaceSceneHudMapResult map;
            if (race_scene_hud_native_map(&scene_dispatch.hud, race_tick_scene_scratch_at, &map)) {
                cpu->eax = map.eax;
                race_tick_ret(cpu, 0);
                ++scene_dispatch.native_hud_maps;
                scene_dispatch.native_world_maps += scene_dispatch.world_job;
                scene_dispatch.native_hud_quads += map.quads;
                return true;
            }
            ++scene_dispatch.native_hud_map_fallbacks;
        }
        if (native_hud_text_step(cpu, execution)) return true;
        if (scene_dispatch.world_job && cpu->eip == SCENE_FLAT_NORMALS) {
            // Preserve the original EAX, TEST flags and renderer-local reset.
            cpu->eax = rd32(cpu->esp + 4);
            flags_logicz(cpu, cpu->eax, 4);
            if (cpu->eax) wr32(SCENE_FLAT_NORMALS_STATE, 0);
            race_tick_ret(cpu, 0);
            return true;
        }
    }
#endif
#if RACE_WORKER_SAMPLES
    if (execution == &game_execution) race_game_where = WORKER_AT_BLOCK | cpu->eip;
#endif
#if VITA_GOG_SCENE_BLOCK_PAGES
    if (scene_dispatch.tail_job && execution == &view_execution) {
        WORKER_WHERE(WORKER_AT_BLOCK | cpu->eip);
        if (queue_scene_texture_touch(cpu)) return true;
#if VITA_GOG_NATIVE
        if (worker_eligible()) {
            race_native_worker_host = true;
            if (race_native_is_loop_entry(cpu->eip)) {
                const RaceNativeResult ran = race_native_worker_call(cpu, cpu->eip, &view_execution.x87_sticky,
                    &view_execution.x87_control);
                if (ran != RACE_NATIVE_NOT_RUN) {
                    native_handed_over(cpu, ran);
                    race_native_worker_host = false;
                    return true;
                }
            }
            bool stepped = race_scene_step(cpu);
            if (!stepped && race_native_is_entry(cpu->eip)) {
                // A translation may leave through a call whose return address the dispatcher handles (0x44dd49). The callee then
                // starts here without race_tick_call; the scene pages hold only a part of the game's functions.
                const RaceNativeResult ran = race_native_worker_call(cpu, cpu->eip, &view_execution.x87_sticky,
                    &view_execution.x87_control);
                stepped = ran != RACE_NATIVE_NOT_RUN;
                if (stepped) native_handed_over(cpu, ran);
            }
            race_native_worker_host = false;
            return stepped;
        }
#endif
        return race_scene_step(cpu);
    }
    if (scene_arena_fast && race_tick_scene_scratch_live
        && (!scene_arena_worker_only || execution == &view_execution) && !scene_dispatch.tail_job
        && race_scene_step(cpu)) return true;
#elif VITA_GOG_RACE_PLAY
    if (execution == &view_execution && queue_scene_texture_touch(cpu)) return true;
#else
    (void)execution;
#endif
#if VITA_GOG_NATIVE
    // Translations with a special entry start here, after the main loop's
    // handling of that address (race_tick_call leaves them to the old path).
#if VITA_GOG_RACE_PLAY
    const bool callee = execution == &game_execution && callee_entry(cpu->eip);
#else
    const bool callee = false;
#endif
    if (execution == &game_execution && race_native_mode == RACE_NATIVE_ON && race_native_frame_on
        && (callee || race_native_is_loop_entry(cpu->eip)) && native_eligible(execution)) {
        native_pages();
#if VITA_GOG_RACE_PLAY
        const bool region_call = tick_sampling && region_sampled && game_execution.call_depth;
        if (region_call) {
            uint32_t *stack = sample_stack_of(&game_execution);
            stack[game_execution.call_depth] = region_sample_key(cpu->eip, REGION_CLASS_NATIVE);
            publish_region_depth(stack, game_execution.call_depth);
        }
#endif
        race_native_fiber_host = true;
#if VITA_GOG_RACE_PLAY
        if (callee) count_callee(cpu->eip);
#endif
        const RaceNativeResult ran = race_native_call(cpu, cpu->eip, &game_execution.x87_sticky,
            &game_execution.x87_control);
#if VITA_GOG_RACE_PLAY
        if (region_call) publish_sample(&game_execution);
#endif
        if (ran != RACE_NATIVE_NOT_RUN) {
            native_handed_over(cpu, ran);
            race_native_fiber_host = false;
            return true;
        }
        race_native_fiber_host = false;
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (region_sampled && execution == &game_execution) {
        atomic_store_explicit(&sampled_in_block, 1, memory_order_relaxed);
#if VITA_GOG_NATIVE
        race_native_fiber_host = true;
#endif
        const bool stepped = race_tick_step(cpu);
#if VITA_GOG_NATIVE
        race_native_fiber_host = false;
#endif
        atomic_store_explicit(&sampled_in_block, 0, memory_order_relaxed);
        if (stepped) return true;
    } else
#endif
    {
#if VITA_GOG_NATIVE
        // Only the game thread owns the flag; the scene worker leaves it alone.
        const bool fiber_host = execution == &game_execution;
        if (fiber_host) race_native_fiber_host = true;
        const bool stepped = race_tick_step(cpu);
        if (fiber_host) race_native_fiber_host = false;
        if (stepped) return true;
#else
        if (race_tick_step(cpu)) return true;
#endif
    }
#if VITA_GOG_MENU_WIDGETS
    if (widgets && widgets->caller && race_tick_widget_step(cpu)) {
        ++widgets->blocks;
        return true;
    }
#else
    (void)widgets;
#endif
    return false;
}

#if RACE_WORKER_SAMPLES
// How often the dispatcher handles each address: with the samples this gives the cost per visit.
enum { WORKER_VISITS = 2048 };
typedef struct {
    uint32_t eip;
    unsigned visits;
} PlaceVisits;
static PlaceVisits worker_visits[WORKER_VISITS], game_visits[WORKER_VISITS];

static inline void count_visit(PlaceVisits *table, uint32_t eip)
{
    unsigned at = (eip * UINT32_C(2654435761)) >> 21;
    while (table[at].eip != eip && table[at].visits) at = (at + 1) % WORKER_VISITS;
    table[at].eip = eip;
    ++table[at].visits;
}
#endif

// Keep the register-file notation local to this dispatcher.
#define cpu (execution->cpu)
static bool run_region_body_inner(RaceArmExecution *execution, RaceRegion region, uint32_t entry,
    uint32_t *resume, RaceTickBridge bridge, RaceTickDraw draw, void *user, bool scene_block)
{
    const uint32_t end = *resume;
#if !VITA_GOG_RACE_LIST
    (void)draw;
#endif
    uint32_t ip = 0;
    if (!scene_block && (uc_reg_read(guest, UC_X86_REG_EIP, &ip) != UC_ERR_OK || ip != entry)) {
        fprintf(report, "race_tick_error=entry_pc pc=%08" PRIx32 "\n", ip);
        return false;
    }
    if (!scene_block && (!transfer(&cpu, false) || (execution->x87_control & 0x0f00) != 0x0200
        || (execution->guest_flags & 0x400))) {
#if VITA_GOG_RACE_PLAY
        if (region == RACE_REGION_HUD_OCCLUSION) {
            fputs("boonta_occlusion_link=arithmetic_fallback\n", report);
            return bridge(guest, user, entry, end);
        }
        if (menu_race) {
            // 10.35: a menu on the paths of the race gives up stage B, not the race paths of the session.
            menu_image_off = true;
            fputs("menu_image_disabled=arithmetic_state\n", report);
            return bridge(guest, user, entry, end);
        }
        if (hangar_native && !armed) {
            hangar_disabled = true;
            fputs("hangar_arm_disabled=arithmetic_state\n", report);
            return bridge(guest, user, entry, end);
        }
#endif
        disabled = true;
        fprintf(report, "race_tick_disabled=arithmetic_state fpcw=%04x eflags=%08" PRIx32 "\n",
            execution->x87_control, execution->guest_flags);
        return bridge(guest, user, entry, end);
    }
    const uint32_t initial_stack = cpu.esp;
    // Both continuations still have the original viewport prologues on their stack.
    const bool resumed_world = region == RACE_REGION_HUD && entry == WORLD_HANDOFF;
    const unsigned viewport_stack = resumed_world ? WORLD_HANDOFF_STACK_BYTES
        : region == RACE_REGION_HUD && entry == HUD_HANDOFF ? HUD_HANDOFF_STACK_BYTES : 0;
    const uint32_t return_slot = initial_stack + viewport_stack;
    const bool menu_prelude = region == RACE_REGION_MENU_PRELUDE;
#if VITA_GOG_RACE_PLAY
    if ((menu_prelude || region == RACE_REGION_MENU_TREE) && rd32(MAIN_MENU_DIALOG_MODE) == MAIN_MENU_QUIT_DIALOG) {
        // The confirmation may enter teardown through a guest callback. Keep
        // the whole dialog dispatch on x86 so none of its cleanup shares the
        // per-frame ARM bridge budget.
        static bool reported;
        if (!reported) {
            fputs("race_menu_quit_dialog=original_dispatch\n", report);
            reported = true;
        }
        return bridge(guest, user, entry, end);
    }
#endif
    MenuWidgetDispatch *widgets = NULL;
#if VITA_GOG_RACE_PLAY
    MenuWidgetDispatch widget_render = {0};
    unsigned tree_calls = 0, default_callbacks = 0, timer_calls = 0;
    const bool use_menu_paths = menu_paths_allowed();
    const bool menu_callback_region = use_menu_paths && (menu_prelude || region == RACE_REGION_MENU_TREE);
    const bool use_menu_timer = draw && menu_direct_timer && menu_callback_region;
#if VITA_GOG_MENU_WIDGETS
    if (menu_render_widgets && menu_callback_region) widgets = &widget_render;
#endif
#endif
    if (!scene_block && region != RACE_REGION_TICK && !menu_prelude && rd32(return_slot) != end) {
        fprintf(report, "race_tick_error=return_address entry=%08" PRIx32 "\n", entry);
        return false;
    }
#if VITA_GOG_RACE_SCENE
    if (region != RACE_REGION_TICK && region != RACE_REGION_LOAD) scene_transforms = scene_meshes = 0;
#endif
#if VITA_GOG_RACE_HUD
    bool in_scene = resumed_world || (scene_block && region == RACE_REGION_HUD && entry != HUD_HANDOFF && entry != HUD_START);
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
    const bool native_track_root = world_renderer_track_root_packets_enabled();
#endif
#if VITA_GOG_RACE_PLAY
    const bool trace_scene = render_thread_trace_scene();
    unsigned trace_scene_nodes = 0, trace_scene_meshes = 0;
    const bool count_scene = scene_counters;
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
    uint32_t clipped_mesh_return = 0, clipped_mesh_stack = 0;
#endif
#endif
#if VITA_GOG_RACE_LIST
    uint32_t list_return = region == RACE_REGION_LIST ? end : 0;
#if VITA_GOG_RACE_PLAY
    const bool private_list_pack = scene_block && scene_dispatch.tail_job;
#else
    const bool private_list_pack = false;
#endif
    bool use_native_lists = list_native;
#if VITA_GOG_RACE_PLAY
    use_native_lists |= hangar_native;
#endif
#endif
    const uint64_t start = sceKernelGetProcessTimeWide();
    execution->div_native = VITA_GOG_RACE_SCENE || (ticks++ / 2) % 2 != 0;
    execution->divisions = 0;
    uint64_t bridge_us = 0;
    unsigned native = 0, bridges = 0, ftol_arm = 0, ftol_x86 = 0, repeated_bridges = 0;
    uint32_t first_unlifted = 0, last_bridge[9] = {0};
#if VITA_GOG_RACE_PLAY
    uint32_t group_return = 0;
    uint64_t group_started = 0;
    const bool preview = hangar_native && region == RACE_REGION_HUD;
    const bool preview_arm = preview && race_drive_preview_arm_alloc();
    const bool profile_preview = preview && race_drive_benchmark_preview_load();
    const bool measure_vehicle = region == RACE_REGION_TICK && vehicle_benchmark;
    const bool original_vehicle = measure_vehicle && race_drive_vehicle_original();
    const bool link_contact = region == RACE_REGION_TICK && race_drive_ground_contact_trial() && !link_vehicle;
    // Until 11.77 Boonta Training always took this path (since 27 November, before the translated functions). There it sent the whole
    // vehicle physics through the dispatcher: 1711 instead of 386 blocks and 10.8 instead of 8.9 ms per tick (11.71).
    const bool linked_vehicle_path = link_vehicle || link_contact;
    const bool watch_vehicle = region == RACE_REGION_TICK && (measure_vehicle || linked_vehicle_path);
    const uint32_t autopilot_pod = region == RACE_REGION_TICK ? race_drive_autopilot_pod() : 0;
    const bool inspect_spline = region == RACE_REGION_TICK
        && (initial_tick_preflight || spline_fast || (spline_mode && spline_mode != 2))
        && !(spline_failed[spline_variant][0] && spline_failed[spline_variant][1]);
    SplineShadow spline_shadow = {0};
    const bool native_connection = region == RACE_REGION_TICK && armed && !menu_race && race_drive_boonta_native_connection();
    PodNormalCheck normal_check = {0};
    PodDeformCheck deform_check = {0};
    const bool hud_probe_region = profile_race_hud && armed
        && (region == RACE_REGION_TICK || region == RACE_REGION_HUD)
        && race_drive_boonta_frame() <= 128 && rd32(BOONTA_PLANET) == 0 && rd32(BOONTA_TRACK) == 0;
    const bool output_hud_region = audit_hud_output && armed && region == RACE_REGION_HUD
        && rd32(BOONTA_PLANET) == 0 && rd32(BOONTA_TRACK) == 0;
    const bool hud_geometry_region = armed && region == RACE_REGION_HUD && (native_hud_text_packet
        || ((audit_hud_geometry || native_hud_glyphs) && rd32(BOONTA_PLANET) == 0 && rd32(BOONTA_TRACK) == 0));
    const unsigned glyphs_before = hud_geometry_region && native_hud_glyphs ? menu_quad_glyph_count() : 0;
    const bool sprite_packets = hud_geometry_region && cached_hud_sprites;
    unsigned sprite_bridge_start = 0;
    if (sprite_packets) hud_sprite_cache_frame(report);
    unsigned viewport_sprite_skips = 0, viewport_dots = 0;
    bool track_sprite_draw = false;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
    if (output_hud_region) face_pack_hud_frame();
    const bool hud_packing = hud_geometry_region && native_hud_glyphs;
    const bool hud_mark_original_quads = hud_packing && !native_hud_text_packet;
    if (hud_packing) face_pack_hud_quad_frame();
    const unsigned hud_packed_before = hud_packing ? face_pack_hud_quad_count() : 0;
#endif
    const bool native_hud_region = native_race_hud && armed
        && (region == RACE_REGION_TICK || region == RACE_REGION_HUD)
        && rd32(BOONTA_PLANET) == 0 && rd32(BOONTA_TRACK) == 0;
    HudMapBatch hud_map;
    bool hud_map_pending = false;
    unsigned hud_map_runs = 0, hud_sprite_skipped = 0;
    const unsigned native_glyphs_before = native_hud_region ? menu_quad_native_count() : 0;
    bool projecting_hud = false;
    unsigned hud_passes = 0, hidden_hud = 0, kept_hud = 0, hud_text_lists = 0, hud_tick_omitted = 0;
    if ((hud_probe_region || output_hud_region || hud_geometry_region) && hud_probe_sprites.load != race_drive_load_count()) {
        memset(hud_probe_sprites.projected, 0, sizeof(hud_probe_sprites.projected));
        hud_probe_sprites.load = race_drive_load_count();
    }
    const unsigned connection_frame = profile_connection_mesh && native_connection ? race_drive_boonta_frame() : 0;
    const bool measure_connection = (connection_frame >= 9 && connection_frame <= 24)
        || (connection_frame >= 65 && connection_frame <= 128);
    uint32_t connection_return = 0, connection_stack = 0;
    uint64_t connection_start = 0, connection_us = 0;
    unsigned connection_calls = 0, connection_omitted = 0;
    const unsigned initial_check_frame = region == RACE_REGION_TICK && race_drive_profile_initial_tick_checks()
        ? race_drive_boonta_frame() : 0;
    initial_checks.enabled = initial_tick_preflight || (initial_check_frame >= 2 && initial_check_frame <= 4);
    if (initial_checks.enabled) memset(&initial_checks.spline, 0, sizeof(initial_checks.spline));
    const bool inspect_vector = region == RACE_REGION_TICK && race_drive_vector_length_trial();
    VectorLengthShadow vector_shadow = {0};
#if VITA_GOG_COLLISION_LIVE
    const bool inspect_collision = region == RACE_REGION_TICK && direct_tick_collision;
    const bool trace_collision = region == RACE_REGION_TICK && race_drive_collision_replay();
    CollisionTickCall collision_shadow = {0};
#endif
    TickCosts *tick_cost = NULL;
    if (region == RACE_REGION_TICK && tick_sampler >= 0 && !region_sampled) {
        const unsigned measured_frame = race_drive_boonta_frame();
        if ((measured_frame >= 9 && measured_frame <= 24) || (measured_frame >= 65 && measured_frame <= 128)) {
            tick_sampling = true;
            sample_window = measured_frame >= 65;
            sample_stack[0] = TICK_START;
            sample_started = sceKernelGetSystemTimeWide();
            publish_tick_function(TICK_START);
        }
    } else if (region == RACE_REGION_TICK && race_drive_boonta_tick_profile()) {
        const unsigned measured_frame = race_drive_boonta_frame();
        if (measured_frame >= 9 && measured_frame <= 24) tick_functions = &tick_function_windows[0];
        if (measured_frame >= 65 && measured_frame <= 128) tick_functions = &tick_function_windows[1];
        const unsigned lap_window = race_drive_tick_cost_lap_window();
        if (lap_window) tick_functions = &tick_function_windows[lap_window + 1];
        if (tick_functions) tick_function_stack[0] = (TickFunctionSpan){
            .pc = TICK_START, .start = sceKernelGetSystemTimeWide()
        };
    } else if (region == RACE_REGION_TICK && race_drive_benchmark_tick_cost()) {
        if (vehicle_frame >= 9 && vehicle_frame <= 24) tick_cost = &tick_costs[0];
        if (vehicle_frame >= 65 && vehicle_frame <= 128) tick_cost = &tick_costs[1];
        const unsigned lap_window = race_drive_tick_cost_lap_window();
        if (lap_window) tick_cost = &tick_costs[lap_window + 1];
    }
    TickSpan tick_spans[TICK_COST_DEPTH];
    unsigned tick_span_count = 0;
    if (tick_cost) ++tick_cost->ticks;
    if (mesh_attribution && region == RACE_REGION_SCENE) mesh_profile_scene_begin(false);
    if (retained_planet_frame && region == RACE_REGION_HUD) {
        const uint32_t selection = rd32(HANGAR_SELECTION);
        if (retained_planet_selection != UINT32_MAX && selection != retained_planet_selection) static_track_reset_meshes();
        retained_planet_selection = selection;
    }
    const bool native_model_frame = native_pod_model_frame || retained_planet_frame;
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
    SceneBranchTiming *branch_timing = NULL;
    unsigned initial_branch_calls = 0, initial_branch_skips = 0;
#endif
#if VITA_GOG_RACE_HUD
    const BoontaWorldMode boonta_mode = race_drive_boonta_world();
    const bool boonta_measure = region == RACE_REGION_HUD && armed && boonta_drawn_batches
        && (boonta_mode != BOONTA_WORLD_OFF || scene_cost_probe);
    const unsigned boonta_viewport_draws = boonta_measure ? *boonta_drawn_batches : 0;
    unsigned boonta_scenes = 0, boonta_skips = 0, boonta_meshes = 0, boonta_world_draws = 0;
    unsigned boonta_scene_draws = 0, boonta_queued_faces = 0;
    uint64_t boonta_scene_start = 0, boonta_world_us = 0, boonta_bridge_start = 0;
    uint64_t boonta_world_bridge_us = 0;
    unsigned boonta_bridge_count = 0, boonta_world_bridges = 0;
#endif
    const bool measure_mesh_phase = race_drive_mesh_diagnostics() && (region == RACE_REGION_SCENE || region == RACE_REGION_HUD);
    uint64_t first_mesh_time = 0, last_mesh_time = 0, scene_entry_time = start;
    unsigned phase_meshes = 0;
    uint64_t scene_cpu = measure_mesh_phase && region == RACE_REGION_SCENE ? current_thread_cpu() : 0;
    uint64_t first_mesh_cpu = 0, submitted_cpu = 0;
    uint64_t opaque_begin = 0, alpha_begin = 0, queue_done = 0, scene_done = 0;
    bool in_mesh_phase = false;
    unsigned vehicle_calls = 0, linked_blocks = 0, vehicle_bridges = 0, vehicle_depth = 0;
    uint32_t vehicle_return = 0, vehicle_stack = 0, vehicle_pod = 0, vehicle_entry = 0;
    uint32_t pose_hash = UINT32_C(2166136261);
    uint64_t vehicle_began = 0, vehicle_us = 0;
    unsigned allocations = 0, allocation_bridges = 0, allocation_failures = 0;
    uint32_t allocation_return = 0, allocation_stack = 0, allocation_size = 0;
    uint32_t allocation_hash = UINT32_C(2166136261);
    uint64_t allocation_began = 0, allocation_us = 0;
    const unsigned producer_trace = region == RACE_REGION_TICK || (scene_block && scene_dispatch.tail_job)
        ? 0 : render_thread_producer_sample();
#if VITA_GOG_RACE_LIST
    uint64_t producer_list = 0;
#endif
#if VITA_GOG_RACE_HUD
    uint64_t producer_sprites = 0, producer_text = 0, producer_project = 0;
#endif
#endif
#if VITA_GOG_NATIVE
    if (region == RACE_REGION_LOAD) {
        // 15 Dec: spline and mesh hand calls over to the old path (generator: "hands over"), so their translations run as fibers.
        // A fiber starts only while the dispatcher owns them (race_native_fiber_host), as in step_region; until 10.31 the start
        // was refused here and every call of both ran emulated. Hand-overs and awaits then go through the loop below.
        const unsigned fibers = race_native_fiber_depth();
        load_stale += fibers != 0;
        const bool fiber_host = execution == &game_execution, previous_host = race_native_fiber_host;
        if (fiber_host) race_native_fiber_host = true;
        race_tick_call(&cpu, entry);  // the whole function as a translation, not block by block
        if (fiber_host) race_native_fiber_host = previous_host;
        // A fiber that handed over at once also stands at the entry, but waits for the end: the loop runs that part.
        // 11.44: an island in blocks has no translation: race_tick_call made the call, the loop runs the function.
        if (cpu.eip == entry && race_native_fiber_depth() == fibers && race_native_mode != RACE_NATIVE_SHADOW
            && !load_sites[load_site].blocks) {
            const unsigned reason = native_block_reason(execution);
            ++load_emulated;  // this call as until 10.28
            ++load_sums[load_site].emulated;
            ++load_block_reasons[reason ? reason & 15 : 12];  // 12: eligible, but the translation did not start
            const bool emulated = transfer(&cpu, true) && bridge(guest, user, entry, end);
            load_sums[load_site].emulated_us += sceKernelGetProcessTimeWide() - start;
            return emulated;
        }
    }
#endif
    // A translation waiting for the region's end address finishes first.
#if VITA_GOG_NATIVE
    while ((cpu.eip != end || native_due(execution, &cpu)) && native < MAX_BLOCKS) {
#else
    while (cpu.eip != end && native < MAX_BLOCKS) {
#endif
#if VITA_GOG_RACE_PLAY
        if (execution == &view_execution) race_tick_stop_late();
        if (__builtin_expect(tick_sampling, false) && !scene_block) region_detail = cpu.eip;
#endif
#if RACE_WORKER_SAMPLES
        if (scene_block) {
            WORKER_WHERE(WORKER_AT_HOOK | cpu.eip);
            count_visit(worker_visits, cpu.eip);
        } else if (armed) {
            race_game_where = WORKER_AT_HOOK | cpu.eip;
            count_visit(game_visits, cpu.eip);
        }
#endif
#if VITA_GOG_NATIVE
        if (native_due(execution, &cpu)) {
            native_resume_from_loop(execution, &cpu);
            ++native;
            continue;
        }
#endif
#if VITA_GOG_RACE_PLAY
        if (cpu.eip == 0x004816b0)
            race_view_serial_trace_rng(guest, cpu.esp, true);
        if (menu_prelude) {
            tree_calls += cpu.eip == MENU_TREE;
            default_callbacks += cpu.eip == MENU_DEFAULT_CALLBACK;
        }
        if (cpu.eip == 0x431ef0) {  // only calls of the old path come here (11.37)
            menu_material = rd32(cpu.esp + 4);
            menu_material_textures = menu_material_surface = menu_material_vtable = 0;
            if (menu_material && uc_mem_read(guest, menu_material + 0x90, &menu_material_textures,
                sizeof(menu_material_textures)) == UC_ERR_OK && menu_material_textures
                && uc_mem_read(guest, menu_material_textures + 0x7c, &menu_material_surface,
                    sizeof(menu_material_surface)) == UC_ERR_OK && menu_material_surface) {
                uc_mem_read(guest, menu_material_surface, &menu_material_vtable, sizeof(menu_material_vtable));
            }
            if (menu_material_x86) {
                fprintf(report, "menu_material_x86 material=%08" PRIx32 " textures=%08" PRIx32
                    " surface=%08" PRIx32 " vtable=%08" PRIx32 "\n",
                    menu_material, menu_material_textures, menu_material_surface, menu_material_vtable);
                return transfer(&cpu, true) && bridge(guest, user, cpu.eip, end);
            }
        }
        // 10.35: translated calls of daAlloc and std3D_AllocSystemTexture and the start of a race load leave the translations here.
        if ((cpu.eip == PREVIEW_ALLOC || cpu.eip == LOAD_SYSTEM_TEXTURE || cpu.eip == GOG_RACE_LOAD || cpu.eip == RACE_TEARDOWN)
            && execution == &game_execution && menu_image_entered()
            && !menu_memory_event(cpu.eip == PREVIEW_ALLOC ? MENU_WAIT_ALLOC : cpu.eip == LOAD_SYSTEM_TEXTURE ? MENU_WAIT_TEXTURE
                : MENU_WAIT_LOAD, cpu.eip, rd32(cpu.esp))) return false;
        if (cpu.eip == RACE_TEARDOWN || cpu.eip == GOG_RACE_LOAD) {
            // Finish the update in the original dispatcher so the transition
            // can free models and invoke the loader's guest hooks.
            *resume = cpu.eip;
            race_tick_vehicle_memory = (RaceTickMemory){0};
            return transfer(&cpu, true);
        }
        if (hangar_tick && !armed && region == RACE_REGION_TICK && cpu.eip == LOAD_SYSTEM_TEXTURE && hangar_texture_fallback) {
            // Until 11.35 (now marker hangar-texture-fallback): model changes can allocate Win32 textures and enter callback-driven
            // code; the original menu update resumed at the allocator with its current stack. That handed the whole rest of the
            // workshop change (model and texture loading, 2.2-2.8 s) to Unicorn and left the translated chain behind (fiber leak at
            // rdMaterial_LoadEntry). 11.36: the dispatcher goes on at the allocator; calls it cannot run translated bridge one by one.
            fputs("menu_tick_fallback=texture_load\n", report);
            return transfer(&cpu, true) && bridge(guest, user, cpu.eip, end);
        }
        if (tick_cost) tick_cost_sample(&cpu, tick_cost, tick_spans, &tick_span_count);
        if (measure_connection) {
            if (connection_return && cpu.eip == connection_return && cpu.esp == connection_stack + 4) {
                connection_us += sceKernelGetSystemTimeWide() - connection_start;
                connection_return = 0;
            }
            if (!connection_return && cpu.eip == POD_CONNECTION_VISUAL) {
                ++connection_calls;
                if (omit_connection_mesh && rd32(POD_CONNECTION_TWIST_TABLE_READY) && !cpu.fpu_valid) {
                    // Profiling only. Keep the previous visual mesh and all simulation, audio and input.
                    ++connection_omitted;
                    race_tick_ret(&cpu, 0);
                    ++native;
                    continue;
                }
                connection_return = rd32(cpu.esp);
                connection_stack = cpu.esp;
                connection_start = sceKernelGetSystemTimeWide();
            }
        }
        if (scene_dispatch.world_requested && region == RACE_REGION_TICK && cpu.eip == POD_DEFORM_COPY
            && rd32(cpu.esp + POD_DEFORM_COUNTER) == POD_DEFORM_BLOCKS) {
            note_scene_deformation(cpu.ecx, (POD_DEFORM_BLOCKS + 1) * sizeof(((PodDeformTemplate *)0)->vertices[0]));
            note_scene_deformation(cpu.ebx, (POD_DEFORM_BLOCKS + 1) * sizeof(((PodDeformTemplate *)0)->colors[0]));
        }
        if (native_connection) {
            if (normal_check.pending) verify_pod_normal(&cpu, &normal_check);
            if (deform_check.pending) verify_pod_deform_copy(&cpu, &deform_check);
            if ((cpu.eip == POD_NORMAL && run_pod_normal(&cpu, &normal_check))
                || (cpu.eip == POD_DEFORM_COPY && run_pod_deform_copy(&cpu, &deform_check))) {
                ++native;
                continue;
            }
        }
        if (inspect_spline && spline_shadow.active) verify_spline_call(&cpu, &spline_shadow);
        if (inspect_vector && vector_shadow.checking) verify_vector_length(&cpu, &vector_shadow);
#if VITA_GOG_COLLISION_LIVE
        if (trace_collision) collision_tick_trace_block(cpu.eip, cpu.esp, race_tick_status(&cpu));
        if (collision_shadow.pending && cpu.eip == collision_shadow.resume && cpu.esp == collision_shadow.stack + 4) {
            collision_tick_verify(&collision_shadow, race_tick_status(&cpu),
                cpu.fpu_top == 7 && cpu.fpu_valid == 0x80 && cpu.st[7] == 0.0);
            collision_shadow.pending = false;
        }
#endif
        if (watch_vehicle) {
            if (vehicle_return && cpu.eip == vehicle_return && cpu.esp == vehicle_stack + 4) {
                if (link_contact) ++linked_contact_calls;
                if (measure_vehicle) {
                    vehicle_us += sceKernelGetProcessTimeWide() - vehicle_began;
                    ++vehicle_calls;
                    if (vehicle_entry == VEHICLE_PHYSICS) {
                        uint32_t position[3];
                        race_tick_read(vehicle_pod + 0x50, position, sizeof(position));
                        for (unsigned i = 0; i < 3; ++i) pose_hash = (pose_hash ^ position[i]) * UINT32_C(16777619);
                        if (vehicle_frame == 9 || vehicle_frame == 24 || vehicle_frame == 48) {
                            float point[3];
                            memcpy(point, position, sizeof(point));
                            fprintf(report, "vehicle_pose frame=%u call=%u local=%u x=%.6f y=%.6f z=%.6f\n",
                                vehicle_frame, vehicle_calls, (rd32(vehicle_pod + 0x60) & 0x20) != 0,
                                point[0], point[1], point[2]);
                        }
                    }
                }
                race_tick_vehicle_memory = (RaceTickMemory){0};
                vehicle_return = 0;
            }
            const bool start_vehicle = cpu.eip == (link_contact ? GROUND_CONTACT : VEHICLE_PHYSICS)
                || (!link_contact && cpu.eip == VEHICLE_CONTROL);
            if (!vehicle_return && execution->call_depth && start_vehicle && rd32(cpu.esp) == execution->return_address[execution->call_depth - 1]) {
                vehicle_return = execution->return_address[execution->call_depth - 1];
                vehicle_stack = cpu.esp;
                vehicle_pod = rd32(cpu.esp + 4);
                vehicle_entry = cpu.eip;
                vehicle_depth = execution->call_depth;
                if (linked_vehicle_path) {
                    void *pod_memory = at(vehicle_pod, VEHICLE_BYTES);
                    if (pod_memory) race_tick_vehicle_memory = (RaceTickMemory){vehicle_pod, VEHICLE_BYTES, pod_memory};
                }
                if (measure_vehicle) vehicle_began = sceKernelGetProcessTimeWide();
            }
        }
        if (profile_preview) {
            if (allocation_return && cpu.eip == allocation_return && cpu.esp == allocation_stack + 4) {
                allocation_us += sceKernelGetProcessTimeWide() - allocation_began;
                ++allocations;
                allocation_failures += cpu.eax == 0;
                const uint32_t header = cpu.eax >= 8 ? rd32(cpu.eax - 8) : 0;
                const uint32_t owner = cpu.eax >= 8 ? rd32(cpu.eax - 4) : 0;
                allocation_hash = (allocation_hash ^ allocation_size) * UINT32_C(16777619);
                allocation_hash = (allocation_hash ^ cpu.eax) * UINT32_C(16777619);
                allocation_hash = (allocation_hash ^ header) * UINT32_C(16777619);
                allocation_hash = (allocation_hash ^ owner) * UINT32_C(16777619);
                allocation_return = 0;
            }
            if (cpu.eip == PREVIEW_ALLOC) {
                allocation_return = rd32(cpu.esp);
                allocation_stack = cpu.esp;
                allocation_size = rd32(cpu.esp + 4);
                allocation_began = sceKernelGetProcessTimeWide();
            }
        }
        if (group_benchmark && region != RACE_REGION_TICK && region != RACE_REGION_LIST) {
            if (group_return && cpu.eip == group_return) {
                group_elapsed_us += sceKernelGetProcessTimeWide() - group_started;
                ++groups_measured;
                group_return = 0;
            }
            if (!group_return && cpu.eip == MESH_GROUP_START) {
                group_return = rd32(cpu.esp);
                group_started = sceKernelGetProcessTimeWide();
            }
        }
        bool group_error = false;
        if (region != RACE_REGION_TICK && run_group_records(&cpu, &group_error)) {
            if (group_error) {
                return false;
            }
            ++native;
            continue;
        }
#endif
#if VITA_GOG_RACE_LIST
        if (list_return && cpu.eip == list_return) {
#if VITA_GOG_RACE_PLAY
            if (producer_list) {
                render_thread_producer_span(producer_trace, PRODUCER_LIST, producer_list);
                producer_list = 0;
            }
#endif
            ++lists_completed;
            race_drive_list_phase(false);
            list_return = 0;
        }
        if (!list_return && cpu.eip == LIST_START && use_native_lists && region != RACE_REGION_TICK) {
            const uint32_t candidate = rd32(cpu.esp);
            if (list_return_address(candidate)) {
                list_return = candidate;
#if VITA_GOG_RACE_PLAY
                if (producer_trace) producer_list = render_thread_producer_span(producer_trace, PRODUCER_LIST, 0);
#endif
                race_drive_list_phase(true);
            }
        }
        const bool use_reference_list = cpu.eip == LIST_START && !list_return;
#else
        const bool use_reference_list = false;
#endif
#if VITA_GOG_RACE_HUD
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
        if (clipped_mesh_return && cpu.eip == clipped_mesh_return && cpu.esp == clipped_mesh_stack + 4) {
            world_cull_mesh_clip_end(guest);
            clipped_mesh_return = 0;
        }
        if (in_scene && cpu.eip == BOUNDED_MESH) {
            menu_image_conversion(cpu.edi);
            const bool use_native = scene_world();
            const bool bounds_enabled = rd32(SCENE_BOUNDS_ENABLED) != 0;
            if (!use_native && !bounds_enabled) TRACE_SCENE_EVENT("mesh", cpu.edi, 0, 3);
            if (use_native || bounds_enabled) {
                const uint32_t converted = rd32(cpu.edi + 0x30);
                const bool rejected = bounds_enabled && world_cull_mesh_reject(guest, cpu.edi, converted);
                const bool replaced = !rejected && use_native
                    && world_renderer_replaces_mesh(rd32(cpu.esp + 0x30), cpu.edi, rd32(cpu.esp + 0x28),
                        world_cull_mesh_crossing(converted));
                TRACE_SCENE_EVENT("mesh", cpu.edi, bounds_enabled, rejected ? 1u : replaced ? 2u : 0u);
                if (rejected || replaced) {
                    cpu.eip = BOUNDED_MESH_NEXT;
                    ++native;
                    continue;
                }
            }
        }
        if (in_scene && cpu.eip == DRAW_MESH && !clipped_mesh_return
            && world_cull_mesh_clip_begin(guest, rd32(cpu.esp + 4))) {
            clipped_mesh_return = rd32(cpu.esp);
            clipped_mesh_stack = cpu.esp;
        }
#endif
        if (region == RACE_REGION_HUD && cpu.eip == SCENE_START) {
            in_scene = true;
            race_drive_scene_started();
#if VITA_GOG_RACE_PLAY
            race_view_serial_note_scene(true);
            if (trace_scene) {
                trace_scene_nodes = trace_scene_meshes = 0;
                render_thread_scene_region(true, 0, 0);
            }
            const unsigned scene_tick_frame = race_tick_boonta_frame();
#if VITA_GOG_WORLD_CULL
            if (scene_branch_trace && scene_tick_frame && scene_branch_times_count < SCENE_BRANCH_TIMES) {
                branch_timing = &scene_branch_times[scene_branch_times_count++];
                *branch_timing = (SceneBranchTiming){.scene = sceKernelGetSystemTimeWide(),
                    .race_frame = scene_tick_frame, .frame = render_thread_last_frame() + 1};
                initial_branch_calls = scene_branch_calls;
                initial_branch_skips = scene_branch_skipped;
            }
#endif
            if (scene_tick_probe_wants(scene_tick_frame) && transfer(&cpu, true))
                scene_tick_probe_capture(guest, scene_tick_frame);
#endif
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
            face_list_stream_scene_begin(guest);
#endif
#if VITA_GOG_MESH_GROUP_WORKER && VITA_GOG_RACE_PLAY
            mesh_group_race_begin(guest);
#endif
#if VITA_GOG_RACE_PLAY
            wide_view_scene(guest, rd32(cpu.esp + 8));
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
            world_renderer_scene_start();
            race_drive_world_view(guest, rd32(cpu.esp + 8));
            if (scene_world() && world_cull_view_active()) {
                world_renderer_begin(rd32(cpu.esp + 8), race_drive_load_count(), world_cull_view_limit());
            }
            if (world_cull_tracing()) {
                // 09.48 (scene-diff): camera of the traced scene (rows and translation as the game keeps them).
                const uint32_t camera_ref = rd32(0x00df7f2c);
                const float *camera_matrix = camera_ref ? race_tick_mapped_read(camera_ref + 8, 12 * sizeof(float)) : NULL;
                if (camera_matrix) world_cull_trace_floats("camera", camera_ref, camera_matrix, 12);
                world_cull_trace_event("scene_path", world_renderer_requested(), race_drive_load_count(), 0);
            }
#endif
#if VITA_GOG_RACE_PLAY
            if (measure_mesh_phase) {
                scene_entry_time = sceKernelGetProcessTimeWide();
                scene_cpu = current_thread_cpu();
            }
            if (mesh_attribution || count_scene
#if VITA_GOG_MESH_GROUP_WORKER
                || mesh_group_race_requested()
#endif
            ) mesh_profile_scene_begin(preview);
            if (count_scene) scene_counter_scene_begin();
#if VITA_GOG_WORLD_CULL
            if (preview) {
                const uint32_t header = hangar_screen == HANGAR_RACER ? rd32(HANGAR_POD_HEADER) : 0;
                const uint32_t *pod = header ? race_tick_mapped_read(header, sizeof(*pod)) : NULL;
                if (hangar_screen == HANGAR_RACER) world_renderer_preview_probe(rd32(cpu.esp + 8), pod ? *pod : 0);
                // 11.29 (default since 11.32, marker menu-models-racer-off): the vehicle selection as a menu-models scene; the preview only
                // resets its state.
                const bool racer_models = hangar_screen == HANGAR_RACER && world_renderer_menu_models_screen(hangar_screen);
                world_renderer_preview_begin(rd32(cpu.esp + 8), pod && !racer_models ? *pod : 0);
                // 10.50 (point 27): the other menu screens with models draw them as resident meshes (default since 11.32, marker menu-models-off).
                if (hangar_screen != HANGAR_RACER || racer_models) world_renderer_menu_models_begin(rd32(cpu.esp + 8), hangar_screen);
            }
#endif
            if (boonta_measure) {
                // Keep the normal list preparation in live timing probes.
                // The old fixed-state classifier still labels replay draw calls.
                if ((!scene_cost_probe || boonta_replayed_frame) && !render_thread_list_worker_available()) face_pack_boonta_begin();
                ++boonta_scenes;
                boonta_scene_start = sceKernelGetSystemTimeWide();
                boonta_scene_draws = *boonta_drawn_batches;
                boonta_bridge_start = bridge_us;
                boonta_bridge_count = bridges;
                if (boonta_mode == BOONTA_WORLD_EMPTY || (scene_cost_probe && scene_cost_skip)) {
                    if (rd32(cpu.esp) != SCENE_END) {
                        fputs("boonta_world_error=scene_return\n", report);
                        return false;
                    }
                    // Keep the scene's two exported inputs for clients of the viewport.
                    wr32(0x00e374c0, rd32(rd32(cpu.esp + 4)));
                    wr32(0x00e67c04, rd32(cpu.esp + 8));
                    cpu.esp += 4;
                    cpu.eip = SCENE_END;
                    ++boonta_skips;
                    continue;
                }
            }
#endif
        } else if (in_scene && cpu.eip == SCENE_END) {
#if VITA_GOG_RACE_PLAY
            if (!scene_block && scene_dispatch.world_requested) race_scene_model_reference_drawn();
            race_view_serial_note_scene(false);
            scene_tick_probe_scene_end();
#if VITA_GOG_WORLD_CULL
            if (branch_timing) {
                branch_timing->end = sceKernelGetSystemTimeWide();
                branch_timing->native_calls = scene_branch_calls - initial_branch_calls;
                branch_timing->skipped = scene_branch_skipped - initial_branch_skips;
                branch_timing = NULL;
            }
            if (scene_branch_check.pending) {
                race_tick_flow_fast = scene_branch_check.linked_before;
                scene_branch_check.pending = false;
            }
#endif
#endif
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
            face_list_stream_scene_stage(true);
#endif
#if VITA_GOG_MESH_GROUP_WORKER && VITA_GOG_RACE_PLAY
            mesh_group_race_end();
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
            world_cull_mesh_clip_end(guest);
            world_renderer_scene_done();
            // The viewport consumes the remaining lists after this scene returns.
            world_renderer_old_faces(rd32(0x006930c8), rd32(0x00af30d8));
            world_renderer_end();
            world_cull_view_end();
#endif
#if VITA_GOG_RACE_PLAY
            if (count_scene) scene_counter_scene_end();
#endif
#if VITA_GOG_RACE_PLAY
            if (boonta_measure) {
                boonta_world_us += sceKernelGetSystemTimeWide() - boonta_scene_start;
                if ((!scene_cost_probe || boonta_replayed_frame) && !render_thread_list_worker_available()) face_pack_boonta_end();
                boonta_world_draws += *boonta_drawn_batches - boonta_scene_draws;
                boonta_queued_faces += rd32(0x006930c8) + rd32(0x00af30d8);
                boonta_world_bridge_us += bridge_us - boonta_bridge_start;
                boonta_world_bridges += bridges - boonta_bridge_count;
            }
            if (measure_mesh_phase) scene_done = sceKernelGetProcessTimeWide();
            if (mesh_profile && mesh_sample.active) ++mesh_profile->incomplete;
#endif
#if VITA_GOG_RACE_PLAY
            if (trace_scene) render_thread_scene_region(false, trace_scene_nodes, trace_scene_meshes);
#endif
            in_scene = false;
            ++scene_completed;
            race_drive_scene_finished();
        }
#endif
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST && VITA_GOG_RACE_HUD
        if (in_scene && (cpu.eip == MESH_FACE_DONE || cpu.eip == MESH_EMPTY_END))
            face_list_stream_scene_stage(false);
#endif
        if (execution->call_depth && cpu.eip == execution->return_address[execution->call_depth - 1]) {
#if VITA_GOG_RACE_PLAY
            if (tick_functions) tick_function_finish(execution->call_depth, sceKernelGetSystemTimeWide());
#endif
            --execution->call_depth;
#if VITA_GOG_NATIVE
            if (race_native_mode == RACE_NATIVE_SHADOW) race_native_shadow_return(&cpu, execution->call_depth);
            else if (race_native_mode == RACE_NATIVE_TIME) race_native_old_return(execution->call_depth);
#endif
#if VITA_GOG_RACE_PLAY
            if (tick_sampling) publish_sample(execution);
#endif
        }
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
        // 11.45: materials and pictures of the loaders (load_paths.c). A malloc inside starts its translation from here.
        if (!armed && execution == &game_execution && !scene_block && race_native_mode == RACE_NATIVE_ON && race_native_frame_on) {
            const bool previous_host = race_native_fiber_host;
            race_native_fiber_host = true;
            const bool done = load_paths_step(&cpu);
            race_native_fiber_host = previous_host;
            if (done) {
                ++native;
                continue;
            }
        }
#endif
#if VITA_GOG_RACE_PLAY
#if VITA_GOG_RACE_HUD
        if (cpu.eip == MENU_ANIMATION && region == RACE_REGION_TICK && run_model_animations(&cpu)) {
            ++native;
            continue;
        }
        if (cpu.eip == MENU_ANIMATION_RETURN && (animation.pending || animation.timing) && cpu.esp == animation.stack)
            check_model_animations();
        if (cpu.eip == HUD_SPLINE_SAMPLE && region == RACE_REGION_TICK && run_minimap_points(&cpu)) {
            ++native;
            continue;
        }
        if (cpu.eip == HUD_SPLINE_SAMPLE_RETURN && minimap.pending && cpu.esp == minimap.stack) check_minimap_points(&cpu);
        if (cpu.eip == HUD_SPLINE_SAMPLE_RETURN && region == RACE_REGION_TICK && run_minimap_dots(&cpu)) {
            ++native;
            continue;
        }
        if (cpu.eip == GENERATE_RACE_HUD_RETURN && minimap_dots.pending) check_minimap_dots();
        if (native_hud_region && region == RACE_REGION_TICK) {
            if (hud_map_pending && cpu.eip == MINIMAP_UPDATE_RETURN) {
                hud_map_pending = false;
                hud_map_rejected = !use_race_hud_map(&hud_map, true);
                if (hud_map_rejected || ++hud_map_checked == 3)
                    fprintf(report, "race_hud_native_map_verify=%s checks=%u\n",
                        hud_map_rejected ? "FAIL" : "PASS", hud_map_checked);
            }
            if (!hud_map_rejected && !cpu.fpu_valid && cpu.eip == GENERATE_RACE_HUD_RETURN
                && prepare_race_hud_map(cpu.ebp, &hud_map)) {
                if (hud_map_checked < 3) hud_map_pending = true;
                else if (use_race_hud_map(&hud_map, false)) {
                    ++hud_map_runs;
                    cpu.esp += 4;
                    cpu.eip = RACE_HUD_BEFORE_COUNTDOWN;
                    ++native;
                    continue;
                }
            }
        }
#if VITA_GOG_RACE_PLAY
        // CPU2 (09.77): about 240 of the 250 sprites are hidden; each one cost a call through the dispatcher (2.3 ms per picture).
        if (scene_block && cpu.eip == HUD_SPRITE_DRAW_RETURN && !hud_probe_region && !recording_hud_sprite)
            hud_sprite_skipped += select_race_hud_sprites(&cpu);
#endif
        if (native_hud_region && region == RACE_REGION_HUD) {
            if (cpu.eip == TOP_SPRITES_RETURN || cpu.eip == HUD_SPRITES_RETURN)
                race_hud_sprite_group = false;
            if (cpu.eip == HUD_SPRITE_DRAW_RETURN && race_hud_sprite_group)
                hud_sprite_skipped += select_race_hud_sprites(&cpu);
        }
        if (hud_probe_region && region == RACE_REGION_TICK && omit_race_hud && !cpu.fpu_valid) {
            if ((cpu.eip == GENERATE_RACE_HUD && rd32(cpu.esp) == GENERATE_RACE_HUD_RETURN)
                || (cpu.eip == RESET_MAP_POSITION && rd32(cpu.esp) == RESET_MAP_RETURN)) {
                ++hud_tick_omitted;
                race_tick_ret(&cpu, 0);
                ++native;
                continue;
            }
            if (cpu.eip == GENERATE_RACE_HUD_RETURN) {
                // Keep the original countdown, race judge, and viewport handling.
                cpu.esp += 4;
                cpu.eip = RACE_HUD_BEFORE_COUNTDOWN;
                ++hud_tick_omitted;
                ++native;
                continue;
            }
            if (cpu.eip == HUD_TIMER_LAYOUT_RETURN && rd32(cpu.ebp + 0x78) == 0) {
                // Rumble already decayed. The first lap has no lap-record sound or popup RNG.
                wr32(HUD_TIMER_LABEL, 0);
                cpu.esp += 4;
                cpu.eip = HUD_TIMER_EPILOGUE;
                ++hud_tick_omitted;
                ++native;
                continue;
            }
        }
        if (output_hud_region || hud_geometry_region) {
            if (recording_hud_sprite && cpu.eip == HUD_SPRITE_DRAW_RETURN) {
                if (!scene_dispatch.tail_job) race_tick_inline_memory = sprite_inline_memory;
                recording_hud_sprite = false;
                hud_sprite_cache_end(bridges == sprite_bridge_start && !cpu.fpu_valid, race_tick_status(&cpu));
            }
            if (native_hud_glyphs && hud_geometry_region
                && (cpu.eip == HUD_TEXT_RETURN || cpu.eip == TOP_TEXT_RETURN))
                menu_quad_hud_glyphs(false);
            if (cpu.eip == HUD_SPRITE_DRAW_RETURN || cpu.eip == HUD_TEXT_RETURN || cpu.eip == TOP_TEXT_RETURN
                || cpu.eip == HUD_SPRITES_RETURN || cpu.eip == TOP_SPRITES_RETURN) {
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
                if ((output_hud_region || hud_mark_original_quads) && (screen_hud_draw || hud_mark_original_quads)) face_pack_hud_mark(false);
#endif
                screen_hud_draw = false;
            }
            if (cpu.eip == HUD_SPRITES_RETURN || cpu.eip == TOP_SPRITES_RETURN) track_sprite_draw = false;
            if (cpu.eip == HUD_SPRITE_DRAW && track_sprite_draw && rd32(cpu.esp) == HUD_SPRITE_DRAW_RETURN) {
                const uint32_t offset = rd32(cpu.esp + 4) - SPRITE_ARRAY;
                const unsigned stride = HUD_SPRITE_WORDS * sizeof(uint32_t);
                const unsigned id = offset / stride;
                const bool own_sprite = offset % stride == 0 && id < HUD_SPRITE_LIMIT && !hud_probe_sprites.projected[id];
                screen_hud_draw = output_hud_region && own_sprite;
                if (own_sprite && sprite_packets && !cpu.fpu_valid && !rd32(0x0050c058)) {
                    uint16_t status = race_tick_status(&cpu);
                    const HudSpriteResult lookup = hud_sprite_cache_begin(id, race_drive_load_count(), cpu.esp, execution->x87_control, &status);
                    if (lookup == HUD_SPRITE_REUSED) {
                        cpu.fpu_sw = status & FP_COMPARE;
                        race_tick_ret(&cpu, 0);
                        ++native;
                        continue;
                    }
                    if (lookup == HUD_SPRITE_RECORD) {
                        sprite_bridge_start = bridges;
                        recording_hud_sprite = true;
                        if (!scene_dispatch.tail_job) {  // the flag belongs to the game thread, the scene pages do not use it
                            sprite_inline_memory = race_tick_inline_memory;
                            race_tick_inline_memory = false;
                        }
                    }
                }
                if (own_sprite && hud_geometry_region && omit_hud_geometry && !cpu.fpu_valid && !rd32(0x0050c058)) {
                    const uint32_t sprite = SPRITE_ARRAY + offset;
                    const uint32_t flags = rd32(sprite + 0x14);
                    if (flags & SPRITE_VISIBLE && flags & rd32(cpu.esp + 8) && rd32(sprite + 0x1c)) {
                        ++viewport_sprite_skips;
                        race_tick_ret(&cpu, 0);
                        ++native;
                        continue;
                    }
                }
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
                if ((output_hud_region || hud_mark_original_quads) && own_sprite) face_pack_hud_mark(true);
#endif
            }
            if ((cpu.eip == DRAW_HUD_TEXT && rd32(cpu.esp) == HUD_TEXT_RETURN)
                || (cpu.eip == DRAW_TOP_TEXT && rd32(cpu.esp) == TOP_TEXT_RETURN)) {
                screen_hud_draw = output_hud_region;
                if (hud_geometry_region && native_hud_glyphs) menu_quad_hud_glyphs(true);
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
                if (output_hud_region || hud_mark_original_quads) face_pack_hud_mark(true);
#endif
            }
        }
        if ((hud_probe_region || output_hud_region || hud_geometry_region) && region == RACE_REGION_HUD) {
            if (cpu.eip == PROJECT_VIEWPORT_SPRITES && rd32(cpu.esp) == PROJECT_VIEWPORT_RETURN) projecting_hud = true;
            if (cpu.eip == PROJECT_VIEWPORT_RETURN) projecting_hud = false;
            if (projecting_hud && cpu.eip == SPRITE_SET_VISIBLE) {
                const unsigned id = rd32(cpu.esp + 4) & 0xffffu;
                if (id < HUD_SPRITE_LIMIT) hud_probe_sprites.projected[id] = true;
            }
            if (cpu.eip == HUD_SPRITES_RETURN || cpu.eip == TOP_SPRITES_RETURN) {
                for (unsigned i = 0; i < hud_probe_sprites.count; ++i)
                    hud_probe_sprites.flags[i * HUD_SPRITE_WORDS + HUD_SPRITE_FLAGS] = hud_probe_sprites.saved[i];
                hud_probe_sprites.count = 0;
            }
            if (cpu.eip == DRAW_HUD_TEXT && rd32(cpu.esp) == 0x00483f90) {
                ++hud_text_lists;
                if (hud_geometry_region) viewport_dots = rd32(MINIMAP_DOT_COUNT);
                if (omit_race_hud || (hud_geometry_region && omit_hud_geometry)) {
                    wr32(HUD_TEXT_COUNT, 0);
                    // Enter the original minimap wrapper and keep its two RNG calls.
                    wr32(MINIMAP_DOT_COUNT, 1);
                }
            }
            if ((omit_race_hud || (hud_geometry_region && omit_hud_geometry)) && cpu.eip == DRAW_MINIMAP_DOTS && rd32(cpu.esp) == 0x004502a1)
                wr32(MINIMAP_DOT_COUNT, 0);
            if (cpu.eip == DRAW_TOP_TEXT && rd32(cpu.esp) == 0x00483f9f) {
                ++hud_text_lists;
                if (omit_race_hud || (hud_geometry_region && omit_hud_geometry)) wr32(TOP_TEXT_COUNT, 0);
            }
        }
        if (producer_trace && region == RACE_REGION_HUD) {
            if (cpu.eip == PROJECT_VIEWPORT_SPRITES && rd32(cpu.esp) == PROJECT_VIEWPORT_RETURN)
                producer_project = render_thread_producer_span(producer_trace, PRODUCER_PROJECT, 0);
            if (producer_project && cpu.eip == PROJECT_VIEWPORT_RETURN) {
                render_thread_producer_span(producer_trace, PRODUCER_PROJECT, producer_project);
                producer_project = 0;
            }
            if ((cpu.eip == DRAW_HUD_TEXT && rd32(cpu.esp) == HUD_TEXT_RETURN)
                || (cpu.eip == DRAW_TOP_TEXT && rd32(cpu.esp) == TOP_TEXT_RETURN))
                producer_text = render_thread_producer_span(producer_trace, PRODUCER_TEXT, 0);
            if (producer_text && (cpu.eip == HUD_TEXT_RETURN || cpu.eip == TOP_TEXT_RETURN)) {
                render_thread_producer_span(producer_trace, PRODUCER_TEXT, producer_text);
                producer_text = 0;
            }
            if (producer_sprites && (cpu.eip == HUD_SPRITES_RETURN || cpu.eip == TOP_SPRITES_RETURN)) {
                render_thread_producer_span(producer_trace, PRODUCER_SPRITES, producer_sprites);
                producer_sprites = 0;
            }
        }
        if (region == RACE_REGION_HUD && cpu.eip == DRAW_SPRITE_PASS) {
            const uint32_t caller = rd32(cpu.esp);
            if (caller == HUD_SPRITES_RETURN || caller == TOP_SPRITES_RETURN) {
                if (producer_trace) producer_sprites = render_thread_producer_span(producer_trace, PRODUCER_SPRITES, 0);
                world_renderer_hud_pass();
                track_sprite_draw = output_hud_region || hud_geometry_region;
                if (native_hud_region) {
                    race_hud_sprite_group = true;
                    menu_quad_race_hud(true);
                }
                if (hud_probe_region) {
                    ++hud_passes;
                    if (omit_race_hud) {
                        const unsigned count = rd32(SPRITE_COUNT);
                        uint32_t *flags = count <= HUD_SPRITE_LIMIT
                            ? race_tick_mapped_write(SPRITE_ARRAY, count * HUD_SPRITE_WORDS * sizeof(*flags)) : NULL;
                        if (flags && !hud_probe_sprites.count) {
                            const unsigned mask = caller == HUD_SPRITES_RETURN ? 1 : 0x800;
                            hud_probe_sprites.flags = flags;
                            hud_probe_sprites.count = count;
                            for (unsigned i = 0; i < count; ++i) {
                                uint32_t *item = &flags[i * HUD_SPRITE_WORDS + HUD_SPRITE_FLAGS];
                                hud_probe_sprites.saved[i] = *item;
                                if ((*item & SPRITE_VISIBLE) && (*item & mask)) {
                                    if (hud_probe_sprites.projected[i]) ++kept_hud;
                                    else {
                                        *item &= ~SPRITE_VISIBLE;
                                        ++hidden_hud;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        if (in_scene && cpu.eip == SCENE_CULL && rd32(cpu.esp) == SCENE_GROUP_CULL_RETURN) {
            const uint32_t bounds = rd32(cpu.esp + 4);
            const unsigned group_bounds_offset = 0x1c;
            if (bounds > group_bounds_offset) world_renderer_track_clip_ready(bounds - group_bounds_offset);
        }
#if VITA_GOG_RACE_PLAY
        if (!scene_block && scene_dispatch.stock_prefix && scene_dispatch.hud_requested
            && region == RACE_REGION_HUD && entry != HUD_HANDOFF && armed && cpu.eip == HUD_HANDOFF
            && race_tick_boonta_frame() >= 9 && (scene_dispatch.long_hud || race_tick_boonta_frame() < 128)) {
            scene_dispatch.hud_ready = true;
            *resume = HUD_HANDOFF;
#if VITA_GOG_NATIVE
            race_native_fibers_drop();  // the translated viewport function waits for its HUD part
#endif
            return transfer(&cpu, true);
        }
        if (scene_dispatch.world_requested && !scene_block && !resumed_world && scene_dispatch.enabled && in_scene
            && cpu.eip == WORLD_HANDOFF && armed && !boonta_replayed_frame && render_thread_producer()
            && race_tick_boonta_frame() >= 9 && race_tick_boonta_frame() < 128) {
            const unsigned load = race_drive_load_count();
            if (load != scene_dispatch.world_check_load) {
                scene_dispatch.world_check_load = load;
                scene_dispatch.world_checked = 0;
                scene_dispatch.world_check_pending = scene_dispatch.world_check_failed = false;
            }
            if (!scene_dispatch.world_check_failed) {
                scene_dispatch.world_check_last = capture_scene_view_output(&cpu, &scene_dispatch.world_expected);
                if (scene_dispatch.world_check_last == VIEW_TRANSFER_READY) {
                    if (scene_dispatch.world_checked >= VIEW_OUTPUT_CHECKS) {
                        scene_dispatch.world_ready = true;
                        *resume = WORLD_HANDOFF;
                        return transfer(&cpu, true);
                    }
                    scene_dispatch.world_check_pending = true;
                }
            }
        }
        if (!scene_block && scene_dispatch.world_check_pending && cpu.eip == HUD_HANDOFF) {
            const SceneViewportOutput *expected = &scene_dispatch.world_expected;
            scene_dispatch.world_check_pending = false;
            scene_dispatch.world_check_failed = *expected->count != 1
                || *expected->current_viewport != expected->default_viewport
                || memcmp(expected->positions, expected->camera_position, sizeof(expected->camera_position));
            if (!scene_dispatch.world_check_failed) ++scene_dispatch.world_checked;
        }
        if (scene_dispatch.world_job && scene_block && cpu.eip == VIEW_POSITION_WRITE) {
            cpu.ebx = 0;
            cpu.eip = VIEW_POSITION_DONE;
            ++native;
            continue;
        }
        if (in_scene && cpu.eip == WORLD_HANDOFF)
            TRACE_SCENE_EVENT("world_handoff", scene_block, scene_dispatch.enabled | scene_dispatch.world_requested << 1
                | scene_dispatch.stock_prefix << 2 | resumed_world << 3, render_thread_producer());
        if (!scene_block && scene_dispatch.enabled && !scene_dispatch.world_requested && !scene_dispatch.stock_prefix
            && in_scene && cpu.eip == WORLD_HANDOFF
            && (!scene_arena_compare || scene_arena_replay_arm == 3) && !race_view_serial_active() && !race_tick_scene_scratch_live && render_thread_producer()) {
            if (!run_scene_dispatch(execution, bridge, draw, user)) return false;
            if (scene_dispatch.hud_requested && scene_arena_lists_pending && cpu.eip == HUD_HANDOFF) {
                scene_dispatch.hud_ready = true;
                *resume = HUD_HANDOFF;
                return transfer(&cpu, true);
            }
            if (cpu.eip != 0x0044dd4e) continue;
        }
#endif
        if (scene_arena_capture && armed && in_scene) {
            if (cpu.eip == WORLD_HANDOFF && !scene_dispatch.world_requested) begin_scene_arena(&cpu);
            if (scene_arena_timing && cpu.eip == DRAW_NODE && !scene_arena_timing->root_begin
                && rd32(cpu.esp) == SCENE_ROOT_RETURN)
                scene_arena_timing->root_begin = sceKernelGetSystemTimeWide();
            if (cpu.eip == SCENE_ROOT_RETURN) record_scene_queue();
            if (scene_arena_timing && cpu.eip == SCENE_DRAIN_MODELS
                && rd32(cpu.esp) == SCENE_MODEL_QUEUE_DONE)
                scene_arena_timing->drain_begin = sceKernelGetSystemTimeWide();
            if (cpu.eip == SCENE_MODEL_QUEUE_DONE) {
                if (scene_arena_timing) scene_arena_timing->drain_end =
                    scene_arena_timing->end = sceKernelGetSystemTimeWide();
                if (!scene_arena_lists_pending) {
                    finish_scene_arena(true);
                    scene_arena_timing = NULL;
                }
            }
        }
        if (branch_timing) {
            if (cpu.eip == DRAW_NODE && !branch_timing->root && rd32(cpu.esp) == SCENE_ROOT_RETURN)
                branch_timing->root = sceKernelGetSystemTimeWide();
            else if (cpu.eip == SCENE_ROOT_RETURN) branch_timing->root_return = sceKernelGetSystemTimeWide();
            else if (cpu.eip == SCENE_DRAIN_MODELS && rd32(cpu.esp) == SCENE_MODEL_QUEUE_DONE)
                branch_timing->drain = sceKernelGetSystemTimeWide();
            else if (cpu.eip == SCENE_MODEL_QUEUE_DONE) branch_timing->drain_return = sceKernelGetSystemTimeWide();
        }
        if (scene_branch_check.pending) verify_scene_branch(&cpu);
        if (in_scene && (cpu.eip == TRACK_BRANCH_CHILDREN || cpu.eip == TRACK_BRANCH_CHILD_RETURN)
            && !cpu.fpu_valid && !cpu.fpu_top) {
            const bool after_child = cpu.eip == TRACK_BRANCH_CHILD_RETURN;
            const unsigned first = after_child ? cpu.ebp + 1 : 0;
            const unsigned children = after_child ? rd32(cpu.esp + 0x4c) : cpu.eax;
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_HUD
            const uint64_t subtree_started = count_scene && scene_counter.counting ? sceKernelGetSystemTimeWide() : 0;
#endif
            const unsigned next = world_renderer_stage_subtrees(cpu.edi, children, first);
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_HUD
            if (subtree_started) {
                scene_frame_counts.subtree_us += sceKernelGetSystemTimeWide() - subtree_started;
                ++scene_frame_counts.subtree_calls;
                scene_frame_counts.subtree_adopted += next > first;
            }
#endif
            TRACE_SCENE_EVENT(next > first ? "subtree_native" : "subtree_original", cpu.edi, first, next);
            if (next > first) {
                // Both hooked original blocks retire their caller argument.
                // The live loop bound is relative to that adjusted stack.
                cpu.esp += 4;
                if (!after_child) wr32(cpu.esp + 0x48, children);
                cpu.eax = children;
                cpu.ebp = next;
                flags_sub(&cpu, next, children, 4);
                cpu.eip = next < children ? TRACK_BRANCH_NEXT : TRACK_BRANCH_FINISH;
                ++native;
                continue;
            }
            if (race_tick_scene_branch_enabled() && !race_view_serial_active() && run_scene_branch(&cpu, children, first)) {
                TRACE_SCENE_EVENT("branch_skip", cpu.edi, first, cpu.ebp);
                ++native;
                continue;
            }
        }
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
        // Diagnostic: the node argument is read on entry only (the callee may reuse
        // its slot) and remembered for the return of the same call.
        if (in_scene && (cpu.eip == DRAW_NODE || cpu.eip == DRAW_NODE_RETURN) && world_cull_tracing()) {
            typedef struct { uint32_t stack, node, type, flags; } TracedNode;
            static TracedNode traced_nodes[64];
            static unsigned traced_depth;
            if (cpu.eip == DRAW_NODE) {
                const uint32_t node = rd32(cpu.esp + 4);
                if (node && race_tick_mapped_read(node, 0x14) && traced_depth < 64) {
                    traced_nodes[traced_depth] = (TracedNode){cpu.esp, node, rd32(node), rd32(node + 0x10)};
                    world_cull_trace_node(node, traced_nodes[traced_depth].type, traced_nodes[traced_depth].flags,
                        rd32(SCENE_BOUNDS_ENABLED), true, traced_depth);
                    // 09.48 (scene-diff): the bounds of each mesh group, to name the objects of a traced scene.
                    const float *box = (traced_nodes[traced_depth].type & 0xffffu) == 0x3064
                        ? race_tick_mapped_read(node + 0x1c, 6 * sizeof(float)) : NULL;
                    if (box) world_cull_trace_floats("box", node, box, 6);
                    ++traced_depth;
                }
            } else {
                while (traced_depth && traced_nodes[traced_depth - 1].stack < cpu.esp) --traced_depth;
                if (traced_depth && traced_nodes[traced_depth - 1].stack == cpu.esp) {
                    --traced_depth;
                    world_cull_trace_node(traced_nodes[traced_depth].node, traced_nodes[traced_depth].type,
                        traced_nodes[traced_depth].flags, rd32(SCENE_BOUNDS_ENABLED), false, traced_depth);
                }
            }
        }
#endif
        // rdModel3_DrawHNode(node) -> rdModel3_DrawMesh: the node is the caller's argument.
        if (in_scene && cpu.eip == DRAW_MESH) {
            world_renderer_scene_mesh(rd32(cpu.esp + 0x24), rd32(cpu.esp + 4));
            TRACE_SCENE_EVENT("draw_mesh", rd32(cpu.esp + 4), rd32(cpu.esp + 0x24), rd32(cpu.esp + 8));
        }
        if (in_scene && cpu.eip == DRAW_NODE && !cpu.fpu_valid && !cpu.fpu_top) {
            const uint32_t root = rd32(cpu.esp + 4);
            if ((native_track_root && world_renderer_produce_track_root(root))
                || world_renderer_coarse_root(root) || world_renderer_coarse_pod_root(root, cpu.esp)) {
                TRACE_SCENE_EVENT("node_native", root, native_track_root, 0);
                if (count_scene && scene_counter.counting) ++scene_frame_counts.native_nodes;
                race_tick_ret(&cpu, 0);
                ++native;
                continue;
            }
        } else if (in_scene && cpu.eip == DRAW_NODE) {
            world_renderer_pod_node_skipped(rd32(cpu.esp + 4), cpu.esp);
        }
        if (in_scene && cpu.eip == BOUNDED_GROUP)
            TRACE_SCENE_EVENT("group", rd32(cpu.esp + 0x30), rd32(cpu.esp + 0x14) & 0xffffu, rd32(SCENE_BOUNDS_ENABLED));
        if (in_scene && cpu.eip == BOUNDED_GROUP && scene_world()) {
            const uint32_t group = rd32(cpu.esp + 0x30);
            const unsigned visibility = rd32(cpu.esp + 0x14) & 0xffffu;
            if (!world_renderer_prepare_track_records(group, visibility)
                && world_renderer_replaces(group, visibility, rd32(SCENE_BOUNDS_ENABLED) != 0)) {
                TRACE_SCENE_EVENT("group_native", group, visibility, 0);
                if (count_scene && scene_counter.counting) ++scene_frame_counts.native_groups;
                cpu.eip = BOUNDED_GROUP_DONE;
                ++native;
                continue;
            }
        }
        if (in_scene && cpu.eip == GROUP_RECORDS_END && world_renderer_track_records_pending()) {
            const uint32_t group = rd32(cpu.esp + 0x30);
            const uint32_t first = rd32(cpu.esp + 0x28) + GROUP_RECORD_BYTES;
            const uint32_t instance = rd32(0x0050c6b0);
            uint32_t *count = instance ? race_tick_mapped_write(instance + 0x74, sizeof(*count)) : NULL;
            if (count && world_renderer_attach_track_records(group, first)) {
                TRACE_SCENE_EVENT("group_records", group, first, cpu.esi);
                *count = cpu.esi;
                cpu.eip = BOUNDED_GROUP_DONE;
                ++native;
                continue;
            }
        }
        if (in_scene && cpu.eip == TRACK_RECORD_DRAW && world_renderer_track_records_pending()) {
            const uint32_t record = rd32(cpu.esp + 4);
            if (native_track_root && !cpu.fpu_valid && !tick_functions && !tick_sampling
                && record == cpu.esi && rd32(cpu.esp) == TRACK_RECORD_RETURN
                && execution->call_depth
                && execution->return_address[execution->call_depth - 1] == TRACK_RECORD_RETURN) {
                unsigned next = cpu.edi, children;
                uint32_t next_record = record;
                if (!world_renderer_consume_track_siblings(cpu.ebx, cpu.ecx, &next_record, &next, &children))
                    return false;
                if (next != cpu.edi) {
                    // Simulate the leaf return and the caller's final count and link update.
                    --execution->call_depth;
                    cpu.esp += 8;
                    cpu.eax = children;
                    cpu.esi = next_record;
                    cpu.edi = next;
                    flags_sub(&cpu, next, children, 4);
                    cpu.eip = next < children ? TRACK_RECORD_CHILDREN : TRACK_RECORD_FINISH;
                    ++native;
                    continue;
                }
            }
            if (!world_renderer_consume_track_record(record)) return false;
        }
        if (native_track_root && in_scene && cpu.eip == SCENE_MODEL_QUEUE_DONE
            && !world_renderer_track_root_drained()) return false;
        if (boonta_measure && in_scene && cpu.eip == DRAW_MESH) ++boonta_meshes;
#endif
#if VITA_GOG_RACE_PLAY
        if (trace_scene && in_scene) {
            trace_scene_nodes += cpu.eip == DRAW_NODE;
            trace_scene_meshes += cpu.eip == DRAW_MESH;
        }
#endif
        if ((region == RACE_REGION_SCENE || in_scene) && measure_mesh_phase) {
            if (cpu.eip == DRAW_MESH) {
                if (!first_mesh_time) {
                    first_mesh_time = sceKernelGetProcessTimeWide();
                    first_mesh_cpu = current_thread_cpu();
                }
                ++phase_meshes;
                in_mesh_phase = true;
            } else if (in_mesh_phase && (cpu.eip == MESH_FACE_DONE || cpu.eip == MESH_EMPTY_END)) {
                last_mesh_time = sceKernelGetProcessTimeWide();
                in_mesh_phase = false;
            } else if (cpu.eip == FLUSH_OPAQUE && !opaque_begin) {
                opaque_begin = sceKernelGetProcessTimeWide();
            } else if (cpu.eip == FLUSH_ALPHA && !alpha_begin) {
                alpha_begin = sceKernelGetProcessTimeWide();
            } else if (cpu.eip == SCENE_MODEL_QUEUE_DONE) {
                queue_done = sceKernelGetProcessTimeWide();
                submitted_cpu = current_thread_cpu();
            }
        }
#if VITA_GOG_MESH_GROUP_WORKER
        if (cpu.eip == MESH_GROUP_ENTRY && mesh_group_dispatch_enabled()) mesh_group_begin(guest, cpu.esp);
        if (cpu.eip == MESH_GROUP_RETURN && mesh_group_dispatch_enabled()) mesh_group_end();
#if VITA_GOG_RACE_PLAY
        if (in_scene && cpu.eip == SCENE_DRAIN_MODELS && rd32(cpu.esp) == SCENE_MODEL_QUEUE_DONE)
            mesh_group_race_prepare(guest);
#endif
#endif
#if VITA_GOG_WORLD_CULL
        if (in_scene && cpu.eip == DRAW_MESH && !cpu.fpu_valid && !cpu.fpu_top && world_renderer_preview_partial()
            && world_renderer_partial_mesh(rd32(cpu.esp + 4))) {
            // Preview pod drawn in parts: its native meshes are not drawn again.
            finish_skipped_mesh(rd32(cpu.esp + 4));
            race_tick_ret(&cpu, 0);
            ++native;
            continue;
        }
        if (in_scene && scene_world()) {
            if (cpu.eip == DRAW_MESH) {
                const WorldCategory group = mesh_attribution
                    ? world_groups[mesh_profile_group(rd32(cpu.esp + 8))] : WORLD_EFFECT;
                if (!cpu.fpu_valid && !cpu.fpu_top
                    && (world_renderer_partial_mesh(rd32(cpu.esp + 4))
                        || world_renderer_place(group, rd32(cpu.esp + 4), rd32(cpu.esp + 8)))) {
                    TRACE_SCENE_EVENT("mesh_skip", rd32(cpu.esp + 4), rd32(cpu.esp + 0x24), rd32(cpu.esp + 8));
                    finish_skipped_mesh(rd32(cpu.esp + 4));
                    race_tick_ret(&cpu, 0);
                    ++native;
                    continue;
                }
                world_renderer_legacy_mesh(rd32(cpu.esp + 0x24), rd32(cpu.esp + 8), rd32(cpu.esp + 4));
                world_renderer_old_mesh(group);
            } else if (cpu.eip == FLUSH_OPAQUE) {
                world_renderer_old_faces(rd32(0x006930c8), 0);
            } else if (cpu.eip == FLUSH_ALPHA) {
                world_renderer_old_faces(0, rd32(0x00af30d8));
            }
        }
#endif
        if (mesh_attribution && (region == RACE_REGION_SCENE || in_scene)) mesh_profile_dispatch(&cpu);
#if VITA_GOG_MESH_GROUP_WORKER
        if (in_scene && (cpu.eip == DRAW_NODE || cpu.eip == DRAW_NODE_RETURN || cpu.eip == QUEUE_MESH)
            && !mesh_attribution && mesh_group_race_requested()) mesh_profile_dispatch(&cpu);
        if (in_scene && cpu.eip == DRAW_MESH && mesh_group_race_requested())
            mesh_group_race_use(rd32(cpu.esp + 4), rd32(cpu.esp + 8));
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_HUD
        // Marker scene-counters: here a DRAW_MESH stays on the old path, DRAW_NODE and BOUNDED_GROUP on the original.
        if (count_scene && in_scene) scene_counter_dispatch(&cpu);
#endif
        if ((retained_model_frame || static_track_scene_pending()) && cpu.eip == FLUSH_OPAQUE && !static_track_model_opaque(guest)) return false;
#if VITA_GOG_WORLD_CULL
        if (in_scene && cpu.eip == TRANSFORM_PRIMARY && !cpu.fpu_valid) {
            const unsigned handle = world_renderer_track_draw_candidate(rd32(cpu.ebp + 8),
                rd32(cpu.ebp + 12), (int32_t)rd32(cpu.ebp + 0x14));
            if (handle && run_retained_model(&cpu, handle)) {
                ++native;
                continue;
            }
        }
#endif
        if ((retained_model_frame || mesh_profile) && region != RACE_REGION_TICK && cpu.eip == TRANSFORM_PRIMARY) {
            const MeshGroup group = mesh_attribution && mesh_sample.active ? mesh_sample.group : MESH_OTHER;
            const uint32_t mesh = rd32(cpu.ebp + 8), model = rd32(cpu.ebp + 12);
            const int32_t secondary = (int32_t)rd32(cpu.ebp + 0x14);
            if (mesh_profile && group == MESH_TRACK && race_drive_mesh_diagnostics()) {
                const uint64_t began = sceKernelGetProcessTimeWide();
                mesh_sample.decision = static_track_group_eligibility(guest, mesh, model, secondary);
                mesh_eligibility_us += sceKernelGetProcessTimeWide() - began;
            }
            if (native_model_frame && (group == MESH_PLAYER || retained_planet_frame) && !cpu.fpu_valid) {
                const StaticTrackResult candidate = static_track_mesh(guest, mesh, model, secondary,
                    false, STATIC_TRACK_NATIVE_MODEL);
                if (mesh_profile) mesh_sample.decision = candidate.decision;
                if (candidate.decision == TRACK_GPU && run_retained_model(&cpu, 0)) {
                    ++native;
                    continue;
                }
            }
            if (!cpu.fpu_valid && retained_model_frame && (!native_model_frame || race_drive_retained_track_bundles())) {
                const bool other_pod = !race_drive_retained_player_only()
                    && ((preview && hangar_screen == 9) || group == MESH_OPPONENT);
                const bool pod = !native_model_frame && race_drive_retained_models() && (group == MESH_PLAYER || other_pod);
                const bool terrain = race_drive_retained_track() && group == MESH_TRACK && current_mesh_leaf
                    && (race_drive_retained_track_bundles() || !retained_track_leaf || retained_track_leaf == current_mesh_leaf);
                if (pod || terrain) {
                    const StaticTrackResult candidate = static_track_mesh(guest, mesh, model, secondary,
                        false, terrain ? STATIC_TRACK_GROUP : STATIC_TRACK_POD);
                    if (mesh_profile) mesh_sample.decision = candidate.decision;
                    if (candidate.decision == TRACK_GPU && run_retained_model(&cpu, 0)) {
                        if (terrain && !retained_track_leaf && cpu.eip == MESH_FACE_DONE) {
                            retained_track_leaf = current_mesh_leaf;
                            if (race_drive_mesh_diagnostics()) {
                                fprintf(report, "retained_track_leaf=%08" PRIx32 " meshes=%" PRIu32 "\n",
                                    retained_track_leaf, rd32(retained_track_leaf + 0x14));
                            }
                        }
                        ++native;
                        continue;
                    }
                }
            }
        }
        if (autopilot_pod && cpu.eip == PLAYER_CONTROL && rd32(cpu.esp + 4) == autopilot_pod) {
            cpu.eip = AUTOPILOT_CONTROL;
        }
#if VITA_GOG_COLLISION_LIVE
        if (inspect_collision && cpu.eip == COLLISION_TICK_ENTRY
            && !collision_shadow.pending && !cpu.fpu_valid && !cpu.fpu_top
            && collision_tick_prepare(guest, &collision_shadow, cpu.esp, race_tick_status(&cpu), true, race_drive_collision_bounds()) == COLLISION_APPLY) {
            collision_tick_apply(&collision_shadow);
            cpu.fpu_sw = collision_shadow.status & FP_COMPARE;
            fpush(&cpu, 0.0);
            race_tick_ret(&cpu, 0);
            ++native;
            continue;
        }
#endif
        if (inspect_spline && cpu.eip == SPLINE_ENTRY
            && (spline_fast || spline_checked[spline_variant][0] < SPLINE_CHECKS
                || spline_checked[spline_variant][1] < SPLINE_CHECKS)
            && run_spline_call(&cpu, &spline_shadow)) {
            ++native;
            continue;
        }
        if (inspect_vector && cpu.eip == VECTOR_LENGTH && !vector_length_failed) {
            if (run_vector_length(&cpu, &vector_shadow)) {
                ++native;
                continue;
            }
            vector_length_fallback += !vector_shadow.checking;
        }
        if (hud_geometry_region && native_hud_glyphs && menu_quad_glyph_boundary(cpu.eip)) {
            MenuQuadRegisters registers = {cpu.eax, cpu.ecx, cpu.edx, cpu.esp, eflags_pack(&cpu), race_tick_status(&cpu)};
            uint32_t destination;
            if (menu_quad_glyph(cpu.eip, &registers, execution->x87_control, !cpu.fpu_valid, &destination)) {
                cpu.eax = registers.eax;
                cpu.ecx = registers.ecx;
                cpu.edx = registers.edx;
                cpu.esp = registers.esp;
                cpu.eip = destination;
                cpu.fpu_sw = registers.status & FP_COMPARE;
                eflags_unpack(&cpu, registers.flags);
                ++native;
                continue;
            }
        }
        if (region != RACE_REGION_TICK && (cpu.eip == MENU_QUAD_ENTRY || cpu.eip == MENU_QUAD_RETURN)
            && menu_quad_arm_boundary(cpu.eip)) {
            MenuQuadRegisters registers = {cpu.eax, cpu.ecx, cpu.edx, cpu.esp, eflags_pack(&cpu), race_tick_status(&cpu)};
            if (menu_quad_arm(cpu.eip, &registers, execution->x87_control, !cpu.fpu_valid)) {
                cpu.eax = registers.eax;
                cpu.ecx = registers.ecx;
                cpu.edx = registers.edx;
                cpu.esp = registers.esp;
                cpu.eip = MENU_QUAD_RETURN;
                cpu.fpu_sw = registers.status & FP_COMPARE;
                eflags_unpack(&cpu, registers.flags);
                ++native;
                continue;
            }
        }
        if (cpu.eip == MENU_SHUTDOWN) {
            const uint32_t stack = cpu.esp, caller = rd32(stack);
            if (caller < 0x00401005 || caller >= 0x004a5000) return false;
            // Each release list can issue thousands of daFree calls. Finish the
            // confirmed menu teardown within the guest before returning to ARM.
            uint32_t returned = 0;
            if (!transfer(&cpu, true) || !bridge(guest, user, MENU_SHUTDOWN, caller)
                || uc_reg_read(guest, UC_X86_REG_EIP, &returned) != UC_ERR_OK || returned != caller
                || !transfer(&cpu, false) || cpu.esp != stack + 4) {
                fprintf(report, "race_tick_error=menu_shutdown returned=%08" PRIx32 " expected=%08" PRIx32 "\n",
                    returned, caller);
                return false;
            }
            fprintf(report, "race_menu_cleanup=complete resume=%08" PRIx32 " prior_bridges=%u\n", caller, bridges);
            cpu.eip = caller;
            ++native;
            continue;
        }
        bool format_error = false;
        if (region == RACE_REGION_TICK && cpu.eip == FLOAT_FORMAT && run_float_format(&cpu, bridge, user, &format_error)) {
            if (format_error) return false;
            ++native;
            continue;
        }
        if (cpu.eip >= WIN32_AUDIO_THUNKS && cpu.eip < WIN32_AUDIO_THUNKS_END) {
            uint32_t result;
            unsigned argument_bytes;
            if (!draw(guest, user, cpu.eip, cpu.esp, &result, &argument_bytes)) {
                fprintf(report, "race_audio_error pc=%08" PRIx32 "\n", cpu.eip);
                return false;
            }
            cpu.eax = result;
            race_tick_ret(&cpu, argument_bytes);
            ++native;
            continue;
        }
#endif
        const bool at_ftol = cpu.eip == FTOL;
        int64_t ftol_value = 0;
        const bool ftol_ready = at_ftol && !ftol_mismatch && ftol_result(&cpu, &ftol_value);
        if (at_ftol) {
            static bool first_ftol = true;
            if (first_ftol) {
                fprintf(report, "race_tick_ftol_setup ready=%u input=%.17g top=%d valid=%02x status=%04x control=%04x ne=%u\n",
                    ftol_ready, cpu.st[cpu.fpu_top], cpu.fpu_top, cpu.fpu_valid, race_tick_status(&cpu),
                    execution->x87_control, x87_native_exceptions);
                first_ftol = false;
            }
        }
        if (ftol_ready && ftol_checked == FTOL_CHECKS) {
            run_ftol(&cpu, ftol_value);
            ++ftol_arm;
            ++native;
            continue;
        }
        if (!use_reference_list && cpu.eip != FLOAT_FORMAT) {
            if (
#if VITA_GOG_RACE_LIST
                (list_return && (run_list_kernel(&cpu) || run_list_draw(&cpu, draw, user))) ||
#endif
#if VITA_GOG_RACE_SCENE
                (region != RACE_REGION_TICK && run_scene_kernel(&cpu, true)) ||
#endif
#if VITA_GOG_RACE_PLAY
                run_pod_lod(&cpu)
#else
                false
#endif
            ) {
                ++native;
                continue;
            }
#if VITA_GOG_RACE_PLAY
            if (vehicle_return && linked_vehicle_path) {
#if VITA_GOG_NATIVE
                // The chained vehicle code continues in the callee after race_tick_call.
                native_in_vehicle = true;
#endif
                const unsigned count = race_tick_vehicle_step(&cpu, MAX_BLOCKS - native, vehicle_depth);
#if VITA_GOG_NATIVE
                native_in_vehicle = false;
#endif
                if (count) {
                    native += count;
                    linked_blocks += count;
                    if (link_contact) linked_contact_blocks += count;
                    continue;
                }
            }
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
            if (private_list_pack && list_return && cpu.eip == LIST_PACK) {
                // The normal native batcher binds live output pointers.
                // Execute the same original x87 packer against owned arrays.
                if (!run_lifted_list_pack(&cpu, &native)) {
                    scene_dispatch.stopped_pc = cpu.eip;
                    scene_dispatch.stop_reason = 4;
                    return false;
                }
                continue;
            }
#endif
            if (cpu.eip != MESH_FACE_LOOP && cpu.eip != LIST_PACK
#if VITA_GOG_RACE_PLAY
                && (cpu.eip != PREVIEW_ALLOC || (preview ? preview_arm : !alloc_x86))
                && ((cpu.eip != MENU_PRELUDE && cpu.eip != MENU_TREE && cpu.eip != MENU_DEFAULT_CALLBACK) || use_menu_paths
                    || (menu_prelude && prelude_native && cpu.eip == MENU_PRELUDE))  // 09.42: race prelude
                && !(original_vehicle && (cpu.eip == VEHICLE_CONTROL || cpu.eip == VEHICLE_PHYSICS))
#endif
                && step_region(&cpu, widgets, execution)) {
                ++native;
#if VITA_GOG_RACE_PLAY
                bool advanced = true;
                // The linked contact routine can return to a regular ARM callee.
                // Keep its normal batching and stop at the outer contact return.
                if (batch_dispatch && !(vehicle_return && (link_vehicle || link_contact))) {
                    const unsigned batch_start = native;
                    while (native < MAX_BLOCKS && cpu.eip != end && !dispatch_boundary(cpu.eip)
#if VITA_GOG_NATIVE
                        && !native_due(execution, &cpu)
#endif
#if VITA_GOG_RACE_HUD && VITA_GOG_WORLD_CULL
                        && (!clipped_mesh_return || cpu.eip != clipped_mesh_return)
#endif
                        && (!measure_vehicle || cpu.eip != vehicle_return)
                        && (!spline_shadow.active || cpu.eip != spline_shadow.call.params[0])
                        && (!vector_shadow.checking || cpu.eip != vector_shadow.result.eip)
#if VITA_GOG_COLLISION_LIVE
                        && (!collision_shadow.pending || cpu.eip != collision_shadow.resume)
#endif
                        && (!tick_cost || (tick_cost_site(cpu.eip) == TICK_COST_SITES
                            && (!tick_span_count || cpu.eip != tick_spans[tick_span_count - 1].resume)))) {
                        if (execution->call_depth && cpu.eip == execution->return_address[execution->call_depth - 1]) {
                            if (tick_functions) tick_function_finish(execution->call_depth, sceKernelGetSystemTimeWide());
                            --execution->call_depth;
#if VITA_GOG_NATIVE
                            if (race_native_mode == RACE_NATIVE_SHADOW) race_native_shadow_return(&cpu, execution->call_depth);
                            else if (race_native_mode == RACE_NATIVE_TIME) race_native_old_return(execution->call_depth);
#endif
                            if (tick_sampling) publish_sample(execution);
                        }
#if VITA_GOG_COLLISION_LIVE
                        if (trace_collision) collision_tick_trace_block(cpu.eip, cpu.esp, race_tick_status(&cpu));
#endif
                        advanced = step_region(&cpu, widgets, execution);
                        if (!advanced) {
                            break;
                        }
                        ++native;
                    }
                    if (dispatch_benchmark) {
                        batched_blocks += native - batch_start;
                    }
                }
                if (!advanced) {
                    // Resume Unicorn at the exact failed instruction within the block.
                    goto bridge_block;
                }
#endif
                continue;
            }
        }
#if VITA_GOG_RACE_PLAY
        if ((mesh_native || hangar_native) && region != RACE_REGION_TICK && cpu.eip == MESH_FACE_LOOP && step_block(&cpu)) {
            ++fallback_meshes;
            ++native;
            continue;
        }
#endif
#if VITA_GOG_RACE_PLAY
bridge_block: ;
        if (draw && (armed || region == RACE_REGION_LOAD || !menu_host_emulated) && !scene_block && execution == &game_execution
            && cpu.eip >= 0x50000000
            && !direct_host_off && (region == RACE_REGION_TICK || region == RACE_REGION_MENU_PRELUDE
                || region == RACE_REGION_HUD_OCCLUSION || region == RACE_REGION_LOAD
                // 11.44: the depth buffer lock of the occlusion test in pictures that the game thread draws (camera flight, countdown):
                // two bridges, 0.5 ms each picture. Not while CPU2 draws: the lock fetches its picture first, with the hook.
                || (region == RACE_REGION_HUD && !race_tick_scene_tail_running()))
            && race_tick_direct_host(cpu.eip)) {
            uint32_t result;
            unsigned argument_bytes;
            if (draw(guest, user, cpu.eip, cpu.esp, &result, &argument_bytes)) {
                cpu.eax = result;
                race_tick_ret(&cpu, argument_bytes);
                ++native;
                continue;
            }
        }
        if (cpu.eip >= 0x50000000 && !scene_block && execution == &game_execution) {
            const RaceMenuHost host = race_tick_direct_menu_host(cpu.eip);
            // 11.37: _read is translated for the file calls of the game; its Unicorn hook (menu_memory_sites) no longer sees them.
            // CPU2 finishes its menu picture before the read writes into the game memory or the heap grows.
            if ((host == RACE_MENU_HOST_FILE_READ || host == RACE_MENU_HOST_HEAP) && menu_image_entered()
                && !menu_memory_event(host == RACE_MENU_HOST_HEAP ? MENU_WAIT_CRT : MENU_WAIT_FILE, cpu.eip, rd32(cpu.esp))) return false;
            uint32_t result;
            unsigned argument_bytes;
            if (draw && host != RACE_MENU_HOST_NONE && race_tick_menu_host_allowed() && !race_view_serial_private_stack()
                && (host != RACE_MENU_HOST_DRAW || (menu_host_region(region) && !race_tick_scene_tail_running()))
                && draw(guest, user, cpu.eip, cpu.esp, &result, &argument_bytes)) {
                cpu.eax = result;
                race_tick_ret(&cpu, argument_bytes);
                ++menu_host_calls[host];
                ++native;
                continue;
            }
        }
        if (draw && cpu.eip >= 0x50002000
            && ((scene_block && scene_dispatch.tail_job) || race_view_serial_direct_devices())) {
            uint32_t result;
            unsigned argument_bytes;
            if (draw(guest, user, cpu.eip, cpu.esp, &result, &argument_bytes)) {
                cpu.eax = result;
                race_tick_ret(&cpu, argument_bytes);
                ++native;
                continue;
            }
        }
        // The batched dispatcher also arrives here if an import has no generated block.
        if (use_menu_timer && cpu.eip >= 0x50000000 && cpu.eip < 0x50001000) {
            uint32_t result;
            unsigned argument_bytes;
            if (draw(guest, user, cpu.eip, cpu.esp, &result, &argument_bytes)) {
                cpu.eax = result;
                race_tick_ret(&cpu, argument_bytes);
                ++timer_calls;
                ++native;
                continue;
            }
        }
#endif
        const uint32_t pc = cpu.eip;
#if VITA_GOG_RACE_PLAY
        if (__builtin_expect(race_tick_scene_scratch_live, false)) race_tick_scene_scratch_bridge(pc);
        if (scene_block) {
            // Resume on the original dispatcher at the first unhandled
            // instruction. All completed draws and guest writes stand.
            scene_dispatch.first_bridge = pc;
            return !scene_dispatch.tail_job;
        }
#endif
#if VITA_GOG_NATIVE
        if (execution == &game_execution && race_native_await_eip && pc == race_native_await_eip) {
            // A deeper frame runs the awaited return address of a waiting
            // translation on Unicorn. A stop there would not move: step one
            // instruction past it; later bridges stop at the await again.
            uint32_t stepped = 0;
            bool moved = transfer(&cpu, true);
#if VITA_GOG_RACE_PLAY
            unicorn_ledger_begin(LEDGER_CHECK, region, pc);
#endif
            moved = moved && uc_emu_start(guest, pc, 0, 0, 1) == UC_ERR_OK;
#if VITA_GOG_RACE_PLAY
            unicorn_ledger_end();
#endif
            if (!moved || uc_reg_read(guest, UC_X86_REG_EIP, &stepped) != UC_ERR_OK || !transfer(&cpu, false)) {
                fprintf(report, "race_tick_error=native_await_step pc=%08" PRIx32 "\n", pc);
                return false;
            }
            cpu.eip = stepped;
            ++race_tick_native_await_steps;
            ++native;
            continue;
        }
#endif
        uint32_t next = execution->call_depth ? execution->return_address[execution->call_depth - 1] : end;
#if VITA_GOG_NATIVE
        // A waiting translation resumes at its await unless a deeper old call
        // returns first; Unicorn must stop there, not run past it.
        if (execution == &game_execution && race_native_await_eip && (!execution->call_depth
                || execution->return_stack[execution->call_depth - 1] >= race_native_await_esp))
            next = race_native_await_eip;
#endif
#if VITA_GOG_RACE_PLAY
        if (measure_vehicle && vehicle_return) ++vehicle_bridges;
        if (profile_preview && (pc == PREVIEW_ALLOC || pc == PREVIEW_ALLOC_LARGE || pc == PREVIEW_ALLOC_NEW_ARENA)) {
            ++allocation_bridges;
        }
        const bool lift_eligible = armed && list_return && pc == LIST_PACK && !cpu.fpu_valid
            && (execution->x87_control & 0x0f00) == 0x0200 && (!x87_native_exceptions || (execution->x87_control & 0x003f) == 0x003f)
            && !list_pack_mismatch;
        const bool verify_pack = lift_eligible && list_pack_checked < LIST_PACK_CHECKS
            && (lift_list_pack || race_drive_benchmark_list_pack());
        CPU pack_expected;
        bool pack_complete = false;
        if (verify_pack) {
            list_pack_snapshot(&list_pack_before, cpu.ebp);
            pack_expected = cpu;
            unsigned blocks = 0;
            pack_complete = run_lifted_list_pack(&pack_expected, &blocks);
            list_pack_snapshot(&list_pack_expected, cpu.ebp);
            list_pack_restore(&list_pack_before, cpu.ebp);
        } else if (lift_eligible && lift_list_pack && list_pack_checked == LIST_PACK_CHECKS) {
            if (!run_lifted_list_pack(&cpu, &native)) {
                fprintf(report, "lifted_list_pack_error pc=%08" PRIx32 "\n", cpu.eip);
                return false;
            }
            ++lifted_list_packs;
            continue;
        }
#endif
        if (!first_unlifted && cpu.eip >= 0x401000 && cpu.eip < 0x004a5000
            && cpu.eip != 0x00426920 && cpu.eip != 0x00440df0 && cpu.eip != 0x00480540
            && cpu.eip != 0x004276c0 && cpu.eip != 0x00427880) {
            first_unlifted = cpu.eip;
        }
        const uint64_t began = sceKernelGetProcessTimeWide();
        if (bridges == 0 && native == 1) {
            static bool first_bridge = true;
            if (first_bridge) {
                fprintf(report, "race_tick_first_bridge pc=%08" PRIx32 " destination=%08" PRIx32 "\n", cpu.eip, next);
                fflush(report);
                first_bridge = false;
            }
        }
        const bool verify_ftol = ftol_ready && ftol_checked < FTOL_CHECKS;
        CPU expected;
        uint16_t expected_status = 0, expected_control = execution->x87_control;
        if (verify_ftol) {
            expected = cpu;
            // Compare Unicorn from the same pre-call state. The scratch words
            // are overwritten by both implementations before they are read.
            run_ftol(&expected, ftol_value);
            expected_status = race_tick_status(&expected);
        }
#if VITA_GOG_RACE_LIST
        list_pack_bridge = list_return && pc == LIST_PACK;
#endif
#if VITA_GOG_RACE_PLAY
        race_view_serial_note_bridge(region, pc, next, native);
#endif
        // 10.27: many bridges no longer end the game. A menu page loads the textures of all pods in one go, and the port can take a menu
        // for a race picture ("Buy Parts" until 10.26). On the race paths only a bridge that comes back with the same registers again
        // and again stops it, or a number no picture can need. A menu may wait for the player as long as it takes.
        enum { BRIDGES_NOTED = 4096, BRIDGES_REPEATED = 4096, BRIDGES_IN_RACE = 200000 };
        const uint32_t bridge_registers[] = {pc, cpu.eax, cpu.ecx, cpu.edx, cpu.ebx, cpu.esp, cpu.ebp, cpu.esi, cpu.edi};
        repeated_bridges = memcmp(bridge_registers, last_bridge, sizeof(last_bridge)) ? 0 : repeated_bridges + 1;
        memcpy(last_bridge, bridge_registers, sizeof(last_bridge));
        if (++bridges == BRIDGES_NOTED && armed) {
            static unsigned lines;
            if (lines++ < 8) fprintf(report, "race_tick_bridges_many region=%d pc=%08" PRIx32 " destination=%08" PRIx32 "\n", (int)region, pc, next);
        }
        // 10.35: a menu on the paths of the race keeps the rule of the menus (Buy Parts, 10.27).
        const bool within_limit = !armed || menu_race || (repeated_bridges < BRIDGES_REPEATED && bridges < BRIDGES_IN_RACE);
        const bool saved = within_limit && transfer(&cpu, true);
        const bool executed = saved && bridge(guest, user, pc, next);
        const bool loaded = executed && transfer(&cpu, false);
        const bool bridged = loaded;
        uint32_t resume = next;
#if VITA_GOG_RACE_LIST
        if (list_pack_stopped) {
            resume = LIST_SUBMIT;
            ++list_pack_resumes;
        }
        list_pack_bridge = list_pack_stopped = false;
#endif
        if (guest_menu_exited) return false;
        if (!bridged) {
            fprintf(report, "race_tick_error=bridge pc=%08" PRIx32 " destination=%08" PRIx32
                " count=%u limit_ok=%u saved=%u executed=%u loaded=%u\n",
                pc, next, bridges, within_limit, saved, executed, loaded);
            return false;
        }
#if VITA_GOG_RACE_PLAY
        if (verify_pack) {
            verify_list_pack(&pack_expected, &cpu, pack_complete && resume == LIST_SUBMIT);
        }
#endif
        const uint64_t elapsed = sceKernelGetProcessTimeWide() - began;
        bridge_us += elapsed;
#if VITA_GOG_RACE_PLAY
        if (tick_functions) tick_function_stack[execution->call_depth].bridge += elapsed;
#endif
        record_bridge(region, pc, elapsed);
#if VITA_GOG_RACE_PLAY
        if (producer_trace) render_thread_producer_bridge(producer_trace, pc, elapsed);
#endif
#if VITA_GOG_RACE_PLAY
        if (format_benchmark && pc == FLOAT_FORMAT && region == RACE_REGION_TICK) {
            fprintf(report, "race_float_format mode=unicorn elapsed_us=%" PRIu64 "\n", elapsed);
        }
        if (region == RACE_REGION_TICK && elapsed >= 20000) {
            fprintf(report, "race_slow_bridge pc=%08" PRIx32 " return=%08" PRIx32 " elapsed_us=%" PRIu64 "\n", pc, next, elapsed);
        }
#endif
        ftol_x86 += pc == FTOL;
        if (verify_ftol) {
            const bool same = cpu.eax == expected.eax && cpu.edx == expected.edx && cpu.esp == expected.esp
                && cpu.ebp == expected.ebp && cpu.fpu_valid == expected.fpu_valid && execution->x87_control == expected_control
                && race_tick_status(&cpu) == expected_status
                && !((eflags_pack(&cpu) ^ eflags_pack(&expected)) & (FLAGS & ~0x10));
            ftol_mismatch = !same;
            if (++ftol_checked == FTOL_CHECKS || !same) {
                fprintf(report, "race_tick_ftol_verify=%s checked=%u input=%.17g expected=%08" PRIx32
                    ":%08" PRIx32 " actual=%08" PRIx32 ":%08" PRIx32 " status=%04x/%04x\n",
                    same ? "pass" : "fail", ftol_checked, expected.st[(expected.fpu_top + 7) & 7],
                    expected.edx, expected.eax, cpu.edx, cpu.eax, expected_status, race_tick_status(&cpu));
            }
        }
        cpu.eip = resume;
    }
    if (scene_block) return cpu.eip == end;
#if RACE_WORKER_SAMPLES
    race_game_where = 0;
#endif
#if VITA_GOG_RACE_PLAY
    if (__builtin_expect(tick_sampling, false)) region_detail = 2;
#endif
#if VITA_GOG_RACE_PLAY
    if (tick_functions && execution->call_depth && cpu.eip == end && execution->return_address[execution->call_depth - 1] == end) {
        tick_function_finish(execution->call_depth, sceKernelGetSystemTimeWide());
        --execution->call_depth;
    }
#endif
#if VITA_GOG_NATIVE && VITA_GOG_RACE_PLAY
    // 15 Dec: in shadow mode the old path ran the island's call and reached the region's end before the loop took the return, so
    // every check of an island ended abandoned (reason 102). Compare here.
    if (region == RACE_REGION_LOAD && race_native_mode == RACE_NATIVE_SHADOW && execution->call_depth == 1 && cpu.eip == end
        && execution->return_address[0] == end && cpu.esp > execution->return_stack[0]) {
        --execution->call_depth;
        race_native_shadow_return(&cpu, execution->call_depth);
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (recording_hud_sprite) {
        if (!scene_dispatch.tail_job) race_tick_inline_memory = sprite_inline_memory;
        recording_hud_sprite = false;
        hud_sprite_cache_end(false, 0);
    }
    if (sprite_packets && race_drive_boonta_frame() <= 128) hud_sprite_cache_report(report, race_drive_boonta_frame());
    if (output_hud_region) screen_hud_draw = false;
    if (hud_geometry_region) {
        const unsigned hud_frame = race_drive_boonta_frame();
        const bool print_hud_frame = hud_frame <= 128 && (!native_hud_text_packet || producer_trace
            || hud_frame == 24 || hud_frame == 128);
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST
        if (hud_packing && print_hud_frame) fprintf(report,
            "race_hud_quad_pack_frame frame=%u quads=%u\n", hud_frame,
            face_pack_hud_quad_count() - hud_packed_before);
#endif
        if (native_hud_glyphs) menu_quad_hud_glyphs(false);
        if (print_hud_frame) fprintf(report,
            "race_hud_viewport_frame frame=%u skipped_sprites=%u live_map_points=%u native_glyphs=%u\n",
            hud_frame, viewport_sprite_skips, viewport_dots,
            native_hud_glyphs ? menu_quad_glyph_count() - glyphs_before : 0);
    }
    if (native_hud_region && region == RACE_REGION_HUD) {
        race_hud_sprite_group = false;
        menu_quad_race_hud(false);
        if (race_drive_boonta_frame() <= 128) fprintf(report,
            "race_hud_native_frame frame=%u inactive_sprites=%u glyph_quads=%u us=%" PRIu64 "\n",
            race_drive_boonta_frame(), hud_sprite_skipped, menu_quad_native_count() - native_glyphs_before,
            sceKernelGetProcessTimeWide() - start);
    }
    if (native_hud_region && region == RACE_REGION_TICK && race_drive_boonta_frame() <= 128)
        fprintf(report, "race_hud_native_tick frame=%u native_minimap=%u us=%" PRIu64 "\n",
            race_drive_boonta_frame(), hud_map_runs, sceKernelGetProcessTimeWide() - start);
    if (hud_probe_region && region == RACE_REGION_HUD) {
        for (unsigned i = 0; i < hud_probe_sprites.count; ++i)
            hud_probe_sprites.flags[i * HUD_SPRITE_WORDS + HUD_SPRITE_FLAGS] = hud_probe_sprites.saved[i];
        hud_probe_sprites.count = 0;
        fprintf(report, "race_hud_trial_frame frame=%u passes=%u hidden=%u projected=%u text_lists=%u us=%" PRIu64 "\n",
            race_drive_boonta_frame(), hud_passes, hidden_hud, kept_hud, hud_text_lists, sceKernelGetProcessTimeWide() - start);
    }
    if (hud_probe_region && region == RACE_REGION_TICK)
        fprintf(report, "race_hud_trial_tick frame=%u omitted=%u us=%" PRIu64 "\n",
            race_drive_boonta_frame(), hud_tick_omitted, sceKernelGetProcessTimeWide() - start);
#endif
    const bool done = cpu.eip == end && (region == RACE_REGION_TICK
        || cpu.esp == return_slot + (menu_prelude ? 0 : 4)) && transfer(&cpu, true);
#if VITA_GOG_RACE_PLAY
    if (measure_mesh_phase && last_mesh_time && first_mesh_time <= last_mesh_time) {
        scene_phase.last_mesh_wall = last_mesh_time;
        scene_phase.scene_cpu = scene_cpu;
        scene_phase.first_mesh_cpu = first_mesh_cpu;
        scene_phase.submitted_cpu = submitted_cpu;
        scene_phase.screen = preview ? hangar_screen : -1;
        fprintf(report, "native_scene_phase screen=%" PRId32 " meshes=%u before_mesh_us=%" PRIu64
            " mixed_mesh_us=%" PRIu64 " after_mesh_us=%" PRIu64 "\n", scene_phase.screen, phase_meshes,
            first_mesh_time - scene_entry_time, last_mesh_time - first_mesh_time, sceKernelGetProcessTimeWide() - last_mesh_time);
        fprintf(report, "native_scene_sections screen=%" PRId32 " mesh_end=%" PRIu64
            " opaque_begin=%" PRIu64 " alpha_begin=%" PRIu64 " scene_queue_done=%" PRIu64
            " scene_done=%" PRIu64 " region_end=%" PRIu64 "\n", scene_phase.screen, last_mesh_time,
            opaque_begin, alpha_begin, queue_done, scene_done, sceKernelGetProcessTimeWide());
    }
#endif
#if VITA_GOG_RACE_LIST
    if (region == RACE_REGION_LIST) {
        lists_completed += done && native != 0;
#if VITA_GOG_RACE_PLAY
        if (!done || !race_drive_quiet_frame())
#endif
        {
            fprintf(report, "race_list=%s blocks=%u bridges=%u elapsed_us=%" PRIu64 " bridge_us=%" PRIu64 "\n",
                done && native ? "arm" : "error", native, bridges, sceKernelGetProcessTimeWide() - start, bridge_us);
        }
        return done;
    }
#endif
#if VITA_GOG_RACE_SCENE
    if (region == RACE_REGION_SCENE) {
#if VITA_GOG_RACE_PLAY
        if (mesh_profile && mesh_sample.active) ++mesh_profile->incomplete;
#endif
        scene_completed += done && native != 0;
#if VITA_GOG_RACE_PLAY
        if (!done || !race_drive_quiet_frame())
#endif
        {
            fprintf(report, "race_scene=%s blocks=%u bridges=%u first_unlifted=%08" PRIx32
                " elapsed_us=%" PRIu64 " bridge_us=%" PRIu64 " transforms=%u meshes=%u\n",
                done ? (native ? "arm" : "x86") : "error", native,
                bridges, first_unlifted, sceKernelGetProcessTimeWide() - start, bridge_us, scene_transforms, scene_meshes);
        }
        return done;
    }
#endif
#if VITA_GOG_RACE_HUD
    if (region == RACE_REGION_HUD) {
#if VITA_GOG_RACE_PLAY
        if (profile_preview) {
            fprintf(report, "preview_alloc mode=%s calls=%u bridges=%u failures=%u elapsed_us=%" PRIu64 " layout=%08" PRIx32 "\n",
                preview_arm ? "arm" : "x86", allocations, allocation_bridges, allocation_failures, allocation_us, allocation_hash);
        }
#endif
        hud_completed += done && native != 0;
#if VITA_GOG_RACE_PLAY
        const unsigned boonta_frame = boonta_replayed_frame ? boonta_replayed_frame : race_drive_boonta_frame();
        if (boonta_measure && (boonta_frame <= 128 || boonta_frame % 64 == 0 || !done)) {
            const unsigned viewport_draws = *boonta_drawn_batches - boonta_viewport_draws;
            fprintf(report, "boonta_world frame=%u mode=%s scenes=%u skipped=%u world_meshes=%u world_draws_in_scene=%u"
                " queued_world_faces=%u after_scene_draws=%u world_us=%" PRIu64 " viewport_us=%" PRIu64
                " bridges=%u world_bridges=%u world_bridge_us=%" PRIu64 " done=%u\n", boonta_frame,
                scene_cost_probe ? (scene_cost_skip ? "probe_skip" : "probe_original")
                    : boonta_replayed_frame ? "replay" : boonta_mode == BOONTA_WORLD_EMPTY ? "empty" : "reference",
                boonta_scenes, boonta_skips, boonta_meshes, boonta_world_draws, boonta_queued_faces,
                viewport_draws - boonta_world_draws, boonta_world_us, sceKernelGetProcessTimeWide() - start,
                bridges, boonta_world_bridges, boonta_world_bridge_us, done);
        }
#endif
#if VITA_GOG_RACE_PLAY
        if (!done || !race_drive_quiet_frame())
#endif
        {
            fprintf(report, "race_hud=%s blocks=%u bridges=%u first_unlifted=%08" PRIx32
                " elapsed_us=%" PRIu64 " bridge_us=%" PRIu64 " transforms=%u meshes=%u"
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
                " direct=%u"
#endif
                "\n", done ? (native ? "arm" : "x86") : "error", native,
                bridges, first_unlifted, sceKernelGetProcessTimeWide() - start, bridge_us, scene_transforms, scene_meshes
#if VITA_GOG_RACE_PLAY && VITA_GOG_NATIVE
                , race_game_direct
#endif
                );
        }
        return done;
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (region == RACE_REGION_LOAD) {
        ++load_sums[load_site].calls;
        load_sums[load_site].blocks += native;
        load_sums[load_site].bridges += bridges;
        load_sums[load_site].us += sceKernelGetProcessTimeWide() - start;
        if (!done) fprintf(report, "race_tick_error=load_island entry=%08" PRIx32 " pc=%08" PRIx32 " blocks=%u bridges=%u\n",
            entry, cpu.eip, native, bridges);
        return done;
    }
    if (region == RACE_REGION_HUD_OCCLUSION) {
        const unsigned load = race_drive_load_count();
        if (native && (!boonta_occlusion.calls || boonta_occlusion.load != load)) {
            fprintf(report, "boonta_occlusion_link=active race_load=%u blocks=%u bridges=%u\n", load, native, bridges);
            boonta_occlusion.load = load;
        }
        ++boonta_occlusion.calls;
        boonta_occlusion.blocks += native;
        boonta_occlusion.bridges += bridges;
        boonta_occlusion.elapsed_us += sceKernelGetProcessTimeWide() - start;
        boonta_occlusion.bridge_us += bridge_us;
        return done;
    }
#if VITA_GOG_MENU_WIDGETS
    // Never leave a button moved when a menu region stops early (menu regions run on the game thread only).
    if (region == RACE_REGION_MENU_PRELUDE || region == RACE_REGION_MENU_TREE) button_text_move(0, -1);
#endif
    if (region == RACE_REGION_MENU_PRELUDE || region == RACE_REGION_MENU_TREE) {
        static unsigned menu_regions[2];
        const unsigned which = region == RACE_REGION_MENU_TREE;
        const unsigned invocation = ++menu_regions[which];
        if (invocation <= 4 || invocation % 32 == 0 || !done) {
            fprintf(report, "menu_region=%s call=%u screen=%" PRId32 " done=%u blocks=%u bridges=%u"
                " elapsed_us=%" PRIu64 " bridge_us=%" PRIu64 " first_unlifted=%08" PRIx32
                " tree_calls=%u default_callbacks=%u widget_blocks=%u timer_calls=%u\n", which ? "tree" : "prelude",
                invocation, hangar_screen, done, native, bridges, sceKernelGetProcessTimeWide() - start,
                bridge_us, first_unlifted, tree_calls, default_callbacks, widget_render.blocks, timer_calls);
        }
        return done;
    }
    if (region == RACE_REGION_MENU_ANIMATION) {
        static unsigned animation_frames;
        if (++animation_frames <= 3 || (race_drive_benchmark() && animation_frames % 64 == 0) || !done) {
            fprintf(report, "menu_animation=%u screen=%" PRId32 " done=%u blocks=%u bridges=%u elapsed_us=%" PRIu64
                " bridge_us=%" PRIu64 " first_unlifted=%08" PRIx32 "\n",
                animation_frames, hangar_screen, done, native, bridges, sceKernelGetProcessTimeWide() - start,
                bridge_us, first_unlifted);
        }
        return done;
    }
    if (tick_cost) {
        tick_cost->incomplete += tick_span_count;
        tick_cost->elapsed += sceKernelGetProcessTimeWide() - start;
    }
    if (measure_connection) fprintf(report, "connection_mesh_tick frame=%u calls=%u omitted=%u us=%" PRIu64
        " pending=%u done=%u\n", connection_frame, connection_calls, connection_omitted,
        connection_us, connection_return != 0, done);
    if (initial_checks.enabled) {
        fprintf(report, "race_initial_checks load=%u frame=%u spline_count=%u spline_us=%" PRIu64 " prerelease=%u\n",
            race_drive_load_count(), initial_tick_preflight ? 0 : initial_check_frame,
            initial_checks.spline.count, initial_checks.spline.elapsed, initial_tick_preflight);
        initial_checks.enabled = false;
    }
    if (normal_check.pending || deform_check.pending) {
        fputs("tick_connection_verify=INCOMPLETE\n", report);
        pod_normal_failed |= normal_check.pending;
        pod_deform_failed |= deform_check.pending;
    }
    if (vector_shadow.checking) {
        vector_length_failed = true;
        fputs("vector_length_verify=INCOMPLETE\n", report);
    }
    if (spline_shadow.active) {
        spline_failed[spline_shadow.call.variant][spline_shadow.call.path] = true;
        fputs("race_spline_verify=INCOMPLETE\n", report);
    }
    if (measure_vehicle) {
        fprintf(report, "vehicle_update mode=%s calls=%u linked_blocks=%u bridges=%u elapsed_us=%" PRIu64 " pose=%08" PRIx32 "\n",
            original_vehicle ? "x86" : link_vehicle ? "linked" : "reference",
            vehicle_calls, linked_blocks, vehicle_bridges, vehicle_us, pose_hash);
    }
    race_tick_vehicle_memory = (RaceTickMemory){0};
    if (linked_vehicle_test != LINKED_VEHICLE_OFF) {
        fprintf(report, "linked_vehicle_frame=%u mode=%s blocks=%u bridge_us=%" PRIu64 "\n",
            vehicle_frame, link_vehicle ? "arm" : "reference", linked_blocks, bridge_us);
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (!done || !race_drive_quiet_frame())
#endif
    {
        fprintf(report, "race_tick=%s blocks=%u bridges=%u first_unlifted=%08" PRIx32
            " elapsed_us=%" PRIu64 " bridge_us=%" PRIu64 " div_mode=%s div_arm=%u ftol_arm=%u ftol_x86=%u\n",
            done ? (native ? "arm" : "x86") : "error", native, bridges, first_unlifted,
            sceKernelGetProcessTimeWide() - start, bridge_us, execution->div_native ? "arm" : "x86",
            execution->divisions, ftol_arm, ftol_x86);
    }
    return done;
}

// Region sampling (marker region-sampled): a nested region restores the outer
// one; after the outermost region the time counts as outside, tagged with it.
static bool run_region_body(RaceArmExecution *execution, RaceRegion region, uint32_t entry,
    uint32_t *resume, RaceTickBridge bridge, RaceTickDraw draw, void *user, bool scene_block)
{
    // Marker menu-sampled (08.90): every region in the menu screens before the first race; the region bits of a
    // sample key then hold the menu screen (screen & 15) instead of the region.
    const int32_t menu_screen = menu_sampling ? race_drive_menu_sample_screen() : -1;
    const bool active = region_sampled && !region_sampling_done && tick_sampler >= 0
        && (!scene_dispatch.enabled || scene_dispatch.drop_cold)
        && !(scene_block && scene_dispatch.tail_job)
        && region >= RACE_REGION_TICK && (menu_sampling ? (menu_screen > 0 || load_profile_on) && region <= RACE_REGION_LOAD
            : (region <= RACE_REGION_LIST || region >= RACE_REGION_HUD_OCCLUSION) && race_drive_boonta_frame() >= 9);
    if (!active) return run_region_body_inner(execution, region, entry, resume, bridge, draw, user, scene_block);
    const bool outer = tick_sampling;
    const unsigned outer_region = sample_region;
    const uint32_t outer_key = atomic_load_explicit(&sampled_function, memory_order_relaxed);
    const uint32_t outer_tree0 = atomic_load_explicit(&sampled_tree[0], memory_order_relaxed);
    const uint32_t outer_tree1 = atomic_load_explicit(&sampled_tree[1], memory_order_relaxed);
    tick_sampling = true;
    sample_region = menu_sampling ? (menu_screen > 0 ? (unsigned)menu_screen & 15 : 0) : region;
    ++region_sample_runs;
    uint32_t *stack = sample_stack_of(execution);
    region_detail = 1;
    region_entry = entry;
    stack[execution->call_depth] = region_sample_key(entry, REGION_CLASS_OLD);
    publish_region_depth(stack, execution->call_depth);
    const bool result = run_region_body_inner(execution, region, entry, resume, bridge, draw, user, scene_block);
    if (region_sampling_done) return result;
    if (outer) {
        sample_region = outer_region;
        publish_region_value(outer_key, outer_tree0, outer_tree1);
    } else {
        tick_sampling = false;
        publish_region_value(region_sample_key(0, REGION_CLASS_OUTSIDE), 0, 0);
    }
    return result;
}

static bool run_region(RaceRegion region, uint32_t entry, uint32_t *resume,
    RaceTickBridge bridge, RaceTickDraw draw, void *user)
{
    RaceArmExecution *const volatile execution = arm_execution();
    cpu = (CPU){.eip = entry, .fs_base = 0x30000000};
    execution->call_depth = 0;
#if VITA_GOG_RACE_PLAY
    const volatile bool private_stack = begin_view_stack();
#endif
    switch (setjmp(execution->failure)) {
    case 1:
#if VITA_GOG_RACE_PLAY
        end_view_stack(private_stack, false);
        format_guard.active = false;
#endif
        fprintf(report, "race_tick_error=memory access=%s pc=%08" PRIx32 " address=%08" PRIx32
            " size=%u unicorn=%d\n", execution->failed_write ? "write" : "read", cpu.eip,
            execution->failed_address, (unsigned)execution->failed_size, execution->failed_error);
#if VITA_GOG_RACE_PLAY
        if (cpu.eip >= 0x431ef0 && cpu.eip < 0x431fd0) {
            fprintf(report, "menu_material_failure material=%08" PRIx32 " textures=%08" PRIx32
                " surface=%08" PRIx32 " vtable=%08" PRIx32 "\n",
                menu_material, menu_material_textures, menu_material_surface, menu_material_vtable);
        }
#endif
        return false;
    case 2:
#if VITA_GOG_RACE_PLAY
        end_view_stack(private_stack, false);
        format_guard.active = false;
#endif
        fprintf(report, "race_tick_error=call_depth pc=%08" PRIx32 " target=%08" PRIx32
            " depth=%u\n", cpu.eip, execution->failed_address, execution->call_depth);
        return false;
    }
    const bool finished = run_region_body(execution, region, entry, resume, bridge, draw, user, false);
#if VITA_GOG_RACE_PLAY
    end_view_stack(private_stack, finished);
#endif
    return finished;
}
#undef cpu

#if VITA_GOG_FRAME_GAP
// ---- 11.41: the code between the regions (frame_gap.c) ----------------------------
// The gap is no region: the hooks report the next one while `running` is off (race_tick_gap_code), and it has no end address. It uses
// the registers, the translations and the blocks of the dispatcher, and the block pages of the frame (generate_frame_gap.py).
bool race_tick_gap_page(CPU *c);                             // frame_gap_pages.c
void race_tick_gap_block_call(CPU *c, uint32_t target);
static uint32_t gap_block_entry;  // the function runs as blocks, not as its translation

bool race_tick_gap_allowed(void)
{
    // The first pictures of a race stay as they are (reference pictures, checks of the fast paths, CPU2 not started yet).
    return armed && !menu_race && !disabled && !game_execution.running && race_native_mode == RACE_NATIVE_ON && race_native_frame_on
        && direct_operands && race_tick_flow_fast && prelude_native && !race_view_memory_enabled && !race_view_serial_active()
        && ftol_checked == FTOL_CHECKS && !ftol_mismatch && race_tick_boonta_frame() >= 9;
}

// 11.44: the 3D menus on their translated paths (hangar_native). Everything the player could notice at once stays with the emulator as
// before: the 2D menus (profiles, settings, text fields), dialogs with their own message loop, the keyboard of the Vita, the scenes of an
// unlocked racer and of the winner, the first pictures of each page, and every load.
bool race_tick_gap_menu_allowed(void)
{
    enum { CALM_PICTURES = 8, MODAL_DIALOG = 0x4d87b0 };
    if (!hangar_native || armed || menu_race || disabled || hangar_disabled || game_execution.running || direct_host_off
        || race_native_mode != RACE_NATIVE_ON || !race_native_frame_on || ftol_mismatch || race_view_memory_enabled
        || race_view_serial_active() || race_tick_scene_tail_running() || frame_image_tracking || !race_drive_menu_renderer()
        || race_drive_benchmark() || race_drive_before_start() || hangar_frames < CALM_PICTURES || text_entry_dialog_open()) return false;
    switch (hangar_screen) {
    case 3: case 4: case 5: case 7: case 8: case 9: case 12: case 13: case 18: break;
    default: return false;
    }
    uint32_t modal;
    return uc_mem_read(guest, MODAL_DIALOG, &modal, sizeof(modal)) == UC_ERR_OK && !modal;
}

// In a menu the regions turn these paths on for their own time (menu_direct), so the gap does as well.
static struct {
    bool menu, on, flow, heap;
} gap_paths;

void race_tick_gap_code(bool on)
{
    if (gap_paths.menu && on != gap_paths.on) {
        if (on) {
            gap_paths.flow = race_tick_flow_fast;
            gap_paths.heap = race_tick_heap_inline;
            race_tick_flow_fast = true;
            race_tick_heap_inline = !heap_check_failed && race_tick_heap_memory.size;
        } else {
            race_tick_flow_fast = gap_paths.flow;
            race_tick_heap_inline = gap_paths.heap && !heap_check_failed;
        }
        gap_paths.on = on;
    }
    race_tick_inline_memory = on && (direct_operands || gap_paths.menu) && !race_view_memory_sampling();
    game_execution.running = on;
}

bool race_tick_gap_from_engine(void)
{
    uint32_t pc;
    if (uc_reg_read(guest, UC_X86_REG_EIP, &pc) != UC_ERR_OK || !transfer(&game_execution.cpu, false)) return false;
    game_execution.cpu.eip = pc;
    return true;
}

bool race_tick_gap_to_engine(uint32_t pc)
{
    return transfer(&game_execution.cpu, true) && uc_reg_write(guest, UC_X86_REG_EIP, &pc) == UC_ERR_OK;
}

bool race_tick_gap_begin(uint32_t pc, bool menu)
{
    gap_paths.menu = menu;
    // As race_view_guest_execute, whose place the gap takes.
    if (race_tick_scene_scratch_live && !race_tick_scene_tail_running() && !race_tick_scene_scratch_game_tail(pc))
        race_tick_scene_scratch_bridge(pc);
    game_execution.cpu = (CPU){.eip = pc, .fs_base = 0x30000000};
    game_execution.call_depth = 0;
    game_execution.div_native = true;
    gap_block_entry = 0;
    // As run_region: 53 bit precision, forward string operations; the frame keeps nothing on the x87 stack at these addresses.
    if (!transfer(&game_execution.cpu, false) || (game_execution.x87_control & 0x0f00) != 0x0200 || (game_execution.guest_flags & 0x400)
        || game_execution.cpu.fpu_valid || race_native_fiber_depth()) return false;
    if (frame_image_tracking) frame_image_serial(false);
    race_tick_gap_code(true);
    return true;
}

void *race_tick_gap_cpu(void)
{
    return &game_execution.cpu;
}

// A call of a function that has to stay on the block pages (BLOCK_CALLS in generate_frame_gap.py).
void race_tick_gap_block_call(CPU *c, uint32_t target)
{
    RaceArmExecution *const execution = &game_execution;
    if (execution->call_depth == CALL_DEPTH) {
        execution->failed_address = target;
        longjmp(execution->failure, 2);
    }
    execution->return_stack[execution->call_depth] = c->esp;
    execution->return_address[execution->call_depth++] = rd32(c->esp);
    c->eip = gap_block_entry = target;
}

bool race_tick_gap_due(void)
{
    return native_due(&game_execution, &game_execution.cpu);
}

bool race_tick_gap_step(void)
{
    RaceArmExecution *const execution = &game_execution;
    CPU *const c = &execution->cpu;
    gap_where = c->eip;
    if (native_due(execution, c)) {
        native_resume_from_loop(execution, c);
        return true;
    }
    if (execution->call_depth && c->eip == execution->return_address[execution->call_depth - 1]
        && c->esp > execution->return_stack[execution->call_depth - 1]) --execution->call_depth;
    if (c->eip == FTOL) {
        int64_t value;
        if (!ftol_result(c, &value)) return false;
        run_ftol(c, value);
        return true;
    }
    // The page first: it holds functions whose translation must not run here (BLOCK_CALLS, the hook inside swrSound_LoadSound).
    const bool blocks_only = c->eip == gap_block_entry;
    gap_block_entry = 0;
    if (region_sampled) atomic_store_explicit(&sampled_in_block, 1, memory_order_relaxed);
    race_native_fiber_host = true;
    const bool stepped = race_tick_gap_page(c) || (blocks_only && race_tick_step(c));
    race_native_fiber_host = false;
    if (region_sampled) atomic_store_explicit(&sampled_in_block, 0, memory_order_relaxed);
    return stepped || step_region(c, NULL, execution);
}

// What the gap runs itself, for the samples: a hook or a call into the host.
void race_tick_gap_at(uint32_t pc)
{
    gap_where = pc;
}

int race_tick_gap_guarded(int (*body)(void *), void *user)
{
    const int failure = setjmp(game_execution.failure);
    if (!failure) return body(user);
    const RaceArmExecution *const execution = &game_execution;
    race_native_fiber_host = false;
    race_tick_gap_code(false);
    fprintf(report, "frame_gap_error=%s access=%s pc=%08" PRIx32 " address=%08" PRIx32 " size=%u unicorn=%d depth=%u\n",
        failure == 1 ? "memory" : "call_depth_or_translation", execution->failed_write ? "write" : "read", execution->cpu.eip, execution->failed_address,
        (unsigned)execution->failed_size, execution->failed_error, execution->call_depth);
    return -1;
}
#endif

#if VITA_GOG_RACE_PLAY
static void copy_scene_execution(RaceArmExecution *to, const RaceArmExecution *from)
{
    to->cpu = from->cpu;
    to->guest_flags = from->guest_flags;
    to->x87_control = from->x87_control;
    to->x87_sticky = from->x87_sticky;
    to->call_depth = from->call_depth;
    memcpy(to->return_address, from->return_address, from->call_depth * sizeof(*from->return_address));
}

static bool run_scene_dispatch_tail(void)
{
    uint32_t after_opaque = SCENE_OPAQUE_RETURN;
    if (!run_region_body(&view_execution, RACE_REGION_LIST, 0x0048dce0, &after_opaque,
            scene_dispatch.bridge, scene_dispatch.draw, scene_dispatch.user, true))
        return false;
    scene_dispatch.tail_opaque_done = sceKernelGetSystemTimeWide();
    CPU *regs = &view_execution.cpu;
    push32(regs, SCENE_ALPHA_RETURN);
    race_tick_call(regs, 0x0048dd80);
    uint32_t after_alpha = SCENE_ALPHA_RETURN;
    return run_region_body(&view_execution, RACE_REGION_LIST, 0x0048dd80, &after_alpha,
        scene_dispatch.bridge, scene_dispatch.draw, scene_dispatch.user, true);
}

// The sprites, fonts and the map were checked before the handoff. Anything else whose texture is not loaded would need a
// guest call, which CPU2 must not make: drop these faces for this frame and let the next one run serially.
static void drop_cold_faces(uint32_t first, uint32_t count_address)
{
    enum { FACE_STRIDE = 0x40, FACE_MATERIAL = 0x1c };
    const unsigned count = rd32(count_address);
    if (!count || count > SCENE_FACE_CACHE_BYTES / FACE_STRIDE) return;
    uint8_t *faces = scene_dispatch.image_job ? at(first, count * FACE_STRIDE) : scene_owned_address(first, count * FACE_STRIDE, NULL);
    if (!faces) return;
    unsigned kept = 0;
    uint32_t known = 0;  // neighbours in a list mostly share their material
    for (unsigned index = 0; index < count; ++index) {
        uint32_t material;
        memcpy(&material, faces + index * FACE_STRIDE + FACE_MATERIAL, sizeof(material));
        if (material && material != known) {
            if (!scene_material_resident(material, first == 0x006830c8, index)) {
                texture_watch_missing(material, material <= UINT32_MAX - 0x90 ? rd32(material + 0x90) : 0);
                continue;
            }
            known = material;
        }
        if (kept != index) memcpy(faces + kept * FACE_STRIDE, faces + index * FACE_STRIDE, FACE_STRIDE);
        ++kept;
    }
    if (kept == count) return;
    scene_dispatch.cold_faces += count - kept;
    ++scene_dispatch.cold_frames;
    scene_dispatch.serial_next = true;
    wr32(count_address, kept);
}

static bool signal_scene_outer(RaceSceneOuterStatus status)
{
    scene_dispatch.outer_status = status;
    return sceKernelSignalSema(scene_dispatch.outer_ready, 1) >= 0;
}

static bool run_scene_dispatch_hud(void)
{
    CPU *regs = &view_execution.cpu;
    uint32_t end = HUD_END;
    const uint32_t start = scene_dispatch.world_job ? WORLD_HANDOFF : HUD_HANDOFF;
    // Punkt 12 (10.40): Sprites des Renn-HUD auf die Breite, an ihren fertigen Flächen (wide_view.c).
    wide_view_hud_faces_begin(WIDE_HUD_WORKER);
    if (!run_region_body(&view_execution, RACE_REGION_HUD, start, &end,
            scene_dispatch.bridge, scene_dispatch.draw, scene_dispatch.user, true)
        || !race_scene_hud_validated(&scene_dispatch.hud)) return false;
    wide_view_hud_faces_end(WIDE_HUD_WORKER);
    scene_dispatch.tail_view_done = sceKernelGetSystemTimeWide();
    if (scene_dispatch.outer_check) {
        const bool resident = scene_list_materials_resident(0x005330c0, rd32(0x006930c8),
                &scene_dispatch.outer_cold_material)
            && scene_list_materials_resident(0x006830c8, rd32(0x00af30d8), &scene_dispatch.outer_cold_material);
        const bool private_lists = resident && !scene_dispatch.outer_forced;
        if (!signal_scene_outer(private_lists ? RACE_SCENE_OUTER_PRIVATE : RACE_SCENE_OUTER_ORIGINAL)) return false;
        // The HUD is complete. Keep its recorded commands and let the guest's
        // outer list calls perform texture allocation and drawing in order.
        if (!private_lists) return true;
    } else if (scene_dispatch.drop_cold) {
        drop_cold_faces(0x005330c0, 0x006930c8);
        drop_cold_faces(0x006830c8, 0x00af30d8);
    }
    push32(regs, SCENE_OPAQUE_RETURN);
    race_tick_call(regs, 0x0048dce0);
    return run_scene_dispatch_tail();
}

#if VITA_GOG_NATIVE
static bool worker_native;
static void worker_begin_job(void);
static void worker_end_job(void);
static bool worker_direct_allowed(void);
static void worker_report(void);
static void vertex_report(void);
static void walk_report(void);
static void count_scene_picture(void);
static void mesh_watch_picture(void);
#endif

// Stage B: the original viewport function from its first instruction, then the final lists, all on CPU2's memory image.
static bool run_scene_dispatch_image(void)
{
    CPU *regs = &view_execution.cpu;
    uint32_t end = HUD_END;
    // Punkt 12 (10.40): Sprites des Renn-HUD auf die Breite, an ihren fertigen Flächen (wide_view.c).
    wide_view_hud_faces_begin(WIDE_HUD_WORKER);
    if (!run_region_body(&view_execution, RACE_REGION_HUD, HUD_START, &end,
            scene_dispatch.bridge, scene_dispatch.draw, scene_dispatch.user, true)) return false;
    wide_view_hud_faces_end(WIDE_HUD_WORKER);
    scene_dispatch.tail_view_done = sceKernelGetSystemTimeWide();
    count_scene_picture();
    WORKER_WHERE(WORKER_AT_COLD);
    // 10.19: a full face cache is drawn in the middle of the scene, past the check for textures that are not loaded. In the camera
    // flight that left holes in the shape of opponents on the background colour.
    if (scene_dispatch.image_before_start && world_renderer_drew_early()) {
        scene_dispatch.serial_next = true;
        return false;
    }
    const unsigned cold = scene_dispatch.cold_frames;
    drop_cold_faces(0x005330c0, 0x006930c8);
    drop_cold_faces(0x006830c8, 0x00af30d8);
    // 10.35: a menu does not show holes either; the textures of a new page or part are loaded by the next picture on CPU1.
    if ((scene_dispatch.image_before_start || menu_image.job) && scene_dispatch.cold_frames != cold) {
        // In the camera flight whole pods come into view with textures the game has not loaded yet. Without them they flickered
        // (drive of 13 December 2026, 09.92). The picture before stays for one more frame, the next one on CPU1 loads them.
        return false;
    }
    push32(regs, SCENE_OPAQUE_RETURN);
    race_tick_call(regs, 0x0048dce0);
    return run_scene_dispatch_tail();
}

#if RACE_WORKER_SAMPLES
// Place and region: the same Direct3D call belongs to the scene or to the lists.
volatile uint32_t race_worker_where, race_game_where, race_worker_context;
enum { WORKER_SAMPLES = 4096 };
typedef struct {
    uint32_t place;
    unsigned hits[2];
} PlaceSamples;
// 11.20: context_samples counts the samples inside a pod the original draws once more, hits[0] opponents, hits[1] own pod.
static PlaceSamples worker_samples[WORKER_SAMPLES], game_samples[WORKER_SAMPLES], context_samples[WORKER_SAMPLES];
static unsigned worker_sample_count, worker_sample_missed, worker_context_count[3];

static void note_sample(PlaceSamples *table, uint32_t place, unsigned column)
{
    const unsigned first = (place * UINT32_C(2654435761)) >> 20;
    for (unsigned i = 0; i < WORKER_SAMPLES; ++i) {
        const unsigned at = (first + i) % WORKER_SAMPLES;
        if (table[at].place == place || !(table[at].hits[0] | table[at].hits[1])) {
            table[at].place = place;
            ++table[at].hits[column];
            return;
        }
    }
    ++worker_sample_missed;
}

static int sample_worker(SceSize bytes, void *args)
{
    (void)bytes;
    (void)args;
    uint32_t random = (uint32_t)sceKernelGetSystemTimeWide();
    for (;;) {
        random = random * UINT32_C(1664525) + UINT32_C(1013904223);
        sceKernelDelayThread(150 + (random >> 25));
        if (!image_pace.filled || !armed) continue;
        const uint32_t place = race_worker_where, context = race_worker_context;
        ++worker_sample_count;
        note_sample(worker_samples, place, place && scene_dispatch.tail_view_done != 0);
        if (context == WORKER_CONTEXT_OPPONENT || context == WORKER_CONTEXT_OWN) {
            ++worker_context_count[context];
            note_sample(context_samples, place, context - 1);
        }
        note_sample(game_samples, race_game_where, 0);
    }
    return 0;
}

static void report_worker_samples(void)
{
    fprintf(report, "worker_samples total=%u missed=%u pictures=%u\n", worker_sample_count, worker_sample_missed, image_pace.pictures);
    for (unsigned i = 0; i < WORKER_SAMPLES; ++i)
        if (worker_samples[i].hits[0] + worker_samples[i].hits[1] > 2)
            fprintf(report, "worker_sample place=%08" PRIx32 " scene=%u lists=%u\n", worker_samples[i].place,
                worker_samples[i].hits[0], worker_samples[i].hits[1]);
    fprintf(report, "worker_context total opponent=%u own=%u\n", worker_context_count[1], worker_context_count[2]);
    for (unsigned i = 0; i < WORKER_SAMPLES; ++i)
        if (context_samples[i].hits[0] + context_samples[i].hits[1] > 2)
            fprintf(report, "worker_context_sample place=%08" PRIx32 " opponent=%u own=%u\n", context_samples[i].place,
                context_samples[i].hits[0], context_samples[i].hits[1]);
    for (unsigned i = 0; i < WORKER_VISITS; ++i)
        if (worker_visits[i].visits > image_pace.pictures / 4)
            fprintf(report, "worker_visit eip=%08" PRIx32 " count=%u\n", worker_visits[i].eip, worker_visits[i].visits);
    for (unsigned i = 0; i < WORKER_SAMPLES; ++i)
        if (game_samples[i].hits[0] > 2)
            fprintf(report, "game_sample place=%08" PRIx32 " hits=%u\n", game_samples[i].place, game_samples[i].hits[0]);
    for (unsigned i = 0; i < WORKER_VISITS; ++i)
        if (game_visits[i].visits > image_pace.pictures / 4)
            fprintf(report, "game_visit eip=%08" PRIx32 " count=%u\n", game_visits[i].eip, game_visits[i].visits);
}
#endif

#if VITA_GOG_NATIVE
// Marker scene-parallel-check (09.80): every eighth picture is built twice from the same memory. The first build uses the scene
// tree without the dispatcher, in every second check the old way too (the control: what differs there has other reasons).
enum { IMAGE_CHECK_EVERY = 8, IMAGE_CHECK_COMMANDS = 1024 };
static struct {
    bool pending, direct, stopped;
    unsigned pictures, rounds[2], differing[2], words[2], commands[2], stops[2];
    uint32_t hashes[IMAGE_CHECK_COMMANDS], again[IMAGE_CHECK_COMMANDS];
    unsigned command_count;
    uint8_t stack[VIEW_STACK_WINDOW];
} image_check;

static void begin_image_check(void)
{
    if (!image_check_requested || race_tick_boonta_frame() < 128 || ++image_check.pictures % IMAGE_CHECK_EVERY
        || !frame_image_check_open()) return;
    const CPU cpu_before = view_execution.cpu;
    const unsigned depth = view_execution.call_depth, load = scene_dispatch.cold_faces, frames = scene_dispatch.cold_frames;
    const uint16_t sticky = view_execution.x87_sticky, control = view_execution.x87_control;
    const bool serial = scene_dispatch.serial_next;
    memcpy(image_check.stack, view_stack.bytes, sizeof(image_check.stack));
    worker_begin_job();
    if (!frame_image_check_begin()) return;
    image_check.direct = (image_check.rounds[0] + image_check.rounds[1]) % 2 && race_worker_direct;
    race_worker_direct = image_check.direct;
    render_thread_scene_span_hold(true);
    image_check.stopped = true;
    if (!setjmp(view_execution.failure)) {
        scene_dispatch.late_stop = true;
        image_check.stopped = !run_scene_dispatch_image() || scene_dispatch.first_bridge;
    }
    scene_dispatch.late_stop = false;
    worker_end_job();
    world_cull_mesh_clip_end(guest);
    world_renderer_end();
    world_cull_view_end();
    image_check.command_count = render_thread_scene_span_digest(image_check.hashes, IMAGE_CHECK_COMMANDS);
    frame_image_check_store();
    frame_image_check_restore();
    world_renderer_abandon();
    win32_draw_abandon_picture();
    render_thread_scene_span_rewind();
    render_thread_scene_span_hold(false);

    view_execution.cpu = cpu_before;
    view_execution.call_depth = depth;
    view_execution.x87_sticky = sticky;
    view_execution.x87_control = control;
    memcpy(view_stack.bytes, image_check.stack, sizeof(image_check.stack));
    memset(race_scene_scalar_bindings, 0, sizeof(race_scene_scalar_bindings));
    scene_dispatch.tail_view_done = scene_dispatch.tail_opaque_done = 0;
    scene_dispatch.first_bridge = scene_dispatch.stopped_pc = 0;
    scene_dispatch.texture_count = scene_dispatch.stop_reason = 0;
    scene_dispatch.cold_faces = load;
    scene_dispatch.cold_frames = frames;
    scene_dispatch.serial_next = serial;
    image_check.pending = true;
}

static void finish_image_check(void)
{
    if (!image_check.pending) return;
    image_check.pending = false;
    const unsigned mode = image_check.direct, race = race_tick_boonta_frame();
    const char *const name = mode ? "direct" : "control";
    ++image_check.rounds[mode];
    if (image_check.stopped || !scene_dispatch.okay) {
        ++image_check.stops[mode];
        return;
    }
    const unsigned count = render_thread_scene_span_digest(image_check.again, IMAGE_CHECK_COMMANDS);
    unsigned commands = count != image_check.command_count, first = 0;
    while (first < count && first < image_check.command_count && image_check.again[first] == image_check.hashes[first]) ++first;
    commands |= first < count;
    const unsigned words = frame_image_check_compare(name, race);
    image_check.words[mode] += words;
    image_check.commands[mode] += commands;
    image_check.differing[mode] += words || commands;
    if (commands && image_check.commands[0] + image_check.commands[1] <= 24)
        fprintf(report, "frame_image_check_commands mode=%s race=%u first=%u second=%u differs_at=%u\n", name, race,
            image_check.command_count, count, first);
}

static void report_image_check(void)
{
    if (!image_check_requested) return;
    for (unsigned mode = 0; mode < 2; ++mode)
        fprintf(report, "frame_image_check mode=%s rounds=%u differing=%u words=%u command_lists=%u stops=%u\n", mode ? "direct" : "control",
            image_check.rounds[mode], image_check.differing[mode], image_check.words[mode], image_check.commands[mode],
            image_check.stops[mode]);
}
#endif

static int scene_dispatch_worker(SceSize size, void *unused)
{
    (void)size;
    (void)unused;
    scene_dispatch.owner_key = race_view_tls_key();
#if RACE_READ_COUNTS
    race_read_count_owner[1] = race_view_tls_key();
#endif
#if VITA_GOG_NATIVE
    if (scene_dispatch.drop_cold && sceIoRemove("ux0:/data/SW_RACER/scene-parallel-old.txt") < 0)
        worker_native = race_native_worker_start(report);
#endif
    sceKernelSignalSema(scene_dispatch.done, 1);
    while (sceKernelWaitSema(scene_dispatch.ready, 1, NULL) >= 0) {
        if (scene_dispatch.stopping) return 0;
        scene_worker_fpscr = fpscr_control();
        if (scene_dispatch.copy_job) {
            scene_dispatch.copy_job = false;
            WORKER_WHERE(WORKER_AT_HELP);
            frame_image_help_handoff();
            WORKER_WHERE(0);
            sceKernelSignalSema(scene_dispatch.done, 1);
            continue;
        }
        WORKER_WHERE(WORKER_AT_JOB);
        race_tick_bind_view_execution(true);
        view_execution.running = true;
        render_thread_serial_producer(sceKernelGetThreadId());
        const bool late = scene_dispatch.tail_job;
        if (late) {
#if VITA_GOG_SCENE_BLOCK_PAGES
            memset(race_scene_scalar_bindings, 0, sizeof(race_scene_scalar_bindings));
#endif
            static bool known;  // 11.87: a normal game asks once
            if (gog_diagnostics || !known) {
                SceKernelThreadInfo info = {.size = sizeof(info)};
                scene_dispatch.cpu = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0
                    ? info.currentCpuId : -1;
                known = true;
            }
        }
        scene_dispatch.began = sceKernelGetSystemTimeWide();
        const unsigned render_frame = late ? scene_dispatch.tail_frame : render_thread_last_frame() + 1;
        const unsigned generation = late ? scene_dispatch.tail_load : race_drive_load_count();
        const bool draws = scene_dispatch.capture_draws && (late || !scene_dispatch.tail_requested)
            && render_thread_scene_span_begin(render_frame, generation);
        const bool stack = !late && scene_dispatch.private_stack && begin_view_stack_at(view_execution.cpu.esp);
        // The entire viewport tail includes world_renderer_old_faces
        // and the original HUD generation, which consumes the scene caches.
        uint32_t end = scene_dispatch.hud_requested ? HUD_HANDOFF
            : scene_dispatch.viewport_tail ? HUD_END : SCENE_MODEL_QUEUE_DONE;
        view_execution.failed_address = 0;
        view_execution.failed_size = 0;
        view_execution.failed_error = UC_ERR_OK;
        view_execution.failed_write = false;
        scene_dispatch.late_read = scene_dispatch.late_stop = false;
        scene_dispatch.lose_nodes = late && scene_dispatch.image_job ? scene_dispatch.lose_next : 0;
        if (scene_dispatch.lose_nodes) scene_dispatch.lose_next = 0;
#if VITA_GOG_NATIVE
        if (late && draws && scene_dispatch.image_job) begin_image_check();
#endif
        const int stopped = setjmp(view_execution.failure);
        if (!stopped) {
            scene_dispatch.late_stop = scene_dispatch.image_job;
#if VITA_GOG_NATIVE
            if (late) worker_begin_job();
            if (image_check.pending) race_worker_direct = false;
#endif
            scene_dispatch.okay = late ? draws && (scene_dispatch.image_job ? run_scene_dispatch_image() : scene_dispatch.hud_job
                ? run_scene_dispatch_hud() : run_scene_dispatch_tail()) : run_region_body(&view_execution, RACE_REGION_HUD, view_execution.cpu.eip,
                    &end, scene_dispatch.bridge, scene_dispatch.draw, scene_dispatch.user, true);
        } else {
            if (late) {
                scene_dispatch.stopped_pc = view_execution.cpu.eip;
                scene_dispatch.stop_reason = stopped;
            } else fprintf(report, "race_scene_dispatch_error pc=%08" PRIx32 " access=%08" PRIx32
                " size=%u depth=%u\n", view_execution.cpu.eip, view_execution.failed_address,
                (unsigned)view_execution.failed_size, view_execution.call_depth);
            scene_dispatch.okay = false;
        }
        scene_dispatch.late_stop = false;
#if VITA_GOG_NATIVE
        if (late) worker_end_job();
#endif
        if (late) {
            scene_dispatch.stopped_ebp = view_execution.cpu.ebp;
            scene_dispatch.stopped_ecx = view_execution.cpu.ecx;
            // The following tick owns all live storage now. Both kinds of
            // face scratch expire when their ordered draw span is sealed.
            scene_dispatch.okay &= scene_dispatch.first_bridge == 0;
            if (scene_dispatch.image_job) {
                // Closed already unless the picture stopped in the middle of the scene.
                world_cull_mesh_clip_end(guest);
                world_renderer_end();
                world_cull_view_end();
                WORKER_WHERE(WORKER_AT_END);
#if VITA_GOG_NATIVE
                if (scene_dispatch.late_read) {
                    scene_dispatch.stop_reason = SCENE_LATE_READ;
                    scene_dispatch.okay = false;
                }
                finish_image_check();
#endif
                if (!scene_dispatch.okay) forget_queued_meshes();
                frame_image_scene_end(scene_dispatch.okay);
            }
            if (scene_dispatch.world_job) world_renderer_end();
            finish_scene_arena(false);
            end_view_stack(true, false);
        } else {
            if (!scene_arena_lists_pending || !scene_dispatch.okay) finish_scene_arena(scene_dispatch.okay);
            end_view_stack(stack, scene_dispatch.okay);
        }
        if ((draws || scene_dispatch.reserved_this) && !render_thread_scene_span_end(draws && scene_dispatch.okay))
            scene_dispatch.okay = false;
        if (late && scene_dispatch.outer_check && scene_dispatch.outer_status == RACE_SCENE_OUTER_NONE)
            signal_scene_outer(RACE_SCENE_OUTER_FAILED);
        if (scene_arena_timing && scene_dispatch.okay && !scene_dispatch.first_bridge)
            scene_arena_timing->end = sceKernelGetSystemTimeWide();
        if (!scene_arena_lists_pending || !scene_dispatch.okay) scene_arena_timing = NULL;
        scene_dispatch.ended = sceKernelGetSystemTimeWide();
        render_thread_serial_producer(-1);
        view_execution.running = false;
        race_tick_bind_view_execution(false);
        WORKER_WHERE(0);
        sceKernelSignalSema(scene_dispatch.done, 1);
    }
    return -1;
}

static bool start_scene_dispatch(void)
{
    scene_dispatch.ready = sceKernelCreateSema("RacerSceneReady", 0, 0, 1, NULL);
    scene_dispatch.done = sceKernelCreateSema("RacerSceneDone", 0, 0, 1, NULL);
    if (scene_dispatch.ready < 0 || scene_dispatch.done < 0) return false;
    if (scene_dispatch.validate_hud_materials) {
        scene_dispatch.outer_ready = sceKernelCreateSema("RacerHudLists", 0, 0, 1, NULL);
        if (scene_dispatch.outer_ready < 0) return false;
    }
    const SceUID worker = sceKernelCreateThread("RacerSceneDispatch", scene_dispatch_worker,
        sceKernelGetThreadCurrentPriority(), scene_dispatch.drop_cold ? 0x100000 : 0x40000, 0, 0x40000, NULL);
    if (worker < 0) return false;
    thread_load_note("RacerSceneDispatch", worker);
    if (sceKernelStartThread(worker, 0, NULL) < 0) {
        sceKernelDeleteThread(worker);
        return false;
    }
    scene_dispatch.worker = worker;
    // 18. Dezember 2026 (Punkt 61, Entscheidung des Nutzers): the helper thread on core 3 takes the own pod's relight from CPU2
    // (world_renderer.c). Copying along at the handoff only with marker handoff-helper: as a third copier it made the pictures slower
    // (11.13, Spice Mine Run, Renntempo, one lap each in one session: 37.2 ms per picture with, 35.7 ms without, CPU2's gap 6.4 against
    // 5.3 ms, the game thread's copy 2.9 against 2.6 ms); the memory is the limit, as with a helper on core 0 in 09.82-09.86.
    sceIoRemove("ux0:/data/SW_RACER/handoff-helper-off.txt");  // the marker of 11.13
    if (core3_helper_start(report))
        scene_dispatch.handoff_helper = sceIoRemove("ux0:/data/SW_RACER/handoff-helper.txt") >= 0;
    fprintf(report, "core3_helper_handoff=%u\n", scene_dispatch.handoff_helper);
    if (sceKernelWaitSema(scene_dispatch.done, 1, NULL) < 0) return false;
#if RACE_WORKER_SAMPLES
    if (scene_dispatch.image_requested) {
        const SceUID sampler = sceKernelCreateThread("RacerWorkerSampler", sample_worker, sceKernelGetThreadCurrentPriority(),
            16 * 1024, 0, 0x80000, NULL);
        if (sampler >= 0) sceKernelStartThread(sampler, 0, NULL);
        fprintf(report, "worker_sampler=%d\n", sampler);
    }
#endif
    const uintptr_t game_key = race_view_tls_key();
    scene_dispatch.fast_owner = game_key && scene_dispatch.owner_key && scene_dispatch.owner_key != game_key;
    return true;
}

static bool run_scene_dispatch(RaceArmExecution *from, RaceTickBridge bridge, RaceTickDraw draw, void *user)
{
    if (scene_dispatch.running || from != &game_execution || from->call_depth > CALL_DEPTH) return true;
    scene_dispatch.tail_job = false;
    scene_dispatch.running = true;
    scene_dispatch.first_bridge = 0;
    scene_dispatch.bridge = bridge;
    scene_dispatch.draw = draw;
    scene_dispatch.user = user;
    copy_scene_execution(&view_execution, from);
    scene_dispatch.reserved_this = scene_dispatch.reserve_draws && !scene_dispatch.tail_requested
        && render_thread_scene_span_reserve(render_thread_last_frame() + 1, race_drive_load_count());
    const bool queued = sceKernelSignalSema(scene_dispatch.ready, 1) >= 0;
    if (!queued) {
        if (scene_dispatch.reserved_this && !render_thread_scene_span_end(false)) return false;
        scene_dispatch.running = scene_dispatch.enabled = false;
        return true;
    }
    ++scene_dispatch.submitted;
    if (sceKernelWaitSema(scene_dispatch.done, 1, NULL) < 0) return false;
    scene_dispatch.running = false;
    if (!scene_dispatch.okay) return false;
    copy_scene_execution(from, &view_execution);
    scene_dispatch.fallback += scene_dispatch.first_bridge != 0;
    scene_dispatch.completed += scene_dispatch.first_bridge == 0;
    const unsigned frame = race_tick_boonta_frame();
    if (frame <= 128 && (frame == 9 || frame == 67 || scene_dispatch.first_bridge)) {
        fprintf(report, "race_scene_dispatch_frame frame=%u load=%u resume=%08" PRIx32
            " bridge=%08" PRIx32 " start=%" PRIu64 " end=%" PRIu64 "\n",
            frame, race_drive_load_count(), from->cpu.eip, scene_dispatch.first_bridge,
            scene_dispatch.began, scene_dispatch.ended);
    }
    return true;
}

bool race_tick_scene_worker_context(void)
{
    return scene_dispatch.running && arm_execution() == &view_execution;
}

bool race_tick_scene_tail_requested(void)
{
    return scene_dispatch.tail_requested && (scene_arena_lists_pending || scene_dispatch.stock_prefix);
}

bool race_tick_scene_hud_pending(void)
{
    return scene_dispatch.hud_ready || scene_dispatch.world_ready;
}

bool race_tick_scene_tail_serial(void)
{
    return scene_dispatch.tail_serial;
}

// 12.04 (Punkt 88): a picture of CPU2 that stops half way has queued meshes it never draws. Queueing raises two counters in the mesh,
// drawing lowers them (finish_skipped_mesh), and they lie in memory the picture writes for good: only the pages of the image go back to
// their old state (frame_image_scene_end). From then on every picture counted one placement too many, and from the second placement on
// rdModel3_DrawMesh turns the visible side round (0x48f64b): a one-sided mesh was seen from behind only, until the end of the race. The
// player missed the rope railing of the bridge on Beedo's Wild Ride. No mesh is queued between two pictures, so both counters go to 0.
static void forget_queued_meshes(void)
{
    enum {
        SCENE_LIST = 0x0050c6b0, LIST_COUNT = 0x74, LIST_ENTRIES = 0x78, ENTRY_BYTES = 0x124, ENTRY_MESH = 0x88, ENTRIES = 8192,
        MODELS = 0x00e37bf0, MODEL_MESHES = 4, MESH_BYTES = 0x94, MESH_NUMBER = 0x40, PLACEMENTS = 0x84, MESHES = 8192,
    };
    const uint32_t scene = rd32(SCENE_LIST), models = rd32(MODELS);
    if (mesh_placement_leak || !scene || !models) return;
    const uint32_t count = rd32(scene + LIST_COUNT), entries = rd32(scene + LIST_ENTRIES), meshes = rd32(models + MODEL_MESHES);
    if (!entries || !meshes || count > ENTRIES) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t number = rd32(entries + i * ENTRY_BYTES + ENTRY_MESH);
        if (number >= MESHES) continue;  // -1: not queued
        const uint32_t mesh = meshes + number * MESH_BYTES;
        if (rd32(mesh + MESH_NUMBER) != number || !rd32(mesh + PLACEMENTS)) continue;
        wr32(mesh + PLACEMENTS, 0);  // open ones in the lower half, those of this picture in the upper one
        ++lost_placements;
    }
}

void race_tick_lose_picture(unsigned node)
{
    scene_dispatch.lose_next = node;
}

bool race_tick_scene_tail_running(void)
{
    return atomic_load_explicit(&scene_dispatch.tail_inflight, memory_order_acquire);
}

// Regions CPU1 may run while CPU2 still draws the previous frame: the tick, and since 09.61 the input prelude in front of it
// (a region of its own since 09.43; before, it ran on x86 in parallel as well).
bool race_tick_scene_overlaps(RaceRegion region)
{
    const bool overlaps = region == RACE_REGION_TICK
        || (region == RACE_REGION_MENU_PRELUDE && prelude_native && scene_dispatch.drop_cold
            && (scene_dispatch.hud_job || scene_dispatch.image_job));
    // 10.35: while the player moves in a menu, its input and tick wait for the menu picture of CPU2 (menu_input_active).
    if (overlaps && menu_image.job && menu_input_active()) {
        ++menu_image.waits[MENU_WAIT_INPUT];
        return false;
    }
    return overlaps;
}

bool race_tick_scene_world_tick(bool enter)
{
    if (!race_tick_scene_tail_running() || !(scene_dispatch.world_job || scene_dispatch.image_job)) return false;
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (enter) scene_dispatch.world_next_tick_start = now;
    else scene_dispatch.world_next_tick_end = now;
    return true;
}

bool race_tick_scene_tail_producer(void)
{
    return race_tick_scene_tail_running() && arm_execution() == &view_execution;
}

bool race_tick_scene_nearest(void)
{
    const RaceArmExecution *execution = arm_execution();
    return !execution->cpu.fpu_valid && !execution->cpu.fpu_top
        && (execution->x87_control & 0x0f00) == 0x0200;
}

const struct WorldViewPods *race_tick_scene_world_pods(unsigned generation)
{
    return race_tick_scene_tail_producer() && scene_dispatch.world_job && scene_dispatch.tail_load == generation
        ? &scene_dispatch.world_pods : NULL;
}

static bool bind_scene_material_word(uint32_t address, uint32_t *value)
{
    SceneMaterialWord *word = scene_material_word(address);
    if (!word) return false;
    if (!word->guest) {
        const uint32_t *live = look(address, sizeof(*live));
        if (!live) return false;
        *word = (SceneMaterialWord){address, *live};
        if (address < scene_dispatch.first_material_word) scene_dispatch.first_material_word = address;
        if (address > scene_dispatch.last_material_word) scene_dispatch.last_material_word = address;
    }
    *value = word->value;
    return true;
}

static void note_scene_material(uint32_t material, uint32_t texture, uint32_t cached, bool resident,
    unsigned pass, unsigned face)
{
    const unsigned load = race_drive_load_count();
    const unsigned race = race_tick_boonta_frame();
    if (load != scene_material_seen_load) {
        memset(scene_material_seen, 0, sizeof(scene_material_seen));
        scene_material_seen_load = load;
    }
    const uint32_t *system = texture && texture <= UINT32_MAX - 0x88
        ? look(texture + 0x7c, 3 * sizeof(*system)) : NULL;
    const uint32_t source = system ? system[0] : 0;
    unsigned first = race, last_resident = 0;
    if (texture) {
        unsigned slot = ((texture >> 4) ^ (texture >> 14)) % SCENE_MATERIAL_SEEN;
        for (unsigned attempt = 0; attempt < SCENE_MATERIAL_SEEN; ++attempt, slot = (slot + 1) % SCENE_MATERIAL_SEEN) {
            if (scene_material_seen[slot].texture && scene_material_seen[slot].texture != texture) continue;
            if (!scene_material_seen[slot].texture || scene_material_seen[slot].source != source) {
                scene_material_seen[slot].texture = texture;
                scene_material_seen[slot].source = source;
                scene_material_seen[slot].first = race;
                scene_material_seen[slot].last_resident = 0;
            }
            first = scene_material_seen[slot].first;
            last_resident = scene_material_seen[slot].last_resident;
            if (resident) scene_material_seen[slot].last_resident = race;
            break;
        }
    }
    if (resident) return;
    if (scene_material_miss_count >= SCENE_MATERIAL_MISSES) {
        ++scene_material_miss_dropped;
        return;
    }
    const uint32_t *animation = material && material <= UINT32_MAX - 0x90
        ? look(material + 0x88, 2 * sizeof(*animation)) : NULL;
    const unsigned index = scene_material_miss_count++;
    scene_material_misses[index].load = load;
    scene_material_misses[index].race = race;
    scene_material_misses[index].frame = render_thread_last_frame() + 1;
    scene_material_misses[index].pass = pass;
    scene_material_misses[index].face = face;
    scene_material_misses[index].first = first;
    scene_material_misses[index].last_resident = last_resident;
    scene_material_misses[index].material = material;
    scene_material_misses[index].texture = texture;
    scene_material_misses[index].source = source;
    scene_material_misses[index].cached = cached;
    scene_material_misses[index].bytes = system ? system[2] : 0;
    scene_material_misses[index].cel = animation ? animation[0] : 0;
    scene_material_misses[index].cels = animation ? animation[1] : 0;
}

static bool scene_material_resident(uint32_t material, unsigned pass, unsigned face)
{
    enum { MATERIAL_MODE = 0x7c, MATERIAL_SYSTEM_TEXTURE = 0x90 };
    if (!material || material > UINT32_MAX - MATERIAL_SYSTEM_TEXTURE) return false;
    uint32_t texture = 0, cached = 0, mode;
    if (scene_dispatch.image_requested) {
        // Both sides read their own memory; nothing has to be frozen.
        texture = rd32(material + MATERIAL_SYSTEM_TEXTURE);
        return texture && texture <= UINT32_MAX - SCENE_TEXTURE_CACHED && rd32(texture + SCENE_TEXTURE_CACHED);
    }
    const bool resident = bind_scene_material_word(material + MATERIAL_MODE, &mode)
        && bind_scene_material_word(material + MATERIAL_SYSTEM_TEXTURE, &texture)
        && texture && texture <= UINT32_MAX - SCENE_TEXTURE_CACHED
        && bind_scene_material_word(texture + SCENE_TEXTURE_CACHED, &cached) && cached;
    if (scene_material_audit) note_scene_material(material, texture, cached, resident, pass, face);
    return resident;
}

static struct {
    unsigned rejected, first_frame, first_sprite, suppressed_passes, suppressed_scale, suppressed_streaks, stopped_pages;
    uint32_t first_material, first_flags, first_x_scale, first_y_scale;
    unsigned first_page;
} scene_hud_sprites;

static bool scene_hud_sprite_materials_resident(bool final_viewport)
{
    enum {
        SPRITES = 0x00e9ba60, COUNT = 0x004b91b8, DRAW_DISABLED = 0x0050c058,
        ROW_WORDS = 8, FLAGS_WORD = 0x14 / 4, TEXTURE_WORD = 0x1c / 4,
        DRAWN = 0x20, HUD_PASSES = 1 | 0x800, STREAK = 0x4000, PAGE_WORDS = 2,
        MAX_SPRITES = 400, MAX_PAGES = 64
    };
    const uint32_t *disabled = look(DRAW_DISABLED, sizeof(*disabled));
    const uint32_t *count = look(COUNT, sizeof(*count));
    if (disabled && *disabled) return true;
    if (!disabled || !count || *count > MAX_SPRITES) return false;
    if (!*count) return true;

    float viewport_x = 0, viewport_y = 0, minimum_scale = 0;
    if (final_viewport) {
        const uint32_t *hud_flags = look(0x0050c048, sizeof(*hud_flags));
        const int32_t *text_end = look(0x0050c040, sizeof(*text_end));
        const uint32_t *visibility = look(0x00e98e90, sizeof(*visibility));
        // At 0x483f41 the original skips both sprite passes together.
        if (hud_flags && text_end && visibility && (*hud_flags & 0x200)
            && *text_end > 0 && (*visibility & 0x1100) == 0x1100) {
            ++scene_hud_sprites.suppressed_passes;
            return true;
        }

        // DrawSomeSprites uses 0x44f640 to scale by the current target.
        const int32_t *width = look(0x00ec86c4, sizeof(*width));
        const int32_t *height = look(0x00ec85e8, sizeof(*height));
        const double *factors = look(0x004accd8, 2 * sizeof(*factors));
        const float *limit = look(0x004acce8, sizeof(*limit));
        if (width && height && factors && limit && *width > 0 && *height > 0
            && isfinite(factors[0]) && isfinite(factors[1]) && isfinite(*limit) && *limit > 0) {
            viewport_x = (float)(*width * factors[0]);
            viewport_y = (float)(*height * factors[1]);
            // Near the original cutoff keep the page eligible regardless of rounding.
            minimum_scale = *limit * 0.5f;
        }
    }

    const uint32_t (*sprites)[ROW_WORDS] = look(SPRITES, *count * sizeof(*sprites));
    if (!sprites) return false;
    for (unsigned index = 0; index < *count; ++index) {
        const uint32_t *sprite = sprites[index];
        const uint32_t flags = sprite[FLAGS_WORD];
        const uint32_t texture = sprite[TEXTURE_WORD];
        if (!(flags & DRAWN) || !(flags & HUD_PASSES) || !texture) continue;
        // 17. Dezember (Punkt 42, Baroo Coast): weather particles moving at least 3 px per frame carry 0x4000
        // (rain streaks). 0x4281bb turns it into draw flag 0x400000, and 0x44f3e4 sends every page of such a
        // sprite to swr_noop2 (0x426910): the original emits no face and never caches the texture. Without
        // this skip CPU2 refused nearly every race image on Baroo Coast (frame_image_gates sprites=7917).
        if (flags & STREAK) {
            ++scene_hud_sprites.suppressed_streaks;
            continue;
        }
        if (viewport_x > 0 && viewport_y > 0) {
            float x, y;
            memcpy(&x, sprite + 2, sizeof(x));
            memcpy(&y, sprite + 3, sizeof(y));
            // 0x44f684 returns before reading a texture page when a scale is too small.
            if (isfinite(x) && isfinite(y) && (x * viewport_x <= minimum_scale || y * viewport_y <= minimum_scale)) {
                ++scene_hud_sprites.suppressed_scale;
                continue;
            }
        }
        // The two HUD passes at 0x483f65/0x483f92 draw masks 1
        // and 0x800. 0x44f670 consumes their page-table material pointers.
        const uint32_t *header = look(texture, 0x14);
        if (!header) return false;
        const int page_count = (int16_t)header[3];
        if (page_count <= 0) continue;
        if (page_count > MAX_PAGES || !header[4]) return false;
        const uint32_t (*pages)[PAGE_WORDS] = look(header[4], (unsigned)page_count * sizeof(*pages));
        if (!pages) return false;
        for (unsigned page = 0; page < (unsigned)page_count; ++page) {
            // 0x44f865 terminates the whole sprite at a nonpositive page width.
            if ((int16_t)pages[page][0] <= 0) {
                ++scene_hud_sprites.stopped_pages;
                break;
            }
            int height = (int16_t)(pages[page][0] >> 16);
            if (!height) height = (int16_t)(header[3] >> 16);
            // At 0x44f971 the first page must fit vertically, also with Y flip.
            if (!page && height > (int16_t)(header[0] >> 16)) {
                ++scene_hud_sprites.stopped_pages;
                break;
            }
            const uint32_t material = pages[page][1];
            if (!material || scene_material_resident(material, 4, index)) continue;
            // 17. Dezember (Punkt 42, Baroo Coast): what the refused sprite is; every 256th refusal, at most 24 lines.
            if ((scene_hud_sprites.rejected & 255) == 0 && scene_hud_sprites.rejected < 256 * 24) {
                const uint32_t system_texture = rd32(material + 0x90);
                fprintf(report, "race_scene_hud_sprite_refused frame=%u sprite=%u count=%u flags=%08" PRIx32 " xy=%08" PRIx32 ",%08" PRIx32
                    " scale=%08" PRIx32 ",%08" PRIx32 " header=%08" PRIx32 " size=%08" PRIx32 " pages=%d page=%u material=%08" PRIx32
                    " mode=%08" PRIx32 " texture=%08" PRIx32 " cached=%08" PRIx32 " texture_frame=%08" PRIx32 " std3d_frame=%08" PRIx32 "\n",
                    race_tick_boonta_frame(), index, *count, flags, sprite[0], sprite[1], sprite[2], sprite[3], texture, header[0],
                    page_count, page, material, rd32(material + 0x7c), system_texture,
                    system_texture ? rd32(system_texture + SCENE_TEXTURE_CACHED) : 0,
                    system_texture ? rd32(system_texture + SCENE_TEXTURE_FRAME) : 0, rd32(0x004c98b4));
            }
            if (!scene_hud_sprites.rejected++) {
                scene_hud_sprites.first_frame = race_tick_boonta_frame();
                scene_hud_sprites.first_sprite = index;
                scene_hud_sprites.first_material = material;
                scene_hud_sprites.first_flags = flags;
                scene_hud_sprites.first_x_scale = sprite[2];
                scene_hud_sprites.first_y_scale = sprite[3];
                scene_hud_sprites.first_page = page;
            }
            return false;
        }
    }
    return true;
}

static bool scene_list_materials_resident(uint32_t first, unsigned count, uint32_t *cold_material)
{
    enum { FACE_STRIDE = 0x40, FACE_MATERIAL = 0x1c };
    if (count > SCENE_FACE_CACHE_BYTES / FACE_STRIDE) return false;
    const uint8_t *faces = count ? scene_owned_address(first, count * FACE_STRIDE, NULL) : NULL;
    if (count && !faces) return false;
    for (unsigned index = 0; index < count; ++index) {
        uint32_t material;
        memcpy(&material, faces + index * FACE_STRIDE + FACE_MATERIAL, sizeof(material));
        if (material && !scene_material_resident(material, first == 0x006830c8, index)) {
            if (cold_material) *cold_material = material;
            return false;
        }
    }
    return true;
}

enum { VIEWPORT_TABLE = 0x00dfb040, VIEWPORT_BYTES = 0x16c, VIEWPORTS = 4, VIEWPORT_ROOT = 0x168 };

bool race_tick_scene_world_marker_pending(void)
{
    if (!gog_isolated_saves) return false;
    FILE *marker = fopen(scene_early_world_marker, "rb");
    if (!marker) return false;
    fclose(marker);
    return true;
}

void race_tick_scene_world_preload(unsigned generation)
{
    if (!scene_dispatch.world_requested || !generation || race_tick_scene_tail_running()) return;
    unsigned active = 0;
    uint32_t root = 0;
    for (unsigned index = 0; index < VIEWPORTS; ++index) {
        const uint32_t viewport = VIEWPORT_TABLE + index * VIEWPORT_BYTES;
        if (!(rd32(viewport) & 1)) continue;
        root = rd32(viewport + VIEWPORT_ROOT);
        ++active;
    }
    if (active != 1 || !root) return;

    const uint64_t started = sceKernelGetSystemTimeWide();
    const bool ready = race_scene_model_preload(root, generation, scene_arena_resolve);
    const RaceSceneModelStats model = race_scene_model_stats();
    fprintf(report, "race_scene_world_preload load=%u root=%08" PRIx32 " ready=%u nodes=%u meshes=%u"
        " converted_faces=%u lighting_bytes=%u builds=%u elapsed_us=%" PRIu64 "\n", generation, root, ready,
        model.nodes, model.meshes, model.faces, model.lighting_bytes, model.builds, sceKernelGetSystemTimeWide() - started);
}

static SceneViewportTransfer capture_scene_view_output(const CPU *cpu, SceneViewportOutput *output)
{
    enum { VIEW_CAMERA_STATES = 0x004b91c4, CAMERA_STATE_BYTES = 124, CAMERA_POSITION = 0x44,
        VIEW_POSITION_COUNT = 0x0050ccec, VIEW_POSITIONS = 0x00e22820, VIEW_CURRENT = 0x004c7cdc };
    const uint32_t *stack = look(cpu->esp, 17 * sizeof(*stack));
    if (!stack || stack[5] != WORLD_VIEW_RETURN || stack[9] != WORLD_WRAPPER_RETURN
        || stack[WORLD_HANDOFF_STACK_BYTES / sizeof(*stack)] != HUD_END) return VIEW_TRANSFER_STACK;
    const unsigned view = stack[10];
    scene_dispatch.world_viewport = cpu->ebp;
    scene_dispatch.world_viewport_live = rd32(VIEW_CURRENT);
    scene_dispatch.world_viewport_stack = stack[7];
    scene_dispatch.world_viewport_index = view;
    scene_dispatch.world_position_count = rd32(VIEW_POSITION_COUNT);
    scene_dispatch.world_projected = rd32(0x0050c084);
    const uint32_t active = cpu->ebp;
    if (view >= VIEWPORTS || active != VIEWPORT_TABLE + view * VIEWPORT_BYTES || stack[7] != active
        || scene_dispatch.world_position_count) return VIEW_TRANSFER_VIEWPORT;
    for (unsigned i = 0; i < VIEWPORTS; ++i)
        if (i != view && (rd32(VIEWPORT_TABLE + i * VIEWPORT_BYTES) & 1)) return VIEW_TRANSFER_EXTRA_VIEW;
    const unsigned camera = rd32(active + 4);
    const uint32_t states = rd32(VIEW_CAMERA_STATES);
    if (!states || states > UINT32_MAX - CAMERA_POSITION - sizeof(output->camera_position)
        || camera > (UINT32_MAX - states - CAMERA_POSITION - sizeof(output->camera_position)) / CAMERA_STATE_BYTES)
        return VIEW_TRANSFER_CAMERA;
    const void *input = look(states + camera * CAMERA_STATE_BYTES + CAMERA_POSITION, sizeof(output->camera_position));
    output->positions = at(VIEW_POSITIONS, sizeof(output->camera_position));
    output->count = at(VIEW_POSITION_COUNT, sizeof(*output->count));
    output->current_viewport = at(VIEW_CURRENT, sizeof(*output->current_viewport));
    output->default_viewport = VIEWPORT_TABLE;
    if (!input || !output->positions || !output->count || !output->current_viewport) return VIEW_TRANSFER_POSITION;
    memcpy(output->camera_position, input, sizeof(output->camera_position));
    return VIEW_TRANSFER_READY;
}

static bool capture_scene_view_geometry(void)
{
    scene_dispatch.world_deform_count = 0;
    if (scene_dispatch.deform_load != race_drive_load_count()) return true;
    if (scene_dispatch.deform_overflow) return false;
    for (unsigned index = 0; index < scene_dispatch.deform_count; ++index) {
        const uint32_t address = scene_dispatch.deform[index].guest;
        const unsigned bytes = scene_dispatch.deform[index].bytes;
        bool lighting;
        if (!race_scene_model_capture_lighting(address, bytes, &lighting)
            || (!lighting && !race_scene_view_capture_geometry(&scene_dispatch.hud, at, address, bytes))) return false;
        ++scene_dispatch.world_deform_count;
    }
    return true;
}

bool race_tick_scene_tail_begin(RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume)
{
    const bool world = scene_dispatch.world_ready, hud = world || scene_dispatch.hud_ready;
    scene_dispatch.hud_ready = scene_dispatch.world_ready = false;
    if (scene_dispatch.image_requested) return false;  // stage B hands over whole pictures only
    if (!(world ? scene_dispatch.tail_requested : race_tick_scene_tail_requested())
        || scene_dispatch.running || scene_dispatch.original_outer_pending || race_view_serial_active()
        || (!world && !scene_dispatch.stock_prefix && !scene_face_lists_initially_empty)
        || !armed || !render_thread_producer()) {
        ++scene_dispatch.tail_gate;
        return false;
    }
    const unsigned frame = race_tick_boonta_frame();
    if (frame < 9 || (frame >= 128 && !(hud && scene_dispatch.long_hud))) return false;
    if (scene_dispatch.serial_next) {
        scene_dispatch.serial_next = false;
        ++scene_dispatch.serial_frames;
        return false;
    }

    const bool inline_before = race_tick_inline_memory;
    const uint64_t capture = sceKernelGetSystemTimeWide();
    scene_dispatch.tail_capture_bytes = 0;
    scene_dispatch.snapshot_counting = scene_dispatch.stock_prefix || world;
    scene_dispatch.running = true;
    race_tick_bind_view_execution(true);
    view_execution.call_depth = 0;
    const uint32_t entry = world ? WORLD_HANDOFF : hud ? HUD_HANDOFF : 0x0048dce0;
    view_execution.cpu = (CPU){.eip = entry, .fs_base = 0x30000000};
    SceneViewportOutput view_outputs = {0};
    const bool registers = transfer(&view_execution.cpu, false) && !view_execution.cpu.fpu_valid;
    const SceneViewportTransfer viewport = world && registers
        ? capture_scene_view_output(&view_execution.cpu, &view_outputs) : VIEW_TRANSFER_READY;
    const bool valid = registers
        && (world ? viewport == VIEW_TRANSFER_READY
            : hud ? rd32(view_execution.cpu.esp + HUD_HANDOFF_STACK_BYTES) == HUD_END
                : rd32(view_execution.cpu.esp) == SCENE_OPAQUE_RETURN)
        && (world ? !rd32(0x006930c8) && !rd32(0x00af30d8) : rd32(0x006930c8) != 0)
        && (!rd32(0x004d79dc) || !rd32(0x0050b5c0));
    bool pods_owned = !world;
    if (world && valid) {
        scene_dispatch.world_pods = (WorldViewPods){0};
        pods_owned = world_renderer_capture_pods(&scene_dispatch.world_pods);
        if (pods_owned) scene_dispatch.tail_capture_bytes += sizeof(scene_dispatch.world_pods);
    }
    const bool hud_owned = !hud || (valid && pods_owned && race_scene_hud_capture(&scene_dispatch.hud, at)
        && (!world || race_scene_view_capture_renderer(&scene_dispatch.hud, at, view_execution.cpu.ebp)));
    if (valid && pods_owned && !hud_owned) {
        ++scene_dispatch.hud_rejected;
        scene_dispatch.hud_last_rejected = scene_dispatch.hud.rejected_at;
    }
    if (valid) {
        memset(scene_dispatch.material_words, 0, sizeof(scene_dispatch.material_words));
        scene_dispatch.first_material_word = UINT32_MAX;
        scene_dispatch.last_material_word = 0;
    }
    if (world && valid && hud_owned) begin_scene_arena(&view_execution.cpu);
    const bool scratch = valid && hud_owned
        && (world ? race_tick_scene_scratch_live && race_scene_model_active() && capture_scene_view_geometry()
            : !scene_dispatch.stock_prefix || begin_scene_tail_arena());
    const bool verify_final_hud = hud && scene_dispatch.validate_hud_materials;
    const bool resident = scratch
        && scene_list_materials_resident(0x005330c0, rd32(0x006930c8), NULL)
        && scene_list_materials_resident(0x006830c8, rd32(0x00af30d8), NULL)
        && (!hud || verify_final_hud || scene_hud_sprite_materials_resident(!world));
    if (valid && hud_owned && !resident) ++scene_dispatch.texture_rejected;
    scene_dispatch.native_hud_admitted = false;
    if (resident && hud && (world || scene_dispatch.stock_prefix)
        && (scene_dispatch.native_hud_map || scene_dispatch.native_hud_text)) {
        // The early producer verifies the actual streams again after the world is built.
        scene_dispatch.native_hud_admitted = !world;
        race_scene_hud_capture_native(&scene_dispatch.hud, at, scene_dispatch.native_hud_map,
            scene_dispatch.native_hud_text);
        RaceSceneHudMapSource *map = &scene_dispatch.hud.map;
        if (scene_dispatch.native_hud_map && map->available) {
            if (map->dots && !scene_material_resident(map->dot.material, 2, 0)) map->available = false;
            if (map->cross.material && !scene_material_resident(map->cross.material, 2, 1)) map->cross.material = 0;
        }
        RaceSceneHudTextSource *text = &scene_dispatch.hud.text;
        if (scene_dispatch.native_hud_text) {
            for (unsigned font = 0; font < text->font_count; ++font) {
                for (unsigned page = 0; page < SCENE_HUD_FONT_PAGES; ++page) {
                    uint32_t *material = &text->fonts[font].materials[page];
                    if (*material && !scene_material_resident(*material, 3, page)) *material = 0;
                }
            }
        }
    }
    const bool stack = resident && begin_view_stack_at(view_execution.cpu.esp);
    const unsigned render_frame = render_thread_last_frame() + 1, generation = race_drive_load_count();
    const bool reserved = stack && render_thread_scene_span_reserve(render_frame, generation);
    if (!reserved) {
        scene_dispatch.snapshot_counting = false;
        if (world) {
            ++scene_dispatch.world_rejected;
            scene_dispatch.world_last_rejected = !registers ? VIEW_TRANSFER_STACK
                : viewport != VIEW_TRANSFER_READY ? viewport : !valid ? VIEW_TRANSFER_FACE_LIST
                : !pods_owned ? VIEW_TRANSFER_PODS : !hud_owned ? VIEW_TRANSFER_HUD
                : !scratch ? VIEW_TRANSFER_MODEL : VIEW_TRANSFER_RESERVATION;
            finish_scene_arena(false);
            scene_arena_timing = NULL;
        } else if (scene_dispatch.stock_prefix) {
            // An unaccepted stock-prefix frame has only read its private
            // lists. The original copies are already ready for ARM.
            finish_scene_arena(false);
        }
        if (!valid) ++scene_dispatch.tail_registers;
        else if (resident && !stack) ++scene_dispatch.tail_stack;
        else if (stack) ++scene_dispatch.tail_reservation;
        end_view_stack(stack, false);
        race_tick_bind_view_execution(false);
        race_tick_inline_memory = inline_before;
        scene_dispatch.running = false;
        return false;
    }

    // Resolve shared model exports while the game is still parked. The
    // worker keeps only its face arrays and private stack from here on.
    if (!scene_dispatch.stock_prefix && !world) {
        publish_scene_arenas(0, SCENE_ROOT_ARENAS);
        race_scene_model_finish(true);
    }
    if (!world) scene_arenas_first = SCENE_ROOT_ARENAS;
    else {
        for (unsigned index = 0; index < 2; ++index)
            scene_owned_address(scene_arenas[index].guest, scene_arenas[index].bytes, NULL);
        for (unsigned index = SCENE_ROOT_ARENAS; index < SCENE_FIRST_FACE_ARRAY; ++index)
            scene_owned_address(scene_arenas[index].guest, scene_arenas[index].bytes, NULL);
    }
    for (unsigned index = SCENE_FACE_ARENAS; index < SCENE_D3D_STATE_END; ++index)
        scene_owned_address(scene_arenas[index].guest, scene_arenas[index].bytes, NULL);
    scene_dispatch.snapshot_counting = false;

    scene_dispatch.bridge = bridge;
    scene_dispatch.draw = draw;
    scene_dispatch.user = user;
    scene_dispatch.tail_frame = render_frame;
    scene_dispatch.tail_load = generation;
    scene_dispatch.tail_job = scene_dispatch.reserved_this = true;
    scene_dispatch.hud_job = hud;
    scene_dispatch.world_job = world;
    scene_dispatch.outer_check = verify_final_hud;
    scene_dispatch.outer_waited = scene_dispatch.outer_seen = false;
    scene_dispatch.outer_status = RACE_SCENE_OUTER_NONE;
    scene_dispatch.outer_cold_material = 0;
    scene_dispatch.outer_race = scene_dispatch.outer_check ? race_tick_boonta_frame() : 0;
    scene_dispatch.outer_forced = scene_dispatch.outer_race == 104 && scene_dispatch.force_original_hud_list;
    scene_dispatch.world_next_tick_start = scene_dispatch.world_next_tick_end = 0;
    scene_dispatch.tail_view_done = scene_dispatch.tail_opaque_done = 0;
    scene_dispatch.first_bridge = scene_dispatch.stopped_pc = 0;
    scene_dispatch.texture_count = scene_dispatch.stop_reason = 0;
    const uint32_t original_stack = view_execution.cpu.esp;
    const uint32_t original_ip = view_execution.cpu.eip;
    const uint32_t game_stack = original_stack + (world ? 44 : 4);
    const uint32_t continuation = hud ? HUD_EPILOGUE : SCENE_ALPHA_RETURN;
    if (uc_reg_write(guest, UC_X86_REG_ESP, &game_stack) != UC_ERR_OK
        || uc_reg_write(guest, UC_X86_REG_EIP, &continuation) != UC_ERR_OK) {
        uc_reg_write(guest, UC_X86_REG_ESP, &original_stack);
        uc_reg_write(guest, UC_X86_REG_EIP, &original_ip);
        render_thread_scene_span_end(false);
        end_view_stack(stack, false);
        race_tick_bind_view_execution(false);
        scene_dispatch.tail_job = scene_dispatch.reserved_this = scene_dispatch.running = false;
        scene_dispatch.hud_job = scene_dispatch.world_job = scene_dispatch.outer_check = false;
        return false;
    }

    race_tick_bind_view_execution(false);
    scene_dispatch.tail_capture_us = sceKernelGetSystemTimeWide() - capture;
    atomic_store_explicit(&scene_dispatch.tail_inflight, true, memory_order_release);
    if (sceKernelSignalSema(scene_dispatch.ready, 1) < 0) {
        atomic_store_explicit(&scene_dispatch.tail_inflight, false, memory_order_release);
        uc_reg_write(guest, UC_X86_REG_ESP, &original_stack);
        uc_reg_write(guest, UC_X86_REG_EIP, &original_ip);
        render_thread_scene_span_end(false);
        end_view_stack(stack, false);
        scene_dispatch.tail_job = scene_dispatch.reserved_this = scene_dispatch.running = false;
        scene_dispatch.hud_job = scene_dispatch.world_job = scene_dispatch.outer_check = false;
        return false;
    }
    ++scene_dispatch.tail_submitted;
    if (scene_dispatch.outer_forced) scene_dispatch.force_original_hud_list = false;
    if (scene_dispatch.stock_prefix) {
        // Original outer flushes consumed both list counts and their
        // position/UV/color cursors before the next game update.
        memset(scene_arenas[SCENE_ROOT_ARENAS].live, 0, sizeof(uint32_t));
        memset(scene_arenas[SCENE_ROOT_ARENAS + 1].live, 0, sizeof(uint32_t));
        memset(scene_arenas[SCENE_ROOT_ARENAS + 2].live + 8, 0, 6 * sizeof(uint32_t));
    }
    if (hud) {
        race_scene_hud_publish(&scene_dispatch.hud);
        scene_dispatch.skip_outer = true;
    }
    if (world) {
        memcpy(view_outputs.positions, view_outputs.camera_position, sizeof(view_outputs.camera_position));
        *view_outputs.count = 1;
        *view_outputs.current_viewport = view_outputs.default_viewport;
    }
    *resume = continuation;
    return true;
}

// The first stops are printed at the end of the race: lines from the race itself may not survive the report's RAM ring.
enum { IMAGE_STOPS = 24 };
typedef struct {
    unsigned race, reason, depth;
    uint32_t bridge, pc, access, eip, esp, caller;
} ImageStop;
static ImageStop image_stops[IMAGE_STOPS];
// 11.74 (Punkt 79): the same for the camera flight and the countdown, where the pictures get slow. Only to read, nothing changes by it.
enum { PRESTART_STOPS = 32 };
static struct {
    ImageStop stop;
    unsigned load, picture;
    uint64_t at, since_us;  // the end of this picture and its distance from the end of the last one, also of a good one
} prestart_stops[PRESTART_STOPS];
static unsigned prestart_stop_count;

static ImageStop describe_image_stop(void)
{
    return (ImageStop){race_tick_boonta_frame(), scene_dispatch.stop_reason, view_execution.call_depth, scene_dispatch.first_bridge,
        scene_dispatch.stopped_pc, view_execution.failed_address, view_execution.cpu.eip, view_execution.cpu.esp,
        view_execution.call_depth ? view_execution.return_address[view_execution.call_depth - 1] : 0};
}

static void print_image_stop(const ImageStop *stop)
{
    fprintf(report, " race=%u reason=%u depth=%u bridge=%08" PRIx32 " pc=%08" PRIx32 " access=%08" PRIx32 " eip=%08" PRIx32
        " esp=%08" PRIx32 " caller=%08" PRIx32 "\n", stop->race, stop->reason, stop->depth, stop->bridge, stop->pc, stop->access, stop->eip, stop->esp,
        stop->caller);
}

bool race_tick_image_wanted(void)
{
    return scene_dispatch.image_requested && !scene_dispatch.image_disabled && !race_tick_scene_tail_running();
}

// What the original picture leaves behind for the next tick: texts and map dots are drawn and cleared, and the map draw
// advances the random numbers twice (race_scene_hud.c). Only the normal race picture is taken over.
// 10.35: the first condition that fails, for the menus (menu_image_screen gate=).
static const char *image_picture_gate(bool *draws_texts)
{
    enum { HUD_MODE = 0x0050c040, HUD_FLAGS = 0x0050c048, HUD_DRAW_MASK = 0x00e98e90, HUD_TIMED_MESSAGE = 0x004c3e40,
        HUD_TEMP_SPRITES = 0x0050b6fc, TEXT_ONE = 0x0050c750, DOTS = 0x0050c764, RNG_READY = 0x0050cb80 };
    const uint32_t mode = rd32(HUD_MODE), message = rd32(HUD_TIMED_MESSAGE);
    float remaining;
    memcpy(&remaining, &message, sizeof(remaining));
    if (mode > 1) return "hud_mode";
    if (rd32(HUD_PAUSE_STATE)) return "pause";
    if (rd32(HUD_TEMP_SPRITES)) return "temp_sprites";
    if (!isfinite(remaining) || remaining > 0) return "timed_message";
    if (!(rd32(RNG_READY) & 0xff)) return "rng_ready";
    if ((rd32(HUD_FLAGS) & 0x200) && mode && (rd32(HUD_DRAW_MASK) & 0x1100) == 0x1100) return "hud_flags";
    if (rd32(0x006930c8) || rd32(0x00af30d8)) return "face_lists";
    if (rd32(0x004d79dc) && rd32(0x0050b5c0)) return "overlay";
    *draws_texts = rd32(TEXT_ONE) || rd32(DOTS);
    return NULL;
}

// 17. Dezember (Punkt 42): why CPU2 did not build a picture, per reason (Baroo Coast: 8037 of ≈ 9800 pictures refused).
static const char *const image_gate_names[] = {"caller", "hud_mode", "pause", "temp_sprites", "timed_message", "rng_ready",
    "hud_flags", "face_lists", "overlay", "sprites"};
static unsigned image_gate_counts[sizeof(image_gate_names) / sizeof(*image_gate_names) + 1];

static void note_image_gate(const char *gate)
{
    unsigned i = 0;
    while (i < sizeof(image_gate_names) / sizeof(*image_gate_names) && strcmp(gate, image_gate_names[i])) ++i;
    ++image_gate_counts[i];
}

bool race_tick_image_begin(RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume)
{
    enum { TEXT_ONE = 0x0050c750, TEXT_TWO = 0x0050c758, DOTS = 0x0050c764, DIRTY_RECTS = 0x0050cd10, RNG = 0x0050cb7c };
    race_tick_handoff_mark(HANDOFF_BEGIN);
    const bool sampled = handoff.on;
    handoff.on = false;  // CPU1 draws this picture if one of the conditions below fails
    const unsigned frame = race_tick_boonta_frame(), load = race_drive_load_count();
    // Before the start as soon as the game and the port have drawn the course a few times on CPU1 (09.99).
    const bool before_start = race_drive_before_start();
    // 10.35: a menu picture once its page has been calm for MENU_IMAGE_HOLD pictures (menu_image_blocked).
    const bool menu = menu_race;
    const bool ready = menu ? !menu_image.hold && !menu_image.reason
        : frame >= 9 || (frame && scene_dispatch.image_prestart_load == load)
            || (before_start && race_drive_prestart_pictures() >= 9 && world_renderer_catalog_ready(load));
    if (!worker_native || !armed || disabled || !ready || scene_dispatch.running || scene_dispatch.original_outer_pending
        || race_view_serial_active() || !render_thread_producer() || race_native_mode != RACE_NATIVE_ON) return false;
    if (scene_dispatch.serial_next) {
        scene_dispatch.serial_next = false;
        ++scene_dispatch.serial_frames;
        return false;
    }
    uint32_t stack, caller;
    bool draws_texts = false;
    const char *gate = uc_reg_read(guest, UC_X86_REG_ESP, &stack) != UC_ERR_OK
        || uc_mem_read(guest, stack, &caller, sizeof(caller)) != UC_ERR_OK || caller != HUD_END ? "caller" : NULL;
    if (!gate) gate = image_picture_gate(&draws_texts);
    if (!gate && !scene_hud_sprite_materials_resident(true)) gate = "sprites";
    if (gate) {
        ++scene_dispatch.image_gate;
        note_image_gate(gate);
        if (menu) {
            ++menu_image.gates;
            menu_image.gate = gate;
        }
        return false;
    }
    const uint64_t capture = sceKernelGetSystemTimeWide();
    if (sampled) note_handoff_copy(capture);
    CORE1_STEP(CORE1_STEP_IMAGE_BEGIN);
    native_pages();
    if (menu) {
        // The image of another page or of a race does not fit: the heap pages always go, the data pages when a race had them
        // (their tick pages would be copied in every menu picture, and the menu's in every race picture: frame_image_forget_all).
        if (!frame_image_tracking || !menu_image.context || menu_image.screen != hangar_screen
            || scene_dispatch.image_regions != shared_count) {
            frame_image_leave();
            const bool all = !menu_image.context;
            if (all) frame_image_forget_all();
            else frame_image_forget();
            frame_image_enter();
            frame_image_learn(MENU_IMAGE_LEARN_FRAMES, MENU_IMAGE_LEARN_PAGES, MENU_IMAGE_SCRUB_PAGES);
            const uint64_t enter_us = frame_image_last_enter_us();
            ++menu_image.enters;
            menu_image.enter_us += enter_us;
            menu_image.since_enter = 0;
            fprintf(report, "menu_image_enter screen=%" PRId32 " enter_us=%" PRIu64 " forget=%s regions=%u\n", hangar_screen,
                enter_us, all ? "all" : "heap", shared_count);
            menu_image.context = true;
            menu_image.screen = hangar_screen;
            scene_dispatch.image_regions = shared_count;
            scene_dispatch.image_load = ~0u;  // the next race enters anew
        }
    } else if (!frame_image_tracking || menu_image.context || scene_dispatch.image_load != load
        || scene_dispatch.image_regions != shared_count) {
        frame_image_leave();
        if (menu_image.context) frame_image_forget_all();
        else if (scene_dispatch.image_load != load) frame_image_forget();
        frame_image_enter();
        frame_image_counters(&menu_image_counted);
        menu_image.context = false;
        menu_image.screen = -1;
        scene_dispatch.image_load = load;
        scene_dispatch.image_regions = shared_count;
    }
    // 11.54: what CPU2 reads during the flight over the course says little about the race.
    if (before_start) frame_image_stay_awake();
    // A page costs about 15 us. CPU2 is idle here and copies along.
    frame_image_settle();
    frame_image_open_handoff();
    if (scene_dispatch.handoff_helper) core3_helper_wake(CORE3_HELPER_HANDOFF);
    scene_dispatch.copy_job = true;
    const bool helped = sceKernelSignalSema(scene_dispatch.ready, 1) >= 0;
    if (!helped) scene_dispatch.copy_job = false;
    const bool handed = frame_image_handoff();
    core1_wait = CORE1_WAIT_HANDOFF;
    const bool handoff_waited = !helped || sceKernelWaitSema(scene_dispatch.done, 1, NULL) >= 0;
    core1_wait = 0;
    if (!handoff_waited) return false;
    if (!handed) {
        fputs("frame_image_error=too_many_scene_pages\n", report);
        scene_dispatch.image_disabled = true;
        return false;
    }

    scene_dispatch.running = true;
    race_tick_bind_view_execution(true);
    view_execution.call_depth = 0;
    view_execution.cpu = (CPU){.eip = HUD_START, .fs_base = 0x30000000};
    const bool registers = transfer(&view_execution.cpu, false) && !view_execution.cpu.fpu_valid
        && (view_execution.x87_control & 0x0f00) == 0x0200 && !(view_execution.guest_flags & 0x400);
    const bool window = registers && begin_view_stack_at(view_execution.cpu.esp);
    race_tick_bind_view_execution(false);
    const unsigned render_frame = render_thread_last_frame() + 1;
    const uint32_t after = stack + 4, continuation = HUD_END;
    if (!window || !render_thread_scene_span_reserve(render_frame, load)) {
        if (!registers) ++scene_dispatch.tail_registers;
        else if (!window) ++scene_dispatch.tail_stack;
        else ++scene_dispatch.tail_reservation;
        end_view_stack(window, false);
        scene_dispatch.running = false;
        return false;
    }
    if (uc_reg_write(guest, UC_X86_REG_ESP, &after) != UC_ERR_OK
        || uc_reg_write(guest, UC_X86_REG_EIP, &continuation) != UC_ERR_OK) {
        fputs("frame_image_error=resume\n", report);
        render_thread_scene_span_end(false);
        end_view_stack(window, false);
        scene_dispatch.running = false;
        scene_dispatch.image_disabled = true;
        return false;
    }
    // The tick goes on as after the original picture.
    wr32(TEXT_ONE, 0);
    wr32(TEXT_TWO, 0);
    wr32(DOTS, 0);
    wr32(DIRTY_RECTS, rd32(DIRTY_RECTS) & UINT32_C(0xffff0000));
    if (draws_texts) {
        uint32_t seed = rd32(RNG);
        for (unsigned i = 0; i < 2; ++i) seed = seed * UINT32_C(0x41c64e6d) + UINT32_C(0x3039);
        wr32(RNG, seed);
    }
    // 10.35: in a menu the prediction is compared with CPU2's own random numbers after the picture (menu_image_screen rng_mismatch).
    menu_image.rng_expected = rd32(RNG);
    menu_image.job = menu;
    menu_image.frame_cpu2 = menu;

    scene_dispatch.bridge = bridge;
    scene_dispatch.draw = draw;
    scene_dispatch.user = user;
    scene_dispatch.tail_frame = render_frame;
    scene_dispatch.tail_load = load;
    scene_dispatch.tail_job = scene_dispatch.reserved_this = true;
    scene_dispatch.hud_job = scene_dispatch.world_job = scene_dispatch.outer_check = false;
    scene_dispatch.outer_waited = scene_dispatch.outer_seen = false;
    scene_dispatch.outer_status = RACE_SCENE_OUTER_NONE;
    scene_dispatch.world_next_tick_start = scene_dispatch.world_next_tick_end = 0;
    scene_dispatch.tail_view_done = scene_dispatch.tail_opaque_done = 0;
    scene_dispatch.first_bridge = scene_dispatch.stopped_pc = 0;
    scene_dispatch.texture_count = scene_dispatch.stop_reason = 0;
    scene_dispatch.tail_capture_bytes = 0;
    scene_arena_worker_only = true;
    scene_arena_restore_inline = race_tick_inline_memory;
    scene_dispatch.image_job = true;
    scene_dispatch.image_before_start = before_start;
    scene_dispatch.image_prestart += before_start;
    if (before_start) scene_dispatch.image_prestart_load = load;
    race_tick_scene_scratch_live = true;
    handoff.copied = sceKernelGetSystemTimeWide();
    scene_dispatch.tail_capture_us = handoff.copied - capture;
    atomic_store_explicit(&scene_dispatch.tail_inflight, true, memory_order_release);
    if (sceKernelSignalSema(scene_dispatch.ready, 1) < 0) return false;
    ++scene_dispatch.tail_submitted;
    scene_dispatch.skip_outer = true;
    *resume = continuation;
    pace_game_thread();
    return true;
}

static RaceSceneOuterStatus wait_scene_outer(void)
{
    if (!scene_dispatch.outer_check) return RACE_SCENE_OUTER_NONE;
    if (!scene_dispatch.outer_waited) {
        const uint64_t began = sceKernelGetSystemTimeWide();
        core1_wait = CORE1_WAIT_OUTER;
        const bool outer_ready = sceKernelWaitSema(scene_dispatch.outer_ready, 1, NULL) >= 0;
        core1_wait = 0;
        if (!outer_ready) return RACE_SCENE_OUTER_FAILED;
        scene_dispatch.outer_wait_us += sceKernelGetSystemTimeWide() - began;
        scene_dispatch.outer_waited = true;
    }
    return scene_dispatch.tail_load == race_drive_load_count()
        ? scene_dispatch.outer_status : RACE_SCENE_OUTER_FAILED;
}

RaceSceneOuterStatus race_tick_scene_outer_status(void)
{
    if (!scene_dispatch.original_outer_pending && (!scene_dispatch.outer_check || !race_tick_scene_tail_running()))
        return RACE_SCENE_OUTER_NONE;
    uint32_t stack, caller;
    if (uc_reg_read(guest, UC_X86_REG_ESP, &stack) != UC_ERR_OK
        || uc_mem_read(guest, stack, &caller, sizeof(caller)) != UC_ERR_OK || caller != SCENE_OPAQUE_RETURN)
        return RACE_SCENE_OUTER_NONE;
    RaceSceneOuterStatus status;
    if (scene_dispatch.original_outer_pending) {
        scene_dispatch.original_outer_pending = false;
        status = scene_dispatch.tail_load == race_drive_load_count() ? RACE_SCENE_OUTER_ORIGINAL : RACE_SCENE_OUTER_FAILED;
    } else {
        scene_dispatch.outer_seen = true;
        status = wait_scene_outer();
    }
    scene_dispatch.original_alpha_pending = status == RACE_SCENE_OUTER_ORIGINAL;
    return status;
}

bool race_tick_scene_skip_outer(uint32_t *resume)
{
    if (!scene_dispatch.skip_outer) return false;
    uint32_t stack, caller;
    if (uc_reg_read(guest, UC_X86_REG_ESP, &stack) != UC_ERR_OK
        || uc_mem_read(guest, stack, &caller, sizeof(caller)) != UC_ERR_OK || caller != SCENE_OPAQUE_RETURN) return false;
    stack += 4;
    const uint32_t continuation = SCENE_ALPHA_RETURN;
    if (uc_reg_write(guest, UC_X86_REG_ESP, &stack) != UC_ERR_OK
        || uc_reg_write(guest, UC_X86_REG_EIP, &continuation) != UC_ERR_OK) return false;
    scene_dispatch.skip_outer = false;
    *resume = continuation;
    return true;
}

void race_tick_scene_tail_fallback(void)
{
    scene_dispatch.hud_ready = scene_dispatch.world_ready = false;
    if (!race_tick_scene_tail_running() && scene_arena_lists_pending) {
        finish_scene_arena(true);
        scene_arena_timing = NULL;
    }
}

// The textures CPU2's picture has used go to the end of the game's list, as 0x48ace0 does it.
static void apply_scene_texture_touches(void)
{
    enum { LINES = 16 };
    static unsigned lines;
    for (unsigned index = 0; index < scene_dispatch.texture_count; ++index) {
        const uint32_t address = scene_dispatch.texture_updates[index];
        const TextureOrder done = texture_order_touch(at, address);
        if (done == TEXTURE_MOVED) continue;
        scene_dispatch.textures_gone += done == TEXTURE_GONE;
        scene_dispatch.textures_misplaced += done == TEXTURE_MISPLACED;
        if (lines++ >= LINES) continue;
        const TextureOrderState state = texture_order_state(at, address);
        fprintf(report, "race_scene_texture_order=%s frame=%u load=%u index=%u of=%u texture=%08" PRIx32 " copy=%08" PRIx32
            " prev=%08" PRIx32 " next=%08" PRIx32 " prev_next=%08" PRIx32 " next_prev=%08" PRIx32 " head=%08" PRIx32 " tail=%08" PRIx32
            " tail_next=%08" PRIx32 " count=%" PRIu32 " length=%u place=%d\n", done == TEXTURE_GONE ? "gone" : "misplaced",
            scene_dispatch.tail_frame, scene_dispatch.tail_load, index, scene_dispatch.texture_count, address, state.copy, state.prev,
            state.next, state.prev_next, state.next_prev, state.head, state.tail, state.tail_next, state.count, state.length, state.place);
    }
}

bool race_tick_scene_tail_join(void)
{
    if (!race_tick_scene_tail_running()) return true;
    const RaceSceneOuterStatus outer = wait_scene_outer();
    const uint64_t arrived = scene_dispatch.image_job ? sceKernelGetSystemTimeWide() : 0;
    CORE1_STEP(CORE1_STEP_IMAGE_JOIN);
    core1_wait = CORE1_WAIT_JOIN;
    const bool joined = sceKernelWaitSema(scene_dispatch.done, 1, NULL) >= 0;
    core1_wait = 0;
    if (!joined) return false;
    texture_watch_collect();
    if (scene_dispatch.image_job) {
        static uint64_t joined_last;
        const uint64_t joined_at = sceKernelGetSystemTimeWide(), joined_before = joined_last;
        joined_last = joined_at;
        note_image_pace(arrived, joined_at);
        scene_dispatch.image_job = false;
        if (!frame_image_join()) {
            fputs("frame_image_error=too_many_changes\n", report);
            scene_dispatch.image_disabled = true;
        }
        race_tick_handoff_mark(HANDOFF_CHANGES);
        ++scene_dispatch.image_completed;
        if (menu_image.job) {
            // 10.35: a menu picture. Its stops (a mesh to convert, a texture to load, a call CPU2 must not make) are part of the menu
            // and do not count towards the limit of the race (image_disabled after 64).
            menu_image.conversions += menu_image_conversions;
            menu_image_conversions = 0;
            static unsigned stop_lines;
            if (!scene_dispatch.okay && ++menu_image.stops && stop_lines++ < 32)
                fprintf(report, "menu_image_stop screen=%" PRId32 " reason=%u bridge=%08" PRIx32 " pc=%08" PRIx32 " access=%08" PRIx32
                    " depth=%u caller=%08" PRIx32 "\n", hangar_screen, scene_dispatch.stop_reason, scene_dispatch.first_bridge,
                    scene_dispatch.stopped_pc, view_execution.failed_address, view_execution.call_depth,
                    view_execution.call_depth ? view_execution.return_address[view_execution.call_depth - 1] : 0);
            menu_image.cold += scene_dispatch.cold_frames != menu_image_cold_frames;
            menu_image_cold_frames = scene_dispatch.cold_frames;
            const uint32_t *rng = frame_image_pointer(MENU_RNG, sizeof(*rng));
            if (scene_dispatch.okay && rng && *rng != menu_image.rng_expected && menu_image.rng_mismatch++ < 4)
                fprintf(report, "menu_image_rng screen=%" PRId32 " predicted=%08" PRIx32 " cpu2=%08" PRIx32 "\n", hangar_screen,
                    menu_image.rng_expected, *rng);
        }
        if (!scene_dispatch.okay) {
            // The picture stops where CPU2 needed the original game (a rare path without translation). The game state is
            // complete, the next picture is drawn on CPU1.
            if (scene_dispatch.late_read) ++scene_dispatch.image_late_stops;
            else if (scene_dispatch.image_before_start || menu_image.job) {
                ++scene_dispatch.image_cold_stops;
                if (!menu_image.job && prestart_stop_count++ < PRESTART_STOPS) {
                    prestart_stops[prestart_stop_count - 1].stop = describe_image_stop();
                    prestart_stops[prestart_stop_count - 1].load = race_drive_load_count();
                    prestart_stops[prestart_stop_count - 1].picture = race_drive_prestart_pictures();
                    prestart_stops[prestart_stop_count - 1].at = joined_at;
                    prestart_stops[prestart_stop_count - 1].since_us = joined_before ? joined_at - joined_before : 0;
                }
            } else if (scene_dispatch.image_failures++ < IMAGE_STOPS)
                image_stops[scene_dispatch.image_failures - 1] = describe_image_stop();
            if (scene_dispatch.image_failures > 64) scene_dispatch.image_disabled = true;
            if (!scene_dispatch.image_before_start && !scene_dispatch.late_read) save_image_trace();
            scene_dispatch.serial_next = true;
            scene_dispatch.okay = true;
            scene_dispatch.texture_count = 0;
            world_renderer_abandon();
            if (scene_dispatch.late_read) world_renderer_forget_registries();
            win32_draw_abandon_picture();
        }
    }
    const bool result = outer != RACE_SCENE_OUTER_FAILED && scene_dispatch.okay;
    if (result) apply_scene_texture_touches();
    race_tick_handoff_mark(HANDOFF_TOUCHES);
    if (scene_dispatch.world_next_tick_start) {
        world_renderer_tick_at(true, scene_dispatch.world_next_tick_start);
        if (scene_dispatch.world_next_tick_end) world_renderer_tick_at(false, scene_dispatch.world_next_tick_end);
    }
    if (result) {
        ++scene_dispatch.tail_completed;
        scene_dispatch.hud_completed += scene_dispatch.hud_job;
        scene_dispatch.world_completed += scene_dispatch.world_job;
        if (outer == RACE_SCENE_OUTER_ORIGINAL) {
            // The caller has stopped before its opaque CALL executes. Restore
            // the completed frame's lists without replaying the HUD itself.
            publish_scene_arenas(SCENE_ROOT_ARENAS, SCENE_FACE_ARENAS);
            scene_dispatch.skip_outer = false;
            scene_dispatch.original_outer_pending = !scene_dispatch.outer_seen;
            ++scene_dispatch.outer_original_count;
            fprintf(report, "race_scene_hud_outer_fallback frame=%u race=%u load=%u material=%08" PRIx32 " forced=%u\n",
                scene_dispatch.tail_frame, scene_dispatch.outer_race, scene_dispatch.tail_load,
                scene_dispatch.outer_cold_material, scene_dispatch.outer_forced);
        } else if (outer == RACE_SCENE_OUTER_PRIVATE) {
            ++scene_dispatch.outer_private_count;
        }
        // The game has already run tick N+1, but has not entered any
        // subsequent draw call. Commit only the renderer's persistent state.
        if (!scene_dispatch.image_requested) publish_scene_arenas(SCENE_FACE_ARENAS, SCENE_D3D_STATE_END);
    }
    if (!result && scene_dispatch.outer_check) ++scene_dispatch.outer_failed_count;
    const unsigned race_frame = race_tick_boonta_frame();
    if (!result || !scene_dispatch.long_hud || race_frame < 128 || race_frame % 64 == 0) {
        fprintf(report, "race_scene_parallel_tail frame=%u load=%u begin=%" PRIu64 " end=%" PRIu64
            " cpu=%d pc=%08" PRIx32 " bridge=%08" PRIx32 " touches=%u hud=%u hud_bytes=%u"
            " stock_prefix=%u world=%u deformation_spans=%u capture_bytes=%u stack_bytes=%u capture_us=%" PRIu64
            " view_done_us=%" PRIu64 " opaque_done_us=%" PRIu64 " complete=%u\n",
            scene_dispatch.tail_frame, scene_dispatch.tail_load, scene_dispatch.began, scene_dispatch.ended,
            scene_dispatch.cpu, scene_dispatch.stopped_pc, scene_dispatch.first_bridge, scene_dispatch.texture_count,
            scene_dispatch.hud_job, scene_dispatch.hud_job ? scene_dispatch.hud.used : 0, scene_dispatch.stock_prefix,
            scene_dispatch.world_job, scene_dispatch.world_job ? scene_dispatch.world_deform_count : 0,
            scene_dispatch.tail_capture_bytes, VIEW_STACK_WINDOW, scene_dispatch.tail_capture_us,
            scene_dispatch.tail_view_done, scene_dispatch.tail_opaque_done, result);
    }
    if (!result)
        fprintf(report, "race_scene_parallel_failure reason=%u address=%08" PRIx32 " bytes=%u unicorn=%d"
            " write=%u ebp=%08" PRIx32 " ecx=%08" PRIx32 " worker=%u\n",
            scene_dispatch.stop_reason, view_execution.failed_address, (unsigned)view_execution.failed_size,
            view_execution.failed_error, view_execution.failed_write, scene_dispatch.stopped_ebp,
            scene_dispatch.stopped_ecx, scene_dispatch.okay);
    scene_dispatch.world_job = scene_dispatch.tail_job = scene_dispatch.running = scene_dispatch.outer_check = false;
    menu_image.job = false;
    atomic_store_explicit(&scene_dispatch.tail_inflight, false, memory_order_release);
    return result;
}

static void close_scene_dispatch(void)
{
    if (scene_dispatch.worker >= 0) {
        race_tick_scene_tail_join();
        scene_dispatch.stopping = true;
        sceKernelSignalSema(scene_dispatch.ready, 1);
        sceKernelWaitThreadEnd(scene_dispatch.worker, NULL, NULL);
        sceKernelDeleteThread(scene_dispatch.worker);
        fprintf(report, "race_scene_dispatch_summary submitted=%u completed=%u fallback=%u\n",
            scene_dispatch.submitted, scene_dispatch.completed, scene_dispatch.fallback);
        if (scene_dispatch.tail_requested)
            fprintf(report, "race_scene_parallel_summary submitted=%u completed=%u gate=%u"
                " registers=%u stack=%u reservation=%u texture_misses=%u hud_completed=%u hud_rejected=%u hud_last_rejected=%08" PRIx32 "\n",
                scene_dispatch.tail_submitted, scene_dispatch.tail_completed, scene_dispatch.tail_gate, scene_dispatch.tail_registers,
                scene_dispatch.tail_stack, scene_dispatch.tail_reservation, scene_dispatch.texture_rejected,
                scene_dispatch.hud_completed, scene_dispatch.hud_rejected, (uint32_t)scene_dispatch.hud_last_rejected);
        if (scene_dispatch.textures_gone || scene_dispatch.textures_misplaced)
            fprintf(report, "race_scene_texture_order_summary gone=%u misplaced=%u\n", scene_dispatch.textures_gone,
                scene_dispatch.textures_misplaced);
        if (scene_dispatch.drop_cold)
            fprintf(report, "scene_parallel_summary completed=%u serial=%u cold_frames=%u cold_faces=%u\n",
                scene_dispatch.tail_completed, scene_dispatch.serial_frames, scene_dispatch.cold_frames, scene_dispatch.cold_faces);
#if VITA_GOG_NATIVE
        if (scene_dispatch.drop_cold) worker_report();
#endif
        if (scene_dispatch.hud_original_resumes)
            fprintf(report, "race_scene_hud_fallback_arm calls=%u\n", scene_dispatch.hud_original_resumes);
        if (scene_dispatch.world_original_resumes)
            fprintf(report, "race_scene_world_fallback_arm calls=%u\n", scene_dispatch.world_original_resumes);
        if (scene_dispatch.validate_hud_materials)
            fprintf(report, "race_scene_hud_outer_summary private=%u original=%u failed=%u wait_us=%" PRIu64 "\n",
                scene_dispatch.outer_private_count, scene_dispatch.outer_original_count,
                scene_dispatch.outer_failed_count, scene_dispatch.outer_wait_us);
        if (scene_hud_sprites.rejected) {
            fprintf(report, "race_scene_hud_sprite_cold rejected=%u first_frame=%u first_sprite=%u material=%08" PRIx32
                " flags=%08" PRIx32 " scale=%08" PRIx32 "/%08" PRIx32 " page=%u\n",
                scene_hud_sprites.rejected, scene_hud_sprites.first_frame, scene_hud_sprites.first_sprite,
                scene_hud_sprites.first_material, scene_hud_sprites.first_flags,
                scene_hud_sprites.first_x_scale, scene_hud_sprites.first_y_scale, scene_hud_sprites.first_page);
        }
        if (scene_hud_sprites.suppressed_passes || scene_hud_sprites.suppressed_scale || scene_hud_sprites.suppressed_streaks
            || scene_hud_sprites.stopped_pages)
            fprintf(report, "race_scene_hud_sprite_demand suppressed_passes=%u suppressed_scale=%u suppressed_streaks=%u"
                " stopped_pages=%u\n", scene_hud_sprites.suppressed_passes, scene_hud_sprites.suppressed_scale,
                scene_hud_sprites.suppressed_streaks, scene_hud_sprites.stopped_pages);
        fprintf(report, "race_mesh_placements balanced=%u turned=%u empty=%u\n", skipped_meshes.balanced,
            skipped_meshes.turned, skipped_meshes.empty);
        if (scene_material_audit) {
            fprintf(report, "race_scene_material_audit misses=%u dropped=%u\n",
                scene_material_miss_count, scene_material_miss_dropped);
            for (unsigned i = 0; i < scene_material_miss_count; ++i) {
                const SceneMaterialMiss *item = &scene_material_misses[i];
                fprintf(report, "race_scene_material_miss load=%u race=%u frame=%u pass=%u face=%u first=%u last_resident=%u"
                    " material=%08" PRIx32 " texture=%08" PRIx32 " source=%08" PRIx32 " cached=%08" PRIx32
                    " bytes=%" PRIu32 " cel=%" PRIu32 " cels=%" PRIu32 "\n", item->load, item->race, item->frame,
                    item->pass, item->face, item->first, item->last_resident, item->material, item->texture,
                    item->source, item->cached, item->bytes, item->cel, item->cels);
            }
        }
        if (scene_dispatch.native_hud_map)
            fprintf(report, "race_scene_native_map calls=%u quads=%u fallbacks=%u\n",
                scene_dispatch.native_hud_maps, scene_dispatch.native_hud_quads, scene_dispatch.native_hud_map_fallbacks);
        if (scene_dispatch.native_hud_text) {
            fprintf(report, "race_scene_native_text calls=%u quads=%u fallbacks=%u\n",
                scene_dispatch.native_hud_strings, scene_dispatch.native_hud_glyphs, scene_dispatch.native_hud_text_fallbacks);
            for (unsigned reason = 0; reason < HUD_TEXT_REJECT_COUNT; ++reason) {
                const unsigned rejected = scene_dispatch.hud.text_rejected[reason];
                if (rejected)
                    fprintf(report, "race_scene_native_text_fallback reason=%s count=%u detail=%08" PRIx32 "\n",
                        race_scene_hud_text_reject_name((RaceSceneHudTextReject)reason), rejected,
                        scene_dispatch.hud.text_rejected_detail[reason]);
            }
        }
        if (scene_dispatch.world_requested && (scene_dispatch.native_hud_map || scene_dispatch.native_hud_text))
            fprintf(report, "race_scene_native_hud_world ready=%u map_calls=%u text_calls=%u\n",
                scene_dispatch.native_world_hud_admitted, scene_dispatch.native_world_maps, scene_dispatch.native_world_strings);
        if (scene_dispatch.native_world_mesh)
            fprintf(report, "race_scene_native_world_mesh materials=%u faces=%u colors=%u vertices=%u declined=%u\n",
                scene_dispatch.native_world_materials, scene_dispatch.native_world_faces, scene_dispatch.native_world_colors,
                scene_dispatch.native_world_vertices, scene_dispatch.native_world_declined);
        if (scene_dispatch.world_requested)
            fprintf(report, "race_scene_parallel_world completed=%u rejected=%u rejected_at=%u"
                " position_checks=%u position_failed=%u position_gate=%u viewport=%08" PRIx32
                " current=%08" PRIx32 " stack_view=%08" PRIx32 " index=%u positions=%u projected=%u\n",
                scene_dispatch.world_completed, scene_dispatch.world_rejected, scene_dispatch.world_last_rejected,
                scene_dispatch.world_checked, scene_dispatch.world_check_failed, scene_dispatch.world_check_last,
                scene_dispatch.world_viewport, scene_dispatch.world_viewport_live, scene_dispatch.world_viewport_stack,
                scene_dispatch.world_viewport_index, scene_dispatch.world_position_count, scene_dispatch.world_projected);
    }
    if (scene_dispatch.ready >= 0) sceKernelDeleteSema(scene_dispatch.ready);
    if (scene_dispatch.done >= 0) sceKernelDeleteSema(scene_dispatch.done);
    if (scene_dispatch.outer_ready >= 0) sceKernelDeleteSema(scene_dispatch.outer_ready);
}
#endif

#if VITA_GOG_NATIVE && VITA_GOG_RACE_PLAY
static bool menu_direct_begin(void);
#endif

#if VITA_GOG_RACE_PLAY
static bool keep_code_cache(uint32_t *blocks)
{
    const uint32_t translated = unicorn_vita_profile.translate.calls;
    if (unicorn_vita_profile.cache_flushes != code_cache.flushes) code_cache.base = code_cache.last;
    code_cache.last = translated;
    *blocks = translated - code_cache.base;
    if (race_drive_keep_jit() && *blocks < CODE_CACHE_BLOCKS && !unicorn_ledger_marked()) return true;
    code_cache.base = translated;
    return false;
}
#endif

static bool race_tick_run_from(RaceRegion region, uint32_t entry_override,
    RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume)
{
    static bool first = true;
    if (first) {
        fputs("race_tick_dispatch=entered\n", report);
        fflush(report);
        first = false;
    }
    const bool animation = region == RACE_REGION_MENU_ANIMATION;
    const bool prelude = region == RACE_REGION_MENU_PRELUDE, tree = region == RACE_REGION_MENU_TREE;
    const bool outer_opaque = region == RACE_REGION_OUTER_OPAQUE;
    const bool outer_alpha = region == RACE_REGION_OUTER_ALPHA;
    if (outer_opaque || outer_alpha) region = RACE_REGION_LIST;
    const uint32_t entry = entry_override ? entry_override : outer_opaque ? 0x0048dce0 : outer_alpha ? 0x0048dd80
        : region == RACE_REGION_LIST ? LIST_START : region == RACE_REGION_HUD ? HUD_START
        : region == RACE_REGION_SCENE ? SCENE_START : animation ? MENU_ANIMATION
        : prelude ? MENU_PRELUDE : tree ? MENU_TREE
        : region == RACE_REGION_LOAD ? load_sites[load_site].entry
        : region == RACE_REGION_HUD_OCCLUSION ? HUD_OCCLUSION : TICK_START;
    *resume = region == RACE_REGION_HUD ? HUD_END : region == RACE_REGION_SCENE ? SCENE_END
        : animation ? MENU_ANIMATION_RETURN : prelude ? MENU_PRELUDE_END
        : region == RACE_REGION_HUD_OCCLUSION ? HUD_OCCLUSION_END : TICK_END;
    if (tree || region == RACE_REGION_LOAD) {
        uint32_t stack;
        if (uc_reg_read(guest, UC_X86_REG_ESP, &stack) != UC_ERR_OK
            || uc_mem_read(guest, stack, resume, sizeof(*resume)) != UC_ERR_OK
            || *resume < 0x401000 || *resume >= 0x004b2000) return false;
    }
#if VITA_GOG_RACE_LIST
    if (outer_opaque || outer_alpha) {
#if VITA_GOG_RACE_PLAY
        *resume = outer_opaque ? SCENE_OPAQUE_RETURN : SCENE_ALPHA_RETURN;
#endif
    } else if (region == RACE_REGION_LIST) {
        uint32_t stack;
        if (uc_reg_read(guest, UC_X86_REG_ESP, &stack) != UC_ERR_OK
            || uc_mem_read(guest, stack, resume, sizeof(*resume)) != UC_ERR_OK || !list_return_address(*resume)) {
            fputs("race_list_error=return_address\n", report);
            return false;
        }
    }
#endif
#if VITA_GOG_RACE_PLAY
    // 10.35: a loader function as a whole translation (10.29) loads and frees like the emulated loader (menu_memory_event).
    if (region == RACE_REGION_LOAD && menu_image_entered() && !menu_memory_event(MENU_WAIT_LOAD, entry, *resume)) return false;
#endif
    arm_execution()->running = true;
#if VITA_GOG_RACE_PLAY
    region_now = region;
    if (frame_image_tracking) {
        // Outside this race the image is worthless: never write its pages back then. 10.35: the same for a menu page.
        const bool menu_owner = menu_image.context && menu_race && menu_image.screen == hangar_screen;
        const bool race_owner = !menu_image.context && armed && (race_tick_boonta_frame() || race_drive_prestart_pictures())
            && race_drive_load_count() == scene_dispatch.image_load;
        if (!menu_owner && !race_owner) {
            if (!finish_race_picture()) {
                arm_execution()->running = false;
                return false;
            }
            frame_image_leave();
        }
        else frame_image_serial(region == RACE_REGION_HUD || region == RACE_REGION_LIST || region == RACE_REGION_SCENE);
    }
#endif
#if VITA_GOG_RACE_PLAY
    const bool preceding_flow = race_tick_flow_fast;
    if (region == RACE_REGION_TICK) load_ticks = 0;
    race_tick_flow_fast |= hangar_native
        || (region == RACE_REGION_LOAD && (load_sites[load_site].blocks || load_sites[load_site].tick));
    const bool viewport = region == RACE_REGION_HUD || region == RACE_REGION_SCENE;
    const bool menu_direct = (viewport || animation || prelude || tree || region == RACE_REGION_LIST)
        && !armed && hangar_native && race_drive_menu_renderer();
    const bool preceding_heap = race_tick_heap_inline;
    const bool preceding_dispatch = batch_dispatch;
    const bool menu_mesh = menu_direct && viewport;
    const bool preceding_pipeline = mesh_pipeline_enabled;
    const bool preceding_groups = native_group_records;
    const bool preceding_input = direct_mesh_inputs;
    const bool preceding_map = mapped_mesh_reads;
    const bool preceding_affine = native_mesh_transform;
    const bool preceding_wide = wide_mesh_transform;
    if (menu_mesh) {
        mesh_pipeline_enabled = native_group_records = direct_mesh_inputs = mapped_mesh_reads = true;
        native_mesh_transform = wide_mesh_transform = true;
    }
    if (menu_direct) {
        race_tick_heap_inline = !heap_check_failed && race_tick_heap_memory.size;
        batch_dispatch = true;
    }
    // 09.43: the race prelude (prelude_native) uses direct operands like the tick, so its translations may run.
    load_region = region == RACE_REGION_LOAD;
    race_tick_inline_memory = !race_view_memory_sampling()
        && (load_region || menu_direct || ((region == RACE_REGION_TICK || (prelude && prelude_native)) && direct_operands)
            || ((viewport || region == RACE_REGION_HUD_OCCLUSION) && scene_native && direct_viewport_operands)
            || (region == RACE_REGION_LIST && direct_list_operands));
#endif
#if VITA_GOG_VERIFY_VIEWPORT_MEMORY
    uint32_t before[5], after[5];
    verify_viewport = viewport && scene_native && race_drive_benchmark_viewport_memory()
        && race_drive_read_pod_state(guest, before);
    verified_reads = verified_writes = operand_mismatches = 0;
#endif
#if VITA_GOG_RACE_PLAY
    const RenderProducerSpan span = region == RACE_REGION_HUD ? PRODUCER_VIEWPORT
        : region == RACE_REGION_LIST ? PRODUCER_LIST : PRODUCER_SPANS;
    const unsigned producer_trace = span != PRODUCER_SPANS ? render_thread_producer_sample() : 0;
    const uint64_t span_start = producer_trace ? render_thread_producer_span(producer_trace, span, 0) : 0;
#endif
#if VITA_GOG_RACE_PLAY
    const unsigned preflight_load = initial_tick_preflight ? race_drive_load_count() : 0;
    const uint64_t preflight_start = preflight_load ? sceKernelGetSystemTimeWide() : 0;
    if (preflight_load && prerelease_spline_load != preflight_load) {
        memset(spline_checked, 0, sizeof(spline_checked));
        memset(spline_failed, 0, sizeof(spline_failed));
    }
#endif
#if VITA_GOG_NATIVE
#if VITA_GOG_RACE_PLAY
    // Path A runs race ticks through the hangar path with armed unset; a race
    // tick is one after the race reported its first track sample.
    // Since 09.99 also in the camera flight of the first race, as in those of the later ones.
    const bool native_tick = region == RACE_REGION_TICK && (race_drive_boonta_frame() || race_drive_prestart_pictures()
        || (hangar_tick && !armed) || menu_race);
#else
    const bool native_tick = region == RACE_REGION_TICK && armed;
#endif
    if (native_tick) race_native_tick_begin(native_tick_frames++);
    native_tick_region = region == RACE_REGION_TICK;
#endif
#if VITA_GOG_NATIVE && VITA_GOG_RACE_PLAY
    const bool menu_picture = menu_direct && region == RACE_REGION_HUD && !entry_override;
    const uint64_t menu_picture_start = menu_picture ? sceKernelGetProcessTimeWide() : 0;
    race_game_direct = menu_picture && menu_direct_begin();
#endif
#if VITA_GOG_NATIVE && VITA_GOG_RACE_PLAY
    const LoadCall load_call = load_region ? load_call_begin(entry) : (LoadCall){0};
    bool result = run_region(region, entry, resume, bridge, draw, user);
    if (load_call.known && load_call_end(&load_call, result)) result = run_region(region, entry, resume, bridge, draw, user);
#else
    const bool result = run_region(region, entry, resume, bridge, draw, user);
#endif
#if VITA_GOG_NATIVE && VITA_GOG_RACE_PLAY
    if (menu_picture) {
        menu_direct_sums[race_game_direct].us += sceKernelGetProcessTimeWide() - menu_picture_start;
        menu_direct_sums[race_game_direct].transforms += scene_transforms;
        menu_direct_sums[race_game_direct].meshes += scene_meshes;
        ++menu_direct_sums[race_game_direct].pictures;
        race_game_direct = false;
        if (menu_direct_sums[0].pictures + menu_direct_sums[1].pictures == 256) report_menu_direct();
    }
#endif
#if VITA_GOG_NATIVE
    native_tick_region = false;
    if (native_tick) race_native_tick_end();
    else race_native_shadow_cancel();
#endif
#if VITA_GOG_RACE_PLAY
    if ((scene_arena_timing || race_tick_scene_scratch_live) && !race_tick_scene_tail_running()
        && (!scene_arena_lists_pending || outer_alpha || !result)) {
        scene_arena_faces_consumed = result && outer_alpha
            && rd32(0x006930c8) == 0 && rd32(0x00af30d8) == 0;
        finish_scene_arena(result);
        scene_arena_timing = NULL;
    }
    if (preflight_load) {
        if (result) prerelease_spline_load = preflight_load;
        fprintf(report, "race_early_tick load=%u elapsed_us=%" PRIu64 " complete=%u"
            " spline_path0=%u\n", preflight_load,
            sceKernelGetSystemTimeWide() - preflight_start, result, spline_checked[spline_variant][0]);
        initial_tick_preflight = false;
    }
    if (span_start) render_thread_producer_span(producer_trace, span, span_start);
    if (tick_sampling && !region_sampled) {
        atomic_store_explicit(&sampled_function, 0, memory_order_relaxed);
        sample_tick_us[sample_window] += sceKernelGetSystemTimeWide() - sample_started;
        ++sample_ticks[sample_window];
        tick_sampling = false;
    }
    if (tick_functions) {
        const uint64_t end = sceKernelGetSystemTimeWide();
        ++tick_functions->ticks;
        tick_functions->elapsed += end - tick_function_stack[0].start;
        tick_functions->unfinished += arm_execution()->call_depth;
        for (unsigned level = arm_execution()->call_depth; level; --level) tick_function_finish(level, end);
        tick_function_finish(0, end);
        tick_functions = NULL;
    }
#if VITA_GOG_WORLD_CULL
    // A mesh is converted in the middle of an emulated scene: what the hooks keep for that scene stays.
    if (!load_region && !scene_dispatch.world_ready
        && !(race_tick_scene_tail_running() && (scene_dispatch.world_job || scene_dispatch.image_job))) {
        world_cull_mesh_clip_end(guest);
        world_renderer_end();
        world_cull_view_end();
    }
#endif
#endif
#if VITA_GOG_VERIFY_VIEWPORT_MEMORY
    if (verify_viewport) {
        const bool observed = race_drive_read_pod_state(guest, after);
        const char *pod = !observed ? "unreadable" : memcmp(before, after, sizeof(before)) == 0 ? "same" : "changed";
        fprintf(report, "viewport_verify mode=%s reads=%u writes=%u mismatches=%u pod=%s\n",
            race_tick_inline_memory ? "direct" : "reference", verified_reads, verified_writes, operand_mismatches, pod);
        verify_viewport = false;
    }
#endif
#if VITA_GOG_RACE_PLAY
    race_tick_flow_fast = preceding_flow;
    race_tick_heap_inline = preceding_heap && !heap_check_failed;
    batch_dispatch = preceding_dispatch;
    mesh_pipeline_enabled = preceding_pipeline;
    native_group_records = preceding_groups;
    direct_mesh_inputs = preceding_input;
    mapped_mesh_reads = preceding_map;
    native_mesh_transform = preceding_affine;
    wide_mesh_transform = preceding_wide;
    race_tick_inline_memory = false;
    load_region = false;
    region_now = RACE_REGION_NONE;
#endif
    arm_execution()->running = false;
#if VITA_GOG_RACE_PLAY
    if (result && (*resume == RACE_TEARDOWN || *resume == GOG_RACE_LOAD)) {
        if (!finish_race_picture()) return false;
        frame_image_leave();
        race_tick_present(false, 0);
        race_tick_hangar_suspend();
#if VITA_GOG_NATIVE
        // A translation of the tick that called the transition waits for its return (08.87: await 0045e92d
        // after RACE_TEARDOWN). The guest finishes that caller on x86, and the menu runs inside the call, so
        // the next race tick, which would drop the wait, comes only after the menu. Until then every menu
        // bridge used the stale await as its end and ran the whole menu on x86 (point 9, 08.84–08.87).
        race_native_fibers_reset();
#endif
        // Until 11.42 the code cache of the emulator was emptied here, against the stops that bounded calls leave in the translated
        // code, and every load translated 4000 to 6300 blocks again (1.2 to 2.1 s). Unicorn removes the stop itself after each call
        // (qemu/softmmu/cpus.c, uc_exit_invalidate_iter), but for one at the start of a page (execute_guest_range_inner does that now).
        // Marker jit-flush-race: as until 11.42.
        uint32_t blocks;
        const bool keep = keep_code_cache(&blocks);
        const uc_err flush = keep ? UC_ERR_OK : race_view_guest_flush(guest);
        code_cache.flushes = unicorn_vita_profile.cache_flushes;
        transition_bridges = race_drive_transition_trace() ? 200 : 0;
        fprintf(report, "race_transition mode=guest pc=%08" PRIx32 " cache_flush=%d kept=%u jit_blocks=%" PRIu32 " jit_flushes=%" PRIu32
            " jit_full=%" PRIu32 "\n", *resume, (int)flush, keep, blocks, unicorn_vita_profile.cache_flushes, unicorn_vita_profile.cache_full);
        fflush(report);
        return flush == UC_ERR_OK;
    }
#endif
    return result;
}

bool race_tick_run(RaceRegion region, RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume)
{
    return race_tick_run_from(region, 0, bridge, draw, user, resume);
}

#if VITA_GOG_RACE_PLAY
bool race_tick_scene_resume_view(RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume)
{
    const uint32_t entry = *resume;
    if (entry != HUD_HANDOFF && entry != WORLD_HANDOFF) return true;
    uint32_t stack;
    if (uc_reg_read(guest, UC_X86_REG_ESP, &stack) != UC_ERR_OK) return true;
    if (entry == WORLD_HANDOFF) {
        uint32_t frames[WORLD_HANDOFF_STACK_BYTES / sizeof(uint32_t) + 1];
        if (uc_mem_read(guest, stack, frames, sizeof(frames)) != UC_ERR_OK
            || frames[5] != WORLD_VIEW_RETURN || frames[9] != WORLD_WRAPPER_RETURN
            || frames[WORLD_HANDOFF_STACK_BYTES / sizeof(*frames)] != HUD_END)
            return true;
    } else {
        uint32_t caller;
        if (uc_mem_read(guest, stack + HUD_HANDOFF_STACK_BYTES, &caller, sizeof(caller)) != UC_ERR_OK
            || caller != HUD_END) return true;
    }

    // The partial ARM run transferred the registers. Only Unicorn's next
    // entry would install this PC, which can still name an earlier bridge.
    if (uc_reg_write(guest, UC_X86_REG_EIP, &entry) != UC_ERR_OK) return false;
    if (entry == WORLD_HANDOFF) ++scene_dispatch.world_original_resumes;
    else ++scene_dispatch.hud_original_resumes;
    return race_tick_run_from(RACE_REGION_HUD, entry, bridge, draw, user, resume);
}
#endif

#if VITA_GOG_NATIVE
// Whole-function translations run only where the old path would read and
// write the shared guest memory directly: the game thread, no private scene or
// view memory, no diagnostics that watch memory, no chained calls.
// 09.63: while CPU2 draws the previous frame, its private scene memory and stack belong to CPU2 alone; the game thread keeps
// working on the live memory, so its translations may run. Until 09.62 the overlapping part of the tick took the old path.
static bool private_memory_blocks(void)
{
    if (scene_dispatch.drop_cold && scene_arena_worker_only && race_tick_scene_tail_running()) return false;
    return race_tick_scene_scratch_live || atomic_load_explicit(&race_tick_view_stack_active, memory_order_relaxed);
}

static unsigned native_block_reason(const RaceArmExecution *execution)
{
    // Same conditions and order as native_eligible; 0 = eligible.
    if (execution != &game_execution) return 1;
    if (native_in_vehicle) return 2;
    if (!race_tick_inline_memory) return 3;
    if (race_tick_chain_calls) return 4;
    if (race_tick_scene_scratch_live && private_memory_blocks()) return 5;
    if (race_view_memory_enabled) return 6;
    if (private_memory_blocks()) return 7;
    if (scene_dispatch.world_requested) return 8;
    if (format_guard.active) return 9;
    if (!execution->div_native) return 10;
    if (x87_native_exceptions && (execution->x87_sticky & FP_EXCEPTION_PENDING)) return 11;
    return 0;
}

#if VITA_GOG_RACE_PLAY
// ---- translations on CPU2 (09.65) ---------------------------------------------
//
// CPU2 reads the live game memory directly, writes only its private copies: the face lists and streams (scene arenas), its
// stack window and the captured HUD state. Pages that hold captured ranges or bound material words take the slow path,
// which resolves them like the old path does.
static bool worker_pages_active;
enum { WORKER_SPECIAL_PAGES = 512 };
static struct {
    uint32_t page;
    uintptr_t offset;
} worker_special[WORKER_SPECIAL_PAGES];
static unsigned worker_special_count, worker_special_overflow, worker_page_builds;
static uint32_t worker_page_signature;

static bool worker_eligible(void)
{
    return worker_pages_active && scene_dispatch.tail_job && view_execution.div_native
        && !(x87_native_exceptions && (view_execution.x87_sticky & FP_EXCEPTION_PENDING));
}

static void worker_map(uint32_t start, uint32_t size, const uint8_t *bytes, unsigned flags)
{
    const uint32_t first = (uint32_t)(((uint64_t)start + 4095) >> 12), end = (uint32_t)(((uint64_t)start + size) >> 12);
    const uintptr_t offset = (uintptr_t)bytes - start;
    for (uint32_t page = first; page < end; ++page) race_native_worker_page[page] = offset & 3 ? 1 : offset | flags;
}

static void worker_unmap(uint32_t start, uint32_t size)
{
    if (!size) return;
    for (uint32_t page = start >> 12; page <= (start + size - 1) >> 12; ++page) race_native_worker_page[page] = 1;
}

// The fixed part: live memory read only, the private arrays and the stack window writable.
static void worker_build_pages(void)
{
    uint32_t signature = shared_count * 31u + (uint32_t)(uintptr_t)draw_page;
    for (unsigned i = SCENE_ROOT_ARENAS; i < sizeof(scene_arenas) / sizeof(*scene_arenas); ++i)
        signature = signature * 33u + scene_arenas[i].guest + (uint32_t)(uintptr_t)scene_arenas[i].scratch;
    signature = signature * 33u + view_stack.base;
    if (signature == worker_page_signature) return;
    worker_page_signature = signature;
    ++worker_page_builds;
    for (uint32_t page = 0; page < 1u << 20; ++page) race_native_worker_page[page] = 1;
    for (unsigned i = 0; i < shared_count; ++i)
        if (&shared[i] != draw_page) worker_map(shared[i].start, shared[i].size, shared[i].bytes, 2);
    worker_unmap(race_tick_stack_memory.start, race_tick_stack_memory.size);
    worker_map(view_stack.base, VIEW_STACK_WINDOW, view_stack.bytes, 0);
    for (unsigned i = SCENE_ROOT_ARENAS; i < sizeof(scene_arenas) / sizeof(*scene_arenas); ++i)
        worker_unmap(scene_arenas[i].guest, scene_arenas[i].bytes);
    // A page shared with a neighbour stays slow: worker_map takes whole pages of one array only.
    for (unsigned i = SCENE_ROOT_ARENAS; i < sizeof(scene_arenas) / sizeof(*scene_arenas); ++i)
        worker_map(scene_arenas[i].guest, scene_arenas[i].bytes, scene_arenas[i].scratch, 0);
}

// Until the end of the job: offset 1 sends a page to the slow path, any other value maps a private copy.
static void worker_mark_page(uint32_t page, uintptr_t offset)
{
    if (race_native_worker_page[page] == offset) return;
    if (worker_special_count == WORKER_SPECIAL_PAGES) {
        ++worker_special_overflow;
        worker_pages_active = false;
        return;
    }
    worker_special[worker_special_count].page = page;
    worker_special[worker_special_count++].offset = race_native_worker_page[page];
    race_native_worker_page[page] = offset;
}

// Stage B: the image is writable once a page is noted, fixed live memory is read only until the first write to a page.
static void worker_build_image_pages(void)
{
    const uint32_t signature = (frame_image_generation() * 1000003u + shared_count * 31u + (uint32_t)(uintptr_t)draw_page
        + view_stack.base) | 1u;
    if (signature == worker_page_signature) return;
    worker_page_signature = signature;
    ++worker_page_builds;
    for (uint32_t page = 0; page < 1u << 20; ++page) race_native_worker_page[page] = 1;
    for (unsigned i = 0; i < shared_count; ++i)
        if (&shared[i] != draw_page) worker_map(shared[i].start, shared[i].size, shared[i].bytes, 2);
    for (unsigned i = 0; i < shared_count; ++i) {
        if (&shared[i] == draw_page) continue;
        for (uint32_t address = (shared[i].start + 4095) & ~UINT32_C(4095);
                (uint64_t)address + 4096 <= (uint64_t)shared[i].start + shared[i].size; address += 4096) {
            const int page = frame_image_page(address);
            if (page >= 0) race_native_worker_page[address >> 12] = ((uintptr_t)frame_image_pointer(address, 4096) - address)
                | (frame_image_page_writable(page) ? 0 : 2);
        }
    }
    // The page with the COM tables: read at every draw call.
    if (draw_page && direct_draw_page) worker_map(draw_page->start, draw_page->size, draw_page->bytes, 2);
    worker_unmap(race_tick_stack_memory.start, race_tick_stack_memory.size);
    worker_map(view_stack.base, VIEW_STACK_WINDOW, view_stack.bytes, 0);
}

// CPU2, at the start of a job: every private copy is in place.
static void worker_begin_job(void)
{
    race_native_worker_reset();
    worker_pages_active = false;
    if (scene_dispatch.image_job) {
        worker_build_image_pages();
        WORKER_WHERE(WORKER_AT_BEGIN);
        frame_image_scene_begin();
        mesh_face_batch_scene_begin();
        frame_image_early = !group_matrix_old && !menu_image.job;
        worker_pages_active = worker_native && race_native_mode == RACE_NATIVE_ON;
        race_worker_direct = worker_pages_active && worker_direct_allowed();
        scene_walk_here = race_worker_direct && !scene_walk_old && !menu_image.job;
#if VITA_GOG_WORLD_CULL && VITA_GOG_RACE_HUD && VITA_GOG_RACE_SCENE && VITA_GOG_RACE_PLAY
        // 11.61: the hooks of a mesh group as in a race: with a course and without the frustum test of the menus (run_scene_kernel).
        // native_world_mesh belongs to a marker that only the translation knows.
        race_scene_walk_groups = scene_walk_here && !scene_group_old && scene_world() && !(hangar_native && race_drive_menu_renderer())
            && !scene_dispatch.native_world_mesh && native_group_records;
#endif
        // 11.34: the image pages hold for the whole job (worker_build_image_pages, frame_image.c notes the first writes).
        race_tick_inline_reader = !mapped_read_old && !race_view_memory_enabled && frame_image_tracking
            && arm_execution() == &view_execution && !view_stack.exposed
            && atomic_load_explicit(&race_tick_view_stack_active, memory_order_relaxed) ? race_view_tls_key() : 0;
        scene_dispatch.image_direct += race_worker_direct;
        return;
    }
    if (!worker_native || !scene_dispatch.hud_job || scene_dispatch.world_job || race_native_mode != RACE_NATIVE_ON) return;
    // The fast pages bypass the copy on first use: the occupied parts are copied already, the rest is written before it is read.
    enum { SUBMITTED_VERTICES = 22, SUBMITTED_INDICES = 23, LIST_STATE = 26, VERTEX_BYTES = 32 };
    scene_owned_address(scene_arenas[SUBMITTED_VERTICES].guest, scene_arenas[SUBMITTED_VERTICES].bytes, NULL);
    scene_owned_address(scene_arenas[SUBMITTED_INDICES].guest, scene_arenas[SUBMITTED_INDICES].bytes, NULL);
    scene_owned_address(scene_arenas[LIST_STATE].guest, scene_arenas[LIST_STATE].bytes, NULL);
    const uint32_t vertices = rd32(scene_arenas[SUBMITTED_VERTICES].guest);
    if (vertices && vertices * VERTEX_BYTES <= scene_arenas[24].bytes)
        scene_owned_address(scene_arenas[24].guest, vertices * VERTEX_BYTES, NULL);
    for (unsigned i = SCENE_FIRST_FACE_ARRAY; i < sizeof(scene_arenas) / sizeof(*scene_arenas); ++i)
        memset(scene_arenas[i].used, 1, (scene_arenas[i].bytes + SCENE_SCRATCH_BLOCK - 1) / SCENE_SCRATCH_BLOCK);
    worker_build_pages();
    worker_pages_active = true;
    for (unsigned i = 0; i < scene_dispatch.hud.count; ++i) {
        const RaceSceneHudSpan *span = &scene_dispatch.hud.spans[i];
        for (uint32_t page = span->guest >> 12; page <= (span->guest + span->bytes - 1) >> 12; ++page) {
            const int slot = race_scene_hud_page_slot(page);
            const bool whole = slot >= 0 && scene_dispatch.hud.page_copied[slot];
            worker_mark_page(page, whole
                ? (uintptr_t)(scene_dispatch.hud.bytes + SCENE_HUD_BYTES + (unsigned)slot * 4096) - (page << 12) : 1);
        }
    }
    if (scene_dispatch.first_material_word <= scene_dispatch.last_material_word)
        for (unsigned i = 0; i < SCENE_MATERIAL_WORDS; ++i)
            if (scene_dispatch.material_words[i].guest) worker_mark_page(scene_dispatch.material_words[i].guest >> 12, 1);
}

static void worker_report(void)
{
    report_menu_image();  // 10.35: the last menu page of the session
    fprintf(report, "scene_parallel_worker native=%u page_builds=%u special_overflow=%u host_calls=%" PRIu64 "\n",
        worker_native, worker_page_builds, worker_special_overflow, worker_host_calls);
    vertex_report();
    walk_report();
    if (scene_dispatch.image_requested) {
        fprintf(report, "frame_image_gates");
        for (unsigned i = 0; i <= sizeof(image_gate_names) / sizeof(*image_gate_names); ++i)
            fprintf(report, " %s=%u", i < sizeof(image_gate_names) / sizeof(*image_gate_names) ? image_gate_names[i] : "other",
                image_gate_counts[i]);
        fputc('\n', report);
        fprintf(report, "frame_image_jobs direct=%u completed=%u stopped=%u gate=%u live_writes=%u crossings=%u disabled=%u prestart=%u"
            " prestart_stops=%u late_stops=%u lost_placements=%u\n",
            scene_dispatch.image_direct, scene_dispatch.image_completed, scene_dispatch.image_failures, scene_dispatch.image_gate,
            scene_dispatch.image_live_writes, scene_dispatch.image_crossings, scene_dispatch.image_disabled,
            scene_dispatch.image_prestart, scene_dispatch.image_cold_stops, scene_dispatch.image_late_stops, lost_placements);
        for (unsigned i = 0; i < scene_dispatch.image_failures && i < IMAGE_STOPS; ++i) {
            fputs("frame_image_stopped", report);
            print_image_stop(&image_stops[i]);
        }
        for (unsigned i = 0; i < prestart_stop_count && i < PRESTART_STOPS; ++i) {
            fprintf(report, "frame_image_prestart_stop load=%u picture=%u at_us=%" PRIu64 " since_us=%" PRIu64, prestart_stops[i].load,
                prestart_stops[i].picture, prestart_stops[i].at, prestart_stops[i].since_us);
            print_image_stop(&prestart_stops[i].stop);
        }
        report_image_traces();
        report_image_pace();
        report_handoff();
        core3_helper_report(report);
        report_image_check();
#if RACE_WORKER_SAMPLES
        report_worker_samples();
#endif
        fprintf(report, "frame_image_course_joins=%u\n", course_joins);
        frame_image_report();
    }
    race_drive_report_ground();
    race_native_worker_report(report);
}

#if VITA_GOG_WORLD_CULL && VITA_GOG_RACE_HUD && VITA_GOG_RACE_SCENE
// ---- the scene tree without the dispatcher (09.80) -------------------------------
//
// The translations of CPU2 run through the addresses the dispatcher knows and call the C of the few that do something in a normal
// race (generate_native_functions.py WORKER_SITES, WORKER_ENTRIES). Each case repeats its code in run_region_body_inner without
// the measurements; worker_direct_allowed switches back to the dispatcher while a marker uses one of the others.
// 10.27: the game thread uses the same hooks while it draws a menu, never in a race.
bool race_worker_direct, race_game_direct;
// The points of the last transform, until the face loop of the same mesh.
static struct {
    MeshTransformView view;
    uint32_t frame;
    bool ready;
} worker_mesh;

static bool worker_direct_allowed(void)
{
    // 10.35: a menu picture has no course; the hooks then leave the world renderer out like the dispatcher (scene_world).
    return !worker_direct_off && scene_dispatch.image_job && (world_renderer_requested() || menu_image.job)
        && !world_renderer_scene_records()
        && !world_renderer_track_records_pending() && !world_renderer_preview_partial() && !world_cull_tracing()
        && !race_tick_scene_branch_enabled() && !scene_branch_check.pending && !scene_branch_trace && !mesh_group_race_requested()
        && !mesh_attribution && !mesh_profile && !scene_counters && !group_benchmark && !retained_model_frame
        && !static_track_scene_pending() && !static_track_benchmark && !race_drive_mesh_diagnostics() && race_drive_boonta_world() == BOONTA_WORLD_OFF
        && !scene_cost_probe && !native_hud_text_packet && !audit_hud_output && !audit_hud_geometry && !native_hud_glyphs
        && !native_race_hud && !profile_race_hud && !menu_quad_arm_boundary(MENU_QUAD_ENTRY);
}

// Why the game thread draws this menu picture through the dispatcher, NULL: direct.
static const char *menu_direct_blocked(void)
{
    if (menu_direct_off) return "marker";
    if (armed || !hangar_native) return "no_menu";
    if (race_native_mode != RACE_NATIVE_ON || !race_native_frame_on || !native_eligible(&game_execution)) return "translations";
    if (race_tick_scene_tail_running()) return "cpu2";  // the hooks keep the state of one picture
    // The vehicle selection finds the pod's meshes at addresses the direct way passes (mesh_profile_dispatch).
    if (mesh_attribution || mesh_profile || retained_model_frame || static_track_scene_pending() || static_track_benchmark)
        return "retained_model";
    if (menu_quad_arm_boundary(MENU_QUAD_ENTRY)) return "menu_quad";
    // 10.31: the four conditions apart (10.29 and 10.30 showed only "world_renderer" in every menu).
    // 10.35: world_renderer_requested is no condition in a menu: there is no course, and the hooks leave the world renderer out
    // like the dispatcher (scene_world). 10.31 stopped at it on every page (normal game, screens 1, 3, 12, 13, 18).
    if (world_renderer_scene_records()) return "world_renderer_scene_records";
    if (world_renderer_track_records_pending()) return "world_renderer_track_records";
    if (world_renderer_track_root_packets_enabled()) return "world_renderer_root_packets";
    if (world_cull_tracing() || race_tick_scene_branch_enabled() || scene_branch_check.pending || scene_branch_trace
#if VITA_GOG_MESH_GROUP_WORKER
        || mesh_group_race_requested() || mesh_group_dispatch_enabled()
#endif
        || scene_counters || group_benchmark || race_drive_mesh_diagnostics() || race_drive_boonta_world() != BOONTA_WORLD_OFF
        || scene_cost_probe || native_hud_text_packet || audit_hud_output || audit_hud_geometry || native_hud_glyphs
        || native_race_hud || profile_race_hud) return "diagnosis";
    if (menu_direct_check && (hangar_frames / 4) % 2) return "check";
    return NULL;
}

static bool menu_direct_begin(void)
{
    static const char *shown = "";
    static int32_t shown_screen = -1;
    const char *const blocked = menu_direct_blocked();
    const char *const reason = !blocked || !strcmp(blocked, "check") ? "none" : blocked;
    if (strcmp(reason, shown) || hangar_screen != shown_screen) {
        shown = reason;
        shown_screen = hangar_screen;
        fprintf(report, "menu_direct_state screen=%" PRId32 " direct=%u reason=%s\n", hangar_screen, !strcmp(reason, "none"), reason);
    }
    return !blocked;
}

// CPU2 has no picture to build while the game thread draws a menu directly, so the switch also names the thread.
extern uint16_t race_native_x87_sticky, race_native_x87_control;
static inline RaceArmExecution *hook_execution(void)
{
    return race_game_direct ? &game_execution : &view_execution;
}

static CPU *worker_site_begin(void *state, uint32_t address)
{
    CPU *const c = state;
    RaceArmExecution *const execution = hook_execution();
    if (execution == &view_execution) race_tick_stop_late();
    c->eip = address;
    execution->x87_sticky = race_game_direct ? race_native_x87_sticky : race_native_worker_x87_sticky;
    execution->x87_control = race_game_direct ? race_native_x87_control : race_native_worker_x87_control;
    return c;
}

static void worker_site_end(void)
{
    const RaceArmExecution *const execution = hook_execution();
    if (race_game_direct) {
        race_native_x87_sticky = execution->x87_sticky;
        race_native_x87_control = execution->x87_control;
    } else {
        race_native_worker_x87_sticky = execution->x87_sticky;
        race_native_worker_x87_control = execution->x87_control;
        race_tick_stop_late();
    }
}

// The frustum test of a menu scene against the translation, as run_scene_kernel does it against the lifted blocks.
static struct {
    WorldCullPreview trial;
    uint32_t stack;
} menu_cull;

static unsigned menu_cull_enter(CPU *c)
{
    uint32_t args[3];
    if (c->fpu_valid || (hook_execution()->x87_control & 0x0f00) != 0x0200) return 0;
    race_tick_read(c->esp, args, sizeof(args));
    const WorldCullPreviewMode mode = world_cull_preview(guest, args, c->eax, race_tick_status(c), &menu_cull.trial);
    menu_cull.stack = c->esp;
    if (mode != CULL_PREVIEW_NATIVE) return mode == CULL_PREVIEW_VERIFY ? 2 : 0;
    c->eax = menu_cull.trial.eax;
    race_tick_ret(c, 0);
    c->fpu_sw = menu_cull.trial.status & FP_COMPARE;
    return 1;
}

uint32_t race_worker_site(void *state, uint32_t address)
{
    WORKER_SCOPE(WORKER_AT_HOOK | address);
    CPU *const c = worker_site_begin(state, address);
    switch (address) {
        case TRACK_BRANCH_CHILDREN:
        case TRACK_BRANCH_CHILD_RETURN: {
            if (c->fpu_valid || c->fpu_top) break;
            const bool after_child = address == TRACK_BRANCH_CHILD_RETURN;
            const unsigned first = after_child ? c->ebp + 1 : 0;
            const unsigned children = after_child ? rd32(c->esp + 0x4c) : c->eax;
            const unsigned next = world_renderer_stage_subtrees(c->edi, children, first);
            if (next <= first) break;
            c->esp += 4;
            if (!after_child) wr32(c->esp + 0x48, children);
            c->eax = children;
            c->ebp = next;
            flags_sub(c, next, children, 4);
            c->eip = next < children ? TRACK_BRANCH_NEXT : TRACK_BRANCH_FINISH;
            break;
        }
        case BOUNDED_GROUP:
            if (scene_world()
                && world_renderer_replaces(rd32(c->esp + 0x30), rd32(c->esp + 0x14) & 0xffffu, rd32(SCENE_BOUNDS_ENABLED) != 0))
                c->eip = BOUNDED_GROUP_DONE;
            break;
        case GROUP_RECORDS: {
            bool error = false;
            if (run_group_records(c, &error) && error) race_native_fail(address, 23);
            break;
        }
        case BOUNDED_MESH: {
            menu_image_conversion(c->edi);
            const uint32_t converted = rd32(c->edi + 0x30);
            if ((rd32(SCENE_BOUNDS_ENABLED) && world_cull_mesh_reject(guest, c->edi, converted))
                || (scene_world() && world_renderer_replaces_mesh(rd32(c->esp + 0x30), c->edi, rd32(c->esp + 0x28),
                    world_cull_mesh_crossing(converted))))
                c->eip = BOUNDED_MESH_NEXT;
            break;
        }
        case TRANSFORM_PRIMARY:
            // As run_mesh_pipeline, but the translation does the setup between the transform and the faces (lighting, streams,
            // model origin) instead of the lifted blocks with checked operands.
            worker_mesh.ready = false;
            if (c->fpu_valid || (hook_execution()->x87_control & 0x0f00) != 0x0200) break;
            if (mesh_pipeline_enabled && (int32_t)rd32(c->ebp + 0x14) <= 0) {
                worker_mesh.frame = c->ebp;
                worker_mesh.ready = run_mesh_transform(c, race_tick_status(c), &worker_mesh.view);
                mesh_pipeline_attempts += worker_mesh.ready;
            } else run_mesh_transform(c, race_tick_status(c), NULL);
            break;
        case TRANSFORM_SECONDARY:
            worker_mesh.ready = false;
            run_scene_kernel(c, true);
            break;
        case MESH_FACE_LOOP:
            if (c->fpu_valid || (hook_execution()->x87_control & 0x0f00) != 0x0200) break;
            if (run_world_lit_mesh(c)
                || run_mesh_faces(c, race_tick_status(c), worker_mesh.ready && worker_mesh.frame == c->ebp ? &worker_mesh.view : NULL))
                mesh_pipeline_completed += worker_mesh.ready;
            worker_mesh.ready = false;
            break;
        case HUD_SPRITE_DRAW_RETURN:
            select_race_hud_sprites(c);
            break;
#if VITA_GOG_RACE_LIST
        case LIST_PACK:
            // 10.70: rdCache_SendFaceListToHardware runs translated (generate_native_functions.py WORKER_STOPS). The dispatcher has
            // handled LIST_START (list_return) and entered the translation after it; the packer runs as the dispatcher runs it at
            // LIST_PACK: run_list_kernel, on CPU2 otherwise the original packer in lifted blocks against owned arrays. Without both
            // the old path runs the rest of the function from here (NX_LEAVE).
            if (run_list_kernel(c)) break;
#if VITA_GOG_RACE_PLAY
            if (hook_execution() == &view_execution && scene_dispatch.tail_job) {
                // The dispatcher stops the picture as well when this fails (stop reason 4, here 2 via native_fail).
                unsigned blocks = 0;
                if (!run_lifted_list_pack(c, &blocks)) race_native_fail(address, 23);
            }
#endif
            break;
#endif
        default:
            race_native_fail(address, 23);
    }
    worker_site_end();
    return c->eip;
}

#if VITA_GOG_RACE_PLAY
// ---- vertex colours and vertex light in C (11.46, vertex_light.c) ------------------
//
// rdModel3Mesh_ApplySwrModelColors writes the colours of every mesh of a picture to two arrays, rdLight_CalcVertexIntensities then
// lights the second one. Both only leave these arrays; their one caller overwrites eax, ecx and edx. Every 61st call runs in the
// translation as well and is compared word for word (race_worker_leave). A difference is counted, and the C stays off from then on.
enum { VERTEX_COLORS, VERTEX_LIGHTING, VERTEX_KINDS, VERTEX_CHECK_EVERY = 61, LIGHT_VERTICES = 0x490550 };
static struct {
    uint32_t calls, vertices, declined, checked, wrong;
    bool off;
} vertex_counts[VERTEX_KINDS];
static struct {
    uint32_t count, out[2];  // guest addresses of the arrays, the second may be 0
    float values[VERTEX_LIGHT_MOST][4];
} vertex_check;

static bool vertex_state(const CPU *c)
{
    return !c->fpu_valid && !c->fpu_top && (hook_execution()->x87_control & 0x0f00) == 0x0200;
}

// The kind's result: into the game's arrays, or every 61st time into vertex_check. As race_worker_enter: 1 done, 2 compare.
static unsigned vertex_done(CPU *c, unsigned kind, uint32_t count, bool check)
{
    ++vertex_counts[kind].calls;
    vertex_counts[kind].vertices += count;
    if (check) return 2;
    race_tick_ret(c, 0);
    return 1;
}

static unsigned worker_vertex_colors(CPU *c)
{
    enum { COLORS = 0x54, LIGHT = 0x58, COUNT = 0x74, MODE = 0x88, HEADER = 0x8c, TINT_RGB = 1, TINT_ALPHA = 2, VERTEX_ALPHA = 4,
        RAW_VERTICES = 0x34, FLAT = 0x11, MATERIAL_TINT = 0xc, TINT_BYTES = 0x22 };
    if (worker_colors_off || vertex_counts[VERTEX_COLORS].off || !vertex_state(c)) return 0;
    const uint32_t raw = rd32(c->esp + 8), material = rd32(raw);
    const uint32_t *const mesh = look(rd32(c->esp + 4), HEADER);
    if (!mesh) return 0;
    const uint32_t count = mesh[COUNT / 4], mode = mesh[MODE / 4], colors = mesh[COLORS / 4], light = mesh[LIGHT / 4];
    if (!material || !count) return vertex_done(c, VERTEX_COLORS, 0, false);
    const uint32_t tint_address = rd32(material + MATERIAL_TINT);
    const bool alpha = (mode & VERTEX_ALPHA) != 0, flat = alpha || (rd32(material) & FLAT);
    const size_t bytes = count * sizeof(float[4]);
    const uint8_t *const vertices = flat && !alpha ? NULL : look(rd32(raw + RAW_VERTICES), count * SWR_VERTEX_BYTES);
    const uint8_t *const rgba = tint_address && (mode & (TINT_RGB | TINT_ALPHA)) ? look(tint_address + TINT_BYTES, 4) : NULL;
    if (count > VERTEX_LIGHT_MOST || (!vertices && !(flat && !alpha)) || (!rgba && tint_address && (mode & (TINT_RGB | TINT_ALPHA)))
        || ((colors | light) & 3)) {
        ++vertex_counts[VERTEX_COLORS].declined;
        return 0;
    }
    float tint[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    for (unsigned i = 0; rgba && i < 4; ++i)
        if (mode & (i == 3 ? TINT_ALPHA : TINT_RGB)) tint[i] = vertex_tint(rgba[i]);
    const bool check = vertex_counts[VERTEX_COLORS].calls % VERTEX_CHECK_EVERY == 0;
    float (*const out)[4] = check ? vertex_check.values : at(colors, bytes);
    float (*const second)[4] = check || light == colors ? out : at(light, bytes);
    if (!out || !second) {
        ++vertex_counts[VERTEX_COLORS].declined;
        return 0;
    }
    vertex_colors(vertices, count, tint, flat, alpha, out, second);
    if (check) vertex_check.count = count, vertex_check.out[0] = colors, vertex_check.out[1] = light;
    return vertex_done(c, VERTEX_COLORS, count, check);
}

static unsigned worker_vertex_light(CPU *c)
{
    enum { CAMERA = 0xdf7f2c, AMBIENT = 0x5c, LIGHT_BYTES = 0x2c };
    if (worker_light_off || vertex_counts[VERTEX_LIGHTING].off || !vertex_state(c)) return 0;
    // Lights, vectors, their count, normals, points, colours, out, count, falloff.
    const uint32_t *const a = look(c->esp + 4, 9 * sizeof(uint32_t));
    if (!a) return 0;
    const uint32_t light_count = a[2], count = a[7], colors = a[5], light = a[6];
    if ((int32_t)count <= 0) return vertex_done(c, VERTEX_LIGHTING, 0, false);
    VertexLight in = {.count = count, .light_count = light_count};
    bool ready = count <= VERTEX_LIGHT_MOST && light_count <= VERTEX_LIGHTS_MOST && colors != light
        && !((a[1] | a[3] | a[4] | colors | light) & 3);
    if (ready) {
        const float *const ambient = look(rd32(CAMERA) + AMBIENT, sizeof(in.ambient));
        in.normals = look(a[3], count * sizeof(*in.normals));
        in.points = look(a[4], count * sizeof(*in.points));
        in.colors = look(colors, count * sizeof(*in.colors));
        in.vectors = light_count ? look(a[1], light_count * sizeof(*in.vectors)) : NULL;
        ready = ambient && in.normals && in.points && in.colors && (in.vectors || !light_count);
        if (ready) memcpy(in.ambient, ambient, sizeof(in.ambient));
        memcpy(&in.falloff, &a[8], sizeof(in.falloff));
        for (uint32_t i = 0; ready && i < light_count; ++i) ready = (in.lights[i] = look(rd32(a[0] + 4 * i), LIGHT_BYTES)) != NULL;
    }
    const bool check = vertex_counts[VERTEX_LIGHTING].calls % VERTEX_CHECK_EVERY == 0;
    float (*const out)[4] = !ready ? NULL : check ? vertex_check.values : at(light, count * sizeof(*out));
    if (!out) {
        ++vertex_counts[VERTEX_LIGHTING].declined;
        return 0;
    }
    vertex_light(&in, out);
    if (check) vertex_check.count = count, vertex_check.out[0] = light, vertex_check.out[1] = 0;
    return vertex_done(c, VERTEX_LIGHTING, count, check);
}

// The translation has run: its arrays against the C.
static void vertex_compare(unsigned kind)
{
    const size_t bytes = vertex_check.count * sizeof(*vertex_check.values);
    ++vertex_counts[kind].checked;
    for (unsigned i = 0; i < 2; ++i) {
        const void *const theirs = vertex_check.out[i] ? look(vertex_check.out[i], bytes) : NULL;
        if (!theirs || !memcmp(theirs, vertex_check.values, bytes)) continue;
        ++vertex_counts[kind].wrong;
        vertex_counts[kind].off = true;
    }
}

static void vertex_report(void)
{
    static const char *const names[VERTEX_KINDS] = {"colors", "light"};
    const bool marker[VERTEX_KINDS] = {worker_colors_off, worker_light_off};
    for (unsigned i = 0; i < VERTEX_KINDS; ++i)
        fprintf(report, "worker_vertex_%s path=%s calls=%" PRIu32 " vertices=%" PRIu32 " declined=%" PRIu32 " checked=%" PRIu32
            " wrong=%" PRIu32 "\n", names[i], marker[i] ? "old" : vertex_counts[i].off ? "stopped" : "c", vertex_counts[i].calls,
            vertex_counts[i].vertices, vertex_counts[i].declined, vertex_counts[i].checked, vertex_counts[i].wrong);
}
#else
static void vertex_report(void) {}
#endif

#if VITA_GOG_RACE_PLAY
// 11.61: what the mesh groups in C did (scene_walk.c walk_group), since the start of the program or since an earlier state.
static void report_walk_groups(const char *line, const SceneWalkCounts *before)
{
    const SceneWalkCounts *const now = &race_scene_walk_counts;
    fprintf(report, "%s groups=%u visible=%u taken=%u matrices=%u entries=%u meshes=%u converted=%u declined=%u\n", line,
        now->groups - before->groups, now->visible - before->visible, now->taken - before->taken, now->matrices - before->matrices,
        now->entries - before->entries, now->meshes - before->meshes, now->converted - before->converted, now->declined - before->declined);
}

static void walk_report(void)
{
    report_walk_groups("scene_walk_groups", &(const SceneWalkCounts){0});
#if VITA_GOG_WORLD_CULL
    world_cull_report();
#endif
    minimap_report();
    model_animation_report();
    spline_bridge_report();
#if VITA_GOG_NATIVE
    tree_walk_report(report);
#endif
#if VITA_GOG_FACE_PACK
    face_pack_vertices_report(report);
#endif
}
#else
static void walk_report(void) {}
#endif

// 11.50, marker scene-node-counters: the nodes CPU2 visits in the scene tree (rdModel_AddNodeToScene), by type, for the plan of a tree
// walk in C. One line for every 64 pictures with the sums of these pictures.
enum { NODE_KINDS = 8, NODE_PICTURES = 64 };
static const struct {
    uint32_t type;
    const char *name;
} node_kinds[NODE_KINDS] = {{0x3064, "mesh_groups"}, {0x5064, "groups"}, {0x5065, "selectors"}, {0x5066, "lods"},
    {0xd064, "transforms"}, {0xd065, "pivots"}, {0xd066, "computed"}, {0, "others"}};
static struct {
    unsigned pictures, visits, adopted, hidden, meshes, children, empty_children, hidden_children, most, picture, kinds[NODE_KINDS];
} node_sums;

static bool node_shown(uint32_t node, uint32_t exact, uint32_t any)
{
    const uint32_t flags = rd32(node + 4);
    return (flags & exact) == exact && (flags & any);
}

static void count_scene_node(uint32_t node, bool adopted)
{
    enum { VIEWPORT = 0xe67c04 };
    ++node_sums.visits;
    ++node_sums.picture;
    if (adopted) {
        ++node_sums.adopted;
        return;
    }
    const uint32_t viewport = rd32(VIEWPORT);
    if (!node || !viewport) return;
    const uint32_t exact = rd32(viewport + 0x158), any = rd32(viewport + 0x15c), type = rd32(node);
    if (!node_shown(node, exact, any)) {
        ++node_sums.hidden;
        return;
    }
    unsigned kind = 0;
    while (kind < NODE_KINDS - 1 && node_kinds[kind].type != type) ++kind;
    ++node_sums.kinds[kind];
    if (type == 0x3064) node_sums.meshes += rd32(node + 0x14);
    if (type != 0x5064) return;
    const uint32_t count = rd32(node + 0x14), list = rd32(node + 0x18);
    node_sums.children += count;
    for (uint32_t i = 0; i < count && i < 4096; ++i) {
        const uint32_t child = rd32(list + 4 * i);
        if (!child) ++node_sums.empty_children;
        else node_sums.hidden_children += !node_shown(child, exact, any);
    }
}

static void count_scene_picture(void)
{
    mesh_watch_picture();
    if (!node_counters || !node_sums.picture) return;
    if (node_sums.picture > node_sums.most) node_sums.most = node_sums.picture;
    node_sums.picture = 0;
    if (++node_sums.pictures < NODE_PICTURES) return;
    fprintf(report, "scene_nodes frame=%u pictures=%u visits=%u most=%u adopted=%u hidden=%u", race_tick_boonta_frame(), node_sums.pictures,
        node_sums.visits, node_sums.most, node_sums.adopted, node_sums.hidden);
    for (unsigned i = 0; i < NODE_KINDS; ++i) fprintf(report, " %s=%u", node_kinds[i].name, node_sums.kinds[i]);
    fprintf(report, " meshes=%u children=%u empty_children=%u hidden_children=%u\n", node_sums.meshes, node_sums.children,
        node_sums.empty_children, node_sums.hidden_children);
#if VITA_GOG_RACE_PLAY
    static SceneWalkCounts before;
    char line[64];
    snprintf(line, sizeof(line), "scene_node_groups frame=%u pictures=%u", race_tick_boonta_frame(), node_sums.pictures);
    report_walk_groups(line, &before);
    before = race_scene_walk_counts;
#endif
    memset(&node_sums, 0, sizeof(node_sums));
}

// rdModel_AddNodeToScene before its first instruction. True: the port has drawn the node.
static bool draw_node_hook(const CPU *c, uint32_t node)
{
    bool adopted = false;
    if (c->fpu_valid || c->fpu_top) world_renderer_pod_node_skipped(node, c->esp);
    else adopted = world_renderer_coarse_root(node) || world_renderer_coarse_pod_root(node, c->esp);
    if (__builtin_expect(node_counters, false) && hook_execution() == &view_execution) count_scene_node(node, adopted);
    return adopted;
}

bool race_scene_walk_hook(void *state, uint32_t node)
{
    if (__builtin_expect(scene_dispatch.lose_nodes, 0) && !--scene_dispatch.lose_nodes) scene_dispatch.late_read = true;
    WORKER_SCOPE(WORKER_AT_HOOK | DRAW_NODE);
    const bool adopted = draw_node_hook(worker_site_begin(state, DRAW_NODE), node);
    worker_site_end();
    return adopted;
}

unsigned race_scene_walk_subtrees(void *state, uint32_t branch, unsigned children, unsigned first)
{
    const uint32_t address = first ? TRACK_BRANCH_CHILD_RETURN : TRACK_BRANCH_CHILDREN;
    WORKER_SCOPE(WORKER_AT_HOOK | address);
    const CPU *const c = worker_site_begin(state, address);
    const unsigned next = c->fpu_valid || c->fpu_top ? first : world_renderer_stage_subtrees(branch, children, first);
    worker_site_end();
    return next;
}

#if VITA_GOG_RACE_PLAY
// 11.61: the hooks of a mesh group (44ca00) for scene_walk.c, in the order and with the effect of SCENE_CULL, BOUNDED_GROUP and
// BOUNDED_MESH in this file. Only with a course (scene_world, race_scene_walk_groups).
void race_scene_walk_clip_ready(void *state, uint32_t group)
{
    WORKER_SCOPE(WORKER_AT_HOOK | SCENE_CULL);
    worker_site_begin(state, SCENE_CULL);
    world_renderer_track_clip_ready(group);
    worker_site_end();
}

int race_scene_walk_cull(void *state, uint32_t address, const float box[2][3], SceneWalkClip *clip, bool whole)
{
    _Static_assert(sizeof(clip->values) == sizeof(WorldCullFrustum), "clip matrix");
    WORKER_SCOPE(WORKER_AT_HOOK | SCENE_CULL);
    const CPU *const c = state;
    if (c->fpu_valid || (race_native_worker_x87_control & 0x0f00) != 0x0200) return -1;
    const WorldCullFrustum *const frustum = (const WorldCullFrustum *)clip->values;
    if (clip->state == SCENE_CLIP_NEW) clip->state = world_cull_frustum_valid(frustum) ? SCENE_CLIP_VALID : SCENE_CLIP_INVALID;
    unsigned visibility;
    return clip->state == SCENE_CLIP_VALID && world_cull_walk(address, box, frustum, whole, &visibility) ? (int)visibility : -1;
}

bool race_scene_walk_replaces(void *state, uint32_t group, unsigned visibility, bool bounds)
{
    WORKER_SCOPE(WORKER_AT_HOOK | BOUNDED_GROUP);
    worker_site_begin(state, BOUNDED_GROUP);
    const bool taken = world_renderer_replaces(group, visibility, bounds);
    worker_site_end();
    return taken;
}

// 12.02 (Punkt 88): the rope railing of the suspension bridge on Beedo's Wild Ride was missing in one race of the player and there in the
// next. A passage over the bridge leaves one line: in how many pictures the mesh was in view, taken out or drawn, and how its faces went
// into the list. Offsets in the model of the course, from its root node.
static struct {
    uint32_t converted, before, flags, material;
    bool open;
    unsigned seen, gone, drawn, empty, faces, idle, lines;
    float alpha;
} mesh_watch;

static void mesh_watch_close(void)
{
    enum { FACES = 0x006930c8, FLUSHED = 0x00deb0e8, LIST = 0x005330c0, FACE = 64, FACE_COLORS = 0x18, FACE_MATERIAL_AT = 0x1c };
    if (!mesh_watch.open) return;
    mesh_watch.open = false;
    const uint32_t flushed = rd32(FLUSHED), added = rd32(FACES) + flushed - mesh_watch.before;
    ++mesh_watch.drawn;
    mesh_watch.empty += !added;
    mesh_watch.faces += added;
    if (!added || mesh_watch.before < flushed) return;
    const uint32_t face = LIST + FACE * (mesh_watch.before - flushed);
    mesh_watch.flags = rd32(face);
    mesh_watch.material = rd32(face + FACE_MATERIAL_AT);
    mesh_watch.alpha = rdf32(rd32(face + FACE_COLORS) + 12);
}

// 12.05 (Punkt 93), marker mesh-watch, content: up to 32 meshes of the course as offsets from its root node (hexadecimal). A line for every
// picture in which one of them changes between not in the scene, taken out (box, catalog), drawn without a face and drawn. For the small
// icicles on Beedo's Wild Ride, which the player saw go and come back; the game breaks eight of them when a pod passes (trigger 100).
enum { WATCHED = 32 };
static struct {
    unsigned count, lines, before, pending;
    uint32_t offset[WATCHED], converted[WATCHED];
    uint32_t seen, gone, drawn, empty, last[4];
} mesh_list;

static void mesh_list_open(void)
{
    FILE *file = fopen("ux0:/data/SW_RACER/mesh-watch.txt", "r");
    if (!file) return;
    while (mesh_list.count < WATCHED && fscanf(file, "%" SCNx32, &mesh_list.offset[mesh_list.count]) == 1) ++mesh_list.count;
    fclose(file);
    sceIoRemove("ux0:/data/SW_RACER/mesh-watch.txt");
    mesh_list.pending = WATCHED;
    fprintf(report, "mesh_list=%u\n", mesh_list.count);
}

static void mesh_list_close_draw(void)
{
    enum { FACES = 0x006930c8, FLUSHED = 0x00deb0e8 };
    if (mesh_list.pending == WATCHED) return;
    const uint32_t bit = UINT32_C(1) << mesh_list.pending;
    if (rd32(FACES) + rd32(FLUSHED) == mesh_list.before) mesh_list.empty |= bit;
    mesh_list.drawn |= bit;
    mesh_list.pending = WATCHED;
}

static void mesh_list_draw(uint32_t mesh)
{
    enum { FACES = 0x006930c8, FLUSHED = 0x00deb0e8, CONVERTED = 0x94 };
    mesh_list_close_draw();
    for (unsigned i = 0; i < mesh_list.count; ++i) {
        if (!mesh_list.converted[i] || mesh - mesh_list.converted[i] >= CONVERTED) continue;
        mesh_list.before = rd32(FACES) + rd32(FLUSHED);
        mesh_list.pending = i;
        return;
    }
}

static void mesh_list_seen(uint32_t offset, uint32_t converted, bool gone)
{
    for (unsigned i = 0; i < mesh_list.count; ++i) {
        if (mesh_list.offset[i] != offset) continue;
        mesh_list.converted[i] = converted;
        mesh_list.seen |= UINT32_C(1) << i;
        if (gone) mesh_list.gone |= UINT32_C(1) << i;
        return;
    }
}

static void mesh_list_picture(void)
{
    enum { LINES = 6000 };
    mesh_list_close_draw();
    const uint32_t now[4] = {mesh_list.seen, mesh_list.gone, mesh_list.drawn, mesh_list.empty};
    if (memcmp(now, mesh_list.last, sizeof(now)) && mesh_list.lines++ < LINES)
        fprintf(report, "mesh_list_state frame=%u seen=%08" PRIx32 " gone=%08" PRIx32 " drawn=%08" PRIx32 " empty=%08" PRIx32 "\n",
            scene_dispatch.tail_frame, now[0], now[1], now[2], now[3]);
    memcpy(mesh_list.last, now, sizeof(now));
    mesh_list.seen = mesh_list.gone = mesh_list.drawn = mesh_list.empty = 0;
}

static void mesh_watch_draw(uint32_t mesh)
{
    enum { FACES = 0x006930c8, FLUSHED = 0x00deb0e8, CONVERTED = 0x94 };
    if (__builtin_expect(mesh_list.count, 0)) mesh_list_draw(mesh);
    if (__builtin_expect(mesh_watch.open, false)) mesh_watch_close();
    if (__builtin_expect(!mesh_watch.converted, true) || mesh - mesh_watch.converted >= CONVERTED) return;
    mesh_watch.before = rd32(FACES) + rd32(FLUSHED);
    mesh_watch.open = true;
}

static void mesh_watch_seen(uint32_t converted, bool gone)
{
    mesh_watch.converted = converted;
    mesh_watch.idle = 0;
    ++mesh_watch.seen;
    mesh_watch.gone += gone;
}

static void mesh_watch_picture(void)
{
    enum { PASSED = 120, LINES = 64 };
    if (__builtin_expect(mesh_list.count, 0)) mesh_list_picture();
    mesh_watch_close();
    if (__builtin_expect(!mesh_watch.seen, true) || ++mesh_watch.idle < PASSED) return;
    if (mesh_watch.lines++ < LINES)
        fprintf(report, "bridge_railing seen=%u gone=%u drawn=%u empty=%u faces=%u flags=%08" PRIx32 " material=%08" PRIx32
            " alpha=%.2f converted=%08" PRIx32 " frame=%u\n", mesh_watch.seen, mesh_watch.gone, mesh_watch.drawn, mesh_watch.empty,
            mesh_watch.faces, mesh_watch.flags, mesh_watch.material, (double)mesh_watch.alpha, mesh_watch.converted,
            scene_dispatch.tail_frame);
    const unsigned lines = mesh_watch.lines;
    memset(&mesh_watch, 0, sizeof(mesh_watch));
    mesh_watch.lines = lines;
}

bool race_scene_walk_mesh(void *state, uint32_t group, uint32_t mesh, unsigned index, uint32_t converted, bool bounds)
{
    enum { RAILING_GROUP = 0x58ca8 - 0x70, RAILING = 0x58ce8 - 0x70 };
    WORKER_SCOPE(WORKER_AT_HOOK | BOUNDED_MESH);
    worker_site_begin(state, BOUNDED_MESH);
    const bool gone = (bounds && world_cull_mesh_reject(guest, mesh, converted))
        || world_renderer_replaces_mesh(group, mesh, index, world_cull_mesh_crossing(converted));
    const uint32_t root = rd32(TRACK_ROOT_REF);
    if (__builtin_expect(mesh - root == RAILING, false) && group - root == RAILING_GROUP) mesh_watch_seen(converted, gone);
    if (__builtin_expect(mesh_list.count, 0)) mesh_list_seen(mesh - root, converted, gone);
    worker_site_end();
    return gone;
}
#endif

unsigned race_worker_enter(void *state, uint32_t address)
{
    WORKER_SCOPE(WORKER_AT_HOOK | address);
    CPU *const c = worker_site_begin(state, address);
    unsigned how = 0;
    switch (address) {
        case DRAW_NODE: {
            const uint32_t root = rd32(c->esp + 4);
            how = draw_node_hook(c, root);
            if (how) race_tick_ret(c, 0);
#if VITA_GOG_RACE_PLAY
            else if (scene_walk_here && !race_game_direct) {
                // 11.55: the node and everything below it as C (scene_walk.c), or the translation if it is not one of its kinds.
                worker_site_end();
                return scene_walk_node(c, root);
            }
#endif
            break;
        }
        case SCENE_CULL:
            if (rd32(c->esp) == SCENE_GROUP_CULL_RETURN) {
                const uint32_t bounds = rd32(c->esp + 4);
                const unsigned group_bounds_offset = 0x1c;
                if (bounds > group_bounds_offset) world_renderer_track_clip_ready(bounds - group_bounds_offset);
            }
            how = race_game_direct ? menu_cull_enter(c) : run_scene_kernel(c, true);
            break;
        case DRAW_MESH: {
            const uint32_t mesh = rd32(c->esp + 4), node = rd32(c->esp + 0x24), placement = rd32(c->esp + 8);
            mesh_watch_draw(mesh);
            const bool clipped = world_cull_mesh_clip_begin(guest, mesh);
            world_renderer_scene_mesh(node, mesh);
            // As the dispatcher: the parts of a preview pod always, the world renderer only in a scene with a course (scene_world).
            const bool world = scene_world();
            if (!c->fpu_valid && !c->fpu_top
                && (((world || world_renderer_preview_partial()) && world_renderer_partial_mesh(mesh))
                    || (world && world_renderer_place(WORLD_EFFECT, mesh, placement)))) {
                finish_skipped_mesh(mesh);
                race_tick_ret(c, 0);
                if (clipped) world_cull_mesh_clip_end(guest);
                how = 1;
                break;
            }
            if (world) {
                world_renderer_legacy_mesh(node, placement, mesh);
                world_renderer_old_mesh(WORLD_EFFECT);
            }
            how = clipped ? 2 : 0;
            break;
        }
#if VITA_GOG_RACE_PLAY
        case RACE_SCENE_MESH_MATERIAL:
        case RACE_SCENE_MESH_COLORS:
            // 10.66: as the dispatcher before these two calls of rdModel_AddMeshGroupToScene. Its native helpers run only with the
            // marker race-scene-native-world-mesh; otherwise the translation runs and the caller stays translated instead of
            // finishing on the old path (Scrapper's Run 10.65: 44 of 49 meshes per picture, ≈ 1 ms in lifted blocks).
            if (hook_execution() == &view_execution && scene_dispatch.hud_job && scene_dispatch.world_job
                && scene_dispatch.native_world_mesh && native_world_mesh_step(c, hook_execution())) how = 1;
            else if (address == RACE_SCENE_MESH_COLORS) how = worker_vertex_colors(c);
            break;
        case LIGHT_VERTICES:
            how = worker_vertex_light(c);
            break;
        case 0x0042e150:
            // 10.67: swrText_DrawString, as the dispatcher (native_hud_text_step); otherwise the translation runs.
            if (hook_execution() == &view_execution && scene_dispatch.hud_job && native_hud_text_step(c, hook_execution())) how = 1;
            break;
        case SCENE_CACHE_TOUCH:
            // 10.70: std3D_UpdateFrameCount from rdCache_AddToTextureCache, as the dispatcher: CPU2 queues the texture touch for the
            // game thread (queue_scene_texture_touch); otherwise the translation runs.
            if (hook_execution() == &view_execution && queue_scene_texture_touch(c)) how = 1;
            break;
#endif
        default:
            race_native_fail(address, 23);
    }
    worker_site_end();
    return how;
}

// 11.46: a Direct3D call of a translation on CPU2, as the dispatcher runs it for a picture (scene_block): SetTexture, SetRenderState,
// DrawIndexedPrimitive … about 150 per picture. The C below it runs on the stack of the fiber: at most ≈ 25 KB (static_track.c).
bool race_worker_host_call(void *state, uint32_t target)
{
    enum { STACK_NEEDED = 40 * 1024 };
    if (worker_draw_off || !race_worker_direct || !scene_dispatch.tail_job || !scene_dispatch.draw
        || race_native_worker_stack_left() < STACK_NEEDED) return false;
    WORKER_SCOPE(WORKER_AT_HOOK | target);
#if RACE_WORKER_SAMPLES
    count_visit(worker_visits, target);
#endif
    CPU *const c = state;
    uint32_t result;
    unsigned argument_bytes;
    if (!scene_dispatch.draw(guest, scene_dispatch.user, target, c->esp, &result, &argument_bytes)) return false;
    c->eax = result;
    race_tick_ret(c, argument_bytes);
    ++list_host_calls;
    ++worker_host_calls;
    race_tick_stop_late();
    return true;
}

void race_worker_leave(void *state, uint32_t address)
{
    if (address == DRAW_MESH) world_cull_mesh_clip_end(guest);
    else if (address == SCENE_CULL) {
        const CPU *const c = worker_site_begin(state, address);
        world_cull_preview_verify(&menu_cull.trial, c->eax, race_tick_status(c), c->esp == menu_cull.stack + 4 && !c->fpu_valid);
    }
#if VITA_GOG_RACE_PLAY
    else if (address == RACE_SCENE_MESH_COLORS) vertex_compare(VERTEX_COLORS);
    else if (address == LIGHT_VERTICES) vertex_compare(VERTEX_LIGHTING);
#endif
}
#else
bool race_worker_direct, race_game_direct;
static bool menu_direct_begin(void) { return false; }
static bool worker_direct_allowed(void) { return false; }
static void vertex_report(void) {}
static void walk_report(void) {}
static void count_scene_picture(void) {}
uint32_t race_worker_site(void *state, uint32_t address) { (void)state; return address; }
bool race_scene_walk_hook(void *state, uint32_t node) { (void)state; (void)node; return false; }
unsigned race_scene_walk_subtrees(void *state, uint32_t branch, unsigned children, unsigned first)
{
    (void)state;
    (void)branch;
    (void)children;
    return first;
}
void race_scene_walk_clip_ready(void *state, uint32_t group) { (void)state; (void)group; }
int race_scene_walk_cull(void *state, uint32_t address, const float box[2][3], SceneWalkClip *clip, bool whole)
{
    (void)state;
    (void)address;
    (void)box;
    (void)clip;
    (void)whole;
    return -1;
}
bool race_scene_walk_replaces(void *state, uint32_t group, unsigned visibility, bool bounds)
{
    (void)state;
    (void)group;
    (void)visibility;
    (void)bounds;
    return false;
}
bool race_scene_walk_mesh(void *state, uint32_t group, uint32_t mesh, unsigned index, uint32_t converted, bool bounds)
{
    (void)state;
    (void)group;
    (void)mesh;
    (void)index;
    (void)converted;
    (void)bounds;
    return false;
}
unsigned race_worker_enter(void *state, uint32_t address) { (void)state; (void)address; return 0; }
bool race_worker_host_call(void *state, uint32_t target) { (void)state; (void)target; return false; }
void race_worker_leave(void *state, uint32_t address) { (void)state; (void)address; }
#endif

static void worker_end_job(void)
{
    race_tick_inline_reader = exposed_inline_reader = 0;
    frame_image_early = false;
    race_worker_direct = false;
    worker_pages_active = false;
    while (worker_special_count) {
        --worker_special_count;
        race_native_worker_page[worker_special[worker_special_count].page] = worker_special[worker_special_count].offset;
    }
    race_native_worker_reset();
}
#endif

static bool native_eligible(const RaceArmExecution *execution)
{
    return execution == &game_execution && !native_in_vehicle && race_tick_inline_memory && !race_tick_chain_calls
        && !race_view_memory_enabled && !private_memory_blocks()
        && !scene_dispatch.world_requested && !format_guard.active && execution->div_native
        && !(x87_native_exceptions && (execution->x87_sticky & FP_EXCEPTION_PENDING));
}

void race_tick_surface_memory(uint32_t start, size_t size, void *bytes)
{
    if (surface_memory_count == WIN32_DRAW_SURFACE_SLABS) return;
    surface_memory[surface_memory_count].start = start;
    surface_memory[surface_memory_count].size = (uint32_t)size;
    surface_memory[surface_memory_count++].bytes = bytes;
    if (native_page_count != ~0u) race_native_map(start, (uint32_t)size, bytes);
}

// One page that only the port writes. Until 11.42 the translations read it through uc_mem_read, twice for each call of a method.
void race_tick_method_page(uint32_t start, void *bytes)
{
    if (method_page_count == METHOD_PAGES) return;
    method_pages[method_page_count].start = start;
    method_pages[method_page_count++].bytes = bytes;
    if (native_page_count != ~0u) race_native_map_read(start, 4096, bytes);
}

static void native_host_pages(void)
{
    for (unsigned i = 0; i < surface_memory_count; ++i)
        race_native_map(surface_memory[i].start, surface_memory[i].size, surface_memory[i].bytes);
    for (unsigned i = 0; i < method_page_count; ++i) race_native_map_read(method_pages[i].start, 4096, method_pages[i].bytes);
}

static void native_pages(void)
{
    if (native_page_count == shared_count && native_page_draw == draw_page) return;
    const uint64_t began = sceKernelGetSystemTimeWide();
    // 15 Dec: the list only grows (race_tick_close empties it and sets the count back). Every heap commit of 256 KB rewrote both
    // tables of 4 MB before the next translation, during a load once per island; now only the new entries are mapped. A draw page
    // that moved to a new entry gives the old one back, as a rebuild would.
    const bool append = native_page_count <= shared_count
        && (native_page_draw == draw_page || !draw_page || draw_page >= &shared[native_page_count]);
    if (append) {
        if (native_page_draw && native_page_draw != draw_page)
            race_native_map(native_page_draw->start, native_page_draw->size, native_page_draw->bytes);
        for (unsigned i = native_page_count; i < shared_count; ++i)
            if (&shared[i] != draw_page) race_native_map(shared[i].start, shared[i].size, shared[i].bytes);
        ++native_page_adds;
    } else {
        race_native_reset_pages();
        for (unsigned i = 0; i < shared_count; ++i)
            if (&shared[i] != draw_page) race_native_map(shared[i].start, shared[i].size, shared[i].bytes);
        native_host_pages();
        ++native_page_rebuilds;
    }
    if (draw_page && direct_draw_page && !port_paths_benchmark) race_native_map_read(draw_page->start, draw_page->size, draw_page->bytes);
    native_page_us += sceKernelGetSystemTimeWide() - began;
    native_page_count = shared_count;
    native_page_draw = draw_page;
#if VITA_GOG_RACE_PLAY
    frame_image_protect();
#endif
}

static void native_fail(uint32_t address, unsigned reason)
{
    (void)reason;
    RaceArmExecution *const execution = arm_execution();
    execution->failed_address = address;
    longjmp(execution->failure, 2);
}

#if VITA_GOG_RACE_PLAY
// 11.72: the C counts only after SPLINE_CHECKS equal results per path, and until 11.49 the dispatcher compared them. Since 11.50 it
// starts finished translations itself and no longer sees 0x44ed80, so the C ran for every call of a race and its result was thrown
// away, then the translation ran as well (80 to 90 calls per picture). Now the bridge compares, as for the ray test since 10.29: the
// first calls of every race and one in SPLINE_CHECK_EVERY later. Translations hand back no flags and the bridge only takes over the
// compare bits of the status word, so these are the two things left out here. Which path it is only the finished C knows, therefore a
// difference in one of them ends both. Marker spline-bridge-old: as in 11.50 to 11.71.
static bool bridge_spline_call(CPU *g, RaceArmExecution *execution)
{
    const unsigned variant = spline_variant;
    if (!spline_fast || (!spline_bridge.old && (spline_failed[variant][0] || spline_failed[variant][1]))) return false;
    SplineMatrixCall call = {.stack = g->esp, .status = race_tick_status(g), .flags = eflags_pack(g), .variant = variant};
    unsigned *const checked = spline_checked[variant];
    const uint64_t began = checked[0] < SPLINE_CHECKS && !spline_bridge.old ? sceKernelGetSystemTimeWide() : 0;
    if (!spline_matrix_recompiled(guest, &call)) {
        ++spline_bridge.rejected;
        return false;
    }
    const bool unproved = checked[call.path] < SPLINE_CHECKS;
    if (spline_bridge.old) {
        if (unproved || spline_failed[variant][call.path]) return false;
    } else if (unproved || ++spline_bridge.since >= SPLINE_CHECK_EVERY) {
        const uint64_t calculated = began ? sceKernelGetSystemTimeWide() : 0;
        if (race_native_call(g, SPLINE_ENTRY, &execution->x87_sticky, &execution->x87_control) != RACE_NATIVE_RETURNED) return false;
        if (began) {
            spline_bridge.own_us += calculated - began;
            spline_bridge.translated_us += sceKernelGetSystemTimeWide() - calculated;
            ++spline_bridge.timed;
        }
        spline_bridge.since = 0;
        ++spline_bridge.compared;
        const bool failed = spline_call_differs(g, &call) || g->esp != call.stack + 4 || g->fpu_valid || g->fpu_top
            || ((race_tick_status(g) ^ call.status) & FP_COMPARE);
        spline_failed[variant][call.path] = failed;
        if (failed || ++checked[call.path] == SPLINE_CHECKS)
            fprintf(report, "race_spline_verify=%s path=%u variant=%u calls=%u at=bridge\n", failed ? "FAIL" : "PASS", call.path, variant,
                checked[call.path]);
        return true;
    }
    void *cursor = race_tick_mapped_write(call.params[1], sizeof(call.cursor));
    void *matrix = race_tick_mapped_write(call.params[2], sizeof(call.matrix));
    if (!cursor || !matrix) return false;
    memcpy(cursor, call.cursor, sizeof(call.cursor));
    memcpy(matrix, call.matrix, sizeof(call.matrix));
    g->eax = call.eax;
    g->ecx = call.ecx;
    g->edx = call.edx;
    g->fpu_sw = call.status & FP_COMPARE;
    eflags_unpack(g, call.flags);
    race_tick_ret(g, 0);
    ++spline_bridge.native;
    ++spline_native_calls;
    spline_segment_calls += call.used_segment;
    return true;
}
#endif

// Native calls to functions this dispatcher runs as hand-written C: the same
// C under the same conditions as in race_tick_step (collision and spline fast
// paths of the race tick), on the state the translation synced out. Returns
// false to run the translation instead.
bool race_native_bridge(void *cpu, uint32_t target)
{
#if VITA_GOG_RACE_PLAY
    extern uint16_t race_native_x87_sticky;
    CPU *const g = cpu;
    RaceArmExecution *const execution = arm_execution();
    if (!(native_tick_region || load_region)) return false;
    if (target == TREE_WALK_RAY || target == TREE_WALK_BALL) return tree_walk_bridge(g, target);
    if (g->fpu_valid || g->fpu_top) return false;
    execution->x87_sticky = race_native_x87_sticky;
#if VITA_GOG_COLLISION_LIVE
    if (target == COLLISION_TICK_ENTRY) {
        CollisionTickCall call = {0};
        if (!direct_tick_collision && !load_region) return false;
        const CollisionTickMode mode = collision_tick_prepare(guest, &call, g->esp, race_tick_status(g), true,
            race_drive_collision_bounds());
        if (mode == COLLISION_SHADOW && race_drive_load_islands()) {
            // 10.29: the C of the ray test waits for 64 equal results, and only the dispatcher compared them. With the translations
            // on from the start (08.91) none of them came through it: the C ran for each mesh and its result was thrown away.
            if (race_native_call(g, target, &execution->x87_sticky, &execution->x87_control) != RACE_NATIVE_RETURNED) return false;
            collision_tick_verify(&call, race_tick_status(g), g->fpu_top == 7 && g->fpu_valid == 0x80 && g->st[7] == 0.0);
            return true;
        }
        if (mode != COLLISION_APPLY) return false;
        collision_tick_apply(&call);
        g->fpu_sw = call.status & FP_COMPARE;
        fpush(g, 0.0);
        race_tick_ret(g, 0);
        return true;
    }
#endif
    if (target == SPLINE_ENTRY) return (execution->x87_control & 0x0f00) == 0x0200 && bridge_spline_call(g, execution);
#else
    (void)cpu;
    (void)target;
#endif
    return false;
}
#endif
