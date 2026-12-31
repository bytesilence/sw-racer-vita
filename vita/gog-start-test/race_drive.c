#include "frame_image.h"
#include "thread_load.h"
#include "race_drive.h"
#if VITA_GOG_RACE_PLAY
#include "fast_memory.h"
#include "font_pages.h"
#endif
#include "stat_clock.h"
#if VITA_GOG_RACE_PLAY
#include "boonta_replay.h"
#endif

#include "clip_live.h"
#if VITA_GOG_FACE_PACK
#include "face_pack_live.h"
#endif
#if VITA_GOG_RACE_TICK
#include "race_tick.h"
#include "write_set.h"
#endif
#if VITA_GOG_NATIVE
#include "race_native.h"
#endif
#if VITA_GOG_MESH_PREPARE_PROBE
#include "mesh_prepare_probe.h"
#elif VITA_GOG_WORLD_PROFILE
#include "mesh_transform.h"
#endif
#if VITA_GOG_BUDGET_PROFILE
#include "guest_pc_profile.h"
#endif

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#if VITA_GOG_RACE_PLAY
#include "gog_start.h"
#include "gpu_timing.h"
#include "race_report.h"
#include "input_latency.h"
#include "static_track.h"
#include "stuck_pilot.h"
#if VITA_GOG_WORLD_CULL
#include "world_cull.h"
#include "world_renderer.h"
#endif
#include "menu_quad.h"
#include "vita_audio.h"
#include "vita_graphics.h"
#include "wide_view.h"
#if VITA_GOG_COLLISION_LIVE
#include "collision_live.h"
#endif
#include "win32_audio.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/promoterutil.h>
#include <psp2/sysmodule.h>
#endif
#include <psp2/kernel/processmgr.h>
#include <unicorn/x86.h>

enum {
    PLAYER_CONTROL = 0x0046bec0,
    PLAYER_POSITION = 0x50, PLAYER_FLAGS = 0x60, PLAYER_SPEED = 0x1a0, PLAYER_STEER_TARGET = 0x1f0,
    RACING = 2, STATE_MASK = 15, LAST_FRAME = 48,
};

static Win32Input *input;
static FILE *report;
static uint64_t guest_started, last_present;
static uint32_t player;
static unsigned frame;
enum { TIMER_RAW_DELTA = 0x00e22a48, LOCAL_SCORE = 0x00e2899c };
#if VITA_GOG_VERIFY_VIEWPORT_MEMORY
bool race_drive_read_pod_state(uc_engine *uc, uint32_t state[5])
{
    return player
        && uc_mem_read(uc, player + PLAYER_POSITION, state, 3 * sizeof(*state)) == UC_ERR_OK
        && uc_mem_read(uc, player + PLAYER_SPEED, state + 3, sizeof(*state)) == UC_ERR_OK
        && uc_mem_read(uc, player + PLAYER_STEER_TARGET, state + 4, sizeof(*state)) == UC_ERR_OK;
}
#endif
#if VITA_GOG_RACE_PLAY
static bool manual_finish_reported;
static bool benchmark, manual_racing, hold_track_selection, benchmark_viewport_memory, benchmark_list_pack, benchmark_mesh_inputs;
static bool benchmark_mesh_groups, benchmark_dispatch, benchmark_audio, audio_off, benchmark_mesh_reads, benchmark_projection;
static bool benchmark_mesh_pipeline, benchmark_static_track, benchmark_mesh_profile, benchmark_native_mesh;
static bool benchmark_wide_mesh;
static unsigned chain_benchmark, spline_benchmark;
static bool pod_lod_reference, collision_reference, bounds_reference;
// Opponent LOD for eligible AI pods: full model up to 50 units from the camera, simplified original model beyond
// (user decision 8 December 2026, point 8). Marker opponent-lod selects 0 or the original selector (100).
// 11.32: 100 = the original selector (decision of the user, 19 December 2026); until 11.31 50. Marker opponent-lod-50: 50.
static int32_t pod_lod_threshold = 100;
static bool benchmark_frame_cost, brief_benchmark, headless_done;
static uint64_t buffered_swap_us, previous_win32_us;
static bool benchmark_play, benchmark_auto_lap, benchmark_draw_stream, benchmark_tick_cost, benchmark_tick_cost_laps, benchmark_pod_near, benchmark_heap;
static bool benchmark_wave_io, reference_wave_io, benchmark_format, benchmark_input_log, benchmark_pod_lod, benchmark_pod_prep;
static bool benchmark_list_memory, benchmark_port_paths;
static bool benchmark_preview_load, preview_reference_alloc;
static bool benchmark_vehicle, vehicle_original;
static bool stage_measurement, scripted_menu, menu_navigation_test, manual_path_test;
static enum {
    VIDEO_GUEST, VIDEO_MINIMUM, VIDEO_MINIMUM_DISTANCE_2, VIDEO_MINIMUM_DISTANCE_2_FLARE, VIDEO_MINIMUM_EFFECTS, VIDEO_GOG_ORIGINAL,
}
    video_profile = VIDEO_MINIMUM;
static bool video_profile_explicit, race_exhaust;
static bool race_model_detail, race_reflections, race_lens_flare;  // markers model-detail, reflections, lens-flare (point 35)
// 10.87 (user's decision, 17 December): the Vita profile keeps engine exhaust and lens flare on (≈ +1 to 1.5 ms, measured
// 10.76); markers engine-exhaust-off and lens-flare-off restore the former profile for comparisons.
static bool race_exhaust_off, race_lens_flare_off;
// 10.76 (user's wish, 17 December): markers z-effects, dynamic-lighting, texture-res. The game never reads these three options
// (only the video menu and video.cfg, analysis build/analyse/grafikeffekte.md); the markers check that on the Vita.
static bool race_z_effects, race_dynamic_lighting, race_texture_high;
// 17. Dezember (Punkt 30, Wunsch des Nutzers): the fine model of model detail 3 only for the own pod. Default since 10.96 (user's
// decision, 17 December); marker model-detail-player-off keeps the own pod at the profile's level for comparisons.
static bool race_model_player;
// 18. Dezember (Punkt 57, marker race-tempo): the autopilot drives the own pod with the opponents' control (0x46bb70), which gives
// full throttle (+0x18c = 0.98) only to pods with flag 0x10 at +0x60 and 0.48 otherwise (0x46af2d, the only test of that flag in the
// EXE). The own pod lacks the flag and drove 148 to 182, last of 12. With the marker the port sets the flag while the autopilot runs.
static bool race_tempo;
static bool menu_dpad_cursor;  // marker menu-dpad-cursor: the D-pad moves the pointer in the menus as until 10.25
static const char *const video_profile_names[] = {
    "guest", "minimum", "minimum-distance-2", "minimum-distance-2-flare", "minimum-distance-2-effects", "gog-original",
};
static unsigned race_load_count, video_reported_load;
#if VITA_GOG_WORLD_CULL
// Default view distance „Voll“ (100 % of the race camera's far plane, user decision 11 December 2026, point 20;
// from 8 December „Mittel“ = 70 %). Marker world-distance with medium or short selects the shorter distances.
// 10.68 (point 41, suggestion of the user): world-distance fog ends the view where the game's fog is complete (fogEnd), only
// while the fog is on; beyond it the game draws everything in the fog colour. Elsewhere „Voll“.
static enum { VIEW_FULL, VIEW_MEDIUM, VIEW_SHORT, VIEW_FOG } view_distance = VIEW_FULL;
static const char *const view_distance_names[] = {"full", "medium", "short", "fog"};
static const float view_distance_factors[] = {1.0f, 0.70f, 0.40f, 1.0f};
static bool replay_world_clip_trace, replay_guest_clip;
static float replay_distance_factor;

static bool take_view_distance(void)
{
    static const char path[] = "ux0:/data/SW_RACER/world-distance.txt";
    FILE *request = gog_isolated_saves ? fopen(path, "rb") : NULL;
    if (!request) return true;
    char value[16];
    const bool complete = fgets(value, sizeof(value), request) && fgetc(request) == EOF;
    fclose(request);
    if (sceIoRemove(path) < 0 || !complete) return false;
    value[strcspn(value, "\n")] = 0;
    for (unsigned i = 0; i < sizeof(view_distance_names) / sizeof(*view_distance_names); ++i) {
        if (!strcmp(value, view_distance_names[i])) {
            view_distance = i;
            return true;
        }
    }
    return false;
}
#endif

unsigned race_drive_load_count(void)
{
    return race_load_count;
}
static bool retained_models, retained_player_only, native_models, retained_track, retained_track_bundles, mesh_diagnostics, model_timing;
static bool retained_racer_model, retained_planet_model, menu_focus_test, scripted_main_cursor;
static bool racer_direct;  // 11.28: native preview pod on the direct menu way, see the markers menu-racer-resident/-reference
static bool ground_contact_trial, vector_length_trial, legacy_collision_dispatch, collision_replay, collision_replay_laps;
static bool collision_sector_profile;
static uint64_t track_confirm_us, first_steering_request, first_steering_applied;
static unsigned first_steering_frame;
static float steering_before, steering_applied;
static bool capture_graphics, capture_steering, coarse_track_capture;
static BoontaWorldMode boonta_world;
static bool boonta_region_sampled;
static unsigned region_sampled_from, region_sampled_to = UINT32_MAX;  // race pictures
// Point 10 (08.90): marker menu-sampled samples the dispatcher regions in the menu screens before the first race.
static bool menu_sampled, menu_sampling_finished;
// 09.02: marker menu-outside splits the time outside the port regions (with menu-sampled; see race_tick.c).
static bool menu_outside;
static int32_t menu_sample_screen = -1;
// Countdown background fill: diagnostic switch-off and capture markers.
// prestart_fast is the default since 08.83 (user decision 8 December 2026); marker prestart-off restores the old start.
// postrace_fast is the default since 08.92 (user decision 8 December 2026, point 18); marker postrace-off restores the
// old scene after the finish.
static bool countdown_fill_off, countdown_capture, prestart_fast = true, postrace_fast = true;
static bool postrace_ending_off;  // 11.65 marker postrace-ending-off, see postrace_ending
static bool prestart_no_wait;  // 09.39 marker prestart-no-wait: fast start without waiting for the native path checks
// 09.47 (point 20): the native world renderer (track and pods) also runs at „Voll“, without a Vita view limit (the game's
// own culling decides, as on the reference path). Until 09.45 it was only enabled with a limited view distance, so at
// „Voll“ everything went through the old mesh path (+19 to +22 ms per frame). Marker world-full-reference: old path.
static bool full_reference;
// 09.48 diagnostic (marker scene-diff, with race-photos): at each photo point the scene of photo N runs natively and the
// scene of photo N+100 (the next frame) entirely on the original path; both scenes are traced node by node
// (world_node, world_box, world_event draw_mesh/group/group_native/subtree_group, tools/auswertung/szene-diff.py).
static bool scene_diff;
static bool pod_close_photos;
static bool preview_photos;
static bool preview_racers;
// Punkt 88 (markers lose-pictures, content: from and to in the first lap in hundredths of a percent; autopilot-side-line).
static unsigned lose_from, lose_to, lose_count;
static bool autopilot_side_line;
// Punkt 93, marker autopilot-route, content: pairs of a fork and the point the autopilot goes on to ("61 62 62 63": the left ice cave on
// Beedo's Wild Ride). Elsewhere it tosses its coin as before.
static struct { int32_t fork, next; } autopilot_route[24];
static unsigned autopilot_forks;
static int wanted_racer = -1;  // marker race-racer, content: place in the vehicle selection from 0 on (Punkt 90)
// 11.43: at a race transition the emulator keeps its translated code (race_tick.c). Marker jit-flush-race: emptied, as until 11.42.
static bool keep_jit = true;
static bool first_menu = true;  // marker first-menu-emulated: false
// The trace of the first bridges after a race transition (08.85) flushed every line: ≈ 5 s of slow pictures. Only with its marker.
static bool transition_trace;
static unsigned countdown_fills, race_view_load;
static bool flicker_capture, flicker_watch, race_photos;
// Marker race-photos: optional content lists progress points (percent of lap 1).
static unsigned photo_progress[8], photo_progress_count, photo_next, photo_pair;
static unsigned flicker_watch_stop_bp;
static bool boonta_tick_profile, boonta_tick_sampled, boonta_contact_reference, boonta_native_connection;
static bool profile_initial_tick_checks;
static bool prerelease_tick_requested;
static bool menu_tick_trial, menu_tick_play;
static bool load_models;  // 11.38, marker load-models-emulated: model and sprite loader under the emulator as until 11.37
static bool load_scene;  // 11.43, marker load-scene-emulated: the pass over all new models under the emulator as until 11.42
static bool load_free;  // 11.43, marker load-free-emulated: the release of the old models under the emulator as until 11.42
static bool load_settings;  // 11.44, marker load-settings-emulated: the settings pages at the start under the emulator as until 11.43
static bool load_tick;  // 11.49, marker load-tick-emulated: the tick in which a course loads under the emulator as until 11.48
static bool load_tga;  // 11.42, marker load-tga-emulated: TGA pictures under the emulator as until 11.41
static bool load_sampled;  // 11.42, markers load-sampled and menu-outside: where the time of each picture over 0.7 s goes (race_tick_load_profile)
static bool load_islands;  // 10.29, marker load-islands-off: the loader under the emulator as until 10.28
static uint64_t race_load_at;
static LinkedVehicleTest linked_vehicle_test;
static bool replay_clock_active, fixed_start_clock;
// The guest's normal track-selection byte indexes its original course table.
static int benchmark_course_index = -1;
static const uint8_t benchmark_course_first[] = {0, 2, 6, 9, 12, 16, 19, 22, 25};

static bool take_benchmark_course(void)
{
    static const char path[] = "ux0:/data/SW_RACER/benchmark-course.txt";
    FILE *request = fopen(path, "rb");
    if (!request) return true;
    char option[8], *end;
    const bool read = fgets(option, sizeof(option), request) && fgetc(request) == EOF;
    fclose(request);
    if (sceIoRemove(path) < 0 || !read || option[0] < '0' || option[0] > '9') return false;
    const unsigned long index = strtoul(option, &end, 10);
    if (strcmp(end, "\n") || index >= benchmark_course_first[sizeof(benchmark_course_first) - 1]) return false;
    benchmark_course_index = (int)index;
    fprintf(report, "benchmark_course_index=%u\n", (unsigned)index);
    return true;
}

enum { ANDO_OFF, ANDO_PHOTO, ANDO_CLEAR, ANDO_COURSE_PHOTO, ANDO_TIME, ANDO_COURSE_TIME, ANDO_BOONTA, ANDO_GUEST_CLEAR, MON_GAZZA };
static unsigned ando_probe, ando_photos;
static unsigned ando_line, ando_guide_start;

static bool ando_photo(void)
{
    return ando_probe == ANDO_PHOTO || ando_probe == ANDO_CLEAR || ando_probe == ANDO_COURSE_PHOTO
        || ando_probe == ANDO_GUEST_CLEAR;
}

static bool take_ando_probe(void)
{
    static const char path[] = "ux0:/data/SW_RACER/ando-probe.txt";
    static const char *const modes[] = {"photo", "clear", "course-photo", "time", "course-time", "boonta", "guest-clear", "mon-gazza"};
    if (!gog_headless_benchmark) return true;
    FILE *request = fopen(path, "rb");
    if (!request) return true;
    char mode[24];
    const bool valid = fgets(mode, sizeof(mode), request) && fgetc(request) == EOF;
    fclose(request);
    if (!valid || sceIoRemove(path) < 0) return false;
    mode[strcspn(mode, "\r\n")] = 0;
    for (unsigned i = 0; i < sizeof(modes) / sizeof(*modes); ++i) {
        if (strcmp(mode, modes[i])) continue;
        ando_probe = i + 1;
        if (sceIoRemove("ux0:/data/SW_RACER/ando-line-right.txt") >= 0) ando_line = 174;
        if (sceIoRemove("ux0:/data/SW_RACER/ando-line-left.txt") >= 0) ando_line = 82;
        if (ando_line) fprintf(report, "ando_line steer_raw=%u first=104 braking_progress=435 target_speed=38-53\n", ando_line);
        fprintf(report, "ando_probe=%s timer=%s\n", mode, ando_photo() ? "fixed_capture" : "original");
        return true;
    }
    return false;
}

static uint32_t replay_ticks, replay_start_clock_calls;
enum {
    REPLAY_GRID = 0x00465d50, REPLAY_RNG = 0x0050cb7c, REPLAY_RNG_INITIALIZED = 0x0050cb80,
    REPLAY_TIME_BASE = 250000, SYSTEM_TIME_MS = 0x0050cb60,
};
static unsigned next_graphics_capture, sector_capture_done;
static bool sector_capture, sector_replay, wall_replay, coarse_track_replay, canyon_capture, distance_replay;
static bool boonta_landmark_capture;
static bool pod_effects_replay;
static bool cpu2_replay;
static bool visible_route, visible_route_started, visible_route_stop, visible_route_finish, visible_route_restart;
static bool visible_route_courses;
#if VITA_GOG_WORLD_CULL
static bool catalog_probe, catalog_early, catalog_photo_requested;
static unsigned catalog_photo_load, catalog_course_generation, catalog_countdown_generation;
enum { INITIAL_GUEST_TICK = 0x00445991, INITIAL_GUEST_RAY = 0x00444bf0, INITIAL_GUEST_SPLINE = 0x0044ed80 };
static struct {
    unsigned load, ticks, rays, splines, attempts;
    uint64_t countdown_started;
} prerelease_checks;
static uint64_t catalog_steer_at;
static bool catalog_steer_seen;
#endif
static bool postrace_trace, postrace_one_lap, postrace_exit_probe, postrace_exit_ready;
static uint32_t visible_autopilot_pod;
static uint64_t visible_route_since;
#if VITA_GOG_WORLD_CULL
enum { COURSE_SWEEP_LIMIT = 25, COURSE_PROBE_FIRST_LOAD = 2 };
static bool course_switch_probe, course_switch_sweep;
static unsigned course_probe_count, course_probe_frame_ready;
static uint8_t course_probe_order[COURSE_SWEEP_LIMIT] = {0, 16, 2};
static atomic_uint course_probe_load, course_probe_drawn;
static const char course_probe_path[] = "ux0:/data/vita-racer-0668-course-switch.txt";

static bool take_course_probe_order(void)
{
    static const char path[] = "ux0:/data/SW_RACER/course-switch-list.txt";
    FILE *request = fopen(path, "rb");
    if (!request) return true;
    const unsigned course_count = benchmark_course_first[sizeof(benchmark_course_first) - 1];
    unsigned count = 0;
    bool valid = true;
    char line[8];
    while (fgets(line, sizeof(line), request)) {
        char *end;
        const unsigned long course = strtoul(line, &end, 10);
        if (line[0] < '0' || line[0] > '9' || strcmp(end, "\n")
            || course >= course_count || count == COURSE_SWEEP_LIMIT) {
            valid = false;
            break;
        }
        course_probe_order[count++] = course;
    }
    const bool read = !ferror(request);
    fclose(request);
    if (sceIoRemove(path) < 0 || !valid || !read || count < 2
        || (!catalog_probe && course_probe_order[0] != 0)) return false;
    course_probe_count = count;
    course_switch_sweep = true;
    course_switch_probe = true;
    fprintf(report, "course_probe_sweep=%u\n", count);
    return true;
}

static bool course_probe_current_load(void)
{
    return course_switch_probe && race_load_count >= COURSE_PROBE_FIRST_LOAD
        && race_load_count - COURSE_PROBE_FIRST_LOAD < course_probe_count;
}

static void course_probe_note(const char *line)
{
    const SceUID fd = sceIoOpen(course_probe_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd < 0) return;
    sceIoWrite(fd, line, strlen(line));
    sceIoClose(fd);
}

void race_drive_course_probe_world(unsigned scene, unsigned meshes, unsigned triangles)
{
    const unsigned load = atomic_load_explicit(&course_probe_load, memory_order_acquire);
    if (!load || !triangles || atomic_load_explicit(&course_probe_drawn, memory_order_relaxed) == load) return;
    atomic_store_explicit(&course_probe_drawn, load, memory_order_release);
    char line[120];
    snprintf(line, sizeof(line), "course_probe_gpu load=%u scene=%u meshes=%u triangles=%u\n",
        load, scene, meshes, triangles);
    course_probe_note(line);
}
#endif
static const unsigned cpu2_landmarks[] = {1130, 6680, 7650, 8350};
static const unsigned canyon_landmarks[] = {6100, 6475, 6740};
static const unsigned boonta_landmark_targets[] = {48, 1130, 5438, 7650, 8350};
static unsigned canyon_last_frame;
static const unsigned coarse_track_landmarks[] = {1130, 6850, 7650, 8350};

bool race_drive_legacy_collision_dispatch(void)
{
    return legacy_collision_dispatch;
}

bool race_drive_collision_replay(void)
{
    return collision_replay;
}

#if VITA_GOG_COLLISION_LIVE
static unsigned collision_sector_ticks, previous_sector_ticks, sector_count, sector_dropped;
static CollisionTickCounters previous_collision;
static struct {
    unsigned frame, ticks;
    CollisionTickCounters counters;
} collision_sector[1024];
#endif

void race_drive_count_sector_tick(void)
{
#if VITA_GOG_COLLISION_LIVE
    collision_sector_ticks += collision_sector_profile;
#endif
}

unsigned race_drive_take_graphics_capture(void)
{
    const unsigned shot = next_graphics_capture;
    next_graphics_capture = 0;
    return shot;
}

bool race_drive_retained_models(void)
{
    return retained_models;
}

bool race_drive_native_models(void)
{
    return native_models;
}

bool race_drive_racer_model(void)
{
    return retained_racer_model;
}

bool race_drive_racer_direct(void)
{
    return racer_direct;
}

bool race_drive_planet_model(void)
{
    return retained_planet_model;
}

bool race_drive_retained_player_only(void)
{
    return retained_player_only;
}

bool race_drive_retained_track(void)
{
    return retained_track;
}

bool race_drive_retained_track_bundles(void)
{
    return retained_track_bundles;
}

bool race_drive_mesh_diagnostics(void)
{
    return mesh_diagnostics;
}

bool race_drive_model_timing(void)
{
    return model_timing;
}

BoontaWorldMode race_drive_boonta_world(void)
{
    return boonta_world;
}

bool race_drive_pod_effects_replay(void)
{
    return pod_effects_replay;
}

bool race_drive_cpu2_replay(void)
{
    return cpu2_replay;
}

bool race_drive_distance_replay(void)
{
    return distance_replay;
}

bool race_drive_coarse_track_replay(void)
{
    return coarse_track_replay;
}

bool race_drive_boonta_sector_replay(void)
{
    return sector_replay;
}

bool race_drive_vector_length_trial(void)
{
    return vector_length_trial;
}

bool race_drive_ground_contact_trial(void)
{
    return ground_contact_trial;
}

bool race_drive_transition_trace(void)
{
    return transition_trace;
}

bool race_drive_keep_jit(void)
{
    return keep_jit;
}

bool race_drive_first_menu(void)
{
    return first_menu;
}

bool race_drive_menu_tick_trial(void)
{
    return menu_tick_trial;
}

bool race_drive_menu_tick_play(void)
{
    return menu_tick_play;
}

bool race_drive_load_islands(void)
{
    return load_islands;
}

bool race_drive_load_models(void)
{
    return load_models;
}

bool race_drive_load_tga(void)
{
    return load_tga;
}

bool race_drive_load_scene(void)
{
    return load_scene;
}

bool race_drive_load_free(void)
{
    return load_free;
}

bool race_drive_load_settings(void)
{
    return load_settings;
}

bool race_drive_load_tick(void)
{
    return load_tick;
}

bool race_drive_load_sampled(void)
{
    return load_sampled;
}

bool race_drive_postrace_exit_ready(void)
{
    return postrace_exit_ready;
}

bool race_drive_menu_cursor_buttons(uint32_t *buttons)
{
#if VITA_GOG_AUTO_MENU_TEST
    if (scripted_main_cursor && input && input->menu_script_active && !input->drive_override) {
        *buttons = input->menu_script_buttons;
        return true;
    }
#endif
    (void)buttons;
    return false;
}

bool race_drive_menu_dpad_cursor(void)
{
    return menu_dpad_cursor;
}

LinkedVehicleTest race_drive_linked_vehicle_test(void)
{
    return linked_vehicle_test;
}

bool race_drive_replay_clock(uint32_t *milliseconds)
{
    if (replay_clock_active) {
        *milliseconds = REPLAY_TIME_BASE + 100u * replay_ticks;
        return true;
    }
    if (!fixed_start_clock) return false;
    *milliseconds = 8u * ++replay_start_clock_calls;
    return true;
}

static bool replay_requested(void)
{
    return linked_vehicle_test >= LINKED_VEHICLE_POSES_REF;
}

// 17. Dezember (Punkt 49, Marker livearea-update): A fresh install shows the LiveArea (test title VITAGOG02), an update
// over an install without one does not: the shell database (ur0:shell/db/app.db, tbl_livearea) has no row for VITAGOG01
// and ur0:appmeta/VITAGOG01 holds only icon0.png. scePromoterUtilityUpdateLiveArea takes the "directory of extracted LA
// update data"; its layout is not documented, so the attempts copy app0:sce_sys into both known layouts
// (sce_sys/livearea/contents and livearea/contents) and pass four directories in turn until one succeeds. Each attempt
// gets its own copy because the call may consume it. Promoter and PAF are loaded only for this (PAF heap as VitaShell).
#define LA_ROOT "ux0:data/SW_RACER/la-update-"
static const char *const la_files[] = {"livearea/contents/template.xml", "livearea/contents/bg.png",
    "livearea/contents/startup.png", "icon0.png", "pic0.png", "param.sfo"};

