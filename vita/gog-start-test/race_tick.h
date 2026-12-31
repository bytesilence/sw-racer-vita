#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

typedef enum {
    RACE_REGION_NONE,
    RACE_REGION_TICK,
    RACE_REGION_SCENE,
    RACE_REGION_HUD,
    RACE_REGION_LIST,
    RACE_REGION_MENU_ANIMATION,
    RACE_REGION_MENU_PRELUDE,
    RACE_REGION_MENU_TREE,
    RACE_REGION_HUD_OCCLUSION,
    RACE_REGION_OUTER_OPAQUE,
    RACE_REGION_OUTER_ALPHA,
    RACE_REGION_LOAD,  // 10.29: one function of the loader, see stop_for_load
} RaceRegion;

typedef bool (*RaceTickBridge)(uc_engine *uc, void *user, uint32_t start, uint32_t end);
typedef bool (*RaceTickDraw)(uc_engine *uc, void *user, uint32_t pc, uint32_t sp,
    uint32_t *result, unsigned *argument_bytes);

bool race_tick_install(uc_engine *uc, FILE *log);
void race_tick_present(bool driving, unsigned frame);
#if VITA_GOG_RACE_FLOW
void race_tick_set_track_record_dispatch(bool enabled);
#endif
#if VITA_GOG_RACE_PLAY
bool race_tick_hangar_present(int32_t screen, bool race);
void race_tick_hangar_suspend(void);
bool race_tick_menu_tick_active(void);
void race_tick_load_report(unsigned load);
void race_tick_load_profile(bool print, int32_t screen, unsigned load);  // 11.42, marker load-sampled; at each presented picture
void race_tick_mesh_profile_report(void);
void race_tick_track_generation(void);
void race_tick_cost_report(void);
void race_tick_boonta_draw_counter(const unsigned *drawn_batches);
bool race_tick_scene_branch_enabled(void);
bool race_tick_scene_arena_compare(void);
void race_tick_scene_arena_replay(unsigned arm);
void race_tick_scene_branch_replay(bool enabled);
void race_tick_bind_view_execution(bool bound);
bool race_tick_expose_view_stack(void);
void race_tick_restore_view_stack(bool exposed);
void race_tick_report_view_stack(FILE *log);
extern bool race_tick_scene_scratch_live;
bool race_tick_scene_scratch_guest(uc_engine *uc);
bool race_tick_scene_tail_check_store(uint32_t address, size_t bytes);
void *race_tick_scene_scratch_at(uint32_t address, size_t bytes);
void race_tick_scene_scratch_bridge(uint32_t pc);
bool race_tick_scene_scratch_game_tail(uint32_t pc);
bool race_tick_scene_world_marker_pending(void);
void race_tick_scene_world_preload(unsigned generation);
bool race_tick_scene_tail_requested(void);
bool race_tick_scene_tail_running(void);
// Diagnostic (Punkt 88): CPU2 throws away its next picture at this node of the scene tree, as after a late read.
void race_tick_lose_picture(unsigned node);
bool race_tick_shared_memory(unsigned index, uint32_t *start, uint32_t *size, const uint8_t **bytes);
bool race_tick_scene_parallel_requested(void);
bool race_tick_scene_overlaps(RaceRegion region);
bool race_tick_is_guest(const uc_engine *uc);
// Point 11, stage B: hands the whole picture (scene, HUD, lists) to CPU2. False: the game thread draws it as before.
bool race_tick_image_wanted(void);
// 11.50: the game thread between the end of a picture on CPU2 and the copy for the next one (line frame_image_gap): time marks.
typedef enum { HANDOFF_JOINED, HANDOFF_CHANGES, HANDOFF_TOUCHES, HANDOFF_FILL, HANDOFF_LOCK, HANDOFF_HUD, HANDOFF_BEGIN, HANDOFF_COPY,
    HANDOFF_MARKS } HandoffMark;