static bool la_copy(const char *from, const char *to)
{
    static char buffer[16 * 1024];
    const SceUID in = sceIoOpen(from, SCE_O_RDONLY, 0);
    if (in < 0) return false;
    const SceUID out = sceIoOpen(to, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    bool ok = out >= 0;
    while (ok) {
        const int got = sceIoRead(in, buffer, sizeof(buffer));
        if (got <= 0) { ok = got == 0; break; }
        ok = sceIoWrite(out, buffer, got) == got;
    }
    if (out >= 0) sceIoClose(out);
    sceIoClose(in);
    return ok;
}

static const char *const la_dirs[] = {"", "/sce_sys", "/sce_sys/livearea", "/sce_sys/livearea/contents", "/livearea",
    "/livearea/contents"};

static unsigned la_prepare(const char *root)
{
    char from[160], to[160];
    unsigned copied = 0;
    for (size_t i = 0; i < sizeof(la_dirs) / sizeof(*la_dirs); ++i) {
        snprintf(to, sizeof(to), "%s%s", root, la_dirs[i]);
        sceIoMkdir(to, 0777);
    }
    for (size_t i = 0; i < sizeof(la_files) / sizeof(*la_files); ++i) {
        snprintf(from, sizeof(from), "app0:sce_sys/%s", la_files[i]);
        snprintf(to, sizeof(to), "%s/sce_sys/%s", root, la_files[i]);
        copied += la_copy(from, to);
        if (i < 3) {
            snprintf(to, sizeof(to), "%s/%s", root, la_files[i]);
            copied += la_copy(from, to);
        }
    }
    return copied;
}

static void la_clean(const char *root)
{
    char path[160];
    for (size_t i = 0; i < sizeof(la_files) / sizeof(*la_files); ++i) {
        snprintf(path, sizeof(path), "%s/sce_sys/%s", root, la_files[i]);
        sceIoRemove(path);
        snprintf(path, sizeof(path), "%s/%s", root, la_files[i]);
        sceIoRemove(path);
    }
    for (size_t i = sizeof(la_dirs) / sizeof(*la_dirs); i-- > 0;) {
        snprintf(path, sizeof(path), "%s%s", root, la_dirs[i]);
        sceIoRmdir(path);
    }
}

static void livearea_update(FILE *log)
{
    static uint32_t paf_args[] = {0x180000, 0xffffffff, 0xffffffff, 1, 0xffffffff, 0xffffffff};
    int paf_result = -1;
    const SceSysmoduleOpt paf_option = {sizeof(SceSysmoduleOpt), &paf_result, {-1, -1}};
    const int paf = sceSysmoduleLoadModuleInternalWithArg(SCE_SYSMODULE_INTERNAL_PAF, sizeof(paf_args), paf_args,
        &paf_option);
    const int module = sceSysmoduleLoadModuleInternal(SCE_SYSMODULE_INTERNAL_PROMOTER_UTIL);
    const int init = module >= 0 ? scePromoterUtilityInit() : module;
    fprintf(log, "livearea_update paf=%08x paf_result=%08x module=%08x init=%08x\n", (unsigned)paf, (unsigned)paf_result,
        (unsigned)module, (unsigned)init);
    fflush(log);
    static const char *const subpaths[] = {"", "/sce_sys", "/livearea", "/livearea/contents"};
    for (unsigned attempt = 0; init >= 0 && attempt < sizeof(subpaths) / sizeof(*subpaths); ++attempt) {
        char root[64];
        snprintf(root, sizeof(root), LA_ROOT "%u", attempt + 1);
        const unsigned copied = la_prepare(root);
        ScePromoterUtilityLAUpdate args;
        memset(&args, 0, sizeof(args));
        strncpy(args.titleid, VITA_GOG_TITLE_ID, sizeof(args.titleid) - 1);
        snprintf(args.path, sizeof(args.path), "%s%s", root, subpaths[attempt]);
        const SceUInt64 started = sceKernelGetSystemTimeWide();
        const int rc = scePromoterUtilityUpdateLiveArea(&args);
        int state = -1, state_rc = 0, result = -1;
        for (unsigned wait = 0; wait < 100; ++wait) {
            state_rc = scePromoterUtilityGetState(&state);
            if (state_rc < 0 || state == 0) break;
            sceKernelDelayThread(100 * 1000);
        }
        const int result_rc = scePromoterUtilityGetResult(&result);
        SceIoStat meta;
        const bool template_there =
            sceIoGetstat("ur0:appmeta/" VITA_GOG_TITLE_ID "/livearea/contents/template.xml", &meta) >= 0;
        fprintf(log, "livearea_update try=%u path=%s copied=%u rc=%08x state_rc=%08x state=%d result_rc=%08x"
            " result=%08x us=%llu template=%u\n", attempt + 1, args.path, copied, (unsigned)rc, (unsigned)state_rc, state,
            (unsigned)result_rc, (unsigned)result, (unsigned long long)(sceKernelGetSystemTimeWide() - started),
            template_there);
        fflush(log);
        la_clean(root);
        if (rc >= 0 && template_there) break;
    }
    const int exit_rc = init >= 0 ? scePromoterUtilityExit() : 0;
    const int unload = module >= 0 ? sceSysmoduleUnloadModuleInternal(SCE_SYSMODULE_INTERNAL_PROMOTER_UTIL) : 0;
    const int paf_unload = paf >= 0 ? sceSysmoduleUnloadModuleInternal(SCE_SYSMODULE_INTERNAL_PAF) : 0;
    fprintf(log, "livearea_update_done exit=%08x unload=%08x paf_unload=%08x\n", (unsigned)exit_rc, (unsigned)unload,
        (unsigned)paf_unload);
}

static void take_video_profile(void)
{
    static const char path[] = "ux0:/data/SW_RACER/graphics-profile.txt";
    FILE *request = fopen(path, "rb");
    if (!request) return;
    char name[32];
    const bool read = fgets(name, sizeof(name), request) && fgetc(request) == EOF;
    fclose(request);
    if (!read || sceIoRemove(path) < 0) return;
    name[strcspn(name, "\r\n")] = '\0';
    for (unsigned i = 0; i < sizeof(video_profile_names) / sizeof(*video_profile_names); ++i) {
        if (!strcmp(name, video_profile_names[i])) {
            video_profile = i;
            video_profile_explicit = true;
            return;
        }
    }
    fputs("graphics_profile_request=invalid\n", report);
}

bool race_drive_manual_path_test(void)
{
    return manual_path_test;
}
static bool reference_menu, loading_race, matrix_pair;

bool race_drive_matrix_pair(void)
{
    return matrix_pair;
}
static int32_t race_loading_screen;

enum {
    HANGAR_SPLASH = 1, HANGAR_MAIN_MENU = 3, HANGAR_RESULTS = 5, HANGAR_SELECT_VEHICLE = 9,
    HANGAR_SELECT_PLANET = 12, HANGAR_SELECT_TRACK = 13, HANGAR_AWARD = 16,
};

bool race_drive_menu_renderer(void)
{
    return !reference_menu;
}

bool race_drive_benchmark_time_laps(void)
{
    return (benchmark || manual_path_test) && stage_measurement;
}

bool race_drive_benchmark(void)
{
    return benchmark;
}

bool race_drive_benchmark_viewport_memory(void)
{
    return benchmark && benchmark_viewport_memory;
}

bool race_drive_benchmark_list_pack(void)
{
    return benchmark && benchmark_list_pack;
}

bool race_drive_benchmark_mesh_inputs(void)
{
    return benchmark && benchmark_mesh_inputs;
}

bool race_drive_benchmark_mesh_groups(void)
{
    return benchmark && benchmark_mesh_groups;
}

bool race_drive_benchmark_dispatch(void)
{
    return benchmark && benchmark_dispatch;
}

bool race_drive_benchmark_audio(void)
{
    return benchmark && benchmark_audio;
}

bool race_drive_benchmark_wave_io(void)
{
    return benchmark && benchmark_wave_io;
}

bool race_drive_benchmark_format(void)
{
    return benchmark && benchmark_format;
}

bool race_drive_benchmark_pod_lod(void)
{
    return benchmark && benchmark_pod_lod;
}

bool race_drive_benchmark_list_memory(void)
{
    return benchmark && benchmark_list_memory;
}

bool race_drive_benchmark_port_paths(void)
{
    return benchmark && benchmark_port_paths;
}

bool race_drive_benchmark_preview_load(void)
{
    return benchmark && benchmark_preview_load;
}

bool race_drive_preview_arm_alloc(void)
{
    return !preview_reference_alloc;
}

bool race_drive_benchmark_vehicle(void)
{
    return benchmark && benchmark_vehicle;
}

bool race_drive_vehicle_original(void)
{
    return benchmark && vehicle_original;
}

bool race_drive_indexed_wave_opens(void)
{
    return !reference_wave_io;
}

bool race_drive_benchmark_mesh_reads(void)
{
    return benchmark && benchmark_mesh_reads;
}

bool race_drive_benchmark_projection(void)
{
    return benchmark && benchmark_projection;
}

bool race_drive_benchmark_mesh_pipeline(void)
{
    return benchmark && benchmark_mesh_pipeline;
}

bool race_drive_pod_lod_reference(void)
{
    return benchmark && pod_lod_reference;
}

int32_t race_drive_pod_lod_threshold(void)
{
    return pod_lod_threshold;
}

bool race_drive_benchmark_pod_near(void)
{
    return benchmark && benchmark_pod_near;
}

bool race_drive_benchmark_pod_prep(void)
{
    return benchmark && benchmark_pod_prep;
}

bool race_drive_benchmark_wide_mesh(void)
{
    return benchmark && benchmark_wide_mesh;
}

bool race_drive_benchmark_native_mesh(void)
{
    return benchmark && benchmark_native_mesh;
}

bool race_drive_benchmark_draw_stream(void)
{
    return benchmark && benchmark_draw_stream;
}

bool race_drive_benchmark_heap(void)
{
    return benchmark && benchmark_heap;
}

bool race_drive_benchmark_tick_cost(void)
{
    return boonta_tick_profile || (benchmark && benchmark_tick_cost);
}

bool race_drive_boonta_tick_profile(void)
{
    return boonta_tick_profile;
}

bool race_drive_boonta_tick_sampled(void)
{
    return boonta_tick_sampled;
}

bool race_drive_region_sampled(void)
{
    return boonta_region_sampled;
}

bool race_drive_region_sampled_at(unsigned picture)
{
    return picture >= region_sampled_from && picture < region_sampled_to;
}

bool race_drive_menu_sampled(void)
{
    return menu_sampled;
}

bool race_drive_menu_outside(void)
{
    return menu_outside;
}

// Menu screen sampled now, or -1 (race, loading or sampling over).
int32_t race_drive_menu_sample_screen(void)
{
    return menu_sample_screen;
}

bool race_drive_boonta_native_connection(void)
{
    return boonta_native_connection;
}

bool race_drive_profile_initial_tick_checks(void)
{
    return profile_initial_tick_checks;
}

bool race_drive_take_prerelease_tick(void)
{
#if VITA_GOG_WORLD_CULL
    if (prerelease_tick_requested && loading_race && prerelease_checks.load == race_load_count
        && prerelease_checks.countdown_started && prerelease_checks.attempts < 3) {
        ++prerelease_checks.attempts;
        return true;
    }
#endif
    return false;
}

bool race_drive_boonta_live_enabled(void)
{
    return !boonta_contact_reference && boonta_world == BOONTA_WORLD_OFF;
}

bool race_drive_quiet_frame(void)
{
    return model_timing || (benchmark && brief_benchmark && input->drive_override);
}

bool race_drive_frame_cost_active(void)
{
    return benchmark && benchmark_frame_cost && input->drive_override;
}

void race_drive_note_swap(uint64_t elapsed)
{
    buffered_swap_us += elapsed;
}

void race_drive_report_frame_cost(uint64_t flip_us, uint64_t diagnostics_us, uint64_t win32_us)
{
    if (frame > 1) {
        fprintf(report, "frame_cost=%u flip_us=%" PRIu64 " swap_us=%" PRIu64
            " diagnostics_us=%" PRIu64 " win32_us=%" PRIu64 "\n",
            frame, flip_us, buffered_swap_us, diagnostics_us, win32_us - previous_win32_us);
    }
    buffered_swap_us = 0;
    previous_win32_us = win32_us;
}

unsigned race_drive_spline_benchmark(void)
{
    return benchmark ? spline_benchmark : 0;
}

unsigned race_drive_chain_benchmark(void)
{
    return benchmark ? chain_benchmark : 0;
}

bool race_drive_collision_bounds(void)
{
    return !bounds_reference;
}

bool race_drive_collision_reference(void)
{
    return benchmark && collision_reference;
}

bool race_drive_benchmark_play(void)
{
    return benchmark && benchmark_play;
}

bool race_drive_headless_done(void)
{
    return headless_done;
}

bool race_drive_benchmark_laps_started(void)
{
    return benchmark_auto_lap && frame != 0;
}

bool race_drive_auto_lap(void)
{
    return benchmark && benchmark_auto_lap && input->drive_override;
}

uint32_t race_drive_autopilot_pod(void)
{
    return race_drive_auto_lap() || (ando_probe && (!ando_line || frame < 103)) ? player : visible_autopilot_pod;
}

bool race_drive_benchmark_static_track(void)
{
    return benchmark && benchmark_static_track;
}

bool race_drive_benchmark_mesh_profile(void)
{
    return benchmark && benchmark_mesh_profile;
}

bool race_drive_audio_enabled(void)
{
    return !audio_off;
}

static bool take_benchmark_request(void)
{
    static const char path[] = "ux0:/data/SW_RACER/race-flow-benchmark.txt";
    FILE *request = fopen(path, "rb");
    if (!request) {
        return false;
    }
    char command[64];
    const bool read = fgets(command, sizeof(command), request) && fgetc(request) == EOF;
    const bool viewport_memory = read && !strcmp(command, "benchmark-viewport\n");
    const bool list_pack = read && !strcmp(command, "benchmark-list\n");
    const bool mesh_inputs = read && !strcmp(command, "benchmark-mesh\n");
    const bool mesh_groups = read && !strcmp(command, "benchmark-group\n");
    const bool dispatch = read && !strcmp(command, "benchmark-dispatch\n");
    const bool audio = read && !strcmp(command, "benchmark-audio\n");
    const bool without_audio = read && !strcmp(command, "benchmark-audio-off\n");
    const bool mesh_reads = read && !strcmp(command, "benchmark-mesh-reads\n");
    const bool projection = read && !strcmp(command, "benchmark-projection\n");
    const bool mesh_pipeline = read && !strcmp(command, "benchmark-mesh-pipe\n");
    const bool pod_prep = read && !strcmp(command, "benchmark-pod-prep\n");
    const bool pod_near = read && !strcmp(command, "benchmark-pod-near\n");
    const bool native_mesh = read && !strcmp(command, "benchmark-mesh-native\n");
    const bool draw_stream = read && !strcmp(command, "benchmark-draw-stream\n");
    const bool wide_mesh = read && !strcmp(command, "benchmark-mesh-wide\n");
    const bool mesh_profile = pod_prep || pod_near || native_mesh || wide_mesh || draw_stream
        || (read && !strcmp(command, "benchmark-mesh-profile\n"));
    const bool lod50_lap = read && !strcmp(command, "benchmark-play-lap-lod50\n");
    const bool reference_lap = read && !strcmp(command, "benchmark-play-lap-collision-ref\n");
    const bool reference_short = read && !strcmp(command, "benchmark-play-short-collision-ref\n");
    const bool bounds_lap = read && !strcmp(command, "benchmark-play-lap-bounds-ref\n");
    const bool bounds_short = read && !strcmp(command, "benchmark-play-short-bounds-ref\n");
    const bool navigation_ref = read && !strcmp(command, "benchmark-menu-nav-reference\n");
    const bool navigation_arm = read && !strcmp(command, "benchmark-menu-nav\n");
    const bool menu_reference = navigation_ref || (read && !strcmp(command, "benchmark-menu-short\n"));
    const bool model_nav = gog_headless_benchmark && read && !strcmp(command, "benchmark-model-fair-nav\n");
    const bool model_fair = model_nav || (gog_headless_benchmark && read && !strcmp(command, "benchmark-model-fair\n"));
    const bool manual_path = model_fair || (gog_headless_benchmark && read && !strcmp(command, "benchmark-manual-path\n"));
    const bool menu = manual_path || menu_reference || navigation_arm || (read && !strcmp(command, "benchmark-menu-full\n"));
    const bool matrix_short = read && !strcmp(command, "benchmark-matrix-pair-short\n");
    const bool matrix_lap = read && !strcmp(command, "benchmark-matrix-pair-lap\n");
    const bool link_pair = gog_headless_benchmark && read && !strcmp(command, "benchmark-linked-short-pair\n");
    const bool replay_laps = gog_headless_benchmark && read && !strcmp(command, "benchmark-collision-replay-laps\n");
    const bool replay_collision = replay_laps
        || (gog_headless_benchmark && read && !strcmp(command, "benchmark-collision-replay\n"));
    const bool link_ref = gog_headless_benchmark && read && !strcmp(command, "benchmark-linked-poses-ref\n");
    const bool link_arm = gog_headless_benchmark && read && !strcmp(command, "benchmark-linked-poses\n");
    const bool stage_short = matrix_short || link_pair || link_ref || link_arm
        || (read && !strcmp(command, "benchmark-stage-short\n"));
    const bool stage_lap = matrix_lap || (read && !strcmp(command, "benchmark-stage-lap\n"));
    const bool profile_mesh = read && !strcmp(command, "benchmark-baseline-mesh\n");
    const bool tick_cost_laps = read && !strcmp(command, "benchmark-tick-cost-laps\n");
    const bool brief_lap = replay_laps || tick_cost_laps || stage_lap || lod50_lap || reference_lap || bounds_lap || (read && !strcmp(command, "benchmark-play-lap-brief\n"));
    const bool brief_short = menu || stage_short || profile_mesh || reference_short || bounds_short || (read && !strcmp(command, "benchmark-play-short-brief\n"));
    const bool auto_lap = replay_collision || brief_lap || (read && !strcmp(command, "benchmark-play-lap\n"));
    const bool tick_cost = tick_cost_laps || (read && !strcmp(command, "benchmark-tick-cost\n"));
    const bool heap = read && !strcmp(command, "benchmark-heap\n");
    const bool chain = read && !strcmp(command, "benchmark-chain\n");
    const bool chain_ref = read && !strcmp(command, "benchmark-chain-ref\n");
    const bool spline = read && !strcmp(command, "benchmark-spline\n");
    const bool spline_ref = read && !strcmp(command, "benchmark-spline-ref\n");
    const bool spline_points = read && !strcmp(command, "benchmark-spline-points\n");
    const bool spline_curve = read && !strcmp(command, "benchmark-spline-curve\n");
    const bool spline_orientation = read && !strcmp(command, "benchmark-spline-matrix\n");
    const bool spline_segment = read && !strcmp(command, "benchmark-spline-segment\n");
    const bool frame_cost = read && !strcmp(command, "benchmark-frame-cost\n");
    const bool play = auto_lap || brief_short || pod_near || heap || tick_cost || chain || chain_ref || frame_cost
        || spline || spline_ref || spline_points || spline_curve || spline_orientation || spline_segment
        || (read && !strcmp(command, "benchmark-play-short\n"));
    const bool static_track = (mesh_profile && !pod_near) || (read && !strcmp(command, "benchmark-track-gpu\n"));
    const bool wave_io = read && !strcmp(command, "benchmark-wave-io\n");
    const bool wave_ref = read && !strcmp(command, "benchmark-wave-ref\n");
    const bool format = read && !strcmp(command, "benchmark-format\n");
    const bool input_log = read && !strcmp(command, "benchmark-input-log\n");
    const bool pod_lod = read && !strcmp(command, "benchmark-pod-lod\n");
    const bool list_memory = read && !strcmp(command, "benchmark-list-memory\n");
    const bool port_paths = read && !strcmp(command, "benchmark-port-paths\n");
    const bool preview_arm = read && !strcmp(command, "benchmark-preview-arm\n");
    const bool preview_x86 = read && !strcmp(command, "benchmark-preview-x86\n");
    const bool vehicle = read && !strcmp(command, "benchmark-vehicle\n");
    const bool original_vehicle = read && !strcmp(command, "benchmark-vehicle-x86\n");
    const bool hold_track = viewport_memory || list_pack || mesh_inputs || mesh_groups || dispatch || audio || without_audio || mesh_reads || projection
        || wave_io || wave_ref || format || input_log || pod_lod || list_memory || port_paths || preview_arm || preview_x86
        || vehicle || original_vehicle || mesh_pipeline || static_track || play
        || (read && !strcmp(command, "benchmark-track\n"));
    const bool match = hold_track || (read && !strcmp(command, "benchmark\n"));
    fclose(request);
    const bool consumed = match && sceIoRemove(path) >= 0;
    collision_replay = consumed && replay_collision;
    collision_replay_laps = consumed && replay_laps;
    if (consumed) {
        linked_vehicle_test = link_pair ? LINKED_VEHICLE_PAIR : link_ref || replay_collision ? LINKED_VEHICLE_POSES_REF
            : link_arm ? LINKED_VEHICLE_POSES_ARM : LINKED_VEHICLE_OFF;
    }
    hold_track_selection = consumed && hold_track;
    benchmark_viewport_memory = consumed && viewport_memory;
    benchmark_list_pack = consumed && list_pack;
    benchmark_mesh_inputs = consumed && mesh_inputs;
    benchmark_mesh_groups = consumed && mesh_groups;
    benchmark_dispatch = consumed && dispatch;
    benchmark_audio = consumed && (audio || without_audio || projection || wave_io || wave_ref
        || format || input_log || pod_lod || list_memory || port_paths || vehicle || original_vehicle || mesh_pipeline || static_track);
    benchmark_vehicle = consumed && (vehicle || original_vehicle);
    vehicle_original = consumed && original_vehicle;
    benchmark_port_paths = consumed && port_paths;
    benchmark_preview_load = consumed && (preview_arm || preview_x86 || menu || stage_short || stage_lap || profile_mesh);
    stage_measurement = consumed && !model_fair && (menu || stage_short || stage_lap || profile_mesh);
    model_timing = consumed && model_fair;
    scripted_menu = consumed && menu;
    menu_navigation_test = consumed && (navigation_ref || navigation_arm || model_nav);
    manual_path_test = consumed && manual_path;
    matrix_pair = consumed && (matrix_short || matrix_lap);
    reference_menu = consumed && (menu_reference || preview_arm || preview_x86 || port_paths);
    preview_reference_alloc = consumed && preview_x86;
    benchmark_list_memory = consumed && list_memory;
    benchmark_pod_lod = consumed && pod_lod;
    benchmark_pod_prep = consumed && pod_prep;
    benchmark_pod_near = consumed && pod_near;
    benchmark_native_mesh = consumed && native_mesh;
    benchmark_wide_mesh = consumed && wide_mesh;
    benchmark_draw_stream = consumed && draw_stream;
    benchmark_play = consumed && play;
    benchmark_tick_cost = consumed && tick_cost;
    benchmark_tick_cost_laps = consumed && tick_cost_laps;
    benchmark_heap = consumed && heap;
    benchmark_frame_cost = consumed && frame_cost;
    benchmark_auto_lap = consumed && auto_lap;
    brief_benchmark = consumed && (brief_lap || brief_short);
    pod_lod_reference = consumed && lod50_lap;
    collision_reference = consumed && (reference_lap || reference_short);
    bounds_reference = consumed && (bounds_lap || bounds_short);
    chain_benchmark = !consumed ? 0 : chain ? 1 : chain_ref ? 2 : 0;
    spline_benchmark = !consumed ? 0 : spline ? 1 : spline_ref ? 2 : spline_points ? 3 : spline_curve ? 4 : spline_orientation ? 5 : spline_segment ? 6 : 0;
    benchmark_input_log = consumed && input_log;
    benchmark_format = consumed && format;
    benchmark_wave_io = consumed && (wave_io || wave_ref);
    reference_wave_io = consumed && wave_ref;
    benchmark_projection = consumed && projection;
    benchmark_mesh_pipeline = consumed && mesh_pipeline;
    benchmark_static_track = consumed && static_track;
    benchmark_mesh_profile = consumed && (mesh_profile || profile_mesh);
    audio_off = consumed && without_audio;
    benchmark_mesh_reads = consumed && mesh_reads;
    return consumed;
}

static uint32_t racing_pod(uc_engine *uc, uint32_t *score_address)
{
    enum { SCORE_FLAGS = 8, SCORE_POD = 0x84, LOCAL_RACER = 0x20 };
    uint32_t score, score_flags, pod, flags;
    if (guest_started && uc_mem_read(uc, LOCAL_SCORE, &score, sizeof(score)) == UC_ERR_OK && score
        && uc_mem_read(uc, score + SCORE_FLAGS, &score_flags, sizeof(score_flags)) == UC_ERR_OK
        && (score_flags & 3)) {
        if (score_address && (score_flags & 2)) *score_address = score;
        if ((score_flags & 3) != 1) return 0;
        if (uc_mem_read(uc, score + SCORE_POD, &pod, sizeof(pod)) == UC_ERR_OK && pod
            && uc_mem_read(uc, pod + PLAYER_FLAGS, &flags, sizeof(flags)) == UC_ERR_OK
            && (flags & LOCAL_RACER)) {
            if (score_address) *score_address = score;
            if ((flags & STATE_MASK) == RACING) return pod;
        }
    }
    return 0;
}

// Point 9 (default since 08.83, marker prestart-off disables it): the course of the current load is published and
// the start signal has not come yet (camera flight and countdown). The port paths then run as in the race.
// The translated code bypasses the countdown event hook, so countdown-capture only photographs the camera flight.
// 09.39: Face packs, race face lists and mesh culling switch to native code only after checks against the x86 path
// (1024 packs, 128 lists, 128 calls per culling site); the checks only see the x86 path. Since 08.83 the translated
// code took over before they finished, and the whole race ran without these paths (Boonta +7.7 ms per frame). The
// fast start therefore waits until no check is pending, at most PRESTART_VERIFY_FRAMES frames per race load.
enum { PRESTART_VERIFY_FRAMES = 60 };

static bool prestart_checks_done(void)
{
    static unsigned load, waited;
    static bool reported;
    if (load != race_load_count) {
        load = race_load_count;
        waited = 0;
        reported = false;
    }
    bool pending = false;
#if VITA_GOG_FACE_PACK
    pending = face_pack_verification_pending();
#endif
#if VITA_GOG_WORLD_CULL
    pending = pending || world_cull_verification_pending();
#endif
    if (pending && !prestart_no_wait && waited < PRESTART_VERIFY_FRAMES) {
        ++waited;
        return false;
    }
    if (!reported) {
        reported = true;
        fprintf(report, "prestart_fast_armed load=%u waited=%u pending=%u no_wait=%u\n", race_load_count, waited, pending,
            prestart_no_wait);
    }
    return true;
}

static bool prestart_scene(void)
{
#if VITA_GOG_WORLD_CULL
    return prestart_fast && loading_race && race_load_count >= 2 && catalog_course_generation == race_load_count
        && prestart_checks_done();
#else
    return false;
#endif
}

// True from the judge's start countdown (on_catalog_countdown) of the current
// race load until the start signal.
static bool countdown_frame(void)
{
#if VITA_GOG_WORLD_CULL
    return loading_race && race_load_count >= 2 && catalog_countdown_generation == race_load_count;
#else
    return false;
#endif
}

// Point 18: after the finish the race scene stays on the race screen until the player moves on.
static int32_t race_screen = -1;
static unsigned race_screen_load;

static uint32_t postrace_judge(uc_engine *uc)
{
    enum { EVENT_MANAGERS = 0x004bfec0, JUDGE_EVENT = 0x4a646765 };
    uint32_t list;
    if (uc_mem_read(uc, EVENT_MANAGERS, &list, sizeof(list)) != UC_ERR_OK || !list) return 0;
    for (unsigned i = 0; i < 16; ++i) {
        uint32_t manager, entry[5];
        if (uc_mem_read(uc, list + i * sizeof(manager), &manager, sizeof(manager)) != UC_ERR_OK || !manager
            || uc_mem_read(uc, manager, entry, sizeof(entry)) != UC_ERR_OK) return 0;
        if (entry[0] == JUDGE_EVENT) return entry[2] ? entry[4] : 0;
    }
    return 0;
}

// 11.65 (Punkt 72): the player's OK behind the times puts the judge into state 6 (swrObjJdge_Clear 0x45d0b0). The course goes on being
// drawn for half a second, then swrObjJdge_TeardownRace (0x45dd80) releases it and puts the judge to sleep (bit 0x10 of its byte 7)
// until the next race. State 6 has bit 4 as well, so until 11.64 the port took these pictures for a menu: its menu models drew them
// without the course (user: only ground and sky were left). Marker postrace-ending-off: as until 11.64.
typedef enum { POSTRACE_NONE, POSTRACE_TIMES, POSTRACE_ENDING } PostraceScene;

#if VITA_GOG_WORLD_CULL
static bool postrace_ending(uc_engine *uc, uint32_t judge, uint32_t flags)
{
    enum { JUDGE_STATE = 0xf, JUDGE_CLEARED = 6, JUDGE_SLEEP = 7, JUDGE_ASLEEP = 0x10 };
    uint8_t sleep;
    return !postrace_ending_off && (flags & JUDGE_STATE) == JUDGE_CLEARED
        && uc_mem_read(uc, judge + JUDGE_SLEEP, &sleep, sizeof(sleep)) == UC_ERR_OK && !(sleep & JUDGE_ASLEEP);
}
#endif

// The menu before the next race has the number of the race screen. Until 10.26 the port took it for the finished course: the menu
// ran without the fast menu paths, and the bridge limit of a race picture ended the game on the way to "Buy Parts" (user, 10.24).
// The judge keeps flag 4 from the teardown of its race to the next start.
static PostraceScene postrace_scene(uc_engine *uc, int32_t screen)
{
#if VITA_GOG_WORLD_CULL
    enum { JUDGE_FLAGS = 8, JUDGE_IDLE = 4 };
    if (loading_race || race_load_count < 2 || race_screen_load != race_load_count
        || catalog_course_generation != race_load_count || screen != race_screen) return POSTRACE_NONE;
    const uint32_t judge = postrace_judge(uc);
    uint32_t flags;
    if (!judge || uc_mem_read(uc, judge + JUDGE_FLAGS, &flags, sizeof(flags)) != UC_ERR_OK) return POSTRACE_NONE;
    if (!(flags & JUDGE_IDLE)) return POSTRACE_TIMES;
    return postrace_ending(uc, judge, flags) ? POSTRACE_ENDING : POSTRACE_NONE;
#else
    (void)uc;
    (void)screen;
    return POSTRACE_NONE;
#endif
}

static void note_postrace_ending(bool ending)
{
    static unsigned load, pictures;
    if (ending) {
        load = race_load_count;
        ++pictures;
    } else if (pictures) {
        fprintf(report, "postrace_ending load=%u pictures=%u\n", load, pictures);
        pictures = 0;
    }
}

// From the first picture of a course (camera flight, countdown) to its start signal.
static bool course_before_start(void)
{
    return loading_race && race_load_count >= 2 && race_view_load == race_load_count;
}

bool race_drive_outside_race(uc_engine *uc)
{
    return course_before_start() || postrace_scene(uc, race_drive_menu_screen(uc)) == POSTRACE_TIMES;
}

// The game never clears the color target. Before the start the race camera
// already shows the course (opening camera run, countdown), so sky beyond the
// far plane needs the racing fill as well, or parts of older images remain there.
// The same holds behind the times after the finish (09.91: snow and rocks smeared over the hidden sky of Ando).
static bool race_camera_frame(uc_engine *uc)
{
    if (racing_pod(uc, NULL) || postrace_scene(uc, race_drive_menu_screen(uc)) != POSTRACE_NONE) return true;
    if (countdown_fill_off || (!countdown_frame() && !course_before_start())) return false;
    ++countdown_fills;
    return true;
}

static void report_racer_poses(uc_engine *uc, unsigned sample)
{
    // Use the stable slot in the game's 20-entry score array.
    enum { SCORES = 0x00e28960, SCORE_COUNT = 20, SCORE_STRIDE = 0x88,
        SCORE_ID = 4, SCORE_FLAG = 8, SCORE_POD = 0x84, SCORE_CURRENT_LAP = 0x78, SCORE_CLOCK = 0x74,
        POD_PROGRESS = 0xe0, POD_FLAGS = 0x60, POD_GROUND_NORMAL = 0x160,
        POD_GROUND_Z = 0x188, POD_VELOCITY_DIR = 0x1b8, POD_CONTACT_VELOCITY = 0x1d0 };
    uint32_t scores;
    if (uc_mem_read(uc, SCORES, &scores, sizeof(scores)) != UC_ERR_OK
        || !scores || scores > UINT32_MAX - SCORE_COUNT * SCORE_STRIDE) return;
    for (unsigned i = 0; i < SCORE_COUNT; ++i) {
        uint32_t record[SCORE_STRIDE / sizeof(uint32_t)], position[3], speed, progress;
        if (uc_mem_read(uc, scores + i * SCORE_STRIDE, record, sizeof(record)) != UC_ERR_OK) break;
        const uint32_t pod = record[SCORE_POD / 4];
        if (!pod || pod > UINT32_MAX - POD_CONTACT_VELOCITY - 6 * sizeof(uint32_t) || !(record[SCORE_FLAG / 4] & 3u)) continue;
        if (uc_mem_read(uc, pod + PLAYER_POSITION, position, sizeof(position)) != UC_ERR_OK
            || uc_mem_read(uc, pod + PLAYER_SPEED, &speed, sizeof(speed)) != UC_ERR_OK
            || uc_mem_read(uc, pod + POD_PROGRESS, &progress, sizeof(progress)) != UC_ERR_OK) continue;
        if (collision_replay_laps) {
            uint32_t flags[2], normal[3], ground_z, velocity[3], contact[6];
            if (uc_mem_read(uc, pod + POD_FLAGS, flags, sizeof(flags)) != UC_ERR_OK
                || uc_mem_read(uc, pod + POD_GROUND_NORMAL, normal, sizeof(normal)) != UC_ERR_OK
                || uc_mem_read(uc, pod + POD_GROUND_Z, &ground_z, sizeof(ground_z)) != UC_ERR_OK
                || uc_mem_read(uc, pod + POD_VELOCITY_DIR, velocity, sizeof(velocity)) != UC_ERR_OK
                || uc_mem_read(uc, pod + POD_CONTACT_VELOCITY, contact, sizeof(contact)) != UC_ERR_OK) {
                fprintf(report, "race_pose_contact_error frame=%u slot=%u\n", sample, i);
            } else {
                fprintf(report, "race_pose_contact frame=%u slot=%u flags=%08" PRIx32 "/%08" PRIx32
                    " normal=%08" PRIx32 "/%08" PRIx32 "/%08" PRIx32 " ground=%08" PRIx32
                    " velocity=%08" PRIx32 "/%08" PRIx32 "/%08" PRIx32
                    " wall=%08" PRIx32 "/%08" PRIx32 "/%08" PRIx32
                    " opponent=%08" PRIx32 "/%08" PRIx32 "/%08" PRIx32 "\n",
                    sample, i, flags[0], flags[1] & UINT32_C(0xffff), normal[0], normal[1], normal[2], ground_z,
                    velocity[0], velocity[1], velocity[2], contact[0], contact[1], contact[2],
                    contact[3], contact[4], contact[5]);
            }
        }
        fprintf(report, "race_pose frame=%u slot=%u kind=%08" PRIx32 " pos=%08" PRIx32 "/%08" PRIx32
            "/%08" PRIx32 " speed=%08" PRIx32 " lap=%u progress=%08" PRIx32 " clock=%08" PRIx32 "\n",
            sample, i, record[SCORE_ID / 4], position[0], position[1], position[2], speed,
            record[SCORE_CURRENT_LAP / 4], progress, record[SCORE_CLOCK / 4]);
    }
}

enum { SCORE_LAP = 0x78, POD_SPLINE_T = 0xb4, POD_LAP_PROGRESS = 0xe0, MAX_LAPS = 5 };

static struct {
    uint32_t number;
    int32_t last_lap;
    uint64_t previous_us;
    unsigned progress_bp;
} track_sample;

unsigned race_drive_boonta_frame(void)
{
    const unsigned presented = benchmark ? frame : track_sample.number;
    return presented ? presented + 1 : 0;
}

bool race_drive_before_start(void)
{
    return loading_race;
}

static unsigned prestart_pictures;

unsigned race_drive_prestart_pictures(void)
{
    return prestart_pictures;
}

unsigned race_drive_race_progress(void)
{
    return track_sample.number ? track_sample.progress_bp : 0;
}

int race_drive_race_lap(void)
{
    return track_sample.number ? track_sample.last_lap : 0;
}

unsigned race_drive_tick_cost_lap_window(void)
{
    if (!benchmark_tick_cost_laps || (track_sample.number & 15u)
        || (track_sample.last_lap != 1 && track_sample.last_lap != 2)) return 0;
    const unsigned progress = track_sample.progress_bp;
    if (progress >= 2500 && progress < 3500) return (unsigned)track_sample.last_lap;
    if (progress >= 6000 && progress < 8000) return 2 + (unsigned)track_sample.last_lap;
    if (track_sample.last_lap == 1 && progress >= 1000 && progress < 2000) return 5;
    if (track_sample.last_lap == 2 && progress >= 8000 && progress < 9000) return 6;
    return 0;
}

bool race_drive_late_mesh_window(void)
{
    return benchmark_auto_lap && track_sample.last_lap == 2
        && track_sample.progress_bp >= 6000 && track_sample.progress_bp < 8000;
}

#if VITA_GOG_COLLISION_LIVE
static void sample_collision_sector(void)
{
    if (!collision_sector_profile) return;
    const CollisionTickCounters now = collision_tick_counters();
    const CollisionTickCounters then = previous_collision;
    const unsigned ticks = collision_sector_ticks - previous_sector_ticks;
    previous_sector_ticks = collision_sector_ticks;
    previous_collision = now;
    if (!race_drive_late_mesh_window()) return;
    if (sector_count == sizeof(collision_sector) / sizeof(*collision_sector)) {
        ++sector_dropped;
        return;
    }
    const unsigned i = sector_count++;
    collision_sector[i].frame = track_sample.number;
    collision_sector[i].ticks = ticks;
    collision_sector[i].counters = (CollisionTickCounters){
        now.attempts - then.attempts, now.native - then.native, now.original - then.original,
        now.shadow - then.shadow, now.hits - then.hits, now.meshes - then.meshes,
        now.faces - then.faces, now.skipped - then.skipped};
}

static void report_collision_sector(void)
{
    if (!collision_sector_profile) return;
    for (unsigned i = 0; i < sector_count; ++i) {
        const CollisionTickCounters *n = &collision_sector[i].counters;
        fprintf(report, "collision_sector frame=%u ticks=%u candidates=%u native=%u fallback=%u shadow=%u"
            " hits=%u meshes=%u faces=%u skipped=%u\n",
            collision_sector[i].frame, collision_sector[i].ticks, n->attempts, n->native, n->original, n->shadow,
            n->hits, n->meshes, n->faces, n->skipped);
    }
    fprintf(report, "collision_sector_summary frames=%u dropped=%u\n", sector_count, sector_dropped);
}
#endif

#if VITA_GOG_RACE_PLAY
static struct {
    uint64_t at;
    int32_t screen;
} model_menu[768];
static unsigned model_menu_count;
static struct {
    uint64_t at;
    int32_t lap, node;
    unsigned progress, segment;
    bool valid;
} model_race[RACE_TRACK_GPU_FRAMES];

static void report_model_timing(void)
{
    for (unsigned i = 1; i < model_menu_count; ++i) {
        fprintf(report, "menu_frame=%u screen=%" PRId32 " previous_screen=%" PRId32
            " at_us=%" PRIu64 " elapsed_us=%" PRIu64 " reads=0 textures=0\n",
            i + 1, model_menu[i].screen, model_menu[i - 1].screen, model_menu[i].at,
            model_menu[i].at - model_menu[i - 1].at);
    }
    for (unsigned i = 0; i < RACE_TRACK_GPU_FRAMES; ++i) {
        const uint64_t now = model_race[i].at;
        const uint64_t interval = i ? now - model_race[i - 1].at : 0;
        fprintf(report, "drive_frame=%u at_us=%" PRIu64 " elapsed_us=%" PRIu64 "\n", i + 1, now, interval);
        if (model_race[i].valid) {
            fprintf(report, "race_track_sample=%u lap=%" PRId32 " progress_bp=%u node=%" PRId32
                " segment_bp=%u at_us=%" PRIu64 " frame_us=%" PRIu64 "\n",
                i + 1, model_race[i].lap, model_race[i].progress, model_race[i].node,
                model_race[i].segment, now, interval);
        }
    }
}
#endif

// Behaviour of the ground under the own pod (mesh + 4): byte 0 bits 1 and 2 switch the sky, byte 2 bits 0 and 1 set fog and far
// plane. The game looks once per tick (0x451a80), so a narrow mesh can be missed at low frame rates (09.88, point 11). Kept in
// memory until the end of the race, the middle of a long report is lost.
static struct {
    uint32_t sample, mesh, behaviour, sky, sky_image, screen_clear;  // flags of the sky node (+4), live and in CPU2's image
    uint16_t progress_bp, lap;
    float far_plane;
    uint8_t bits[2];
    int16_t fog, far;
} ground[1024];
static unsigned ground_count;
static float view_far;  // far plane of the last picture, before the port's own limit

static void trace_ground(uc_engine *uc, uint32_t pod)
{
    enum { POD_GROUND = 0x140, SKY_NODE = 0x00e287e0, SCREEN_CLEAR = 0x00e996e0, STEP_BP = 100 };
    if (track_sample.number == 1) ground_count = 0;
    if (ground_count == sizeof(ground) / sizeof(*ground)) return;
    uint32_t mesh = 0, behaviour = 0;
    uint8_t data[12] = {0};
    uint32_t node = 0, sky = 0, sky_image = 0, screen_clear = 0;
    if (uc_mem_read(uc, pod + POD_GROUND, &mesh, sizeof(mesh)) != UC_ERR_OK || !mesh
        || uc_mem_read(uc, mesh + 4, &behaviour, sizeof(behaviour)) != UC_ERR_OK) return;
    (void)uc_mem_read(uc, SCREEN_CLEAR, &screen_clear, 2);
    if (uc_mem_read(uc, SKY_NODE, &node, sizeof(node)) == UC_ERR_OK && node) {
        (void)uc_mem_read(uc, node + 4, &sky, sizeof(sky));
        const uint32_t *copy = frame_image_tracking ? frame_image_pointer(node + 4, sizeof(sky)) : NULL;
        sky_image = copy ? *copy : sky;
    }
    const typeof(*ground) *last = ground_count ? &ground[ground_count - 1] : NULL;
    if (last && last->behaviour == behaviour && last->sky == sky && last->sky_image == sky_image && last->screen_clear == screen_clear
        && last->progress_bp / STEP_BP == track_sample.progress_bp / STEP_BP) return;
    if (behaviour) (void)uc_mem_read(uc, behaviour, data, sizeof(data));
    ground[ground_count++] = (typeof(*ground)){.sample = track_sample.number, .mesh = mesh, .behaviour = behaviour,
        .progress_bp = (uint16_t)track_sample.progress_bp, .lap = (uint16_t)track_sample.last_lap, .sky = sky,
        .sky_image = sky_image, .screen_clear = screen_clear, .far_plane = view_far,
        .bits = {data[0], data[2]}, .fog = (int16_t)(data[6] | data[7] << 8), .far = (int16_t)(data[8] | data[9] << 8)};
}

void race_drive_report_ground(void)
{
    for (unsigned i = 0; i < ground_count; ++i)
        fprintf(report, "race_ground sample=%" PRIu32 " lap=%d progress_bp=%u mesh=%08" PRIx32 " behaviour=%08" PRIx32
            " bits=%02x,%02x fog=%d far=%d sky=%08" PRIx32 " sky_image=%08" PRIx32 " clear=%" PRIx32 " view_far=%.0f\n", ground[i].sample, (int16_t)ground[i].lap, ground[i].progress_bp,
            ground[i].mesh, ground[i].behaviour, ground[i].bits[0], ground[i].bits[1], ground[i].fog, ground[i].far,
            ground[i].sky, ground[i].sky_image, ground[i].screen_clear, (double)ground[i].far_plane);
    ground_count = 0;
}

static void report_race_progress(uc_engine *uc, uint32_t pod, uint32_t score)
{
    struct {
        float fraction, tangent_length;
        int32_t node;
    } segment;
    int32_t lap;
    float progress;
    const uint64_t now = sceKernelGetSystemTimeWide();
    const uint64_t interval = track_sample.previous_us == 0 ? 0 : now - track_sample.previous_us;
    track_sample.previous_us = now;
    ++track_sample.number;
#if VITA_GOG_RACE_PLAY
    trace_ground(uc, pod);
    const bool buffered = model_timing && track_sample.number <= RACE_TRACK_GPU_FRAMES;
    const unsigned index = track_sample.number - 1;
    if (buffered) model_race[index].at = now;
#endif
    if (uc_mem_read(uc, score + SCORE_LAP, &lap, sizeof(lap)) != UC_ERR_OK || lap < 0 || lap >= MAX_LAPS) {
        return;
    }
    if (lap != track_sample.last_lap) {
        track_sample.last_lap = lap;
        fprintf(report, "race_lap=%" PRId32 " frame=%" PRIu32 " at_us=%" PRIu64 "\n",
            lap + 1, track_sample.number, now);
#if VITA_GOG_RACE_PLAY
        if (!model_timing)
#endif
            fflush(report);
    }
    if (uc_mem_read(uc, pod + POD_LAP_PROGRESS, &progress, sizeof(progress)) != UC_ERR_OK
        || !(progress >= 0 && progress <= 1)
        || uc_mem_read(uc, pod + POD_SPLINE_T, &segment, sizeof(segment)) != UC_ERR_OK
        || !(segment.fraction >= 0 && segment.fraction <= 1) || segment.node < 0) {
        track_sample.progress_bp = 0;
        return;
    }
    track_sample.progress_bp = (unsigned)(progress * 10000.0f + 0.5f);
#if VITA_GOG_COLLISION_LIVE
    sample_collision_sector();
#endif
#if VITA_GOG_RACE_PLAY
    if (buffered) {
        model_race[index].lap = lap + 1;
        model_race[index].node = segment.node;
        model_race[index].progress = (unsigned)(progress * 10000.0f + 0.5f);
        model_race[index].segment = (unsigned)(segment.fraction * 10000.0f + 0.5f);
        model_race[index].valid = true;
        return;
    }
#endif
    const unsigned progress_bp = track_sample.progress_bp;
    const unsigned segment_bp = (unsigned)(segment.fraction * 10000.0f + 0.5f);
#if VITA_GOG_RACE_PLAY
    if (race_report_track(track_sample.number, lap + 1, progress_bp, segment.node, segment_bp, now, interval))
        return;
    if (!gog_diagnostics) {
        // 11.87: one line in 64 pictures, with the longest picture since the line before and how many took more than 40 ms.
        enum { SAMPLE_PICTURES = 64, SLOW_US = 40000 };
        static uint64_t longest;
        static unsigned slow;
        if (track_sample.number == 1) longest = slow = 0;
        if (interval > longest) longest = interval;
        slow += interval > SLOW_US;
        if (track_sample.number % SAMPLE_PICTURES) return;
        fprintf(report, "race_track_sample=%" PRIu32 " lap=%" PRId32 " progress_bp=%u node=%" PRId32 " segment_bp=%u at_us=%" PRIu64
            " frame_us=%" PRIu64 " longest_us=%" PRIu64 " slow=%u\n", track_sample.number, lap + 1, progress_bp, segment.node, segment_bp,
            now, interval, longest, slow);
        longest = slow = 0;
        return;
    }
#endif
    fprintf(report, "race_track_sample=%" PRIu32 " lap=%" PRId32 " progress_bp=%u node=%" PRId32
        " segment_bp=%u at_us=%" PRIu64 " frame_us=%" PRIu64 "\n",
        track_sample.number, lap + 1, progress_bp, segment.node, segment_bp, now, interval);
}

enum { HANGAR = 0x0050c454, MENU_SCREEN = 8 };

int32_t race_drive_menu_screen(uc_engine *uc)
{
    uint32_t object;
    int32_t screen;
    return uc_mem_read(uc, HANGAR, &object, sizeof(object)) == UC_ERR_OK && object
        && uc_mem_read(uc, object + MENU_SCREEN, &screen, sizeof(screen)) == UC_ERR_OK ? screen : -1;
}

// The start counts as load 1 (on_race_load) and loads the menu; from load 2 on a load is a course until its first picture.
int32_t race_drive_first_menu_screen(uc_engine *uc)
{
    return (loading_race && race_load_count != 1) || !race_load_count || racing_pod(uc, NULL) ? -1 : race_drive_menu_screen(uc);
}

// 18. Dezember diagnostic (Punkte 27 und 43, marker menu-scene-test holding "17" or "16"): the scene of a newly unlocked racer (17,
// only after the first win on a course) and the winner scene (16, end of a league) opened from the race menu (3), where racer and
// course are chosen. The game changes the screen itself with swrObjHang_SetMenuState (0x454d40: hangar object, screen); it is called
// behind the flip like the music stream. Nothing is unlocked or saved.
uint32_t race_drive_menu_scene_request(uc_engine *uc, uint32_t args[2])
{
    enum { SET_MENU_STATE = 0x00454d40, CALM_PICTURES = 60 };
    static int wanted = -1;
    static unsigned calm;
    if (wanted < 0) {
        wanted = 0;
        FILE *marker = fopen("ux0:/data/SW_RACER/menu-scene-test.txt", "r");
        if (marker) {
            if (fscanf(marker, "%d", &wanted) != 1 || (wanted != 16 && wanted != 17)) wanted = 0;
            fclose(marker);
            sceIoRemove("ux0:/data/SW_RACER/menu-scene-test.txt");
            fprintf(report, "menu_scene_test=%d\n", wanted);
        }
    }
    if (!wanted || loading_race || race_drive_menu_screen(uc) != HANGAR_MAIN_MENU) {
        calm = 0;
        return 0;
    }
    uint32_t object;
    if (++calm < CALM_PICTURES || uc_mem_read(uc, HANGAR, &object, sizeof(object)) != UC_ERR_OK || !object) return 0;
    args[0] = object;
    args[1] = (uint32_t)wanted;
    fprintf(report, "menu_scene_open screen=%d\n", wanted);
    wanted = 0;
    return SET_MENU_STATE;
}

// 18. Dezember diagnostic (Punkt 55, marker dust-test holding "R G B A", default 203 203 204 75 = the grey of Executioner): the
// ground dust of the engine effects only comes above speed 200 (swrRace_SpawnGroundDustKick 0x46fd60), the autopilot drives
// 148 to 182. During the race the port spawns one cloud every second picture itself, as the game does (swrObjToss spawn 0x47bc40:
// engine matrix of the own pod at +0x1310 / +0x12d0, R, G, B, A, 0.2 s, flags), behind the flip. After a few clouds it logs the
// cloud model (world_renderer_describe_model) and then the draw states of its textures (win32_draw_watch_textures).
// Marker ground-dust-off (18. Dezember, user: compare without dust, only the engine heat): the same textures are found once per race
// and their draws left out (win32_draw_hide_watched); with dust-test the synthetic clouds are spawned but not drawn.
// 11.02 (Punkt 55, user's choice of 18. Dezember): in the normal game the clouds' textures are found in every race (the Toss pool
// only holds ground dust: its spawn 0x47bc40 has the one caller 0x470498 in swrRace_SpawnGroundDustKick) and drawn without depth
// writes and with the brightness as coverage, a soft veil instead of hard grey wedges. Markers dust-depth-on and dust-soft-off
// bring back the PC's drawing for comparisons; dust-watch logs the model and the draws as 10.98 to 11.01 did.
uint32_t race_drive_dust_request(uc_engine *uc, uint32_t args[8], unsigned *count)
{
    enum { SPAWN_TOSS = 0x0047bc40, ENGINE_LEFT = 0x1310, ENGINE_RIGHT = 0x12d0, SCORE_POD = 0x84, POD_FLAGS = 0x60,
        LOCAL_RACER = 0x20, JUDGE_FLAGS = 8, EVENT_MANAGERS = 0x004bfec0, TOSS_TAG = 0x546f7373, TOSS_MODEL = 0x78 };
    static int armed = -1;
    static unsigned color[4] = {203, 203, 204, 75}, pictures, spawned, described_load, cleared_load;
    static bool hide, watch, diagnose;
    if (armed < 0) {
        armed = 0;
        hide = sceIoRemove("ux0:/data/SW_RACER/ground-dust-off.txt") >= 0;
        if (hide) fputs("ground_dust=off\n", report);
        // Opt-in markers of 11.00 and 11.01: a leftover file changes nothing.
        sceIoRemove("ux0:/data/SW_RACER/dust-soft.txt");
        sceIoRemove("ux0:/data/SW_RACER/dust-depth-off.txt");
        const bool soft = sceIoRemove("ux0:/data/SW_RACER/dust-soft-off.txt") < 0;
        const bool depth_off = sceIoRemove("ux0:/data/SW_RACER/dust-depth-on.txt") < 0;
        fprintf(report, "dust_soft=%s dust_depth_write=%s\n", soft ? "on" : "off", depth_off ? "off" : "on");
        win32_draw_soften_watched(soft);
        win32_draw_watched_depth_off(depth_off);
        // 10.98: marker dust-watch logs the clouds' model and their draws (the game's own dust, e.g. Executioner).
        diagnose = sceIoRemove("ux0:/data/SW_RACER/dust-watch.txt") >= 0;
        if (diagnose) fputs("dust_watch=on\n", report);
        win32_draw_log_watched(diagnose);
        watch = hide || soft || depth_off || diagnose;
        win32_draw_hide_watched(hide);
        FILE *marker = fopen("ux0:/data/SW_RACER/dust-test.txt", "r");
        if (marker) {
            unsigned value[4];
            if (fscanf(marker, "%u %u %u %u", &value[0], &value[1], &value[2], &value[3]) == 4)
                memcpy(color, value, sizeof(color));
            fclose(marker);
            sceIoRemove("ux0:/data/SW_RACER/dust-test.txt");
            armed = 1;
            fprintf(report, "dust_test color=%u,%u,%u,%u\n", color[0], color[1], color[2], color[3]);
            diagnose = true;
            win32_draw_log_watched(true);
        }
    }
    if ((!armed && !watch) || loading_race) return 0;
    // A new race: the textures of the last one may have been freed and their addresses taken by others.
    if (cleared_load != race_load_count) {
        cleared_load = race_load_count;
        win32_draw_watch_textures(NULL, 0);
    }
    const uint32_t judge = postrace_judge(uc);
    uint32_t state = 0, score = 0, pod = 0, flags = 0;
    if (!judge || uc_mem_read(uc, judge + JUDGE_FLAGS, &state, sizeof(state)) != UC_ERR_OK || (state & 0xf) != 1
        || uc_mem_read(uc, LOCAL_SCORE, &score, sizeof(score)) != UC_ERR_OK || !score
        || uc_mem_read(uc, score + SCORE_POD, &pod, sizeof(pod)) != UC_ERR_OK || !pod
        || uc_mem_read(uc, pod + POD_FLAGS, &flags, sizeof(flags)) != UC_ERR_OK || !(flags & LOCAL_RACER)) {
        // 10.96: the dust-test run of 10.94 spawned no cloud; this line shows which test held it back.
        static unsigned waits;
        if (diagnose && ++waits % 600 == 1 && waits < 12000)
            fprintf(report, "dust_request_wait judge=%08" PRIx32 " state=%" PRIx32 " score=%08" PRIx32 " pod=%08" PRIx32
                " flags=%" PRIx32 " load=%u\n", judge, state, score, pod, flags, race_load_count);
        return 0;
    }
    ++pictures;
#if VITA_GOG_WORLD_CULL
    if (described_load != race_load_count && pictures % 60 == 0 && (watch || spawned >= 8)) {
        uint32_t list = 0, manager = 0, entry[5] = {0}, node = 0;
        for (unsigned i = 0; uc_mem_read(uc, EVENT_MANAGERS, &list, sizeof(list)) == UC_ERR_OK && list && i < 16; ++i) {
            if (uc_mem_read(uc, list + 4 * i, &manager, sizeof(manager)) != UC_ERR_OK || !manager
                || uc_mem_read(uc, manager, entry, sizeof(entry)) != UC_ERR_OK) break;
            if (entry[0] == TOSS_TAG) break;
            entry[0] = 0;
        }
        // 10.98: the first cloud of the pool may be free (no model, 10.97); the first one with a model counts.
        for (uint32_t i = 0; entry[0] == TOSS_TAG && entry[4] && !node && i < entry[2] && i < 64 && entry[3] && entry[3] < 4096; ++i)
            uc_mem_read(uc, entry[4] + i * entry[3] + TOSS_MODEL, &node, sizeof(node));
        uint32_t textures[8];
        unsigned texture_count = 0;
        const unsigned meshes = node ? world_renderer_describe_model(diagnose ? report : NULL, node, textures, &texture_count, 8) : 0;
        if (diagnose || texture_count)
            fprintf(report, "dust_test_model tosses=%u size=%u node=%08" PRIx32 " meshes=%u textures=%u load=%u\n", entry[2],
                entry[3], node, meshes, texture_count, race_load_count);
        win32_draw_watch_textures(textures, texture_count);
        // The pool's clouds may not have a model before the first one was spawned: then again 60 pictures later.
        if (texture_count) described_load = race_load_count;
    }
#endif
    if (!armed || pictures % 2) return 0;
    if (!spawned) fprintf(report, "dust_test_spawn pod=%08" PRIx32 " load=%u\n", pod, race_load_count);
    args[0] = pod + ((spawned & 1) ? ENGINE_RIGHT : ENGINE_LEFT);
    args[1] = color[0];
    args[2] = color[1];
    args[3] = color[2];
    args[4] = color[3];
    args[5] = 0x3e4ccccd;  // 0.2f
    args[6] = 0;
    ++spawned;
    *count = 7;
    return SPAWN_TOSS;
}

// 10.26: the 2D menu (main menu, racer roster, settings) is up and takes directions as arrow keys, see menu_message in win32_window.c.
// Not while a dialog runs its own loop (0x414655): that one fetches no messages, the stick keeps the joystick path there.
bool race_drive_menu_gui(uc_engine *uc)
{
    enum { MODAL_DIALOG = 0x004d87b0 };
    uint32_t modal;
    return !menu_dpad_cursor && !(input && input->drive_override) && race_drive_menu_screen(uc) == HANGAR_SPLASH
        && uc_mem_read(uc, MODAL_DIALOG, &modal, sizeof(modal)) == UC_ERR_OK && !modal && !racing_pod(uc, NULL);
}

// One line for each step in the 2D menu, in the normal game as well: the page, the element with the focus and the one that holds the
// mouse after the key is up again (has to be 0). Key 0: another page or dialog has come up.
void race_drive_report_menu(uc_engine *uc, uint32_t key)
{
    enum { PAGE_STACK = 0x004d8110, PAGE_DEPTH = 0x004d87a4, MOUSE_CAPTURE = 0x004d8790, FOCUSED_ELEMENT = 0x004d8794,
        OPEN_DIALOG = 0x004d87b4, ELEMENT_ID = 0x1c };
    static uint32_t last_page, last_dialog;
    uint32_t depth = 0, page = 0, page_id = 0, dialog = 0, focus = 0, focus_id = 0, capture = 0;
    if (!report || uc_mem_read(uc, PAGE_DEPTH, &depth, sizeof(depth)) != UC_ERR_OK || depth > 20
        || uc_mem_read(uc, PAGE_STACK + depth * sizeof(page), &page, sizeof(page)) != UC_ERR_OK
        || uc_mem_read(uc, OPEN_DIALOG, &dialog, sizeof(dialog)) != UC_ERR_OK) return;
    uc_mem_read(uc, FOCUSED_ELEMENT, &focus, sizeof(focus));
    if (!key && ((page == last_page && dialog == last_dialog) || !focus)) return;
    last_page = page;
    last_dialog = dialog;
    uc_mem_read(uc, MOUSE_CAPTURE, &capture, sizeof(capture));
    if (page) uc_mem_read(uc, page + ELEMENT_ID, &page_id, sizeof(page_id));
    if (focus) uc_mem_read(uc, focus + ELEMENT_ID, &focus_id, sizeof(focus_id));
    fprintf(report, "menu_key=%02" PRIx32 " page=%" PRIx32 " focus_id=%" PRIx32 " capture=%" PRIx32 " focus=%u dialog=%u at_us=%" PRIu64 "\n",
        key, page_id, focus_id, capture, focus != 0, dialog != 0, sceKernelGetSystemTimeWide());
}

static void report_manual_finish(uc_engine *uc, uint32_t score)
{
    if (!gog_isolated_saves || gog_headless_benchmark || manual_finish_reported
        || !score || track_sample.last_lap != (postrace_one_lap ? 0 : 2)) return;
    enum { SCORE_FLAGS = 8, SCORE_FINISHED = 2, SCORE_POSITION = 0x5c, SCORE_LAP_TIMES = 0x60 };
    uint32_t flags, position;
    struct {
        float laps[MAX_LAPS], total;
    } times;
    if (uc_mem_read(uc, score + SCORE_FLAGS, &flags, sizeof(flags)) != UC_ERR_OK || !(flags & SCORE_FINISHED)
        || uc_mem_read(uc, score + SCORE_POSITION, &position, sizeof(position)) != UC_ERR_OK
        || uc_mem_read(uc, score + SCORE_LAP_TIMES, &times, sizeof(times)) != UC_ERR_OK) return;
    manual_finish_reported = true;
    fprintf(report, "race_manual_finished frame=%" PRIu32 " at_us=%" PRIu64
        " position=%u total_s=%.6f lap1_s=%.6f lap2_s=%.6f lap3_s=%.6f\n",
        track_sample.number, track_sample.previous_us, position & 0xffffu,
        (double)times.total, (double)times.laps[0], (double)times.laps[1], (double)times.laps[2]);
    vita_audio_report(report, track_sample.number);
    fflush(report);
}

static void trace_postrace(uc_engine *uc, int32_t screen, bool driving)
{
    if (!postrace_trace) return;
    if (postrace_one_lap && screen == HANGAR_SELECT_TRACK) {
        uint32_t hangar;
        const uint8_t laps = 1;
        if (uc_mem_read(uc, HANGAR, &hangar, sizeof(hangar)) == UC_ERR_OK && hangar)
            uc_mem_write(uc, hangar + 0x8f, &laps, sizeof(laps));
    }
    static unsigned seen_load;
    if (driving && seen_load != race_load_count) {
        const uint32_t judge = postrace_judge(uc);
        uint32_t laps;
        if (judge && uc_mem_read(uc, judge + 0x1c8, &laps, sizeof(laps)) == UC_ERR_OK) {
            seen_load = race_load_count;
            fprintf(report, "postrace_config load=%u judge=%08" PRIx32 " laps=%" PRIu32 "\n",
                seen_load, judge, laps);
            fflush(report);
        }
    }
    if (!manual_finish_reported) return;
    if (capture_graphics && (screen == HANGAR_RESULTS || screen == HANGAR_SELECT_VEHICLE)) {
        static unsigned last_picture;
        const unsigned picture = 9000 + race_load_count * 10 + (unsigned)screen;
        if (picture != last_picture) {
            last_picture = next_graphics_capture = picture;
            fprintf(report, "postrace_capture_requested id=%u screen=%" PRId32 " load=%u\n",
                picture, screen, race_load_count);
        }
    }
    const uint64_t now = sceKernelGetSystemTimeWide();
    const uint32_t judge = postrace_judge(uc);
    struct {
        uint32_t flags;
        float timer;
    } state = {0};
    uint32_t keys[2] = {0}, press = 0, release = 0, triggered = 0, results = 0, sweep = 0, sweep_end = 0;
    double delta = 0;
    SceCtrlData pad = {0};
    if (judge) {
        uc_mem_read(uc, judge + 8, &state, sizeof(state));
        uc_mem_read(uc, judge + 0x130, &sweep, sizeof(sweep));
        uc_mem_read(uc, judge + 0x154, &sweep_end, sizeof(sweep_end));
    }
    uc_mem_read(uc, 0x00e98eb0, keys, sizeof(keys));
    uc_mem_read(uc, 0x004d6b40, &press, sizeof(press));
    uc_mem_read(uc, 0x004d6b4c, &release, sizeof(release));
    uc_mem_read(uc, 0x004c5294, &triggered, sizeof(triggered));
    uc_mem_read(uc, 0x004d789c, &results, sizeof(results));
    uc_mem_read(uc, 0x00e22a40, &delta, sizeof(delta));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    static uint32_t last_flags = UINT32_MAX, last_pad;
    static int32_t last_screen = -1;
    static uint64_t last_sample;
    if (screen == last_screen && state.flags == last_flags && pad.buttons == last_pad
        && (screen != HANGAR_MAIN_MENU || now - last_sample < UINT64_C(4000000))) return;
    last_flags = state.flags;
    last_pad = pad.buttons;
    last_screen = screen;
    last_sample = now;
    fprintf(report, "postrace at_us=%" PRIu64 " screen=%" PRId32 " judge=%08" PRIx32
        " flags=%08" PRIx32 " time=%.4f delta=%.5f sweep=%08" PRIx32 " sweep_end=%" PRIu32
        " pad=%08" PRIx32 " keys=%08" PRIx32 "/%08" PRIx32
        " press=%" PRIu32 " release=%" PRIu32 " triggered=%" PRIu32 " results=%" PRIu32
        " drive=%u\n",
        now, screen, judge, state.flags, (double)state.timer, delta, sweep, sweep_end,
        pad.buttons, keys[0], keys[1], press, release, triggered, results, input->drive_override);
    fflush(report);
}

static void report_main_menu_focus(uc_engine *uc, int32_t screen)
{
    enum { UI_HOVER = 0x004d878c, UI_FOCUS = 0x004d8794, CONTROL_BOUNDS = 0x24 };
    static uint32_t previous;
    if (screen != 1) {
        previous = 0;
        return;
    }
    uint32_t focus;
    const bool mouse = uc_mem_read(uc, UI_HOVER, &focus, sizeof(focus)) == UC_ERR_OK && focus;
    if (!mouse && uc_mem_read(uc, UI_FOCUS, &focus, sizeof(focus)) != UC_ERR_OK) return;
    int32_t bounds[4];
    if (!focus || focus == previous || focus > UINT32_MAX - CONTROL_BOUNDS - sizeof(bounds)
        || uc_mem_read(uc, focus + CONTROL_BOUNDS, bounds, sizeof(bounds)) != UC_ERR_OK) return;
    previous = focus;
    fprintf(report, "menu_focus=%08" PRIx32 " screen=1 x=%" PRId32 " y=%" PRId32
        " right=%" PRId32 " bottom=%" PRId32 " source=%s at_us=%" PRIu64 "\n", focus, bounds[0], bounds[1], bounds[2],
        bounds[3], mouse ? "mouse" : "keyboard", sceKernelGetSystemTimeWide());
}

// 11.57 (wish of the user): the version, small, at the bottom left of the main menu. It is one entry in the text list the game draws and
// empties with every picture (450100, filled by 4503e0; the captions of the menu's buttons go the same way). Written after the flip, when
// the list is empty, as plain data: no call into the game. The page comes first in the next picture (415400), its entries follow this one.
// Only with the main menu on top, not on its other pages; anything unexpected: no line. Marker version-line holding 1 to 5: the look,
// version-line-off: none. Tests only, marker version-line-text: another text for one start, for example the name of the next release.
#if VITA_GOG_RELEASE
#define VERSION_LINE_TEXT VITA_GOG_RELEASE_NAME
#else
#define VERSION_LINE_TEXT VITA_GOG_BUILD_VERSION
#endif
enum { VERSION_LOOKS = 5 };
static unsigned version_line = 4;  // 11.58, the user's choice of 28 December: small and white
static char version_text[40] = VERSION_LINE_TEXT;
_Static_assert(sizeof(VERSION_LINE_TEXT) <= sizeof(version_text), "the version line is short");

#if !VITA_GOG_RELEASE
static const char *read_version_text(void)
{
    static const char path[] = "ux0:/data/SW_RACER/version-line-text.txt";
    FILE *request = fopen(path, "rb");
    if (!request) return "none";
    char line[sizeof(version_text) + 2] = "";
    const size_t bytes = fread(line, 1, sizeof(line) - 1, request);
    fclose(request);
    const size_t length = strcspn(line, "\r\n");
    bool valid = length && length < sizeof(version_text) && strlen(line) == bytes;
    for (size_t i = 0; i < length; ++i) valid = valid && line[i] >= ' ' && line[i] < '~';  // ~ starts a code of the game's texts
    if (sceIoRemove(path) < 0) return "stays";
    if (!valid) return "invalid";
    memcpy(version_text, line, length);
    version_text[length] = 0;
    return "read";
}
#endif

static void configure_version_line(FILE *log)
{
    static const char path[] = "ux0:/data/SW_RACER/version-line.txt";
    const char *marker = "none", *text_marker = "none";
#if !VITA_GOG_RELEASE
    text_marker = read_version_text();
#endif
    FILE *request = fopen(path, "rb");
    if (request) {
        const int look = fgetc(request) - '0', end = fgetc(request);
        fclose(request);
        const bool valid = look >= 1 && look <= VERSION_LOOKS && (end == '\n' || end == '\r' || end == EOF);
        if (valid) version_line = (unsigned)look;
        marker = sceIoRemove(path) < 0 ? "stays" : valid ? "read" : "invalid";
    }
    if (sceIoRemove("ux0:/data/SW_RACER/version-line-off.txt") >= 0) version_line = 0;
    fprintf(log, "version_line=%u marker=%s text=%s text_marker=%s\n", version_line, marker, version_text, text_marker);
}

// 11.70 (Punkt 66, the user's decision of 28 December): the award ceremony (screen 16, 33 s) can be skipped like the other scenes
// between the menus. The original has the way for it: a new press of confirm or cancel sets the time left to 0, and the next picture
// ends the scene as it ends by itself (43d497). Only it asks for a player whose name begins with DBG. The port sets the same 0 after
// the picture with the press. The game sets both flags for new presses only, so a button held since the race does nothing; and not
// before the ceremony is in view, so a press from the loading time does not end it unseen. Marker award-skip-off: as the original.
static bool award_skip_off;

static void skip_award_ceremony(uc_engine *uc, int32_t screen)
{
    enum { PRESSED = 0x4d6b44, TIME_LEFT = 0x50c0d8, FADE = 0x50c944, IN_VIEW = 0 };  // PRESSED: cancel, then confirm
    if (award_skip_off || screen != HANGAR_AWARD) return;
    uint32_t pressed[2];
    int32_t fade;
    float left;
    if (uc_mem_read(uc, PRESSED, pressed, sizeof(pressed)) != UC_ERR_OK || !(pressed[0] | pressed[1])
        || uc_mem_read(uc, FADE, &fade, sizeof(fade)) != UC_ERR_OK || fade != IN_VIEW
        || uc_mem_read(uc, TIME_LEFT, &left, sizeof(left)) != UC_ERR_OK || !(left > 0.0f)) return;
    const float over = 0.0f;
    const bool set = uc_mem_write(uc, TIME_LEFT, &over, sizeof(over)) == UC_ERR_OK;
    fprintf(report, "award_ceremony=%s button=%s seconds_left=%.1f\n", set ? "skipped" : "write_failed", pressed[1] ? "confirm" : "cancel",
        (double)left);
}

static void draw_version_line(uc_engine *uc, int32_t screen, bool driving)
{
    enum { PAGE_STACK = 0x4d8110, PAGE_DEPTH = 0x4d87a4, PAGE_LIMIT = 20, PAGE_ID = 0x1c, MAIN_MENU_PAGE = 0xb,
        MODAL_DIALOG = 0x4d87b0, OPEN_DIALOG = 0x4d87b4,
        ENTRY_COUNT = 0x50c750, ENTRY_TEXT = 0xe2c380, ENTRY_XY = 0xe34860, ENTRY_COLOR = 0xe2b480, ENTRY_CLIP = 0xe2be80,
        CODES = 5, ENTRY_BYTES = CODES + sizeof(version_text) };
    // ~f4: the smallest font with letters, ~f0 the next one; ~F: the same at half the size, placed in 640 x 480 instead of 320 x 240
    // (42ecd6, 42dc12; ~F4 is what the menu's copyright line uses); ~s: with a shadow. All end on the same line.
    static const struct {
        char codes[CODES + 1];
        int16_t xy[2];
        uint8_t color[4];
    } looks[VERSION_LOOKS] = {
        {"~f4~s", {5, 222}, {255, 255, 255, 176}},
        {"~f4~s", {5, 222}, {50, 255, 255, 255}},  // the colour of the menu's captions
        {"~f0~s", {5, 222}, {255, 255, 255, 176}},
        {"~F0~s", {10, 447}, {255, 255, 255, 176}},
        {"~F4~s", {10, 449}, {255, 255, 255, 176}},
    };
    _Static_assert(ENTRY_BYTES <= 128, "an entry of the game's text list holds 128 bytes");
    static bool drawn, refused;
    if (!version_line || driving || screen != HANGAR_SPLASH || !*version_text) return;
    uint32_t depth, page, id, modal, dialog, entries;
    if (uc_mem_read(uc, PAGE_DEPTH, &depth, sizeof(depth)) != UC_ERR_OK || depth > PAGE_LIMIT
        || uc_mem_read(uc, PAGE_STACK + depth * sizeof(page), &page, sizeof(page)) != UC_ERR_OK || !page
        || uc_mem_read(uc, page + PAGE_ID, &id, sizeof(id)) != UC_ERR_OK || id != MAIN_MENU_PAGE
        || uc_mem_read(uc, MODAL_DIALOG, &modal, sizeof(modal)) != UC_ERR_OK || modal
        || uc_mem_read(uc, OPEN_DIALOG, &dialog, sizeof(dialog)) != UC_ERR_OK || dialog
        || uc_mem_read(uc, ENTRY_COUNT, &entries, sizeof(entries)) != UC_ERR_OK) return;
    if (entries) {
        if (!refused) fprintf(report, "version_line_refused entries=%" PRIu32 "\n", entries);
        refused = true;
        return;
    }
    char *const text = race_tick_mapped_write(ENTRY_TEXT, ENTRY_BYTES);
    void *const position = race_tick_mapped_write(ENTRY_XY, sizeof(looks[0].xy));
    void *const color = race_tick_mapped_write(ENTRY_COLOR, sizeof(looks[0].color));
    uint32_t *const clip = race_tick_mapped_write(ENTRY_CLIP, sizeof(*clip));
    uint32_t *const count = race_tick_mapped_write(ENTRY_COUNT, sizeof(*count));
    if (!text || !position || !color || !clip || !count) return;
    memcpy(text, looks[version_line - 1].codes, CODES);
    memcpy(text + CODES, version_text, sizeof(version_text));
    if (looks[version_line - 1].codes[2] == '0' && font_pages_dash())  // 11.62: the hyphen of this font looks like a dot
        for (char *c = text + CODES; *c; ++c) if (*c == '-') *c = FONT_PAGES_DASH;
    memcpy(position, looks[version_line - 1].xy, sizeof(looks[0].xy));
    memcpy(color, looks[version_line - 1].color, sizeof(looks[0].color));
    *clip = 0;
    *count = 1;
    if (!drawn) fprintf(report, "version_line_drawn look=%u at_us=%" PRIu64 "\n", version_line, sceKernelGetSystemTimeWide());
    drawn = true;
}

static void report_visible_input_state(uc_engine *uc, int32_t screen, bool driving)
{
    if (!gog_isolated_saves || gog_headless_benchmark) return;
    static int32_t previous_screen = -1, previous_pick = -1, previous_pause = -1, previous_choice = -1;
    static unsigned previous_venue = UINT32_MAX;
    if (!driving && (screen == 9 || screen == 12 || screen == 13)) {
        uint32_t hangar;
        int32_t pick;
        uint8_t venue[2];
        if (uc_mem_read(uc, HANGAR, &hangar, sizeof(hangar)) == UC_ERR_OK && hangar
            && uc_mem_read(uc, 0x00e295d0, &pick, sizeof(pick)) == UC_ERR_OK
            && uc_mem_read(uc, hangar + 0x5d, venue, sizeof(venue)) == UC_ERR_OK) {
            const unsigned packed = venue[0] | (unsigned)venue[1] << 8;
            if (screen != previous_screen || pick != previous_pick || packed != previous_venue) {
                fprintf(report, "visible_menu screen=%" PRId32 " index=%" PRId32 " planet=%u track=%u\n",
                    screen, pick, venue[1], venue[0]);
                fprintf(report, "visible_menu_time screen=%" PRId32 " index=%" PRId32 " at_us=%" PRIu64 "\n",
                    screen, pick, sceKernelGetSystemTimeWide());
                previous_pick = pick;
                previous_venue = packed;
                fflush(report);
            }
        }
    }
    previous_screen = screen;
    if (driving) {
        int32_t pause, choice;
        if (uc_mem_read(uc, 0x0050c5f0, &pause, sizeof(pause)) == UC_ERR_OK
            && uc_mem_read(uc, 0x0050c04c, &choice, sizeof(choice)) == UC_ERR_OK
            && (pause != previous_pause || (pause && choice != previous_choice))) {
            fprintf(report, "visible_pause state=%" PRId32 " choice=%" PRId32 "\n", pause, choice);
            previous_pause = pause;
            previous_choice = choice;
            fflush(report);
        }
    } else {
        previous_pause = previous_choice = -1;
    }
}

#if VITA_GOG_AUTO_MENU_TEST
static bool headless_track_seen;

static bool choose_boonta(uc_engine *uc, int32_t screen);

static void script_menu(uc_engine *uc, int32_t screen)
{
    static int32_t previous = -1, vehicle = -1, track = -1;
    static unsigned displayed, track_visits;
    static uint64_t menu_started;
    static uint8_t previous_choice = UINT8_MAX;
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (!menu_started) menu_started = now;
    if (now - menu_started > UINT64_C(560000000)) {
        fputs("drive_result=menu_script_timeout\n", report);
        headless_done = true;
        uc_emu_stop(uc);
        return;
    }
    enum { SELECTION = 0x00e295d0, SELECT_VEHICLE = 9, SELECT_PLANET = 12, SELECT_TRACK = 13 };
    if (previous != screen) {
        if (screen == SELECT_TRACK) ++track_visits;
        track = -1;
        displayed = 0;
    }
    ++displayed;
    if (capture_graphics && ((screen == 1 && displayed == 12) || (screen == 3 && displayed == 10)
            || (screen == SELECT_VEHICLE && (displayed == 17 || displayed == 35 || displayed == 55))
            || (screen == SELECT_PLANET && displayed == 8))) {
        next_graphics_capture = (unsigned)screen * 100 + displayed + 1;
    }
    uint32_t buttons = 0;
    if (screen == 1) {
        const unsigned step = menu_focus_test && displayed >= 33 && displayed <= 41 ? displayed - 16 : displayed;
        const unsigned hold = menu_focus_test ? 3 : 1;
        if (step >= 17 && step < 17 + hold) buttons = SCE_CTRL_DOWN;
        if (step >= 23 && step < 23 + hold) buttons = SCE_CTRL_UP;
        if (displayed >= (menu_navigation_test ? 65u : 30u) && displayed % 16 < 4) buttons = SCE_CTRL_CROSS;
    } else if (screen == 3) {
        if (displayed >= 17 && displayed % 16 < 4) buttons = SCE_CTRL_CROSS;
    } else if (screen == SELECT_VEHICLE) {
        if (displayed == 26) buttons = SCE_CTRL_RIGHT;
        if (displayed == 48) buttons = SCE_CTRL_LEFT;
        if (displayed >= (menu_navigation_test ? 96u : 67u) && displayed % 16 < 4) buttons = SCE_CTRL_CROSS;
    } else if (screen == SELECT_PLANET) {
        const unsigned confirm = menu_navigation_test ? 60 : 12;
        if (menu_navigation_test && track_visits == 0) {
            if (displayed == 13) buttons = SCE_CTRL_LEFT;
            if (displayed == 24) buttons = SCE_CTRL_RIGHT;
            if (displayed == 35) buttons = SCE_CTRL_UP;
            if (displayed == 46) buttons = SCE_CTRL_DOWN;
        }
        if (displayed >= confirm && displayed % 12 < 4) buttons = SCE_CTRL_CROSS;
    } else if (screen == SELECT_TRACK) {
        if (displayed == 17) buttons = SCE_CTRL_RIGHT;
        if (displayed == 26) buttons = SCE_CTRL_LEFT;
        if (displayed >= 38 && displayed % 16 < 4)
            buttons = track_visits == 1 ? SCE_CTRL_CIRCLE : SCE_CTRL_CROSS;
    }
    if (screen == SELECT_PLANET || screen == SELECT_TRACK) {
        int32_t selected;
        if (uc_mem_read(uc, SELECTION, &selected, sizeof(selected)) == UC_ERR_OK && selected != track) {
            fprintf(report, "menu_track=%" PRId32 " previous=%" PRId32 " screen=%" PRId32 " visit=%u at_us=%" PRIu64 "\n",
                selected, track, screen, track_visits, now);
            track = selected;
        }
    }
    if (screen == SELECT_VEHICLE) {
        int32_t selected;
        if (uc_mem_read(uc, SELECTION, &selected, sizeof(selected)) == UC_ERR_OK && selected != vehicle) {
            fprintf(report, "menu_vehicle=%" PRId32 " previous=%" PRId32 " at_us=%" PRIu64 "\n",
                selected, vehicle, sceKernelGetSystemTimeWide());
            vehicle = selected;
        }
    }
    uint32_t hangar;
    uint8_t choice;
    const uint32_t choice_offset = screen == SELECT_TRACK ? 0x5d : 0x5f;
    if ((screen == 1 || screen == 3 || screen == SELECT_TRACK)
        && uc_mem_read(uc, HANGAR, &hangar, sizeof(hangar)) == UC_ERR_OK && hangar
        && uc_mem_read(uc, hangar + choice_offset, &choice, sizeof(choice)) == UC_ERR_OK
        && (previous != screen || choice != previous_choice)) {
        fprintf(report, "menu_choice=%u screen=%" PRId32 " seq=%u at_us=%" PRIu64 "\n",
            choice, screen, displayed, now);
        previous_choice = choice;
    }
    if (screen == SELECT_TRACK && buttons == SCE_CTRL_CROSS) choose_boonta(uc, screen);
    if (buttons != input->menu_script_buttons) {
        if (screen == SELECT_TRACK && buttons == SCE_CTRL_CROSS) track_confirm_us = now;
        fprintf(report, "menu_script_input=%08" PRIx32 " screen=%" PRId32 " seq=%u at_us=%" PRIu64 "\n",
            buttons, screen, displayed, sceKernelGetSystemTimeWide());
    }
    input->menu_script_buttons = buttons;
    input->menu_script_lx = 128;
    input->menu_script_active = true;
    previous = screen;
}

static bool choose_boonta(uc_engine *uc, int32_t screen)
{
    enum { SELECT_CIRCUIT = 12, SELECT_TRACK = 13, HANGAR_TRACK = 0x5d };
    if (screen != SELECT_CIRCUIT && screen != SELECT_TRACK) return true;
    static int32_t recorded_screen = -1;
    uint32_t object;
    uint8_t selection[2];
    const uint8_t selected = benchmark_course_index >= 0 ? (uint8_t)benchmark_course_index
        : ando_probe == MON_GAZZA ? 16 : ando_probe && ando_probe != ANDO_BOONTA ? 2 : 0;
    const uint8_t course[] = {selected, 0};
    if (uc_mem_read(uc, HANGAR, &object, sizeof(object)) != UC_ERR_OK || !object
        || uc_mem_read(uc, object + HANGAR_TRACK, selection, sizeof(selection)) != UC_ERR_OK
        || (memcmp(selection, course, sizeof(selection)) != 0
            && uc_mem_write(uc, object + HANGAR_TRACK, course, sizeof(course)) != UC_ERR_OK)) return false;
    if (screen == SELECT_TRACK) headless_track_seen = true;
    if (recorded_screen != screen) {
        recorded_screen = screen;
        fprintf(report, "benchmark_boonta_menu=%" PRId32 " track_before=%u circuit_before=%u\n",
            screen, selection[0], selection[1]);
    }
    return true;
}
#endif
#endif
#if VITA_GOG_HUD_CAPTURE
unsigned race_drive_capture_frame(void)
{
    const unsigned next = frame + 1;
    return input && input->drive_override && (next == 12 || next == 22 || next == 40) ? next : 0;
}
#endif
#if VITA_GOG_GEOMETRY_BUDGET
static unsigned world_calls;
#endif
#if VITA_GOG_BUDGET_PROFILE
static uint64_t first_graphics_us, first_win32_us;
#endif

#if VITA_GOG_MINIMUM_DETAILS || VITA_GOG_RACE_PLAY
enum { VIDEO_SETTINGS = 0x00ec86a0 };

typedef struct {
    uint32_t reflections, z_effects, dynamic_lighting, vsync, lens_flare, engine_exhaust;
    uint32_t textures, model_detail, draw_distance;
} VideoSettings;

#if VITA_GOG_RACE_PLAY
static VideoSettings saved_video_settings, current_video_settings;
static bool video_override_active, writing_saved_video;

#if VITA_GOG_WORLD_CULL
void race_drive_replay_distance(float factor)
{
    replay_distance_factor = factor;
}

void race_drive_replay_world_clip(bool trace, bool guest_clip)
{
    replay_world_clip_trace = trace;
    replay_guest_clip = guest_clip;
}

bool race_drive_backbuffer_color(uc_engine *uc, uint32_t *rgb)
{
    if (race_load_count < 2 || (!input->drive_override && !race_camera_frame(uc))) return false;
#if VITA_GOG_WORLD_CULL
    if (catalog_photo_load && race_load_count == catalog_photo_load && !catalog_photo_requested) {
        catalog_photo_requested = true;
        next_graphics_capture = 9104;
    }
#endif
    // stdDisplay_BackBufferFill receives the low byte of each guest channel.
    uint16_t color[3];
    if (uc_mem_read(uc, 0x00e229a8, color, sizeof(color)) != UC_ERR_OK) return false;
    *rgb = (uint32_t)(color[0] & 255) << 16 | (uint32_t)(color[1] & 255) << 8 | (color[2] & 255);
    return true;
}

static bool world_view_log;
// 09.97: the native track and pods also draw the camera flight, the countdown and the picture behind the times after the finish.
// Until then those went over the old path (Ando 78 instead of about 25 ms for the scene). Set with every picture, see race_tick_present.
// CPU2 does not draw the camera flight yet (marker prestart-parallel, 09.99): pictures with white opponents and missing rocks.
static bool outside_race_scene, outside_race_old, prestart_parallel;
static bool outside_race_pods;  // 10.16: the fast pods there as well; marker outside-race-original: original pods as in 10.02 to 10.15

void race_drive_world_view(uc_engine *uc, uint32_t viewport)
{
    uint32_t score;
    if (loading_race && race_load_count >= 2) race_view_load = race_load_count;
    if (!race_load_count || (!input->drive_override && !racing_pod(uc, &score) && !outside_race_scene)) {
        if (world_view_log) fprintf(report, "world_view_skip frame=%u reason=not_racing\n", track_sample.number);
        return;
    }

    enum { CAMERA_REF = 0x00df7f2c, CAMERA_FRUSTUM = 0x48, VIEWPORT_FAR = 0x144 };
    uint32_t camera, frustum_address;
    ClipFrustum frustum;
    uint32_t distance;
    const uint32_t setting = VIDEO_SETTINGS + offsetof(VideoSettings, draw_distance);
    if (uc_mem_read(uc, CAMERA_REF, &camera, sizeof(camera)) != UC_ERR_OK || !camera
        || uc_mem_read(uc, camera + CAMERA_FRUSTUM, &frustum_address, sizeof(frustum_address)) != UC_ERR_OK
        || !frustum_address || uc_mem_read(uc, frustum_address, &frustum, sizeof(frustum)) != UC_ERR_OK
        || uc_mem_read(uc, setting, &distance, sizeof(distance)) != UC_ERR_OK
        || !isfinite(frustum.far_y) || frustum.far_y <= frustum.near_y) {
        if (world_view_log) fprintf(report, "world_view_skip frame=%u reason=camera far=%.3f near=%.3f\n",
            track_sample.number, (double)frustum.far_y, (double)frustum.near_y);
        return;
    }

    // The GOG camera has already applied its own draw-distance multiplier.
    const float scale = distance == 1 ? 0.40f : distance == 3 ? 1.50f : 1.0f;
    // The viewport retains its own camera-manager setting even when the
    // shared rasterizer frustum has no active far plane.
    float camera_far = frustum.far_y, viewport_far = -1.0f;
    if (viewport && uc_mem_read(uc, viewport + VIEWPORT_FAR, &viewport_far, sizeof(viewport_far)) == UC_ERR_OK
        && isfinite(viewport_far) && viewport_far > frustum.near_y) camera_far = viewport_far;
    uint32_t matrix[12], hash = 0;
    if (uc_mem_read(uc, camera + 8, matrix, sizeof(matrix)) == UC_ERR_OK) {
        hash = UINT32_C(2166136261);
        for (unsigned i = 0; i < 12; ++i) hash = (hash ^ matrix[i]) * UINT32_C(16777619);
    }
    const float nominal = camera_far / scale;
    view_far = nominal;
    float factor = replay_distance_factor > 0 ? replay_distance_factor
        : replay_guest_clip ? 1.0f : view_distance_factors[view_distance];
    if (view_distance == VIEW_FOG && !(replay_distance_factor > 0) && !replay_guest_clip) {
        // rdFace_ConfigureFogStartEnd (0x409380) stores the distances, fogEnd = start + 0.7 × (far − start). Fog is on while
        // the scene faces carry the fog flag (rdModel3_SetFogFlags) and GameSettingFlags has no fog-disabled bit.
        enum { FOG_START = 0x00ec8578, FOG_END = 0x00ec857c, FACE_FLAGS = 0x00df7f18, GAME_SETTING_FLAGS = 0x00e996dc };
        float fog[2];
        uint32_t face_flags, settings;
        if (uc_mem_read(uc, FOG_START, fog, sizeof(fog)) == UC_ERR_OK
            && uc_mem_read(uc, FACE_FLAGS, &face_flags, sizeof(face_flags)) == UC_ERR_OK
            && uc_mem_read(uc, GAME_SETTING_FLAGS, &settings, sizeof(settings)) == UC_ERR_OK
            && (face_flags & 0x100) && !(settings & 0x40) && isfinite(fog[0]) && isfinite(fog[1])
            && fog[0] > 0.0f && fog[1] > fog[0] && fog[1] < nominal) {
            // One percent beyond the end: what lies there is fog colour only, also with rounding in the fog stage.
            factor = fog[1] * 1.01f / nominal;
            if (factor > 1.0f) factor = 1.0f;
        }
    }
    const char *mode = replay_distance_factor > 0 ? (factor < 0.5f ? "short" : "medium")
        : replay_guest_clip ? "guest_clip" : view_distance_names[view_distance];
    if (replay_world_clip_trace || replay_distance_factor > 0) {
        fprintf(report, "boonta_world_clip camera=%08" PRIx32 " setting=%" PRIu32
            " viewport_far=%.3f guest_far=%.3f guest_far_enabled=%u host_factor=%.2f host_far=%.3f\n",
            hash, distance, (double)camera_far, (double)frustum.far_y, frustum.far_enabled != 0,
            (double)factor, factor < 1.0f ? (double)(nominal * factor) : 0.0);
    }
    if (world_view_log)
        fprintf(report, "world_view frame=%u viewport=%08" PRIx32 " viewport_far=%.3f guest_far=%.3f far_enabled=%u"
            " setting=%" PRIu32 " nominal=%.3f\n", track_sample.number, viewport, viewport ? (double)viewport_far : -1.0,
            (double)frustum.far_y, frustum.far_enabled != 0, distance, (double)nominal);
    if (ando_photo() && next_graphics_capture >= 8801 && next_graphics_capture <= 8804)
        fprintf(report, "ando_photo_camera id=%u hash=%08" PRIx32 " viewport=%08" PRIx32 " far=%.3f\n",
            next_graphics_capture, hash, viewport, (double)(nominal * factor));
    world_cull_view_begin(race_load_count, mode, nominal, factor, frustum.near_y, hash);
    world_renderer_original_pods(outside_race_scene && !outside_race_pods, outside_race_scene);
}
#endif

static bool write_video_settings(uc_engine *uc, const VideoSettings *video)
{
    if (uc_mem_write(uc, VIDEO_SETTINGS, video, sizeof(*video)) == UC_ERR_OK) return true;
    fputs("video_settings_error=write\n", report);
    uc_emu_stop(uc);
    return false;
}

static void on_write_video_settings(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)size;
    (void)user;
    // Keep the race-only override out of the guest's video.cfg writer.
    if (address == 0x00408880) {
        if (video_override_active) writing_saved_video = write_video_settings(uc, &saved_video_settings);
    } else if (writing_saved_video) {
        writing_saved_video = false;
        write_video_settings(uc, &current_video_settings);
    }
}
#endif

static void print_video_settings(const char *stage, const VideoSettings *video)
{
    fprintf(report, "video_settings=%s reflections=%" PRIu32 " z_effects=%" PRIu32
        " dynamic_lighting=%" PRIu32 " vsync=%" PRIu32 " lens_flare=%" PRIu32 " engine_exhaust=%" PRIu32
        " textures=%" PRIu32 " model_detail=%" PRIu32 " draw_distance=%" PRIu32 "\n",
        stage, video->reflections, video->z_effects, video->dynamic_lighting, video->vsync, video->lens_flare,
        video->engine_exhaust, video->textures, video->model_detail, video->draw_distance);
}

static bool read_video_settings(uc_engine *uc, VideoSettings *video)
{
    if (uc_mem_read(uc, VIDEO_SETTINGS, video, sizeof(*video)) == UC_ERR_OK) return true;
    fputs("video_settings_error=read\n", report);
    uc_emu_stop(uc);
    return false;
}

static bool apply_video_profile(uc_engine *uc)
{
    VideoSettings video;
    if (!read_video_settings(uc, &video)) return false;
    print_video_settings("load", &video);
#if VITA_GOG_RACE_PLAY
    if (video_profile == VIDEO_GUEST) return true;
    if (!video_override_active) saved_video_settings = video;
    current_video_settings = (VideoSettings){
        .textures = race_texture_high ? 2 : 1, .model_detail = race_model_detail ? 3 : 1,  // the game only asks for 1 (0x476237); else fine cockpit with the driver
        .reflections = race_reflections, .z_effects = race_z_effects, .dynamic_lighting = race_dynamic_lighting,
        // The option only scales the far plane the game derives its fog from (0x483590); step 1 = 0.4 fits „Kurz“, the fog
        // belongs to step 2 = 1.0 as „Voll“ does.
        .draw_distance = video_profile == VIDEO_MINIMUM && !win32_draw_fog_reported() ? 1 : 2,
        .lens_flare = !race_lens_flare_off && (race_lens_flare || video_profile == VIDEO_MINIMUM
            || video_profile == VIDEO_MINIMUM_DISTANCE_2_FLARE || video_profile == VIDEO_MINIMUM_EFFECTS),
        .engine_exhaust = !race_exhaust_off && (race_exhaust || video_profile == VIDEO_MINIMUM || video_profile == VIDEO_MINIMUM_EFFECTS),
    };
    if (video_profile == VIDEO_GOG_ORIGINAL) {
        current_video_settings = (VideoSettings){.reflections = 1, .lens_flare = 1, .engine_exhaust = 1,
            .textures = 1, .model_detail = 3, .draw_distance = 2};
    }
    video_override_active = write_video_settings(uc, &current_video_settings);
    if (video_override_active) print_video_settings(video_profile == VIDEO_GOG_ORIGINAL ? "gog-original" : "minimum",
        &current_video_settings);
    return video_override_active;
#else
    const uint32_t distance = 1;
    video = (VideoSettings){.textures = 1, .model_detail = 1, .draw_distance = distance};
    if (uc_mem_write(uc, VIDEO_SETTINGS, &video, sizeof(video)) == UC_ERR_OK) {
        print_video_settings("minimum", &video);
        return true;
    }
    fputs("video_settings_error=write\n", report);
    uc_emu_stop(uc);
    return false;
#endif
}