void race_tick_handoff_mark(HandoffMark mark);
bool race_tick_image_begin(RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume);
bool race_tick_scene_world_tick(bool enter);
bool race_tick_scene_nearest(void);
struct WorldViewPods;
const struct WorldViewPods *race_tick_scene_world_pods(unsigned generation);
bool race_tick_scene_tail_serial(void);
bool race_tick_scene_hud_pending(void);
typedef enum {
    RACE_SCENE_OUTER_NONE,
    RACE_SCENE_OUTER_PRIVATE,
    RACE_SCENE_OUTER_ORIGINAL,
    RACE_SCENE_OUTER_FAILED,
} RaceSceneOuterStatus;
void race_tick_region_sampling_finished(void);
RaceSceneOuterStatus race_tick_scene_outer_status(void);
bool race_tick_scene_skip_outer(uint32_t *resume);
bool race_tick_scene_tail_producer(void);
// 11.37, gog_start.c: calls of the loaders and the menus the dispatcher may run without the emulator. File and heap imports
// everywhere, the DirectDraw methods only in menus while CPU2 draws nothing (race_tick.c menu_host_region).
typedef enum { RACE_MENU_HOST_NONE, RACE_MENU_HOST_FILE_READ, RACE_MENU_HOST_HEAP, RACE_MENU_HOST_FILE, RACE_MENU_HOST_DRAW } RaceMenuHost;
RaceMenuHost race_tick_direct_menu_host(uint32_t pc);
bool race_tick_menu_host_allowed(void);
bool race_tick_direct_host(uint32_t pc);  // gog_start.c: RaceTickDraw runs this host call without the emulator
// CPU2 while it builds a whole picture: its image of the address for reading, else NULL.
const void *race_tick_scene_image_read(uint32_t address, size_t bytes);
bool race_tick_scene_worker_context(void);
bool race_tick_scene_tail_begin(RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume);
bool race_tick_scene_tail_join(void);
// 10.35, gog_start.c: join_parallel_scene for race_tick.c (user: the probe of race_tick_image_begin). False: the game must stop.
bool race_tick_join_parallel(void *user);
void race_tick_scene_tail_fallback(void);
bool race_tick_scene_resume_view(RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume);
void *race_tick_view_stack_at(uint32_t address, size_t bytes);
void race_tick_scene_cost_probe(bool enabled, bool skip);
bool race_tick_scene_cost_active(void);
unsigned race_tick_boonta_frame(void);
bool race_tick_hud_output_audit(void);
bool race_tick_hud_output_omit(void);
bool race_tick_screen_hud_draw(void);
void race_tick_boonta_replay_frame(unsigned frame);
void race_tick_boonta_replay_pod(bool reference);
bool race_tick_direct_draw_stream(void);
void race_tick_note_direct_draw_stream(bool indices);
// 11.34 (main list step 2): reads of the hand-written paths on CPU2 take the page table of its translated functions
// (race_native_worker_page, as nx_read in native_runtime.h) inline while its picture job runs; the table resolves them as image_at
// does. The call (resolve and its special cases) only for pages on the slow path, reads across a page boundary and the other
// threads. Until 11.33 every read was a call, about 170-190 ns (mesh-face-bench 11.18). Marker mapped-read-old: the call always.
extern uintptr_t race_native_worker_page[1u << 20];
extern uintptr_t race_tick_inline_reader;  // TLS key of the thread that may read through the table, 0 for none
const void *race_tick_mapped_read_call(uint32_t address, size_t length);
static inline __attribute__((always_inline)) const void *race_tick_inline_read(uint32_t address, size_t length)
{
#if defined(__arm__)
    const uintptr_t reader = race_tick_inline_reader;
    uintptr_t key;
    __asm__ ("mrc p15, 0, %0, c13, c0, 3" : "=r"(key));
    if (reader && reader == key) {
        const uintptr_t offset = race_native_worker_page[address >> 12];
        if (__builtin_expect(!(offset & 1) && length <= 4096u - (address & 4095u), 1))
            return (const void *)((uintptr_t)address + (offset & ~(uintptr_t)2));
    }
#else
    (void)address;
    (void)length;
#endif
    return NULL;
}
static inline __attribute__((always_inline)) const void *race_tick_mapped_read(uint32_t address, size_t length)
{
    const void *fast = race_tick_inline_read(address, length);
    return fast ? fast : race_tick_mapped_read_call(address, length);
}
const void *race_tick_mapped_span(uint32_t address, size_t length, uint32_t *first, uint32_t *last);
void *race_tick_mapped_write(uint32_t address, size_t length);
void *race_tick_mapped_stack(uint32_t address, size_t length);
typedef struct {
    uint64_t read_bytes, write_bytes;
    uint32_t reads, writes, last_read, last_write;
} RaceMemoryProfile;
void race_tick_enable_memory_profile(void);
RaceMemoryProfile race_tick_memory_profile(void);
uc_err race_tick_map_draw_page(uc_engine *uc, uint32_t address, size_t bytes);
void race_tick_surface_memory(uint32_t start, size_t size, void *bytes);  // win32_draw.c: new pixel memory, for the translations
void race_tick_method_page(uint32_t start, void *bytes);  // win32_audio.c, win32_input.c: objects and method tables, for the translations
uc_err race_tick_map_heap(uc_engine *uc, uint32_t base, uint32_t capacity, uint32_t start, uint32_t end);
#endif
RaceRegion race_tick_pending(void);
#if VITA_GOG_RACE_PLAY
bool race_tick_course_built(void);  // the last RACE_REGION_LOAD was the pass that converts all meshes of a course
#endif
// 09.02 diagnostic (marker menu-outside): phase of the game thread outside the port regions. Both return the
// previous phase for restoring it; without the marker they do nothing.
enum {
    RACE_OUTSIDE_GUEST = 0,
    RACE_OUTSIDE_IMPORT = 0x810000,
    RACE_OUTSIDE_DRAW = 0x820000,
    RACE_OUTSIDE_INPUT = 0x830000,
    RACE_OUTSIDE_GAP = 0x840000,  // 11.41: translated code between the regions (frame_gap.c)
    RACE_OUTSIDE_FRAME_END = 0x8e0000,
    RACE_OUTSIDE_HOST = 0x8f0000,
};
uint32_t race_tick_outside_phase(uint32_t phase);
uint32_t race_tick_outside_enter(uint32_t phase, const char *name);
#if VITA_GOG_RACE_PLAY
void race_tick_set_pending(RaceRegion region);
#endif
void race_tick_note_menu_exit(void);
bool race_tick_trace_bridge(void);
bool race_tick_run(RaceRegion region, RaceTickBridge bridge, RaceTickDraw draw, void *user, uint32_t *resume);
#if VITA_GOG_RACE_LIST
bool race_tick_list_pack_stopped(uint32_t pc);
#endif
#if VITA_GOG_RACE_SCENE
void race_tick_scene_present(unsigned batches, unsigned triangles);
#endif
#if VITA_GOG_HUD_CAPTURE
const char *race_tick_hud_capture_mode(void);
#endif
void race_tick_share(uc_engine *uc, uint32_t address, void *memory, size_t size, uint32_t stack_base);
uc_err race_tick_map(uc_engine *uc, uint32_t address, size_t size, uint32_t permissions);
void race_tick_close(void);