static void on_race_load(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
#if VITA_GOG_RACE_PLAY
    if (!race_tick_scene_tail_join()) {
        fputs("race_scene_parallel_tail_error=course_change\n", report);
        uc_emu_stop(uc);
        return;
    }
#endif
    (void)address;
    (void)size;
    (void)unused;
#if VITA_GOG_RACE_PLAY
    race_load_at = sceKernelGetSystemTimeWide();
    fprintf(report, "race_load_index=%u at_us=%" PRIu64 "\n", ++race_load_count, race_load_at);
    prestart_pictures = 0;
#if VITA_GOG_WORLD_CULL
    if (catalog_probe) {
        catalog_course_generation = 0;
        catalog_steer_at = 0;
        catalog_steer_seen = false;
        catalog_photo_requested = false;
        input->catalog_probe_pad = false;
        fprintf(report, "catalog_race_load load=%u at_us=%" PRIu64 "\n", race_load_count, sceKernelGetSystemTimeWide());
    }
#endif
    gpu_timing_jit_load(report, race_load_count);
    manual_finish_reported = false;
    if (visible_route_courses) {
        visible_route_started = false;
        visible_route_since = 0;
        visible_autopilot_pod = 0;
        input->drive_override = false;
    }
    sector_capture_done = 0;
    if (retained_models || retained_track || retained_racer_model || retained_planet_model) static_track_reset_meshes();
    race_tick_track_generation();
#endif
    if (!apply_video_profile(uc)) return;
#if VITA_GOG_RACE_PLAY
#if VITA_GOG_WORLD_CULL
    // The global pair may still describe the previous race here.
    const uint64_t retiring = catalog_probe ? sceKernelGetSystemTimeWide() : 0;
    world_renderer_track_unload();
    if (retiring) fprintf(report, "catalog_race_retire load=%u us=%" PRIu64 "\n", race_load_count,
        sceKernelGetSystemTimeWide() - retiring);
    if (course_probe_current_load() && race_load_count > COURSE_PROBE_FIRST_LOAD) {
        char line[80];
        snprintf(line, sizeof(line), "course_probe_old_generation_released load=%u\n", race_load_count - 1);
        course_probe_note(line);
    }
    atomic_store_explicit(&course_probe_load, 0, memory_order_release);
    world_renderer_select_course(UINT32_MAX, UINT32_MAX, false, false);
#endif
    race_loading_screen = race_drive_menu_screen(uc);
    loading_race = true;
    race_tick_hangar_suspend();
    if (scripted_menu) fprintf(report, "menu_race_load_at_us=%" PRIu64 "\n", sceKernelGetSystemTimeWide());
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_AUTO_MENU_TEST
    if (gog_headless_benchmark && headless_track_seen) {
        if ((replay_requested() || fixed_start_clock) && !replay_clock_active) {
            const uint32_t seed = UINT32_C(0x02750250);
            const uint8_t initialized = 1;
            if (uc_mem_write(uc, REPLAY_RNG, &seed, sizeof(seed)) != UC_ERR_OK
                || uc_mem_write(uc, REPLAY_RNG_INITIALIZED, &initialized, sizeof(initialized)) != UC_ERR_OK) {
                fputs("benchmark_error=seeded_load\n", report);
                uc_emu_stop(uc);
                return;
            }
            fprintf(report, "replay_load=seeded seed=%08" PRIx32 "\n", seed);
        }
        input->menu_test_started = 0;
        fputs("benchmark_menu_confirmed=track_load\n", report);
    }
#endif
    fflush(report);
}

#if VITA_GOG_RACE_PLAY
static void reset_preview_model(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    uint32_t sp, slot;
    // swrModel_LoadModelIntoScene publishes the Racer preview in scene slot 15.
    if (uc_reg_read(uc, UC_X86_REG_ESP, &sp) == UC_ERR_OK
        && uc_mem_read(uc, sp + 12, &slot, sizeof(slot)) == UC_ERR_OK && slot == 15) static_track_reset_meshes();
}
#endif

#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
static void on_course_probe_selection(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!course_probe_current_load() || race_load_count == COURSE_PROBE_FIRST_LOAD) return;
    if (course_switch_sweep ? course_probe_frame_ready != race_load_count - 1
        : atomic_load_explicit(&course_probe_drawn, memory_order_acquire) != race_load_count - 1) return;
    // swrObjHang_StartRace is already running on its normal Restart Race stack.
    // Its last read of this selection indexes the original 12-byte course table.
    uint32_t hangar;
    uint8_t previous;
    const unsigned step = race_load_count - COURSE_PROBE_FIRST_LOAD;
    const uint8_t expected = course_probe_order[step - 1];
    const uint8_t course = course_probe_order[step];
    if (uc_reg_read(uc, UC_X86_REG_ESI, &hangar) != UC_ERR_OK || !hangar
        || uc_mem_read(uc, hangar + 0x5d, &previous, sizeof(previous)) != UC_ERR_OK || previous != expected
        || uc_mem_write(uc, hangar + 0x5d, &course, sizeof(course)) != UC_ERR_OK) {
        course_probe_note("course_probe_selection_failed\n");
        return;
    }
    char line[100];
    snprintf(line, sizeof(line), "course_probe_loader=original_restart load=%u selection=%u->%u\n",
        race_load_count, (unsigned)previous, (unsigned)course);
    course_probe_note(line);
}

static void on_course_published(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (race_load_count < 2) return;
    uint32_t course[2];
    if (uc_mem_read(uc, 0x0050ca8c, course, sizeof(course)) != UC_ERR_OK) return;
    fprintf(report, "race_course_published load=%u planet=%" PRIu32 " track=%" PRIu32 " at_us=%" PRIu64 "\n",
        race_load_count, course[0], course[1], sceKernelGetSystemTimeWide());
    catalog_course_generation = race_load_count;
    world_renderer_select_course(course[0], course[1], video_profile != VIDEO_GUEST && video_profile != VIDEO_GOG_ORIGINAL,
        view_distance != VIEW_FULL || !full_reference);
    if (course_probe_current_load()) {
        char line[120];
        snprintf(line, sizeof(line), "course_probe_published load=%u planet=%" PRIu32 " track=%" PRIu32 "\n",
            race_load_count, course[0], course[1]);
        course_probe_note(line);
        atomic_store_explicit(&course_probe_load, race_load_count, memory_order_release);
    }
}

// swrObjJdge_InitTrack has returned from SpawnRacers. Intro rendering still
// has to finish material and animation bindings for some track meshes.
static void on_catalog_model_loaded(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!loading_race || race_load_count < 2 || catalog_course_generation != race_load_count) return;
    uint32_t judge, root, registered;
    if (uc_reg_read(uc, UC_X86_REG_EDI, &judge) != UC_ERR_OK || !judge || judge > UINT32_MAX - 0x34
        || uc_mem_read(uc, judge + 0x30, &root, sizeof(root)) != UC_ERR_OK || !root
        || uc_mem_read(uc, 0x00e287ec, &registered, sizeof(registered)) != UC_ERR_OK || registered != root) return;
    fprintf(report, "catalog_model_loaded load=%u root=%08" PRIx32 " at_us=%" PRIu64 "\n",
        race_load_count, root, sceKernelGetSystemTimeWide());
}

static void on_prerelease_tick_check(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)uc;
    (void)size;
    (void)unused;
    if (!loading_race || !prerelease_checks.countdown_started || prerelease_checks.load != race_load_count) return;
    if (address == INITIAL_GUEST_TICK) ++prerelease_checks.ticks;
    else if (address == INITIAL_GUEST_RAY) ++prerelease_checks.rays;
    else if (address == INITIAL_GUEST_SPLINE) ++prerelease_checks.splines;
}

// The judge has entered the actual start countdown after the intro and
// original setup passes. Build once while the pod is still held at the grid.
static void on_catalog_countdown(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!loading_race || race_load_count < 2 || catalog_course_generation != race_load_count
        || catalog_countdown_generation == race_load_count) return;
    uint32_t judge, root, registered;
    float remaining;
    if (uc_reg_read(uc, UC_X86_REG_ESI, &judge) != UC_ERR_OK || !judge || judge > UINT32_MAX - 0x34
        || uc_mem_read(uc, judge + 0x0c, &remaining, sizeof(remaining)) != UC_ERR_OK
        || !(remaining > 0.0f && remaining <= 2.5f)
        || uc_mem_read(uc, judge + 0x30, &root, sizeof(root)) != UC_ERR_OK || !root
        || uc_mem_read(uc, 0x00e287ec, &registered, sizeof(registered)) != UC_ERR_OK || registered != root) return;
    catalog_countdown_generation = race_load_count;
    const uint64_t began = sceKernelGetSystemTimeWide();
    if (profile_initial_tick_checks) {
        memset(&prerelease_checks, 0, sizeof(prerelease_checks));
        prerelease_checks.load = race_load_count;
        prerelease_checks.countdown_started = began;
    }
    if (catalog_early) world_renderer_preload_track(race_load_count, root);
    race_tick_scene_world_preload(race_load_count);
    fprintf(report, "catalog_race_ready load=%u root=%08" PRIx32 " at_us=%" PRIu64 " total_us=%" PRIu64
        " countdown=%.6f\n", race_load_count, root, began, sceKernelGetSystemTimeWide() - began, (double)remaining);
}
#endif

static bool install_race_load(uc_engine *uc)
{
    const uint8_t original[] = {0x83, 0xec, 0x40, 0x53, 0x55};
    uint8_t actual[sizeof(original)];
    uc_hook hook;
    if (uc_mem_read(uc, GOG_RACE_LOAD, actual, sizeof(actual)) != UC_ERR_OK
        || memcmp(actual, original, sizeof(actual))
        || uc_hook_add(uc, &hook, UC_HOOK_CODE, on_race_load, NULL, GOG_RACE_LOAD, GOG_RACE_LOAD) != UC_ERR_OK)
        return false;
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
    // Both course globals are valid at the return from the guest setter.
    static const uint8_t setter_return[] = {0x89, 0x0d, 0x90, 0xca, 0x50, 0x00, 0xc3};
    uint8_t setter_code[sizeof(setter_return)];
    if (catalog_probe) {
        static const uint8_t ready_code[] = {0x83, 0xc4, 0x08, 0xe8, 0xbc, 0x0f, 0xfc, 0xff};
        uint8_t live[sizeof(ready_code)];
        if (uc_mem_read(uc, 0x00466dac, live, sizeof(live)) != UC_ERR_OK || memcmp(live, ready_code, sizeof(live))
            || uc_hook_add(uc, &hook, UC_HOOK_CODE, on_catalog_model_loaded, NULL, 0x00466dac, 0x00466dac) != UC_ERR_OK)
            return false;
    }
    if (catalog_early || catalog_probe || race_tick_scene_world_marker_pending()) {
        static const uint8_t expected[] = {0xd9, 0x46, 0x0c, 0xdc, 0x25, 0x40, 0x2a, 0xe2, 0x00};
        uint8_t countdown[sizeof(expected)];
        if (uc_mem_read(uc, 0x0045e623, countdown, sizeof(countdown)) != UC_ERR_OK
            || memcmp(countdown, expected, sizeof(countdown))
            || uc_hook_add(uc, &hook, UC_HOOK_CODE, on_catalog_countdown, NULL, 0x0045e623, 0x0045e623) != UC_ERR_OK) {
            if (catalog_probe) return false;
            catalog_early = false;
            fputs("catalog_preload=active_fallback reason=countdown_hook\n", report);
        } else if (catalog_early && !catalog_probe) {
            fputs("catalog_preload=countdown input=player\n", report);
        }
    }
    if (profile_initial_tick_checks) {
        const uint32_t entry[] = {INITIAL_GUEST_TICK, INITIAL_GUEST_RAY, INITIAL_GUEST_SPLINE};
        for (unsigned i = 0; i < sizeof(entry) / sizeof(*entry); ++i) {
            if (uc_hook_add(uc, &hook, UC_HOOK_CODE, on_prerelease_tick_check, NULL, entry[i], entry[i]) != UC_ERR_OK) {
                fputs("race_initial_checks_error=prerelease_hook\n", report);
                return false;
            }
        }
    }
    if (course_switch_probe) {
        static const uint8_t selection_code[] = {0x0f, 0xbe, 0x4e, 0x5d};
        uint8_t live[sizeof(selection_code)];
        if (uc_mem_read(uc, 0x0045b409, live, sizeof(live)) != UC_ERR_OK || memcmp(live, selection_code, sizeof(live))
            || uc_hook_add(uc, &hook, UC_HOOK_CODE, on_course_probe_selection, NULL, 0x0045b409, 0x0045b409) != UC_ERR_OK)
            return false;
    }
    return uc_mem_read(uc, 0x00463ffd, setter_code, sizeof(setter_code)) == UC_ERR_OK
        && !memcmp(setter_code, setter_return, sizeof(setter_code))
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_course_published, NULL, 0x00464003, 0x00464003) == UC_ERR_OK;
#else
    return true;
#endif
}
#endif

#if VITA_GOG_FRAME_PHASES
typedef struct {
    uint64_t start, elapsed;
    unsigned depth, calls;
} PhaseTimer;

static PhaseTimer simulation, simulation_events, world, face_list;
#if VITA_GOG_RACE_HUD
static PhaseTimer viewport_render;
#endif
static uint64_t world_face_list_us;
#if VITA_GOG_WORLD_PROFILE
static PhaseTimer scene_setup, traversal, mesh_group, model_submit, draw_mesh;
static uint64_t group_mesh_us, traversal_mesh_us, submit_mesh_us, submit_face_list_us;
#endif

typedef struct {
    uint32_t address;
    uint8_t size, instruction[5];
    PhaseTimer *timer;
    bool enter;
} PhaseHook;

static void measure_phase(uc_engine *uc, uint64_t address, uint32_t size, void *data)
{
    (void)uc;
    (void)address;
    (void)size;
    if (!input->drive_override) {
        return;
    }
    const PhaseHook *hook = data;
    PhaseTimer *timer = hook->timer;
    if (hook->enter) {
        if (timer->depth++ == 0) {
            timer->start = sceKernelGetProcessTimeWide();
        }
    } else if (timer->depth && --timer->depth == 0) {
        const uint64_t elapsed = sceKernelGetProcessTimeWide() - timer->start;
        timer->elapsed += elapsed;
        timer->calls++;
        if (timer == &face_list && world.depth) {
            world_face_list_us += elapsed;
        }
#if VITA_GOG_WORLD_PROFILE
        if (timer == &draw_mesh) {
            if (mesh_group.depth) {
                group_mesh_us += elapsed;
            }
            if (traversal.depth) {
                traversal_mesh_us += elapsed;
            }
            if (model_submit.depth) {
                submit_mesh_us += elapsed;
            }
        }
        if (timer == &face_list && model_submit.depth) {
            submit_face_list_us += elapsed;
        }
#endif
    }
}

static bool install_frame_phases(uc_engine *uc)
{
    static PhaseHook hooks[] = {
        {0x00445991, 5, {0xe8, 0x8a, 0x0f, 0xfe, 0xff}, &simulation, true},
        {0x00445a05, 4, {0x66, 0x83, 0xfe, 0x02}, &simulation, false},
        {0x004459e5, 5, {0xe8, 0xc6, 0xaf, 0, 0}, &simulation_events, true},
        {0x004459ea, 5, {0xe8, 0xd1, 0x16, 0xfe, 0xff}, &simulation_events, false},
        {0x0044db70, 4, {0x8b, 0x44, 0x24, 0x04}, &world, true},
        {0x0044de05, 1, {0xc3}, &world, false},
        {0x0048df30, 3, {0x55, 0x8b, 0xec}, &face_list, true},
        {0x0048e491, 1, {0xc3}, &face_list, false},
#if VITA_GOG_RACE_HUD
        {0x00483cb0, 1, {0x51}, &viewport_render, true},
        {0x00483fb8, 1, {0xc3}, &viewport_render, false},
#endif
#if VITA_GOG_WORLD_PROFILE
        {0x0044dd58, 5, {0xe8, 0xe3, 0xdd, 0xff, 0xff}, &scene_setup, true},
        {0x0044dd5d, 5, {0xa1, 0xc0, 0xc6, 0x50, 0}, &scene_setup, false},
        {0x0044dd93, 5, {0xe8, 0x28, 0xfa, 0xff, 0xff}, &traversal, true},
        {0x0044dd98, 5, {0x8b, 0x0d, 0xe0, 0x74, 0xe3}, &traversal, false},
        {0x0044ca00, 3, {0x83, 0xec, 0x1c}, &mesh_group, true},
        {0x0044cea2, 1, {0xc3}, &mesh_group, false},
        {0x0044ddee, 5, {0xe8, 0x8d, 0x2e, 0x04, 0}, &model_submit, true},
        {0x0044ddf3, 4, {0x8b, 0x4c, 0x24, 0x24}, &model_submit, false},
        {0x0048f210, 3, {0x55, 0x8b, 0xec}, &draw_mesh, true},
        {0x0048f280, 1, {0xc3}, &draw_mesh, false},
        {0x0048f6fd, 1, {0xc3}, &draw_mesh, false},
#endif
    };
    for (unsigned i = 0; i < sizeof(hooks) / sizeof(hooks[0]); ++i) {
        PhaseHook *phase = &hooks[i];
        uc_hook hook;
        uint8_t actual[sizeof(phase->instruction)];
        if (uc_mem_read(uc, phase->address, actual, phase->size) != UC_ERR_OK
            || memcmp(actual, phase->instruction, phase->size) != 0
            || uc_hook_add(uc, &hook, UC_HOOK_CODE, measure_phase, phase, phase->address, phase->address) != UC_ERR_OK) {
            fprintf(report, "frame_phases_hook_error=%08" PRIx32 "\n", phase->address);
            return false;
        }
    }
    return true;
}

static void report_frame_phases(bool write_report)
{
    if (!write_report) {
        simulation = simulation_events = world = face_list = (PhaseTimer){0};
        world_face_list_us = 0;
#if VITA_GOG_RACE_HUD
        viewport_render = (PhaseTimer){0};
#endif
#if VITA_GOG_WORLD_PROFILE
        scene_setup = traversal = mesh_group = model_submit = draw_mesh = (PhaseTimer){0};
        group_mesh_us = traversal_mesh_us = submit_mesh_us = submit_face_list_us = 0;
#endif
        return;
    }
#if VITA_GOG_RACE_HUD
    fprintf(report, "hud_phase=%u render_us=%" PRIu64 " calls=%u open=%u\n",
        frame, viewport_render.elapsed, viewport_render.calls, viewport_render.depth);
    viewport_render = (PhaseTimer){0};
#endif
    fprintf(report, "frame_phases=%u sim_us=%" PRIu64 " events_f2_us=%" PRIu64
        " world_us=%" PRIu64 " face_list_us=%" PRIu64 " world_face_list_us=%" PRIu64
        " calls=%u/%u/%u/%u open=%u/%u/%u/%u\n",
        frame, simulation.elapsed, simulation_events.elapsed, world.elapsed, face_list.elapsed,
        world_face_list_us, simulation.calls, simulation_events.calls, world.calls, face_list.calls,
        simulation.depth, simulation_events.depth, world.depth, face_list.depth);
    simulation = simulation_events = world = face_list = (PhaseTimer){0};
    world_face_list_us = 0;
#if VITA_GOG_WORLD_PROFILE
    fprintf(report, "world_profile=%u setup_us=%" PRIu64 " traversal_us=%" PRIu64 " group_us=%" PRIu64
        " model_submit_us=%" PRIu64 " mesh_us=%" PRIu64 " group_mesh_us=%" PRIu64
        " traversal_mesh_us=%" PRIu64 " submit_mesh_us=%" PRIu64 " submit_face_list_us=%" PRIu64
        " groups=%u meshes=%u open=%u/%u/%u/%u/%u\n", frame, scene_setup.elapsed, traversal.elapsed,
        mesh_group.elapsed, model_submit.elapsed, draw_mesh.elapsed, group_mesh_us, traversal_mesh_us,
        submit_mesh_us, submit_face_list_us, mesh_group.calls, draw_mesh.calls,
        scene_setup.depth, traversal.depth, mesh_group.depth, model_submit.depth, draw_mesh.depth);
    scene_setup = traversal = mesh_group = model_submit = draw_mesh = (PhaseTimer){0};
    group_mesh_us = traversal_mesh_us = submit_mesh_us = submit_face_list_us = 0;
#endif
}

#if VITA_GOG_RACE_SCENE
void race_drive_scene_finished(void)
{
    PhaseHook completion = {.timer = &world};
    measure_phase(NULL, 0, 0, &completion);
}
#endif
#if VITA_GOG_RACE_LIST
void race_drive_list_phase(bool entering)
{
    PhaseHook phase = {.timer = &face_list, .enter = entering};
    measure_phase(NULL, 0, 0, &phase);
}
#endif
#if VITA_GOG_RACE_HUD
void race_drive_scene_started(void)
{
    PhaseHook entry = {.timer = &world, .enter = true};
    measure_phase(NULL, 0, 0, &entry);
#if VITA_GOG_GEOMETRY_BUDGET
    ++world_calls;
#endif
}

void race_drive_hud_finished(void)
{
    PhaseHook completion = {.timer = &viewport_render};
    measure_phase(NULL, 0, 0, &completion);
}
#endif
#endif

#if VITA_GOG_GEOMETRY_BUDGET
enum {
    FRAME_TIMER = 0x00480618, TIMER_DELTA = 0x00e22a40, TIMER_FLOAT_DELTA = 0x00e22a50,
    TIMER_TICKS = 0x00e22a30, TIMER_TOTAL = 0x00e22a38,
    WORLD_DRAW_CALL = 0x00483b8d, WORLD_DRAW = 0x0044db70,
    SCENE_GATE = 0x1200e000, SCENE_MODE = 0x1200f000, PAGE = 4096,
};

static const double measurement_step = 0.1f;

#if VITA_GOG_RACE_PLAY
static void on_replay_grid(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    const uint32_t milliseconds = REPLAY_TIME_BASE;
    uint32_t seed;
    if (uc_mem_read(uc, REPLAY_RNG, &seed, sizeof(seed)) != UC_ERR_OK
        || uc_mem_write(uc, SYSTEM_TIME_MS, &milliseconds, sizeof(milliseconds)) != UC_ERR_OK) {
        fputs("benchmark_error=seeded_grid\n", report);
        uc_emu_stop(uc);
        return;
    }
    replay_ticks = 0;
    replay_clock_active = true;
    if (fixed_start_clock) fprintf(report, "replay_start_clock=synthetic calls=%" PRIu32 " step_ms=8\n", replay_start_clock_calls);
    fprintf(report, "replay_grid=seeded seed=%08" PRIx32 " clock=%u\n", seed, milliseconds);
}
#endif

static bool set_world_bypass(uc_engine *uc, bool bypass)
{
    const uint8_t mode = bypass;
    if (uc_mem_write(uc, SCENE_MODE, &mode, sizeof(mode)) == UC_ERR_OK) {
        return true;
    }
    fputs("geometry_budget_error=gate_write\n", report);
    fflush(report);
    uc_emu_stop(uc);
    return false;
}

static void on_frame_timer(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    // Comparisons of exact poses freeze the raw delta for both variants.
#if VITA_GOG_HUD_CAPTURE
    if (uc_mem_write(uc, TIMER_RAW_DELTA, &measurement_step, sizeof(measurement_step)) != UC_ERR_OK) {
        fputs("hud_capture_error=raw_timer_write\n", report);
        uc_emu_stop(uc);
        return;
    }
#endif
#if VITA_GOG_RACE_PLAY
    // A seeded lap advances its clock here, even before the green flag.
    if (benchmark && benchmark_auto_lap && !collision_replay && !replay_clock_active) return;
    if (linked_vehicle_test == LINKED_VEHICLE_PAIR) return;
    if (replay_clock_active) {
        const double elapsed = ++replay_ticks * measurement_step;
        const float delta = measurement_step;
        if (uc_mem_write(uc, TIMER_RAW_DELTA, &measurement_step, sizeof(measurement_step)) != UC_ERR_OK
            || uc_mem_write(uc, TIMER_DELTA, &measurement_step, sizeof(measurement_step)) != UC_ERR_OK
            || uc_mem_write(uc, TIMER_FLOAT_DELTA, &delta, sizeof(delta)) != UC_ERR_OK
            || uc_mem_write(uc, TIMER_TOTAL, &elapsed, sizeof(elapsed)) != UC_ERR_OK) {
            fputs("benchmark_error=seeded_timer\n", report);
            uc_emu_stop(uc);
        }
        return;
    }
    if ((race_drive_benchmark_vehicle() || chain_benchmark || spline_benchmark || benchmark_pod_near || benchmark_heap) && input->drive_override
        && uc_mem_write(uc, TIMER_RAW_DELTA, &measurement_step, sizeof(measurement_step)) != UC_ERR_OK) {
        fputs("benchmark_error=raw_timer_write\n", report);
        uc_emu_stop(uc);
        return;
    }
#endif
    if (!ando_probe && input->drive_override && uc_mem_write(uc, TIMER_DELTA, &measurement_step, sizeof(measurement_step)) != UC_ERR_OK) {
        fputs("geometry_budget_error=step_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
    }
}

static void on_world_draw(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)uc;
    (void)address;
    (void)size;
    (void)unused;
    if (input->drive_override) {
        ++world_calls;
    }
}

static bool install_geometry_budget(uc_engine *uc)
{
    // The viewport already sets up fog and lighting. Skip only its final void scene draw call.
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 6, 0x9d, 0xe9, 0, 0, 0, 0, 0x9d, 0xc3};
    uint8_t original[5], call[] = {0xe8, 0, 0, 0, 0};
    const uint32_t mode = SCENE_MODE, normal = WORLD_DRAW - (SCENE_GATE + 16);
    const uint32_t target = SCENE_GATE - (WORLD_DRAW_CALL + 5), expected = WORLD_DRAW - (WORLD_DRAW_CALL + 5);
    const uint8_t timer_instruction[] = {0xdd, 0x05, 0x38, 0x2a, 0xe2, 0x00};
    uint8_t timer_original[sizeof(timer_instruction)];
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 12, &normal, sizeof(normal));
    memcpy(call + 1, &target, sizeof(target));
    uc_hook scene, timer;
    return uc_mem_read(uc, WORLD_DRAW_CALL, original, sizeof(original)) == UC_ERR_OK
        && original[0] == 0xe8 && memcmp(original + 1, &expected, sizeof(expected)) == 0
        && uc_mem_read(uc, FRAME_TIMER, timer_original, sizeof(timer_original)) == UC_ERR_OK
        && memcmp(timer_original, timer_instruction, sizeof(timer_instruction)) == 0
        && uc_mem_map(uc, SCENE_GATE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, SCENE_MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, SCENE_GATE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, WORLD_DRAW_CALL, call, sizeof(call)) == UC_ERR_OK
        && uc_hook_add(uc, &scene, UC_HOOK_CODE, on_world_draw, NULL, SCENE_GATE, SCENE_GATE) == UC_ERR_OK
        && uc_hook_add(uc, &timer, UC_HOOK_CODE, on_frame_timer, NULL, FRAME_TIMER, FRAME_TIMER) == UC_ERR_OK;
}
#endif

static void on_player_control(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (guest_started == 0 || player != 0 || !clip_live_active()) {
        return;
    }
    uint32_t sp, call[2], flags;
    if (uc_reg_read(uc, UC_X86_REG_ESP, &sp) != UC_ERR_OK
        || uc_mem_read(uc, sp, call, sizeof(call)) != UC_ERR_OK || call[1] == 0
        || uc_mem_read(uc, call[1] + PLAYER_FLAGS, &flags, sizeof(flags)) != UC_ERR_OK
        || (flags & STATE_MASK) != RACING) {
        return;
    }
#if VITA_GOG_GEOMETRY_BUDGET
    if (!set_world_bypass(uc, VITA_GOG_GEOMETRY_BUDGET == 2)) {
        return;
    }
    fprintf(report, "geometry_budget_mode=%s\n", VITA_GOG_GEOMETRY_BUDGET == 2 ? "skip_world" : "normal");
#endif
#if VITA_GOG_MINIMUM_DETAILS || VITA_GOG_RACE_PLAY
    VideoSettings video;
    if (!read_video_settings(uc, &video)) return;
    print_video_settings("race", &video);
#endif
#if VITA_GOG_RACE_PLAY
    if (gog_headless_benchmark) {
        uint32_t venue[2];
        unsigned expected_planet = ando_probe == MON_GAZZA ? 5 : ando_probe && ando_probe != ANDO_BOONTA ? 1 : 0;
        unsigned expected_track = 0;
        if (benchmark_course_index >= 0) {
            expected_planet = 0;
            while (benchmark_course_index >= benchmark_course_first[expected_planet + 1]) ++expected_planet;
            expected_track = (unsigned)benchmark_course_index - benchmark_course_first[expected_planet];
        }
        if (uc_mem_read(uc, 0x0050ca8c, venue, sizeof(venue)) != UC_ERR_OK
            || venue[0] != expected_planet || venue[1] != expected_track) {
            fputs("drive_result=wrong_course\n", report);
            uc_emu_stop(uc);
            return;
        }
        fprintf(report, "benchmark_course planet=%" PRIu32 " track=%" PRIu32 "\n", venue[0], venue[1]);
        if (venue[0] || venue[1]) boonta_landmark_capture = false;
    }
#endif
    player = call[1];
    last_present = sceKernelGetProcessTimeWide();
#if VITA_GOG_AUTO_MENU_TEST
    input->menu_test_started = 0;
#endif
    input->drive_override = true;
    input->drive_buttons = VITA_PAD_THRUST;
    input->drive_lx = 128;
    fprintf(report, "drive_start_us=%" PRIu64 " joystick=%d player=0x%08" PRIx32 "\n",
        last_present - guest_started, input->joystick_acquired, player);
#if VITA_GOG_BUDGET_PROFILE
    start_guest_pc_profile(report, guest_started);
#endif
    fflush(report);
#if VITA_GOG_RACE_PLAY
    race_report_begin();
#endif
}

bool race_drive_install(uc_engine *uc, Win32Input *live_input, FILE *log)
{
    uc_hook hook;
    input = live_input;
    report = log;
#if VITA_GOG_RACE_PLAY
    benchmark = gog_headless_benchmark && take_benchmark_request() && !manual_path_test;
#if VITA_GOG_WORLD_CULL
    catalog_early = !gog_headless_benchmark;
#endif
    if (gog_isolated_saves && !gog_headless_benchmark) {
#if VITA_GOG_WORLD_CULL
        if (sceIoRemove("ux0:/data/SW_RACER/race-catalog-photo-first.txt") >= 0)
            catalog_photo_load = 2;
        static const char catalog_path[] = "ux0:/data/SW_RACER/race-catalog-probe.txt";
        FILE *catalog_marker = fopen(catalog_path, "rb");
        if (catalog_marker) {
            char mode[12];
            const bool valid = fgets(mode, sizeof(mode), catalog_marker) && fgetc(catalog_marker) == EOF;
            fclose(catalog_marker);
            if (sceIoRemove(catalog_path) < 0 || !valid || (strcmp(mode, "late\n") && strcmp(mode, "early\n"))) {
                fputs("catalog_probe_error=invalid_request\n", report);
                return false;
            }
            catalog_probe = true;
            catalog_early = !strcmp(mode, "early\n");
            if (sceIoRemove("ux0:/data/SW_RACER/race-catalog-photo.txt") >= 0 && !catalog_photo_load)
                catalog_photo_load = 4;
            fprintf(report, "catalog_probe=%s photo_load=%u\n", catalog_early ? "early" : "late", catalog_photo_load);
        }
        const bool chain = sceIoRemove("ux0:/data/SW_RACER/course-switch-chain.txt") >= 0;
        course_switch_probe = sceIoRemove("ux0:/data/SW_RACER/course-switch-probe.txt") >= 0 || chain;
        course_probe_count = chain ? 3 : 2;
        if (!take_course_probe_order()) {
            fputs("course_probe_error=invalid_sweep\n", report);
            return false;
        }
        if (course_switch_probe) {
            sceIoRemove(course_probe_path);
            course_probe_note("course_probe_begin=isolated\n");
        }
#endif
        postrace_exit_probe = sceIoRemove("ux0:/data/SW_RACER/race-postrace-exit.txt") >= 0;
        postrace_one_lap = sceIoRemove("ux0:/data/SW_RACER/race-postrace-one-lap.txt") >= 0;
        transition_trace = sceIoRemove("ux0:/data/SW_RACER/race-postrace-trace.txt") >= 0;
        postrace_trace = transition_trace || postrace_one_lap;
        const char route_path[] = "ux0:/data/SW_RACER/race-visible-route.txt";
        FILE *route_file = fopen(route_path, "rb");
        if (route_file) {
            char mode[12];
            if (fgets(mode, sizeof(mode), route_file)) {
                visible_route_stop = !strcmp(mode, "stop\n");
                visible_route_restart = !strcmp(mode, "restart\n");
                visible_route_courses = !strcmp(mode, "courses\n");
                visible_route_finish = visible_route_courses || visible_route_restart || !strcmp(mode, "finish\n");
            }
            fclose(route_file);
            visible_route = sceIoRemove(route_path) >= 0;
        }
    }
    if (visible_route) fputs("race_visible_route=armed\n", log);
    if (!take_ando_probe() || (gog_headless_benchmark && !take_benchmark_course())) return false;
    fixed_start_clock = ando_photo() || (gog_headless_benchmark && sceIoRemove("ux0:/data/SW_RACER/world-track-fixed.txt") >= 0) || (gog_headless_benchmark && replay_requested()
        && sceIoRemove("ux0:/data/SW_RACER/fixed-start-clock.txt") >= 0);
    take_video_profile();
    race_exhaust = sceIoRemove("ux0:/data/SW_RACER/engine-exhaust.txt") >= 0;
    race_model_detail = sceIoRemove("ux0:/data/SW_RACER/model-detail.txt") >= 0;
    sceIoRemove("ux0:/data/SW_RACER/model-detail-player.txt");  // opt-in marker until 10.95
    race_model_player = sceIoRemove("ux0:/data/SW_RACER/model-detail-player-off.txt") < 0;
    race_tempo = sceIoRemove("ux0:/data/SW_RACER/race-tempo.txt") >= 0;
    if (race_tempo) fputs("race_tempo=full_throttle\n", log);
    race_reflections = sceIoRemove("ux0:/data/SW_RACER/reflections.txt") >= 0;
    race_lens_flare = sceIoRemove("ux0:/data/SW_RACER/lens-flare.txt") >= 0;
    race_exhaust_off = sceIoRemove("ux0:/data/SW_RACER/engine-exhaust-off.txt") >= 0;
    race_lens_flare_off = sceIoRemove("ux0:/data/SW_RACER/lens-flare-off.txt") >= 0;
    race_z_effects = sceIoRemove("ux0:/data/SW_RACER/z-effects.txt") >= 0;
    race_dynamic_lighting = sceIoRemove("ux0:/data/SW_RACER/dynamic-lighting.txt") >= 0;
    race_texture_high = sceIoRemove("ux0:/data/SW_RACER/texture-res.txt") >= 0;
    stat_clock_on = sceIoRemove("ux0:/data/SW_RACER/timer-stats.txt") >= 0;
    fprintf(log, "timer_stats=%u\n", stat_clock_on);
#if VITA_GOG_RACE_PLAY
    // 19. Dezember (Punkt 61, fast_memory.c): marker memcpy-system = small copies through the system module as until 11.18.
    fast_memory_system = sceIoRemove("ux0:/data/SW_RACER/memcpy-system.txt") >= 0;
    fprintf(log, "fast_memory=%s\n", fast_memory_system ? "system" : "small_local");
#endif
    if (sceIoRemove("ux0:/data/SW_RACER/livearea-update.txt") >= 0) livearea_update(log);
    {
        // 17. Dezember (Punkt 49): Slim 10.85 showed only the bubble icon. The app folder held the LiveArea, the system copy
        // (ur0:appmeta, from which the shell draws bubble and LiveArea) only icon0.png. Logged here for every start.
        SceIoStat meta;
        fprintf(log, "livearea_meta template=%u pic0=%u\n",
            sceIoGetstat("ur0:appmeta/" VITA_GOG_TITLE_ID "/livearea/contents/template.xml", &meta) >= 0,
            sceIoGetstat("ur0:appmeta/" VITA_GOG_TITLE_ID "/pic0.png", &meta) >= 0);
    }
    fprintf(log, "graphics_options model_detail=%u engine_exhaust=%u reflections=%u lens_flare=%u z_effects=%u"
        " dynamic_lighting=%u textures=%u model_detail_player=%u engine_exhaust_off=%u lens_flare_off=%u\n",
        race_model_detail ? 3 : 1, race_exhaust, race_reflections, race_lens_flare, race_z_effects, race_dynamic_lighting,
        race_texture_high ? 2 : 1, race_model_player, race_exhaust_off, race_lens_flare_off);
    if (race_exhaust) fputs("engine_exhaust_override=on\n", log);
#if VITA_GOG_WORLD_CULL
    if (!take_view_distance()) {
        fputs("world_distance_error=invalid_request\n", log);
        return false;
    }
    if (video_profile == VIDEO_GOG_ORIGINAL) view_distance = VIEW_FULL;
    fprintf(log, "world_distance_mode=%s\n", view_distance_names[view_distance]);
#endif
    boonta_native_connection = true;
    // Defaults of the normal game. Until 10.22 these lines stood in the block below and only test runs had them.
    sceIoRemove("ux0:/data/SW_RACER/prestart-parallel.txt");
    prestart_parallel = sceIoRemove("ux0:/data/SW_RACER/prestart-cpu1.txt") < 0;  // 10.19: CPU2 from the camera flight on
    sceIoRemove("ux0:/data/SW_RACER/outside-race-pods.txt");
    outside_race_pods = sceIoRemove("ux0:/data/SW_RACER/outside-race-original.txt") < 0;
    // 10.10: the object update of the menus through the translator like the race tick. 37 to 48 % of a menu picture were
    // emulated game logic (menu profile, 10.07); now ≈ 5 ms. Marker menu-tick-off: emulated as until 10.07.
    // Not menu_tick_trial: that one belongs to the headless comparison of 04.84 and needs its time account.
    sceIoRemove("ux0:/data/SW_RACER/menu-tick.txt");
    menu_tick_play = sceIoRemove("ux0:/data/SW_RACER/menu-tick-off.txt") < 0 && !gog_headless_benchmark;
    fprintf(log, "menu_tick=%u\n", menu_tick_play);
    load_islands = sceIoRemove("ux0:/data/SW_RACER/load-islands-off.txt") < 0;
    load_models = sceIoRemove("ux0:/data/SW_RACER/load-models-emulated.txt") < 0;
    load_tga = sceIoRemove("ux0:/data/SW_RACER/load-tga-emulated.txt") < 0;
    load_scene = sceIoRemove("ux0:/data/SW_RACER/load-scene-emulated.txt") < 0;
    load_free = sceIoRemove("ux0:/data/SW_RACER/load-free-emulated.txt") < 0;
    load_settings = sceIoRemove("ux0:/data/SW_RACER/load-settings-emulated.txt") < 0;
    load_tick = sceIoRemove("ux0:/data/SW_RACER/load-tick-emulated.txt") < 0;
    fprintf(log, "load_islands=%u load_models=%u load_tga=%u load_scene=%u load_free=%u load_settings=%u load_tick=%u\n", load_islands,
        load_models, load_tga, load_scene, load_free, load_settings, load_tick);
#if VITA_GOG_NATIVE
    // 11.59: the base colours of the meshes in the pass of a load (native_runtime.h nx_base_colors); marker base-colors-late: as until
    // 11.58 only when the game draws a mesh itself.
    race_base_colors = sceIoRemove("ux0:/data/SW_RACER/base-colors-late.txt") < 0;
    fprintf(log, "base_colors=%s\n", race_base_colors ? "load" : "late");
#endif
    menu_dpad_cursor = sceIoRemove("ux0:/data/SW_RACER/menu-dpad-cursor.txt") >= 0;
    fprintf(log, "menu_dpad_cursor=%u\n", menu_dpad_cursor);
    // Punkt 12 (10.40): Renn-HUD über die ganze Breite (wide_view.c), auch im normalen Spiel. Marker hud-wide-off: HUD im
    // 4:3-Bereich wie bis 10.3x. Vor race_tick_install, siehe dort. 10.55: gestreckte obere Leiste am oberen Rand (10.53) als
    // Standard (Entscheidung des Nutzers, 15. Dezember), Marker hud-top-off: Leiste an ihrer Stelle wie in 10.40.
    const bool hud_wide = sceIoRemove("ux0:/data/SW_RACER/hud-wide-off.txt") < 0;
    sceIoRemove("ux0:/data/SW_RACER/hud-top-edge.txt");
    const bool hud_top = hud_wide && sceIoRemove("ux0:/data/SW_RACER/hud-top-off.txt") < 0;
    wide_view_hud_install(uc, hud_wide, hud_top, log);
    fprintf(log, "outside_race_pods=%u prestart_parallel=%u\n", outside_race_pods, prestart_parallel);
    // 11.35: the sampler markers also in the normal game (menu checks with data-from-ux0 such as fahrzeug-pruefung.sh). Until 11.34
    // they were read only in test runs, so a menu run left menu-sampled.txt on the Vita and the next test run sampled its menus.
    // 12.17: two numbers in region-sampled.txt limit the samples to these race pictures ("110 300").
    FILE *const sampled_file = fopen("ux0:/data/SW_RACER/region-sampled.txt", "r");
    if (sampled_file) {
        unsigned first, last;
        if (fscanf(sampled_file, "%u %u", &first, &last) == 2 && first < last) {
            region_sampled_from = first;
            region_sampled_to = last;
            fprintf(log, "region_sampled_window=%u-%u\n", first, last);
        }
        fclose(sampled_file);
    }
    boonta_region_sampled = sceIoRemove("ux0:/data/SW_RACER/region-sampled.txt") >= 0;
    menu_sampled = sceIoRemove("ux0:/data/SW_RACER/menu-sampled.txt") >= 0;
    if (menu_sampled) fputs("menu_sampled=enabled\n", log);
    menu_outside = sceIoRemove("ux0:/data/SW_RACER/menu-outside.txt") >= 0;
    // As menu-sampled, but through the whole session: it does not end with the first course. Needs menu-outside as well, which has to
    // be there before Unicorn opens (configure_guest_pc_profile).
    load_sampled = sceIoRemove("ux0:/data/SW_RACER/load-sampled.txt") >= 0;
    if (load_sampled) {
        menu_sampled = true;
        fprintf(log, "load_sampled=%s\n", menu_outside ? "enabled" : "needs_menu_outside");
    }
    // The scenes between menus and races, also in the normal game: until 11.76 only test runs with saves of their own read these.
    sceIoRemove("ux0:/data/SW_RACER/postrace-fast.txt");
    if (sceIoRemove("ux0:/data/SW_RACER/postrace-off.txt") >= 0) postrace_fast = false;
    postrace_ending_off = sceIoRemove("ux0:/data/SW_RACER/postrace-ending-off.txt") >= 0;
    award_skip_off = sceIoRemove("ux0:/data/SW_RACER/award-skip-off.txt") >= 0;
    first_menu = sceIoRemove("ux0:/data/SW_RACER/first-menu-emulated.txt") < 0;
    fprintf(log, "award_skip=%s postrace_fast=%u postrace_ending=%u first_menu=%u\n", award_skip_off ? "off" : "on", postrace_fast,
        !postrace_ending_off, first_menu);
    if (gog_isolated_saves) {
        const bool world_reference = sceIoRemove("ux0:/data/SW_RACER/boonta-world-reference.txt") >= 0;
        const bool world_empty = sceIoRemove("ux0:/data/SW_RACER/boonta-world-empty.txt") >= 0;
        static const char record_path[] = "ux0:/data/SW_RACER/boonta-world-record.txt";
        FILE *record = gog_headless_benchmark ? fopen(record_path, "rb") : NULL;
        unsigned record_first = 0;
        if (record) {
            char name[16];
            const bool complete = fgets(name, sizeof(name), record) && fgetc(record) == EOF;
            fclose(record);
            if (!complete || sceIoRemove(record_path) < 0 || (strcmp(name, "start\n") && strcmp(name, "free\n") && strcmp(name, "entry\n"))) {
                fputs("boonta_world_error=record_window\n", log);
                return false;
            }
            record_first = !strcmp(name, "start\n") ? 9 : !strcmp(name, "entry\n") ? 109 : 76;
        }
        if (world_reference + world_empty + (record_first != 0) > 1) {
            fputs("boonta_world_error=conflicting_modes\n", log);
            return false;
        }
        boonta_world = world_empty ? BOONTA_WORLD_EMPTY : world_reference ? BOONTA_WORLD_REFERENCE
            : record_first ? BOONTA_WORLD_REPLAY : BOONTA_WORLD_OFF;
        if (record_first && !boonta_replay_begin(log, record_first)) return false;
        boonta_contact_reference = sceIoRemove("ux0:/data/SW_RACER/boonta-live-reference.txt") >= 0;
        if (boonta_contact_reference) fputs("boonta_contact_link=reference\n", log);
        boonta_tick_profile = sceIoRemove("ux0:/data/SW_RACER/boonta-tick-profile.txt") >= 0;
        if (boonta_tick_profile) fputs("boonta_tick_profile=enabled\n", log);
        boonta_tick_sampled = sceIoRemove("ux0:/data/SW_RACER/tick-sampled.txt") >= 0;
        countdown_fill_off = sceIoRemove("ux0:/data/SW_RACER/countdown-fill-off.txt") >= 0;
        countdown_capture = sceIoRemove("ux0:/data/SW_RACER/countdown-capture.txt") >= 0;
        pod_close_photos = sceIoRemove("ux0:/data/SW_RACER/pod-close-photos.txt") >= 0;
        preview_photos = sceIoRemove("ux0:/data/SW_RACER/preview-photos.txt") >= 0;
        preview_racers = sceIoRemove("ux0:/data/SW_RACER/preview-racers.txt") >= 0;
        autopilot_side_line = sceIoRemove("ux0:/data/SW_RACER/autopilot-side-line.txt") >= 0;
        FILE *route = fopen("ux0:/data/SW_RACER/autopilot-route.txt", "r");
        if (route) {
            while (autopilot_forks < sizeof(autopilot_route) / sizeof(*autopilot_route)
                && fscanf(route, "%" SCNd32 " %" SCNd32, &autopilot_route[autopilot_forks].fork, &autopilot_route[autopilot_forks].next) == 2)
                ++autopilot_forks;
            fclose(route);
            sceIoRemove("ux0:/data/SW_RACER/autopilot-route.txt");
            fprintf(report, "autopilot_route=%u\n", autopilot_forks);
        }
        FILE *lose = fopen("ux0:/data/SW_RACER/lose-pictures.txt", "r");
        if (lose) {
            if (fscanf(lose, "%u %u", &lose_from, &lose_to) != 2) lose_to = 0;
            fclose(lose);
            sceIoRemove("ux0:/data/SW_RACER/lose-pictures.txt");
        }
        if (autopilot_side_line || lose_to)
            fprintf(report, "autopilot_side_line=%u lose_pictures=%u..%u\n", autopilot_side_line, lose_from, lose_to);
        FILE *racer = fopen("ux0:/data/SW_RACER/race-racer.txt", "r");
        if (racer) {
            if (fscanf(racer, "%d", &wanted_racer) != 1 || wanted_racer < 0 || wanted_racer > 22) wanted_racer = -1;
            fclose(racer);
            sceIoRemove("ux0:/data/SW_RACER/race-racer.txt");
            fprintf(report, "race_racer=%d\n", wanted_racer);
        }
#if VITA_GOG_WORLD_CULL
        if (pod_close_photos) {
            world_renderer_watch_partial_near();
            fputs("pod_close_photos=armed\n", log);
        }
#endif
        sceIoRemove("ux0:/data/SW_RACER/prestart-fast.txt");
        if (sceIoRemove("ux0:/data/SW_RACER/prestart-off.txt") >= 0) prestart_fast = false;
        prestart_no_wait = sceIoRemove("ux0:/data/SW_RACER/prestart-no-wait.txt") >= 0;
        outside_race_old = sceIoRemove("ux0:/data/SW_RACER/outside-race-old.txt") >= 0;
        full_reference = sceIoRemove("ux0:/data/SW_RACER/world-full-reference.txt") >= 0;
        sceIoRemove("ux0:/data/SW_RACER/postrace-noflush.txt");
        keep_jit = sceIoRemove("ux0:/data/SW_RACER/jit-flush-race.txt") < 0;
        fprintf(log, "keep_jit=%u first_menu=%u\n", keep_jit, first_menu);
        flicker_capture = sceIoRemove("ux0:/data/SW_RACER/flicker-capture.txt") >= 0;
        if (flicker_capture) fputs("flicker_capture=armed\n", log);
        FILE *photo_file = fopen("ux0:/data/SW_RACER/race-photos.txt", "rb");
        if (photo_file) {
            char text[64];
            const size_t got = fread(text, 1, sizeof(text) - 1, photo_file);
            fclose(photo_file);
            text[got] = 0;
            for (char *p = text, *end; photo_progress_count < 8; p = end) {
                const long value = strtol(p, &end, 10);
                if (end == p) break;
                if (value >= 0 && value < 100) photo_progress[photo_progress_count++] = (unsigned)value * 100;
            }
        }
        race_photos = sceIoRemove("ux0:/data/SW_RACER/race-photos.txt") >= 0;
        if (race_photos) fputs("race_photos=armed\n", log);
        scene_diff = sceIoRemove("ux0:/data/SW_RACER/scene-diff.txt") >= 0;
        if (scene_diff) fprintf(log, "scene_diff=armed photos=%u\n", race_photos);
        if (race_photos && photo_progress_count) fprintf(log, "race_photos_progress points=%u\n", photo_progress_count);
        // Marker content: a number N watches lap 1 up to N basis points, anything else laps 1 and 2.
        FILE *watch_file = fopen("ux0:/data/SW_RACER/flicker-watch.txt", "rb");
        if (watch_file) {
            char window[12] = {0};
            if (fgets(window, sizeof(window), watch_file)) flicker_watch_stop_bp = (unsigned)strtoul(window, NULL, 10);
            fclose(watch_file);
        }
        flicker_watch = sceIoRemove("ux0:/data/SW_RACER/flicker-watch.txt") >= 0;
#if VITA_GOG_RACE_PLAY
        if (flicker_watch) {
            vita_graphics_flicker_watch_enable(log);
            fprintf(log, "flicker_watch=armed stop_bp=%u\n", flicker_watch_stop_bp);
        }
#endif
        fprintf(log, "countdown_fill=%s capture=%u\n", countdown_fill_off ? "off" : "on", countdown_capture);
        fprintf(log, "prestart_fast=%u postrace_fast=%u outside_race_native=%u postrace_ending=%u\n", prestart_fast, postrace_fast,
            !outside_race_old, !postrace_ending_off);
        const bool reference_tick = sceIoRemove("ux0:/data/SW_RACER/tick-reference.txt") >= 0;
        const bool native_tick = sceIoRemove("ux0:/data/SW_RACER/tick-native-connection.txt") >= 0;
        profile_initial_tick_checks = sceIoRemove("ux0:/data/SW_RACER/race-initial-checks.txt") >= 0;
        prerelease_tick_requested = !gog_headless_benchmark && profile_initial_tick_checks
            && sceIoRemove("ux0:/data/SW_RACER/race-early-checks.txt") >= 0;
        if (profile_initial_tick_checks)
            fprintf(log, "race_early_checks=%s\n", prerelease_tick_requested ? "countdown" : "reference");
        if (reference_tick && native_tick) {
            fputs("tick_connection_error=conflicting_modes\n", log);
            return false;
        }
        boonta_native_connection = !reference_tick;
        if (boonta_world != BOONTA_WORLD_OFF) {
            fprintf(log, "boonta_world_mode=%s\n", world_empty ? "empty" : record_first ? "record" : "reference");
        }
    }
    fprintf(log, "tick_connection=%s\n", boonta_native_connection ? "native" : "reference");
    // 11.27 (Punkt 44/19): also in the normal game, the old resident racer model blocks the direct menu way on the vehicle selection
    // (menu_direct_state screen=9 reason=retained_model; the preview pod itself is native since 09.36).
    // 11.28: the native preview pod (world_renderer.c) needs only the colour streams of resident_vram (vita_graphics.c), which hung on
    // the old model; without the old model the vehicle selection runs on the direct menu way with the native pod (racer_direct;
    // 11.27 with markers menu-racer-reference and resident-vram: 14.6 instead of 12.1 fps). Marker menu-racer-resident: old way;
    // menu-racer-reference: neither (the original draws the pod).
    const bool racer_reference = sceIoRemove("ux0:/data/SW_RACER/menu-racer-reference.txt") >= 0;
    const bool racer_resident = sceIoRemove("ux0:/data/SW_RACER/menu-racer-resident.txt") >= 0;
    retained_racer_model = race_drive_menu_renderer() && racer_resident && !racer_reference;
    if (gog_isolated_saves) {
        static const char path[] = "ux0:/data/SW_RACER/model-path.txt";
        FILE *request = fopen(path, "rb");
        if (request) {
            char option[8];
            const bool complete = fgets(option, sizeof(option), request) && fgetc(request) == EOF;
            fclose(request);
            if (sceIoRemove(path) < 0 || !complete
                || (strcmp(option, "on\n") && strcmp(option, "off\n")
                    && strcmp(option, "player\n") && strcmp(option, "native\n"))) {
                fputs("model_path_error=invalid_request\n", log);
                return false;
            }
            retained_player_only = video_profile == VIDEO_GUEST && !strcmp(option, "player\n");
            native_models = !strcmp(option, "native\n");
            retained_models = native_models || (video_profile == VIDEO_GUEST
                && (retained_player_only || !strcmp(option, "on\n")));
        } else if (model_timing) {
            fputs("model_path_error=request_missing\n", log);
            return false;
        } else {
            retained_models = video_profile == VIDEO_GUEST && sceIoRemove("ux0:/data/SW_RACER/retained-model.txt") >= 0;
        }
        menu_focus_test = sceIoRemove("ux0:/data/SW_RACER/menu-focus-test.txt") >= 0;
        if (sceIoRemove("ux0:/data/SW_RACER/menu-racer-model.txt") >= 0 && !racer_reference)
            retained_racer_model = true;
        retained_planet_model = sceIoRemove("ux0:/data/SW_RACER/menu-planet-model.txt") >= 0;
        if (retained_planet_model) fputs("menu_planet_model=resident\n", log);
        retained_track_bundles = sceIoRemove("ux0:/data/SW_RACER/track-bundles.txt") >= 0;
        retained_track = (sceIoRemove("ux0:/data/SW_RACER/track-group.txt") >= 0 && video_profile == VIDEO_GUEST)
            || retained_track_bundles;
        if (retained_track_bundles) fputs("retained_track_bundle=enabled\n", log);
        mesh_diagnostics = sceIoRemove("ux0:/data/SW_RACER/model-diagnostics.txt") >= 0 && !model_timing;
        capture_graphics = sceIoRemove("ux0:/data/SW_RACER/graphics-capture.txt") >= 0 && !model_timing;
        capture_steering = sceIoRemove("ux0:/data/SW_RACER/graphics-steering-capture.txt") >= 0
            && !model_timing && gog_isolated_saves;
        pod_effects_replay = gog_headless_benchmark
            && sceIoRemove("ux0:/data/SW_RACER/boonta-pod-effects-replay.txt") >= 0;
        coarse_track_capture = sceIoRemove("ux0:/data/SW_RACER/world-track-coarse-capture.txt") >= 0;
        sector_capture = sceIoRemove("ux0:/data/SW_RACER/boonta-sector-capture.txt") >= 0 && benchmark_auto_lap;
        canyon_capture = sceIoRemove("ux0:/data/SW_RACER/boonta-canyon-capture.txt") >= 0 && benchmark_auto_lap;
        boonta_landmark_capture = sceIoRemove("ux0:/data/SW_RACER/boonta-landmark-capture.txt") >= 0
            && benchmark_auto_lap && !canyon_capture;
        sector_replay = sceIoRemove("ux0:/data/SW_RACER/boonta-sector-replay.txt") >= 0 && benchmark_auto_lap
            && boonta_world == BOONTA_WORLD_OFF;
        coarse_track_replay = sceIoRemove("ux0:/data/SW_RACER/boonta-missing-track-replay.txt") >= 0
            && benchmark_auto_lap && !sector_replay && boonta_world == BOONTA_WORLD_OFF;
        distance_replay = sceIoRemove("ux0:/data/SW_RACER/boonta-distance-replay.txt") >= 0
            && benchmark_auto_lap && !sector_replay && !coarse_track_replay && boonta_world == BOONTA_WORLD_OFF;
        if (distance_replay) {
            if (!boonta_replay_begin_sparse(log, 1)) return false;
            boonta_world = BOONTA_WORLD_REPLAY;
        }
        cpu2_replay = gog_headless_benchmark
            && sceIoRemove("ux0:/data/SW_RACER/boonta-cpu2-replay.txt") >= 0;
        if (cpu2_replay) {
            if (!benchmark_auto_lap || boonta_world != BOONTA_WORLD_OFF
                || sector_replay || coarse_track_replay || distance_replay
                || !boonta_replay_begin_sparse(log, sizeof(cpu2_landmarks) / sizeof(*cpu2_landmarks))) return false;
            boonta_world = BOONTA_WORLD_REPLAY;
        }
        if (coarse_track_replay) {
            if (!boonta_replay_begin_sparse(log, sizeof(coarse_track_landmarks) / sizeof(*coarse_track_landmarks)))
                return false;
            boonta_world = BOONTA_WORLD_REPLAY;
        }
        if (sector_replay) {
            boonta_world = BOONTA_WORLD_REPLAY;
            wall_replay = sceIoRemove("ux0:/data/SW_RACER/boonta-sector-wall.txt") >= 0;
        }
    }
    configure_version_line(log);
    // 11.32: marker opponent-lod-50, also in the normal game: full opponent models only up to 50 units as until 11.31.
    if (sceIoRemove("ux0:/data/SW_RACER/opponent-lod-50.txt") >= 0) pod_lod_threshold = 50;
    if (gog_headless_benchmark || gog_isolated_saves) {
        // 0: simplified model for every eligible AI pod; 50: full model up to 50 units from the camera
        // (02.61 distance); 100 (default since 11.32): original selector.
        static const char path[] = "ux0:/data/SW_RACER/opponent-lod.txt";
        FILE *request = fopen(path, "rb");
        if (request) {
            char option[8];
            const bool complete = fgets(option, sizeof(option), request) && fgetc(request) == EOF;
            fclose(request);
            if (sceIoRemove(path) < 0 || !complete
                || (strcmp(option, "0\n") && strcmp(option, "50\n") && strcmp(option, "100\n"))) {
                fputs("opponent_lod_error=invalid_request\n", log);
                return false;
            }
            pod_lod_threshold = !strcmp(option, "100\n") ? 100 : !strcmp(option, "50\n") ? 50 : 0;
        }
    }
    fprintf(log, "opponent_lod_target=%" PRId32 "\n", pod_lod_threshold);
    ground_contact_trial = gog_headless_benchmark
        && sceIoRemove("ux0:/data/SW_RACER/ground-contact.txt") >= 0;
    if (ground_contact_trial) fputs("ground_contact_trial=arm\n", log);
    vector_length_trial = gog_headless_benchmark && sceIoRemove("ux0:/data/SW_RACER/vector-length.txt") >= 0;
    if (vector_length_trial) fputs("vector_length_trial=arm\n", log);
    collision_sector_profile = gog_headless_benchmark && benchmark_auto_lap
        && sceIoRemove("ux0:/data/SW_RACER/collision-sector.txt") >= 0;
    if (collision_sector_profile) fputs("collision_sector_profile=lap3_60_80\n", log);
    if (gog_headless_benchmark) {
        static const char collision_path[] = "ux0:/data/SW_RACER/collision-dispatch.txt";
        FILE *marker = fopen(collision_path, "rb");
        if (marker) {
            char mode[12];
            const bool read = fgets(mode, sizeof(mode), marker) && fgetc(marker) == EOF;
            fclose(marker);
            if (sceIoRemove(collision_path) < 0 || !read || (strcmp(mode, "legacy\n") && strcmp(mode, "fixed\n"))) {
                fputs("collision_dispatch_error=invalid_request\n", log);
                return false;
            }
            legacy_collision_dispatch = !strcmp(mode, "legacy\n");
        }
    }
    fprintf(log, "collision_dispatch=%s\n", legacy_collision_dispatch ? "legacy" : "fixed");
    racer_direct = race_drive_menu_renderer() && !racer_reference && !retained_racer_model;
    if (racer_direct) fputs("menu_racer_model=direct\n", log);
    static_track_set_model_diagnostics(mesh_diagnostics);
    bool ordered_scene = false;
#if VITA_GOG_WORLD_CULL
    ordered_scene = world_renderer_ordered_list_requested();
#endif
    if ((retained_models || retained_track || retained_racer_model || retained_planet_model || ordered_scene)
        && !static_track_install_model_hook(uc)) return false;
    if ((native_models || retained_racer_model) && uc_hook_add(uc, &hook, UC_HOOK_CODE, reset_preview_model, NULL,
            0x00454bc0, 0x00454bc0) != UC_ERR_OK) return false;
    if (retained_racer_model) fputs("menu_racer_model=resident\n", log);
    fprintf(log, "retained_track=%s\n", retained_track ? "one_mesh_group" : "reference");
    fprintf(log, "model_timing=%s mesh_diagnostics=%u graphics_capture=%u\n",
        model_timing ? "buffered" : "legacy", mesh_diagnostics, capture_graphics);
    menu_tick_trial = gog_headless_benchmark && scripted_menu
        && sceIoRemove("ux0:/data/SW_RACER/menu-tick.txt") >= 0;
    fprintf(log, "retained_model=%s\n", native_models ? "gpu-native"
        : retained_player_only ? "gpu-player" : retained_models ? "gpu-probe" : "reference");
    fprintf(log, "graphics_profile=%s\n", video_profile_names[video_profile]);
    fprintf(log, "graphics_profile_source=%s\n", video_profile_explicit ? "request" : "vita_default");
    fprintf(log, "race_input_mode=%s\n", benchmark ? "benchmark" : "manual");
    if (benchmark_play) fprintf(log, "play_benchmark controls=%s diagnostics=%s\n",
        benchmark_auto_lap ? "autopilot" : "fixed-script", brief_benchmark ? "brief" : "detailed");
    if (!gog_headless_benchmark && video_profile != VIDEO_GUEST) {
        const uint32_t writer_sites[] = {0x00408880, 0x004088c6, 0x00408b4a, 0x00408b5b};
        for (unsigned i = 0; i < sizeof(writer_sites) / sizeof(*writer_sites); ++i) {
            const uint32_t pc = writer_sites[i];
            if (uc_hook_add(uc, &hook, UC_HOOK_CODE, on_write_video_settings, NULL, pc, pc) != UC_ERR_OK) {
                return false;
            }
        }
    }
    if (!benchmark) {
        return install_race_load(uc);
    }
#if VITA_GOG_GEOMETRY_BUDGET
    if ((replay_requested() || fixed_start_clock) && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_replay_grid, NULL, REPLAY_GRID, REPLAY_GRID) != UC_ERR_OK) {
        return false;
    }
#endif
#endif
    if (uc_hook_add(uc, &hook, UC_HOOK_CODE, on_player_control, NULL, PLAYER_CONTROL, PLAYER_CONTROL) != UC_ERR_OK) {
        return false;
    }
#if VITA_GOG_MINIMUM_DETAILS || VITA_GOG_RACE_PLAY
    if (!install_race_load(uc)) {
        return false;
    }
#endif
#if VITA_GOG_FRAME_PHASES
    if (!install_frame_phases(uc)) {
        return false;
    }
#endif
#if VITA_GOG_GEOMETRY_BUDGET
    return install_geometry_budget(uc);
#else
    return true;
#endif
}

void race_drive_start(uint64_t guest_start)
{
    if (guest_started == 0) {
        guest_started = guest_start;
    }
}

static uint8_t steering_at(unsigned next_frame)
{
    if (next_frame >= 11 && next_frame <= 15) {
        return 101;
    }
    if (next_frame >= 16 && next_frame <= 18) {
        return 0;
    }
    if (next_frame >= 19 && next_frame <= 29) {
        return 168;
    }
    return 128;
}

#if VITA_GOG_RACE_FLOW
static void report_race_clock(uc_engine *uc)
{
    enum { SCORE_RACE_TIME = 0x74 };
    uint32_t score;
    float elapsed;
    double delta;
    if (uc_mem_read(uc, LOCAL_SCORE, &score, sizeof(score)) == UC_ERR_OK && score
        && uc_mem_read(uc, score + SCORE_RACE_TIME, &elapsed, sizeof(elapsed)) == UC_ERR_OK
        && uc_mem_read(uc, TIMER_RAW_DELTA, &delta, sizeof(delta)) == UC_ERR_OK) {
        fprintf(report, "race_clock_frame=%u elapsed_s=%.7f raw_delta_s=%.7f\n", frame, elapsed, delta);
    }
}
#endif

#if VITA_GOG_RACE_PLAY
static void update_visible_route(uc_engine *uc, uint32_t pod)
{
    if (!visible_route) return;
    if (visible_route_finish && visible_autopilot_pod && manual_finish_reported) {
        visible_autopilot_pod = 0;
        input->drive_override = false;
        race_report_end();
#if VITA_GOG_NATIVE
        race_native_race_finished(report);
        write_set_report();
#endif
        race_tick_region_sampling_finished();
        fprintf(report, "race_visible_route=finished frame=%u\n", track_sample.number);
        fflush(report);
        return;
    }
    if (!pod || (visible_route_restart && race_load_count < 3)) return;
    if (!visible_route_started) {
        uint32_t venue[2];
        const uint64_t delay = visible_route_finish ? UINT64_C(1000000) : UINT64_C(62000000);
        if (!visible_route_since || track_sample.previous_us < visible_route_since + delay
            || (!visible_route_courses && !visible_route_restart
                && (uc_mem_read(uc, 0x0050ca8c, venue, sizeof(venue)) != UC_ERR_OK || venue[0] || venue[1]))) return;
        visible_route_started = true;
        visible_autopilot_pod = pod;
        input->drive_override = true;
        input->drive_buttons = VITA_PAD_THRUST;
        input->drive_lx = 128;
        fprintf(report, "race_visible_route=autopilot frame=%u at_us=%" PRIu64 "\n",
            track_sample.number, track_sample.previous_us);
    }
    if (!visible_route_finish && visible_autopilot_pod && track_sample.last_lap == 0
        && track_sample.progress_bp >= 6875 && track_sample.progress_bp < 8500) {
        visible_autopilot_pod = 0;
        input->drive_override = false;
        race_report_end();
#if VITA_GOG_NATIVE
        race_native_race_finished(report);
        write_set_report();
#endif
        race_tick_region_sampling_finished();
        fprintf(report, "race_visible_route=complete frame=%u at_us=%" PRIu64 " progress_bp=%u\n",
            track_sample.number, track_sample.previous_us, track_sample.progress_bp);
        fflush(report);
        if (visible_route_stop) {
            fputs("drive_result=complete\n", report);
            headless_done = true;
            uc_emu_stop(uc);
        }
    }
}
#endif

#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
static void update_catalog_probe(uc_engine *uc, uint32_t pod)
{
    const unsigned frame = track_sample.number;
    if (race_load_count > 3) return;
    if (catalog_steer_at && !catalog_steer_seen && frame > 4 && frame <= 18) {
        float turn;
        if (uc_mem_read(uc, pod + PLAYER_STEER_TARGET, &turn, sizeof(turn)) == UC_ERR_OK && turn > 0.5f) {
            catalog_steer_seen = true;
            fprintf(report, "catalog_steering load=%u racing_frame=%u command_us=%" PRIu64 " turn=%.6f\n",
                race_load_count, frame, catalog_steer_at, (double)turn);
        }
    }
    input->catalog_probe_pad = frame < 136;
    input->catalog_probe_lx = frame >= 4 && frame < 10 ? 72 : 128;
    if (frame == 4) catalog_steer_at = sceKernelGetSystemTimeWide();
}
#endif

// Diagnostic (marker countdown-capture): from the race load to the start
// signal, log the local pod values on change and capture images of the intro
// (every 10th image, up to 4) and of the countdown (every 5th, up to 6).
static void countdown_probe(uc_engine *uc, bool race_active)
{
    enum { SCORE_FLAGS = 8, SCORE_POD = 0x84 };
    static unsigned load, frames, countdown_frames, intro_captures, countdown_captures;
    static uint32_t last[4];
    static bool last_countdown;
    if (!countdown_capture || race_load_count < 2) return;
    if (load != race_load_count) {
        load = race_load_count;
        frames = countdown_frames = intro_captures = countdown_captures = countdown_fills = 0;
        memset(last, 0xff, sizeof(last));
        last_countdown = false;
    }
    if (!loading_race) return;
    uint32_t now[4] = {0, 0, 0, 0};
    if (uc_mem_read(uc, LOCAL_SCORE, &now[0], sizeof(now[0])) == UC_ERR_OK && now[0]) {
        uc_mem_read(uc, now[0] + SCORE_FLAGS, &now[1], sizeof(now[1]));
        if (uc_mem_read(uc, now[0] + SCORE_POD, &now[2], sizeof(now[2])) == UC_ERR_OK && now[2])
            uc_mem_read(uc, now[2] + PLAYER_FLAGS, &now[3], sizeof(now[3]));
    }
    const bool countdown = countdown_frame();
    ++frames;
    if (memcmp(now, last, sizeof(now)) || countdown != last_countdown) {
        fprintf(report, "countdown_state load=%u frame=%u countdown=%u score=%08" PRIx32 " score_flags=%08" PRIx32
            " pod=%08" PRIx32 " pod_flags=%08" PRIx32 " fills=%u at_us=%" PRIu64 "\n", load, frames, countdown,
            now[0], now[1], now[2], now[3], countdown_fills, sceKernelGetSystemTimeWide());
        memcpy(last, now, sizeof(now));
        last_countdown = countdown;
    }
    unsigned id = 0;
    if (countdown && ++countdown_frames % 5 == 0 && countdown_captures < 6) id = 9311 + countdown_captures++;
    else if (!countdown && frames % 10 == 0 && intro_captures < 4) id = 9301 + intro_captures++;
    if (id) {
        next_graphics_capture = id;
        fprintf(report, "countdown_capture id=%u frame=%u phase=%s at_us=%" PRIu64 "\n", id, frames,
            countdown ? "countdown" : "intro", sceKernelGetSystemTimeWide());
    }
    if (race_active) {
        fprintf(report, "countdown_capture_done load=%u frames=%u countdown_frames=%u captures=%u fills=%u fill=%s\n",
            load, frames, countdown_frames, intro_captures + countdown_captures, countdown_fills,
            countdown_fill_off ? "off" : "on");
        fflush(report);
    }
}

#if VITA_GOG_WORLD_CULL
// Diagnostic (marker pod-close-photos, 09.01): photo pairs from the camera run before the start and from lap 1 of the
// first race whenever an opponent pod drawn in parts stands close in the middle of the picture. 97NN shows the fast
// path, 98NN the following frame with the own pod and all opponents on the original path (as race-photos).
// 09.00 photographed only the camera run: the pods on the grid are drawn completely natively there.
static void pod_close_photo_probe(bool race_active)
{
    enum { SHOTS = 8, SPACING = 45 };
    static const float close_depth = 40.0f;
    static unsigned frames[2], partial_frames[2], shots, last_shot, pair;
    static float nearest[2] = {FLT_MAX, FLT_MAX};
    static bool started, done;
    if (!pod_close_photos || done || race_load_count != 2 || (!loading_race && !race_active && !started)) return;
    const unsigned phase = race_active;
    if (race_active && !started) {
        started = true;
        fprintf(report, "pod_close_photo_prestart frames=%u partial_frames=%u shots=%u nearest=%.2f\n", frames[0],
            partial_frames[0], shots, nearest[0] == FLT_MAX ? -1.0 : (double)nearest[0]);
    }
    if (started && (!race_active || track_sample.last_lap >= 1)) {
        done = true;
        fprintf(report, "pod_close_photo_done race_frames=%u partial_frames=%u shots=%u nearest=%.2f\n", frames[1],
            partial_frames[1], shots, nearest[1] == FLT_MAX ? -1.0 : (double)nearest[1]);
        fflush(report);
        return;
    }
    float near[3];
    unsigned meshes, skipped;
    const unsigned roots = world_renderer_partial_near(near, &meshes, &skipped);
    const unsigned frame = frames[0] + frames[1];
    ++frames[phase];
    partial_frames[phase] += roots != 0;
    if (near[1] < nearest[phase]) nearest[phase] = near[1];
    if (next_graphics_capture) return;
    if (pair) {
        // The scene just drawn is the 97NN photo: its partial roots and nearest pod confirm the picture.
        next_graphics_capture = pair;
        pair = 0;
        world_renderer_original_player_frame();
        fprintf(report, "pod_close_photo id=%u frame=%u pods=original photo_roots=%u photo_position=%.2f,%.2f,%.2f"
            " photo_meshes=%u photo_skipped=%u\n", next_graphics_capture, frame, roots, (double)near[0], (double)near[1],
            (double)near[2], meshes, skipped);
        return;
    }
    if (shots >= SHOTS || (shots && frame - last_shot < SPACING) || !roots || !(near[1] < close_depth)) return;
    next_graphics_capture = 9701 + shots++;
    pair = next_graphics_capture + 100;
    last_shot = frame;
    fprintf(report, "pod_close_photo id=%u frame=%u race=%u lap=%d progress_bp=%u roots=%u position=%.2f,%.2f,%.2f"
        " meshes=%u skipped=%u\n", next_graphics_capture, frame, phase, track_sample.last_lap, track_sample.progress_bp,
        roots, (double)near[0], (double)near[1], (double)near[2], meshes, skipped);
}

// Point 10 (09.06, marker preview-photos): photo pairs of the vehicle selection before the first race, 99NN with the
// preview pod as the session draws it, 100NN in the next picture over the original path.
static void preview_photo_probe(int32_t screen, bool race_active)
{
    enum { SHOTS = 3, FIRST = 20, SPACING = 12 };
    static unsigned frames, shots, pair;
    if (!preview_photos || race_active || race_load_count > 1 || screen != 9) return;
    ++frames;
    if (next_graphics_capture) return;
    if (pair) {
        next_graphics_capture = pair;
        pair = 0;
        world_renderer_original_player_frame();
        fprintf(report, "preview_photo id=%u frame=%u path=original\n", next_graphics_capture, frames);
        return;
    }
    if (shots >= SHOTS || frames < FIRST + shots * SPACING) return;
    next_graphics_capture = 9901 + shots++;
    pair = next_graphics_capture + 100;
    fprintf(report, "preview_photo id=%u frame=%u path=session\n", next_graphics_capture, frames);
}

// Point 10 (09.24, marker preview-racers): before the first race the vehicle selection steps through RACERS pods at
// fixed frames (RIGHT for two frames over menu_probe_buttons; drive_override would start the driving state and stalled
// the game in 09.24), two photos per pod (99NN, no pair), then back to the first pod. The menu turns
// the pod by a fixed step per frame, so the same number in a native and an original run shows the same angle
// (fotopaare.py --gegen). The session waits for preview_racers_done before it confirms the racer.
static void preview_racer_probe(int32_t screen, bool race_active)
{
    enum { RACERS = 7, PER = 50, SHOT0 = 24, SHOT1 = 36, BACK = 8 };
    static unsigned frames;
    static bool done;
    if (!preview_racers || !input || done || race_active || race_load_count > 1 || screen != 9) return;
    const unsigned frame = frames++, racer = frame / PER, local = frame % PER;
    uint32_t buttons = 0;
    if (racer < RACERS) {
        if (racer && local < 2) buttons = SCE_CTRL_RIGHT;
        if (!next_graphics_capture && (local == SHOT0 || local == SHOT1)) {
            next_graphics_capture = 9901 + racer * 2 + (local == SHOT1);
            fprintf(report, "preview_photo id=%u frame=%u path=session racer=%u\n", next_graphics_capture, frame, racer);
        }
    } else {
        const unsigned back = frame - RACERS * PER;
        if (back / BACK < RACERS - 1 && back % BACK < 2) buttons = SCE_CTRL_LEFT;
        if (back == (RACERS + 1) * BACK) {
            done = true;
            fputs("preview_racers_done=1\n", report);
            fflush(report);
        }
    }
    input->menu_probe_buttons = buttons;
}

// 12.16 (Punkte 93, 95): the way at a fork is the selector of the cursor modulo the number of ways (0x44eb06), and the game draws lots for the
// selector in its tick (0x46afdc), so a value written between two pictures does not last (12.10). On seven courses the original gives the way
// itself while the lap progress lies in a range (0x4c7084: 1 to 4 the first way, 5 and 6 the second). The test drives use that: rule 4 or 6,
// its range opened to the whole lap, for the next fork of the route. It holds for the opponents as well.
static void choose_route(uc_engine *uc)
{
    enum { CURSOR = 0xac, SPLINE_POINTS = 0x0c, POINT_BYTES = 84, RULE = 0x004c7084, FIRST = 4, SECOND = 6,
        FIRST_FROM = 0x004ad7d4, SECOND_FROM = 0x004ad7e4 };
    static unsigned at;
    static int32_t told = -1;
    struct { uint32_t spline; float speed, t, length; int32_t node[4], end, start, selector, flags; } cursor;
    const uint32_t pod = race_drive_autopilot_pod();
    uint32_t points;
    if (!pod || uc_mem_read(uc, pod + CURSOR, &cursor, sizeof(cursor)) != UC_ERR_OK || !cursor.spline
        || uc_mem_read(uc, cursor.spline + SPLINE_POINTS, &points, sizeof(points)) != UC_ERR_OK) return;
    if (cursor.node[0] == autopilot_route[at].fork && cursor.node[1] >= 0 && told == autopilot_route[at].fork) {
        fprintf(report, "autopilot_route_passed fork=%" PRId32 " wanted=%" PRId32 " took=%" PRId32 " progress_bp=%u\n", cursor.node[0],
            autopilot_route[at].next, cursor.node[1], track_sample.progress_bp);
        at = (at + 1) % autopilot_forks;
        told = -1;
    }
    uint16_t point[4];  // ways on, ways back, first and second way on
    if (uc_mem_read(uc, points + (uint32_t)autopilot_route[at].fork * POINT_BYTES, point, sizeof(point)) != UC_ERR_OK || point[0] != 2) return;
    const bool second = autopilot_route[at].next == point[3];
    if (!second && autopilot_route[at].next != point[2]) return;
    const uint32_t rule = second ? SECOND : FIRST;
    const float range[2] = {-1.0f, 2.0f};
    if (uc_mem_write(uc, second ? SECOND_FROM : FIRST_FROM, range, sizeof(range)) != UC_ERR_OK
        || uc_mem_write(uc, RULE, &rule, sizeof(rule)) != UC_ERR_OK || told == autopilot_route[at].fork) return;
    told = autopilot_route[at].fork;
    fprintf(report, "autopilot_route_chosen fork=%" PRId32 " next=%" PRId32 " rule=%" PRIu32 " progress_bp=%u\n", autopilot_route[at].fork,
        autopilot_route[at].next, rule, track_sample.progress_bp);
}

// Punkt 88 (marker autopilot-side-line): where the track forks the opponents toss a coin (swrSpline_CursorStep takes next1 or next2). The
// autopilot takes the second line at the first fork it meets: the node the cursor has just appended is replaced.
static void take_side_line(uc_engine *uc)
{
    enum { CURSOR = 0xac, SPLINE_POINTS = 0x0c, POINT_BYTES = 84, SECOND_LINE = 4 };
    struct { uint32_t spline; float speed, t, length; int32_t node[4], end, start, selector, flags; } cursor;
    const uint32_t pod = race_drive_autopilot_pod();
    uint32_t points;
    uint16_t point[4];
    if (!pod || uc_mem_read(uc, pod + CURSOR, &cursor, sizeof(cursor)) != UC_ERR_OK || !cursor.spline || cursor.node[2] < 0
        || uc_mem_read(uc, cursor.spline + SPLINE_POINTS, &points, sizeof(points)) != UC_ERR_OK
        || uc_mem_read(uc, points + (uint32_t)cursor.node[2] * POINT_BYTES, point, sizeof(point)) != UC_ERR_OK
        || point[0] < 2) return;
    int32_t next = -1;
    for (unsigned i = 0; i < autopilot_forks; ++i)
        if (autopilot_route[i].fork == cursor.node[2]) next = autopilot_route[i].next;
    if (next < 0 && autopilot_side_line) next = point[3];
    if (next == cursor.node[3] || (next != point[2] && next != point[3])) return;
    cursor.node[3] = next;
    if (next == point[3]) cursor.flags |= SECOND_LINE;
    else cursor.flags &= ~SECOND_LINE;
    uc_mem_write(uc, pod + CURSOR, &cursor, sizeof(cursor));
    fprintf(report, "autopilot_route_taken fork=%" PRId32 " next=%" PRId32 " progress_bp=%u\n", cursor.node[2], next,
        track_sample.progress_bp);
    autopilot_side_line = false;
}

// Punkt 90 (marker race-racer): RIGHT until the wanted pod is chosen, then the session confirms it (it waits for race_racer_chosen).
static void choose_racer(uc_engine *uc, int32_t screen, bool race_active)
{
    enum { PICK = 0x00e295d0, PER = 14, HOLD = 2, SETTLED = 40, LIMIT = 1500 };
    static unsigned frames, settled;
    int32_t pick;
    if (wanted_racer < 0 || !input || race_active || race_load_count > 1 || screen != 9
        || uc_mem_read(uc, PICK, &pick, sizeof(pick)) != UC_ERR_OK) return;
    ++frames;
    settled = pick == wanted_racer ? settled + 1 : 0;
    input->menu_probe_buttons = !settled && frames % PER < HOLD ? SCE_CTRL_RIGHT : 0;
    if (settled < SETTLED && frames < LIMIT) return;
    fprintf(report, "race_racer_chosen=%" PRId32 " wanted=%d frames=%u\n", pick, wanted_racer, frames);
    fflush(report);
    input->menu_probe_buttons = 0;
    wanted_racer = -1;
}

// Diagnostic (marker flicker-capture): 40 consecutive images at three points
// of the first lap, each with the depth decisions of the same scene.
static void flicker_probe(void)
{
    static const unsigned starts[] = {2500, 5000, 7500};
    enum { SHOTS = 40, WINDOWS = sizeof(starts) / sizeof(*starts) };
    static unsigned shots;
    if (!flicker_capture || track_sample.last_lap != 0 || shots >= WINDOWS * SHOTS) return;
    if (shots % SHOTS == 0 && track_sample.progress_bp < starts[shots / SHOTS]) return;
    next_graphics_capture = 9401 + shots++;
    world_cull_trace_next_scene();
    fprintf(report, "flicker_capture id=%u race_frame=%u progress_bp=%u\n", next_graphics_capture,
        track_sample.number, track_sample.progress_bp);
    if (shots == WINDOWS * SHOTS) {
        fputs("flicker_capture_done\n", report);
        fflush(report);
    }
}
#endif

#if VITA_GOG_RACE_PLAY
// Diagnostic (marker flicker-watch): the render thread checks every race image
// of the watch window; this marks the window and the lap position.
static void flicker_watch_step(bool race_active)
{
    static bool done;
    if (!flicker_watch || done) return;
    // Lap 1 starts behind the line (progress near 100 %), so the window ends below 95 %.
    const unsigned progress = track_sample.progress_bp;
    const bool finished = flicker_watch_stop_bp
        ? track_sample.last_lap >= 1 || (track_sample.last_lap == 0 && progress >= flicker_watch_stop_bp && progress < 9500)
        : track_sample.last_lap >= 2;
    const bool active = race_active && track_sample.last_lap >= 0 && !finished;
#if VITA_GOG_WORLD_CULL
    // Every scene's view line during the watch; every node, depth decision and drawn
    // mesh around the large flicker point of Ando lap 1 at 11 % (measured with 08.31-08.36).
    const bool depth = active && track_sample.last_lap == 0 && progress >= 1060 && progress < 1160;
    world_view_log = active;
    world_cull_watch(active, depth, track_sample.number + 1);
#endif
    if (race_active && finished) {
        done = true;
        fprintf(report, "flicker_watch_done race_frame=%u\n", track_sample.number);
        fflush(report);
    }
    vita_graphics_flicker_watch_note(active, track_sample.last_lap, track_sample.progress_bp, track_sample.number);
}
#endif

#if VITA_GOG_RACE_PLAY
// 10.29: waits the player sees, in the normal game as well: each race load from its start to the first picture, and every picture
// that took longer than 0.7 s (a change of the menu page, the way back from a race).
static void report_waits(uc_engine *uc)
{
    enum { SLOW_PICTURE_US = 700000 };
    static unsigned reported_load;
    static uint64_t previous;
    const uint64_t now = sceKernelGetSystemTimeWide();
    if (previous && now - previous > SLOW_PICTURE_US)
        fprintf(report, "slow_picture us=%" PRIu64 " screen=%" PRId32 " race_load=%u at_us=%" PRIu64 "\n", now - previous,
            race_drive_menu_screen(uc), race_load_count, now);
    if (load_sampled) race_tick_load_profile(!previous || now - previous > SLOW_PICTURE_US, race_drive_menu_screen(uc), race_load_count);
    previous = now;
    if (reported_load == race_load_count) return;
    reported_load = race_load_count;
    uint32_t course[2] = {UINT32_MAX, UINT32_MAX};
    uc_mem_read(uc, 0x0050ca8c, course, sizeof(course));
    fprintf(report, "load_time load=%u planet=%" PRId32 " track=%" PRId32 " first_picture_us=%" PRIu64 " at_us=%" PRIu64 "\n",
        race_load_count, (int32_t)course[0], (int32_t)course[1], now - race_load_at, now);
    race_tick_load_report(race_load_count);
}
#endif

#if VITA_GOG_RACE_PLAY
// Port of 0x481b30: under a model node, every LOD node (type 0x5066) gets the limits of a table row at +0x1c through
// 0x431750 (entry 0 becomes 0, then the row while its values are not negative, then -1); group nodes (0x4000) recurse.
static unsigned player_lod_limits(uc_engine *uc, uint32_t node, const float row[8], unsigned depth, unsigned *changed)
{
    enum { LOD_NODE = 0x5066, GROUP_FLAG = 0x4000, CHILD_COUNT = 0x14, CHILDREN = 0x18, LIMITS = 0x1c };
    uint32_t type;
    if (!node || depth > 12 || uc_mem_read(uc, node, &type, sizeof(type)) != UC_ERR_OK) return 0;
    unsigned lod_nodes = 0;
    if (type == LOD_NODE) {
        float want[8], have[8];
        unsigned count = 0;
        if (row[0] >= 0.0f) {
            want[count++] = 0.0f;
            while (count < 8 && row[count] >= 0.0f) {
                want[count] = row[count];
                ++count;
            }
        }
        if (count < 8) want[count++] = -1.0f;
        if (uc_mem_read(uc, node + LIMITS, have, count * sizeof(*have)) == UC_ERR_OK && memcmp(have, want, count * sizeof(*have))
            && uc_mem_write(uc, node + LIMITS, want, count * sizeof(*want)) == UC_ERR_OK) ++*changed;
        ++lod_nodes;
    }
    uint32_t children = 0, child_list = 0;
    if ((type & GROUP_FLAG) && uc_mem_read(uc, node + CHILD_COUNT, &children, sizeof(children)) == UC_ERR_OK
        && uc_mem_read(uc, node + CHILDREN, &child_list, sizeof(child_list)) == UC_ERR_OK && child_list && children <= 64) {
        for (uint32_t i = 0; i < children; ++i) {
            uint32_t child;
            if (uc_mem_read(uc, child_list + i * 4, &child, sizeof(child)) == UC_ERR_OK)
                lod_nodes += player_lod_limits(uc, child, row, depth + 1, changed);
        }
    }
    return lod_nodes;
}

// Model detail 3 for the own pod only: swrRace_Init (0x476237) reads the global detail once per pod and sends 'sLOD'
// (row 0 for detail 3, row 2 for detail 1); its handler (0x475904) sets the own pod (flag 0x20 at +0x60) from the table
// at 0x4c7ab8 (cockpit node models+0x14 from +0, engine nodes +4..+0x10 from +4) and opponents from 0x4c7b38. The global
// detail stays 1 (opponents coarse); here the own pod gets row 0. Checked every frame, because a restart sends 'sLOD' again.
static void apply_player_model_detail(uc_engine *uc)
{
    enum { SCORE_POD = 0x84, POD_FLAGS = 0x60, LOCAL_RACER = 0x20, POD_MODELS = 0x344, PLAYER_TABLE = 0x004c7ab8 };
    static unsigned applied_load, lines;
    uint32_t score, pod, flags, models;
    float cockpit[8], engine[8];
    if (uc_mem_read(uc, LOCAL_SCORE, &score, sizeof(score)) != UC_ERR_OK || !score
        || uc_mem_read(uc, score + SCORE_POD, &pod, sizeof(pod)) != UC_ERR_OK || !pod
        || uc_mem_read(uc, pod + POD_FLAGS, &flags, sizeof(flags)) != UC_ERR_OK || !(flags & LOCAL_RACER)
        || uc_mem_read(uc, pod + POD_MODELS, &models, sizeof(models)) != UC_ERR_OK || !models
        || uc_mem_read(uc, PLAYER_TABLE, cockpit, sizeof(cockpit)) != UC_ERR_OK
        || uc_mem_read(uc, PLAYER_TABLE + 4, engine, sizeof(engine)) != UC_ERR_OK) return;
    unsigned changed = 0, lod_nodes = 0;
    uint32_t node;
    if (uc_mem_read(uc, models + 0x14, &node, sizeof(node)) == UC_ERR_OK) lod_nodes += player_lod_limits(uc, node, cockpit, 0, &changed);
    for (uint32_t offset = 4; offset <= 0x10; offset += 4) {
        if (uc_mem_read(uc, models + offset, &node, sizeof(node)) == UC_ERR_OK)
            lod_nodes += player_lod_limits(uc, node, engine, 0, &changed);
    }
    if ((changed || applied_load != race_load_count) && lines < 16) {
        ++lines;
        fprintf(report, "model_detail_player load=%u pod=%08" PRIx32 " lod_nodes=%u changed=%u\n",
            race_load_count, pod, lod_nodes, changed);
    }
    applied_load = race_load_count;
}
#endif

#if VITA_GOG_RACE_PLAY
// 11.84: test drives only, see stuck_pilot.h.
static void free_stuck_pod(uc_engine *uc, uint32_t pod)
{
    enum { SCORE_RACE_TIME = 0x74, POD_FLAGS = 0x60, STATE = 0xf, RACING = 2, DEAD = 0x4000 };
    static StuckPilot pilot;
    static unsigned load;
    uint32_t score, flags;
    float seconds;
    if (load != race_load_count) pilot = (StuckPilot){0};
    load = race_load_count;
    if (uc_mem_read(uc, LOCAL_SCORE, &score, sizeof(score)) != UC_ERR_OK || !score
        || uc_mem_read(uc, score + SCORE_RACE_TIME, &seconds, sizeof(seconds)) != UC_ERR_OK
        || uc_mem_read(uc, pod + POD_FLAGS, &flags, sizeof(flags)) != UC_ERR_OK || (flags & STATE) != RACING) return;
    const unsigned bits = stuck_pilot_step(&pilot, seconds, track_sample.last_lap * 10000 + (int)track_sample.progress_bp);
    if (!bits || (flags & DEAD)) return;
    flags |= bits;
    uc_mem_write(uc, pod + POD_FLAGS, &flags, sizeof(flags));
    fprintf(report, "race_tempo_reset count=%u kind=%s lap=%" PRId32 " progress_bp=%u frame=%" PRIu32 " race_s=%.1f load=%u\n", pilot.resets,
        bits == STUCK_PILOT_AHEAD ? "ahead" : "respawn", track_sample.last_lap + 1, track_sample.progress_bp, track_sample.number,
        (double)seconds, race_load_count);
}
#endif

void race_drive_present(uc_engine *uc, uint64_t graphics_us, uint64_t win32_us)
{
#if VITA_GOG_RACE_PLAY
    static uint32_t previous_vsync = UINT32_MAX;
    uint32_t vsync;
    const uint32_t address = VIDEO_SETTINGS + offsetof(VideoSettings, vsync);
    const uint32_t *setting = race_tick_mapped_read(address, sizeof(vsync));
    if (setting) vsync = *setting;
    else if (uc_mem_read(uc, address, &vsync, sizeof(vsync)) != UC_ERR_OK) vsync = UINT32_MAX;
    if (vsync <= 1 && vsync != previous_vsync) {
        vita_graphics_set_vsync(report, vsync != 0);
        previous_vsync = vsync;
    }
    report_waits(uc);
    if (race_model_player && !race_model_detail && race_load_count >= 2) apply_player_model_detail(uc);
    if (race_tempo && race_drive_autopilot_pod()) {
        enum { POD_FLAGS = 0x60, AI_FULL_THROTTLE = 0x10 };
        const uint32_t pod = race_drive_autopilot_pod();
        uint32_t flags;
        if (uc_mem_read(uc, pod + POD_FLAGS, &flags, sizeof(flags)) == UC_ERR_OK && !(flags & AI_FULL_THROTTLE)) {
            flags |= AI_FULL_THROTTLE;
            uc_mem_write(uc, pod + POD_FLAGS, &flags, sizeof(flags));
            fprintf(report, "race_tempo pod=%08" PRIx32 " load=%u\n", pod, race_load_count);
        }
        free_stuck_pod(uc, pod);
    }
    const int32_t screen = race_drive_menu_screen(uc);
    uint32_t manual_score = 0;
    const uint32_t manual_pod = benchmark ? 0 : racing_pod(uc, &manual_score);
    const bool race_active = manual_pod != 0 || input->drive_override;
    if (menu_sampled && !menu_sampling_finished) {
        menu_sample_screen = !race_active && (race_load_count <= 1 || load_sampled) && screen > 0 ? screen : -1;
        if (race_load_count >= 2 && !load_sampled) {
            menu_sampling_finished = true;
            menu_sample_screen = -1;
            race_tick_region_sampling_finished();
        }
    }
    if (postrace_trace && !race_active && race_load_count >= 2) {
        // Point 9 diagnostic (08.89): raw pad state per menu frame after a race. 08.88 with postrace-fast saw no pad
        // change after the second Circle on screen 9 for 287 frames, although the agent applied the release.
        static uint32_t pad_last = UINT32_MAX;
        static unsigned pad_frames;
        SceCtrlData raw = {0};
        const int sampled = sceCtrlPeekBufferPositive(0, &raw, 1);
        uint32_t keys = 0;
        uc_mem_read(uc, 0x00e98eb0, &keys, sizeof(keys));
        if (raw.buttons != pad_last || ++pad_frames % 32 == 0) {
            fprintf(report, "pad_raw screen=%" PRId32 " buttons=%08" PRIx32 " sampled=%d stamp=%" PRIu64
                " keys=%08" PRIx32 " at_us=%" PRIu64 "\n", screen, raw.buttons, sampled, (uint64_t)raw.timeStamp, keys,
                sceKernelGetSystemTimeWide());
            pad_last = raw.buttons;
        }
    }
    countdown_probe(uc, race_active);
#if VITA_GOG_WORLD_CULL
    pod_close_photo_probe(race_active);
    preview_photo_probe(screen, race_active);
    preview_racer_probe(screen, race_active);
    choose_racer(uc, screen, race_active);
#endif
    vita_graphics_note_stage(screen, race_load_count, race_active);
    race_report_driving(race_active);
    menu_quad_frame(screen, race_active);
    draw_version_line(uc, screen, race_active);
    if (!race_active) skip_award_ceremony(uc, screen);
    input->menu_gui = race_drive_menu_gui(uc);
    scripted_main_cursor = menu_focus_test && screen == HANGAR_SPLASH && !race_active;
    if (gog_isolated_saves && (!gog_headless_benchmark || menu_focus_test) && !race_active) report_main_menu_focus(uc, screen);
    if (retained_models && !native_models) {
        static int32_t last_racer = -1;
        int32_t racer = -1;
        if (screen == HANGAR_SELECT_VEHICLE && !race_active)
            uc_mem_read(uc, 0x00e295d0, &racer, sizeof(racer));
        if (racer != last_racer) static_track_reset_meshes();
        last_racer = racer;
    }
    if (race_active && video_reported_load != race_load_count) {
#if VITA_GOG_WORLD_CULL
        world_renderer_track_loaded(race_load_count);
#endif
        VideoSettings video;
        if (!read_video_settings(uc, &video)) return;
        video_reported_load = race_load_count;
        uint32_t venue[2];
        if (uc_mem_read(uc, 0x0050ca8c, venue, sizeof(venue)) == UC_ERR_OK)
            fprintf(report, "driving_course planet=%" PRIu32 " track=%" PRIu32 "\n", venue[0], venue[1]);
        print_video_settings("driving", &video);
        enum { CAMERA_REF = 0x00df7f2c, CAMERA_FRUSTUM = 0x48 };
        uint32_t camera, frustum_address;
        ClipFrustum frustum;
        if (uc_mem_read(uc, CAMERA_REF, &camera, sizeof(camera)) == UC_ERR_OK && camera
            && uc_mem_read(uc, camera + CAMERA_FRUSTUM, &frustum_address, sizeof(frustum_address)) == UC_ERR_OK
            && frustum_address && uc_mem_read(uc, frustum_address, &frustum, sizeof(frustum)) == UC_ERR_OK) {
            fprintf(report, "race_clip far_enabled=%" PRIu32 " near=%.4f far=%.4f\n",
                frustum.far_enabled, (double)frustum.near_y, (double)frustum.far_y);
        }
    }
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
    if (race_active && loading_race && profile_initial_tick_checks && prerelease_checks.load == race_load_count
        && prerelease_checks.countdown_started) {
        fprintf(report, "race_prerelease_checks load=%u elapsed_us=%" PRIu64 " guest_ticks=%u"
            " collision_entries=%u spline_entries=%u\n", race_load_count,
            sceKernelGetSystemTimeWide() - prerelease_checks.countdown_started,
            prerelease_checks.ticks, prerelease_checks.rays, prerelease_checks.splines);
    }
#endif
    if (race_active || (screen != race_loading_screen && (screen == HANGAR_SPLASH
            || screen == HANGAR_SELECT_VEHICLE || screen == HANGAR_SELECT_PLANET || screen == HANGAR_SELECT_TRACK))) {
        loading_race = false;
    }
    if (video_profile_explicit && !gog_headless_benchmark && video_override_active && !race_active && !loading_race
        && (screen == HANGAR_SPLASH || screen == HANGAR_MAIN_MENU || screen == HANGAR_SELECT_VEHICLE
            || screen == HANGAR_SELECT_PLANET || screen == HANGAR_SELECT_TRACK)) {
        if (!write_video_settings(uc, &saved_video_settings)) return;
        video_override_active = false;
        print_video_settings("restored", &saved_video_settings);
    }
    static int32_t reported_video_menu = -1;
    const bool show_video_menu = !video_profile_explicit && !race_active && !loading_race
        && (screen == HANGAR_SPLASH || screen == HANGAR_MAIN_MENU);
    if (show_video_menu && screen != reported_video_menu) {
        VideoSettings video;
        if (!read_video_settings(uc, &video)) return;
        print_video_settings("menu", &video);
    }
    reported_video_menu = show_video_menu ? screen : -1;
    const bool measure_hangar = race_tick_hangar_present(screen, loading_race || race_active);
#if VITA_GOG_AUTO_MENU_TEST
    if (scripted_menu && !race_active) {
        if (model_timing && model_menu_count < sizeof(model_menu) / sizeof(*model_menu)) {
            model_menu[model_menu_count].at = sceKernelGetSystemTimeWide();
            model_menu[model_menu_count++].screen = screen;
        }
        script_menu(uc, screen);
    }
    if (input->drive_override) input->menu_script_active = false;
    input->menu_test_hold = measure_hangar
        || (benchmark && (gog_headless_benchmark ? (!scripted_menu && !choose_boonta(uc, screen)) : hold_track_selection && screen == HANGAR_SELECT_TRACK));
#else
    (void)measure_hangar;
#endif
    if (!benchmark) {
        // The log buffer holds 64 KB; in the menus its lines reached the card only after many seconds and the test scripts, which
        // read along, missed the screens between two races (09.93). The background writer does the writing.
        static uint64_t report_flushed;
        const uint64_t report_now = sceKernelGetSystemTimeWide();
        if (!race_active && report_now - report_flushed > 500000) {
            report_flushed = report_now;
            race_report_periodic_flush(report);
        }
        input->race_active = race_active;
        if (!race_active) input->catalog_probe_pad = false;
        report_visible_input_state(uc, screen, race_active);
        report_manual_finish(uc, manual_score);
        postrace_exit_ready = postrace_exit_probe && manual_finish_reported && screen == HANGAR_SPLASH;
        trace_postrace(uc, screen, race_active);
        input_latency_present(uc, screen, manual_pod);
        if (race_active != manual_racing) {
            manual_racing = race_active;
            input_latency_drain(report);
            fprintf(report, "race_manual_active=%u joystick=%u\n", race_active, (unsigned)input->joystick_acquired);
            // 18. Dezember (Punkt 61): run time of the port's threads over the race (thread_load.c).
            if (race_active) thread_load_begin();
            else {
                thread_load_report(report);
                if (!gog_diagnostics) race_native_report(report);  // 11.87: tests write it every 600 pictures (race_native_tick_end)
            }
            fflush(report);
            if (race_active) {
                if (visible_route && !visible_route_started) visible_route_since = sceKernelGetSystemTimeWide();
                race_report_begin();
                track_sample.number = 0;
                track_sample.last_lap = -1;
                track_sample.previous_us = 0;
            }
        }
        if (race_active) {
            report_race_progress(uc, manual_pod, manual_score);
            if (gog_isolated_saves && !gog_headless_benchmark)
                gpu_timing_visible_race(report, race_load_count, track_sample.number);
            update_visible_route(uc, manual_pod);
            if (autopilot_forks) choose_route(uc);
            if (autopilot_side_line || autopilot_forks) take_side_line(uc);
            // Every eighth picture, each time further on in the scene tree.
            if (track_sample.last_lap == 0 && track_sample.progress_bp >= lose_from && track_sample.progress_bp < lose_to
                && track_sample.number % 8 == 0) {
                static const unsigned nodes[] = {1, 12, 40, 90, 160, 260, 400, 600, 900, 1300};
                const unsigned node = nodes[lose_count++ % (sizeof(nodes) / sizeof(*nodes))];
                fprintf(report, "race_picture_lost=%u node=%u progress_bp=%u\n", lose_count, node, track_sample.progress_bp);
                race_tick_lose_picture(node);
            }
#if VITA_GOG_WORLD_CULL
            flicker_probe();
#endif
            // Diagnostic (marker race-photos): four images of the first race for picture checks.
            if (race_photos && race_load_count == 2 && !next_graphics_capture && photo_pair) {
                // The following frame with the own pod on the original path, for a same-run comparison.
                next_graphics_capture = photo_pair;
                photo_pair = 0;
                const bool shader_pair = vita_graphics_shader_photo_pairs();
#if VITA_GOG_WORLD_CULL
                if (scene_diff) {
                    world_renderer_reference_frame();
                    world_cull_trace_next_scene();
                } else if (!shader_pair) world_renderer_original_player_frame();
#endif
                fprintf(report, "race_photo id=%u frame=%u lap=%d progress_bp=%u %s\n",
                    next_graphics_capture, track_sample.number, track_sample.last_lap, track_sample.progress_bp,
                    scene_diff ? "world=reference" : shader_pair ? "shader=uber" : "own_pod=original");
            } else if (race_photos && race_load_count == 2 && !next_graphics_capture && photo_progress_count) {
                const unsigned target = photo_next < photo_progress_count ? photo_progress[photo_next] : UINT32_MAX;
                if (track_sample.last_lap == 0 && track_sample.progress_bp >= target && track_sample.progress_bp < target + 500) {
                    next_graphics_capture = 9501 + photo_next++;
                    photo_pair = next_graphics_capture + 100;
#if VITA_GOG_WORLD_CULL
                    world_renderer_trace_player_frame();
                    if (scene_diff) world_cull_trace_next_scene();
#endif
                    fprintf(report, "race_photo id=%u frame=%u lap=%d progress_bp=%u\n", next_graphics_capture,
                        track_sample.number, track_sample.last_lap, track_sample.progress_bp);
                }
            } else if (race_photos && race_load_count == 2 && !next_graphics_capture) {
                static const unsigned photo_frames[] = {40, 400, 900, 1500};
                for (unsigned i = 0; i < sizeof(photo_frames) / sizeof(*photo_frames); ++i) {
                    if (track_sample.number != photo_frames[i]) continue;
                    next_graphics_capture = 9501 + i;
                    fprintf(report, "race_photo id=%u frame=%u lap=%d progress_bp=%u\n", next_graphics_capture,
                        track_sample.number, track_sample.last_lap, track_sample.progress_bp);
                }
            }
        }
        flicker_watch_step(race_active);
        if (race_active) {
#if VITA_GOG_WORLD_CULL
            if (catalog_probe && catalog_photo_load != 2 && manual_pod) update_catalog_probe(uc, manual_pod);
            if (catalog_photo_load && race_load_count == catalog_photo_load && track_sample.number == 12) next_graphics_capture = 9124;
            if (course_probe_current_load() && track_sample.number == 20) {
                course_probe_frame_ready = race_load_count;
                if (!catalog_probe) next_graphics_capture = 8900 + race_load_count;
                uint32_t root = 0;
                uc_mem_read(uc, 0x00e287ec, &root, sizeof(root));
                char line[120];
                snprintf(line, sizeof(line), "course_probe_frame load=%u race=%u root=%08" PRIx32 " capture=%u\n",
                    race_load_count, track_sample.number, root, next_graphics_capture);
                course_probe_note(line);
            }
#endif
#if VITA_GOG_AUTO_MENU_TEST
            if (manual_path_test) {
                const unsigned presented = track_sample.number;
                if (coarse_track_capture && (presented == 24 || presented == 57))
                    next_graphics_capture = 8000 + presented + 1;
                if (capture_graphics && (presented == 11 || presented == 23 || presented == 79 || presented == 107)) {
                    next_graphics_capture = 2000 + presented + 1;
                }
                if (presented == 1) {
                    uint32_t venue[2];
                    if (uc_mem_read(uc, 0x0050ca8c, venue, sizeof(venue)) != UC_ERR_OK || venue[0] || venue[1]) {
                        fputs("drive_result=wrong_course\n", report);
                        uc_emu_stop(uc);
                        return;
                    }
                    fputs("benchmark_course planet=0 track=0\n", report);
                    fputs("benchmark_manual_path=active\n", report);
                }
                if (!model_timing) {
                    const uint64_t now = sceKernelGetProcessTimeWide();
                    fprintf(report, "drive_frame=%u at_us=%" PRIu64 " elapsed_us=%" PRIu64 "\n", presented, now,
                        presented == 1 ? UINT64_C(0) : now - last_present);
                    last_present = now;
                }
                input->menu_script_buttons = VITA_PAD_THRUST;
                input->menu_script_lx = steering_at(presented + 1);
                if (!first_steering_request && input->menu_script_lx != 128) {
                    if (uc_mem_read(uc, manual_pod + PLAYER_STEER_TARGET, &steering_before,
                            sizeof(steering_before)) == UC_ERR_OK)
                        first_steering_request = track_sample.previous_us;
                } else if (first_steering_request && !first_steering_applied) {
                    float steer;
                    if (uc_mem_read(uc, manual_pod + PLAYER_STEER_TARGET, &steer, sizeof(steer)) == UC_ERR_OK
                        && fabsf(steer - steering_before) >= 0.05f) {
                        first_steering_applied = track_sample.previous_us;
                        first_steering_frame = presented;
                        steering_applied = steer;
                    }
                }
                if (presented == RACE_TRACK_GPU_FRAMES) {
                    if (model_timing) report_model_timing();
                    if (track_confirm_us && first_steering_applied > first_steering_request
                        && first_steering_request >= track_confirm_us) {
                        fprintf(report, "manual_first_steering frame=%u confirm_us=%" PRIu64
                            " request_us=%" PRIu64 " presented_us=%" PRIu64 " from_confirm_us=%" PRIu64
                            " input_to_frame_us=%" PRIu64 " initial=%.5f applied=%.5f\n",
                            first_steering_frame, track_confirm_us, first_steering_request,
                            first_steering_applied, first_steering_applied - track_confirm_us,
                            first_steering_applied - first_steering_request, steering_before, steering_applied);
                    }
                    if (mesh_diagnostics) race_tick_mesh_profile_report();
                    if (boonta_tick_profile) race_tick_cost_report();
                    fputs("drive_result=complete\n", report);
                    headless_done = true;
                    uc_emu_stop(uc);
                    return;
                }
            }
#endif
        } else {
            update_visible_route(uc, 0);
        }
        // Point 18 (default since 08.92, marker postrace-off disables it): the port paths keep running after the finish while
        // the course of this load is still shown.
        if (race_active) {
            race_screen = screen;
            race_screen_load = race_load_count;
        }
        const PostraceScene scene = postrace_fast && !race_active ? postrace_scene(uc, screen) : POSTRACE_NONE;
        const bool postrace = scene != POSTRACE_NONE;
        const bool prestart = prestart_scene();
        outside_race_scene = (prestart || postrace) && !outside_race_old;
        win32_input_after_finish(scene == POSTRACE_TIMES);
        note_postrace_ending(scene == POSTRACE_ENDING);
        prestart_pictures += prestart && outside_race_scene && prestart_parallel;
        race_tick_present(race_active || prestart || postrace, 0);
        return;
    }
#endif
#if !VITA_GOG_BUDGET_PROFILE
    (void)graphics_us;
    (void)win32_us;
#endif
    if (player == 0 || !input->drive_override) {
        return;
    }
    uint64_t now = sceKernelGetProcessTimeWide();
    float position[3], speed, steering;
    if (uc_mem_read(uc, player + PLAYER_POSITION, position, sizeof(position)) != UC_ERR_OK
        || uc_mem_read(uc, player + PLAYER_SPEED, &speed, sizeof(speed)) != UC_ERR_OK
        || uc_mem_read(uc, player + PLAYER_STEER_TARGET, &steering, sizeof(steering)) != UC_ERR_OK) {
        fputs("drive_result=unreadable_player\n", report);
        input->drive_override = false;
#if VITA_GOG_GEOMETRY_BUDGET
        set_world_bypass(uc, false);
#endif
        fflush(report);
        return;
    }
#if VITA_GOG_RACE_PLAY
    const bool quiet = race_drive_quiet_frame();
#endif
    ++frame;
#if VITA_GOG_RACE_PLAY
    // Separate image probe for the first left/right request after frame 103.
    if (capture_steering && ando_line && frame >= 102 && frame <= 105) {
        next_graphics_capture = 2000 + frame + 1;
    } else if (capture_graphics && (frame == 11 || frame == 23 || frame == 79 || frame == 107
            || (collision_replay && (frame == 255 || frame == 399 || frame == 599 || frame == 759)))) {
        next_graphics_capture = 2000 + frame + 1;
    }
    if (replay_requested()) {
        uint32_t seed;
        if (uc_mem_read(uc, REPLAY_RNG, &seed, sizeof(seed)) == UC_ERR_OK) {
            fprintf(report, "replay_tick=%u serial=%" PRIu32 " rng=%08" PRIx32 "\n", frame, replay_ticks, seed);
        }
        if (!collision_replay_laps || frame <= 128 || (frame & 63u) == 0) report_racer_poses(uc, frame);
#if VITA_GOG_COLLISION_LIVE
        if (collision_replay && !collision_replay_laps) collision_tick_trace_frame(frame);
#endif
    } else if ((chain_benchmark || spline_benchmark || (brief_benchmark && !benchmark_auto_lap))
        && (frame == 1 || frame == 9 || frame == 24 || frame == 65 || frame == 128)) {
        report_racer_poses(uc, frame);
    }
    if (benchmark_input_log && frame >= 9) {
        const unsigned phase = (frame - 9) % 4;
        input_latency_benchmark(report, frame, phase == 1 || phase == 2);
        now = sceKernelGetProcessTimeWide();
    }
    if (benchmark_list_memory) {
        static uint64_t previous_graphics_us, previous_win32_us;
        if (frame > 1) {
            fprintf(report, "race_host_frame=%u graphics_us=%" PRIu64 " win32_us=%" PRIu64 "\n",
                frame, graphics_us - previous_graphics_us, win32_us - previous_win32_us);
        }
        previous_graphics_us = graphics_us;
        previous_win32_us = win32_us;
    }
    if (race_drive_benchmark_audio()) {
        vita_audio_report(report, frame);
        win32_audio_report(report, frame);
    }
    uint32_t score;
    const uint32_t active_pod = (benchmark_play || benchmark_static_track || race_drive_benchmark_mesh_inputs()
        || race_drive_benchmark_mesh_reads()) ? racing_pod(uc, &score) : 0;
    if (active_pod) {
        const uint32_t pod = active_pod;
        if (frame == 1) track_sample.last_lap = -1;
        const int32_t previous_lap = track_sample.last_lap;
        report_race_progress(uc, pod, score);
        if (collision_replay_laps && frame > 128 && (frame & 63u) && track_sample.last_lap != previous_lap) {
            fprintf(report, "race_replay_lap frame=%u lap=%" PRId32 "\n", frame, track_sample.last_lap);
            report_racer_poses(uc, frame);
        }
        if (ando_photo() && track_sample.last_lap == 0) {
            bool take = false;
            uint32_t flags = 0;
            if (ando_line && track_sample.progress_bp >= 430 && track_sample.progress_bp < 850) {
                uc_mem_read(uc, player + PLAYER_FLAGS, &flags, sizeof(flags));
                const bool guide = (flags & UINT32_C(0x08000000)) != 0;
                if (ando_photos == 0 && guide && speed < 60.0f) {
                    ando_guide_start = frame;
                    take = true;
                } else if (ando_photos == 1 && guide && frame == ando_guide_start + 1) take = true;
                else if (ando_photos < 3 && ando_guide_start && guide && frame >= ando_guide_start + 12) take = true;
                else if (ando_photos == 3 && !guide && speed >= 60.0f) take = true;
            } else if (!ando_line && ando_photos < 3 && track_sample.progress_bp >= 490 && track_sample.progress_bp < 650) {
                take = true;
            }
            if (take) {
                next_graphics_capture = 8801 + ando_photos++;
                fprintf(report, "ando_photo_select id=%u frame=%u progress_bp=%u speed=%.3f flags=%08" PRIx32 "\n",
                    next_graphics_capture, frame + 1, track_sample.progress_bp, (double)speed, flags);
            }
        }
        const unsigned sector_lap = wall_replay ? 1 : 3;
        const unsigned sector_first = wall_replay ? 5200 : 6850;
        const unsigned sector_last = wall_replay ? 5400 : 8000;
        if (sector_replay && !sector_capture_done && track_sample.last_lap == (int)sector_lap - 1
            && track_sample.progress_bp >= sector_first && track_sample.progress_bp < sector_last) {
            if (!boonta_replay_begin(report, frame + 1)) {
                fputs("boonta_sector_replay_error=begin\n", report);
                uc_emu_stop(uc);
                return;
            }
            sector_capture_done = 1;
            fprintf(report, "boonta_sector_replay lap=%u progress_bp=%u first=%u\n", sector_lap,
                track_sample.progress_bp, frame + 1);
        }
        const unsigned replay_site = distance_replay && !sector_capture_done ? 6450
            : cpu2_replay && sector_capture_done < sizeof(cpu2_landmarks) / sizeof(*cpu2_landmarks)
                ? cpu2_landmarks[sector_capture_done] : 0;
        // The CPU2 picture run is separate from the timing run. The first
        // Boonta landmark can be reached before the short timing window ends.
        if (replay_site && (cpu2_replay || frame > RACE_TRACK_GPU_FRAMES) && track_sample.last_lap == 0
            && track_sample.progress_bp >= replay_site && track_sample.progress_bp < replay_site + 150) {
            if (!boonta_replay_select(frame + 1)) {
                fputs("boonta_visibility_replay_error=record_selection\n", report);
                uc_emu_stop(uc);
                return;
            }
            ++sector_capture_done;
            fprintf(report, "boonta_%s_site progress_bp=%u frame=%u\n", distance_replay ? "distance" : "cpu2",
                track_sample.progress_bp, frame + 1);
        }
        if (coarse_track_replay && frame > RACE_TRACK_GPU_FRAMES && track_sample.last_lap == 0
            && sector_capture_done < sizeof(coarse_track_landmarks) / sizeof(*coarse_track_landmarks)
            && track_sample.progress_bp >= coarse_track_landmarks[sector_capture_done]
            && track_sample.progress_bp < coarse_track_landmarks[sector_capture_done] + 150) {
            if (!boonta_replay_select(frame + 1)) {
                fputs("boonta_missing_track_error=record_selection\n", report);
                uc_emu_stop(uc);
                return;
            }
            ++sector_capture_done;
            fprintf(report, "boonta_missing_track_site=%u progress_bp=%u frame=%u\n",
                sector_capture_done, track_sample.progress_bp, frame + 1);
        }
        if (canyon_capture && frame > RACE_TRACK_GPU_FRAMES && track_sample.last_lap == 0
            && sector_capture_done < sizeof(canyon_landmarks) / sizeof(*canyon_landmarks)
            && track_sample.progress_bp >= canyon_landmarks[sector_capture_done]
            && track_sample.progress_bp < canyon_landmarks[sector_capture_done] + 175) {
            next_graphics_capture = 7500 + ++sector_capture_done;
            fprintf(report, "boonta_canyon_capture id=%u frame=%u progress_bp=%u\n",
                next_graphics_capture, frame + 1, track_sample.progress_bp);
            if (sector_capture_done == sizeof(canyon_landmarks) / sizeof(*canyon_landmarks))
                canyon_last_frame = frame + 3;
        }
        if (boonta_landmark_capture && track_sample.last_lap == 0
            && sector_capture_done < sizeof(boonta_landmark_targets) / sizeof(*boonta_landmark_targets)) {
            const unsigned target = boonta_landmark_targets[sector_capture_done];
            if (track_sample.progress_bp >= target && track_sample.progress_bp < target + 150) {
                uint32_t camera, matrix[12];
                uint32_t camera_signature = 0;
                if (uc_mem_read(uc, 0x00df7f2c, &camera, sizeof(camera)) == UC_ERR_OK && camera
                    && uc_mem_read(uc, camera + 8, matrix, sizeof(matrix)) == UC_ERR_OK) {
                    camera_signature = UINT32_C(2166136261);
                    for (unsigned index = 0; index < sizeof(matrix) / sizeof(*matrix); ++index)
                        camera_signature = (camera_signature ^ matrix[index]) * UINT32_C(16777619);
                }
                next_graphics_capture = 8400 + ++sector_capture_done;
                fprintf(report, "boonta_landmark_capture id=%u frame=%u target_bp=%u progress_bp=%u"
                    " camera=%08" PRIx32 " turn=%.6f speed=%.3f x=%.5f y=%.5f z=%.5f\n",
                    next_graphics_capture, frame + 1, target, track_sample.progress_bp,
                    camera_signature, (double)steering, (double)speed,
                    (double)position[0], (double)position[1], (double)position[2]);
                if (sector_capture_done == sizeof(boonta_landmark_targets) / sizeof(*boonta_landmark_targets))
                    canyon_last_frame = frame + 3;
            }
        }
        if (!sector_replay && !coarse_track_replay && sector_capture && track_sample.last_lap == 2) {
            static const unsigned landmarks[] = {6200, 6900, 7600};
            if (sector_capture_done < sizeof(landmarks) / sizeof(*landmarks)
                && track_sample.progress_bp >= landmarks[sector_capture_done] && track_sample.progress_bp < 8000) {
                next_graphics_capture = 7600 + ++sector_capture_done;
                fprintf(report, "boonta_sector_capture id=%u frame=%" PRIu32 " progress_bp=%u\n",
                    next_graphics_capture, track_sample.number + 1, track_sample.progress_bp);
                report_racer_poses(uc, track_sample.number);
            }
        }
    }
#endif
#if VITA_GOG_FRAME_PHASES
#if VITA_GOG_RACE_PLAY
    report_frame_phases(!quiet && (!benchmark_auto_lap || frame <= RACE_TRACK_GPU_FRAMES || frame % 60 == 0));
#else
    report_frame_phases(true);
#endif
#endif
#if VITA_GOG_BUDGET_PROFILE
    if (frame == 1) {
        first_graphics_us = graphics_us;
        first_win32_us = win32_us;
    }
#endif
    fprintf(report, "drive_frame=%u at_us=%" PRIu64 " elapsed_us=%" PRIu64
        " lx=%u turn=%.6f speed=%.3f x=%.3f y=%.3f z=%.3f\n",
        frame, now - guest_started, now - last_present, input->drive_lx, steering,
        speed, position[0], position[1], position[2]);
#if VITA_GOG_RACE_FLOW
#if VITA_GOG_RACE_PLAY
    if (!quiet && (!benchmark_auto_lap || frame <= RACE_TRACK_GPU_FRAMES || frame % 60 == 0))
#endif
    report_race_clock(uc);
#endif
#if VITA_GOG_GEOMETRY_BUDGET
    uint32_t ticks;
    double total;
    float delta;
    if (uc_mem_read(uc, TIMER_TICKS, &ticks, sizeof(ticks)) != UC_ERR_OK
        || uc_mem_read(uc, TIMER_TOTAL, &total, sizeof(total)) != UC_ERR_OK
        || uc_mem_read(uc, TIMER_FLOAT_DELTA, &delta, sizeof(delta)) != UC_ERR_OK) {
        fputs("geometry_budget_error=timer_read\n", report);
        set_world_bypass(uc, false);
        fflush(report);
        uc_emu_stop(uc);
        return;
    }
#if VITA_GOG_RACE_PLAY
    if (!quiet)
#endif
    fprintf(report, "geometry_budget_frame=%u scene_calls=%u sim_tick=%" PRIu32 " sim_total=%.7f sim_delta=%.7f\n",
        frame, world_calls, ticks, total, delta);
    world_calls = 0;
#endif
    last_present = now;
    input->drive_lx = ando_probe ? 128 : steering_at(frame + 1);
    if (ando_line && frame >= 103) {
        const bool braking = ando_photos < 3 && track_sample.progress_bp >= 435 && track_sample.progress_bp < 740;
        input->drive_buttons = !braking || speed < 38.0f ? VITA_PAD_THRUST : speed > 53.0f ? VITA_PAD_BRAKE : 0;
        if (frame < 132 || (braking && ando_guide_start && frame <= ando_guide_start + 12))
            input->drive_lx = ando_line;
        if (frame == 103)
            fprintf(report, "drive_steer_request frame=%u input=%u at_us=%" PRIu64 "\n",
                frame, input->drive_lx, sceKernelGetSystemTimeWide());
    }
    unsigned last_frame = LAST_FRAME;
    bool finished = true;
#if VITA_GOG_RACE_PLAY
    if (collision_replay && !collision_replay_laps) {
        last_frame = 768;
    } else if (benchmark_auto_lap) {
        last_frame = 24000;
        enum { POD_FINISH_FLAGS = 0x64, FINISHED = 0x02000000 };
        uint32_t flags;
        finished = frame > 128 && track_sample.last_lap == 2
            && uc_mem_read(uc, player + POD_FINISH_FLAGS, &flags, sizeof(flags)) == UC_ERR_OK && (flags & FINISHED);
        if ((canyon_capture || boonta_landmark_capture) && canyon_last_frame && frame == canyon_last_frame) {
            fputs(boonta_landmark_capture ? "boonta_landmark_result=complete\n"
                : "boonta_canyon_result=complete\n", report);
            finished = true;
        }
        if (finished) last_frame = frame;
    } else if (benchmark_static_track || benchmark_play) {
        last_frame = RACE_TRACK_GPU_FRAMES;
    }
    if (ando_photo()) {
        last_frame = ando_photos == (ando_line ? 4u : 3u) && !next_graphics_capture ? frame : 310;
        if (frame == last_frame) fprintf(report, "ando_photo_done captures=%u progress_bp=%u\n", ando_photos, track_sample.progress_bp);
    }
    if (boonta_world == BOONTA_WORLD_REPLAY && !coarse_track_replay && boonta_replay_frames()) {
        // Keep the live texture and surface generations from the recorded window.
        last_frame = frame;
        if (sector_replay || distance_replay || cpu2_replay) {
            finished = true;
            fprintf(report, "boonta_sector_replay_capture_complete first=%u last=%u\n",
                boonta_replay_frame(0), boonta_replay_frame(boonta_replay_frames() - 1));
        }
    }
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_COLLISION_LIVE
    if (collision_replay_laps) {
        collision_tick_trace_frame(frame);
        if (frame == last_frame && finished && frame > 128 && (frame & 63u)) report_racer_poses(uc, frame);
    }
#endif
    if (frame == last_frame) {
        input->drive_override = false;
#if VITA_GOG_GEOMETRY_BUDGET
        if (!set_world_bypass(uc, false)) {
            return;
        }
#endif
#if VITA_GOG_BUDGET_PROFILE
        fprintf(report, "geometry_budget_host graphics_us=%" PRIu64 " win32_us=%" PRIu64 " frames=%u\n",
            graphics_us - first_graphics_us, win32_us - first_win32_us, frame - 1);
        stop_guest_pc_profile(report);
#endif
#if VITA_GOG_MESH_PREPARE_PROBE
        mesh_prepare_probe_run(report);
#elif VITA_GOG_WORLD_PROFILE
        mesh_transform_replay();
#endif
#if VITA_GOG_RACE_PLAY
        input_latency_drain(report);
        if (benchmark_mesh_profile || mesh_diagnostics
#if VITA_GOG_WORLD_CULL
            || world_renderer_attribution_requested()
#endif
        ) race_tick_mesh_profile_report();
        if (benchmark_tick_cost || boonta_tick_profile) race_tick_cost_report();
#if VITA_GOG_COLLISION_LIVE
        report_collision_sector();
#endif
#endif
        fputs(finished ? "drive_result=complete\n" : "drive_result=lap_limit\n", report);
#if VITA_GOG_RACE_PLAY
        race_tick_present(false, frame);
        benchmark = false;
        fputs("race_input_mode=manual\n", report);
        if (gog_headless_benchmark) {
            headless_done = finished;
            uc_emu_stop(uc);
        }
#endif
    }
#if VITA_GOG_RACE_TICK
    bool racing = input->drive_override;
#if VITA_GOG_RACE_PLAY
    if (!benchmark) {
        racing = racing_pod(uc, NULL) != 0;
    }
#endif
    race_tick_present(racing, frame);
#endif
#if VITA_GOG_RACE_PLAY
    if ((benchmark_input_log || benchmark_pod_lod || benchmark_list_memory || benchmark_port_paths
            || benchmark_vehicle || benchmark_static_track || benchmark_play) && frame != last_frame) return;
#endif
    fflush(report);
}
