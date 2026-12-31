#ifndef VITA_GOG_RACE_DRIVE_H
#define VITA_GOG_RACE_DRIVE_H

#include "win32_input.h"

#include <stdio.h>

enum { GOG_RACE_LOAD = 0x0045b290 };

bool race_drive_install(uc_engine *uc, Win32Input *input, FILE *log);
void race_drive_start(uint64_t guest_start);
bool race_drive_benchmark_time_laps(void);
bool race_drive_menu_renderer(void);
bool race_drive_matrix_pair(void);
bool race_drive_manual_path_test(void);
unsigned race_drive_load_count(void);
// The ground meshes the own pod crossed in the last race and the sky they switched.
void race_drive_report_ground(void);
int32_t race_drive_menu_screen(uc_engine *uc);
// Diagnostic (marker menu-scene-test): the game function and its two arguments that open scene 16 or 17 from the race menu.
uint32_t race_drive_menu_scene_request(uc_engine *uc, uint32_t args[2]);
// Diagnostic (marker dust-test): the game function and its arguments that spawn one ground dust cloud at an engine of the own pod.
uint32_t race_drive_dust_request(uc_engine *uc, uint32_t args[8], unsigned *count);
void race_drive_present(uc_engine *uc, uint64_t graphics_us, uint64_t win32_us);
#if VITA_GOG_RACE_PLAY
bool race_drive_benchmark(void);
#if VITA_GOG_WORLD_CULL
void race_drive_course_probe_world(unsigned scene, unsigned meshes, unsigned triangles);
#endif
bool race_drive_benchmark_viewport_memory(void);
bool race_drive_benchmark_list_pack(void);
bool race_drive_benchmark_mesh_inputs(void);
bool race_drive_benchmark_mesh_groups(void);
bool race_drive_benchmark_dispatch(void);
bool race_drive_benchmark_audio(void);
bool race_drive_benchmark_wave_io(void);
bool race_drive_benchmark_format(void);
bool race_drive_benchmark_pod_lod(void);
bool race_drive_benchmark_pod_prep(void);
bool race_drive_benchmark_pod_near(void);
bool race_drive_pod_lod_reference(void);
int32_t race_drive_pod_lod_threshold(void);
bool race_drive_retained_models(void);
bool race_drive_native_models(void);
bool race_drive_racer_model(void);
bool race_drive_racer_direct(void);
bool race_drive_planet_model(void);
bool race_drive_retained_player_only(void);
bool race_drive_retained_track(void);
bool race_drive_retained_track_bundles(void);
bool race_drive_late_mesh_window(void);
bool race_drive_mesh_diagnostics(void);
bool race_drive_model_timing(void);
typedef enum { BOONTA_WORLD_OFF, BOONTA_WORLD_REFERENCE, BOONTA_WORLD_EMPTY, BOONTA_WORLD_REPLAY } BoontaWorldMode;
BoontaWorldMode race_drive_boonta_world(void);
bool race_drive_boonta_sector_replay(void);
bool race_drive_coarse_track_replay(void);
bool race_drive_distance_replay(void);
bool race_drive_cpu2_replay(void);
bool race_drive_pod_effects_replay(void);
unsigned race_drive_boonta_frame(void);
unsigned race_drive_prestart_pictures(void);  // pictures of the camera flight and countdown with the native track, stays until the next load
bool race_drive_before_start(void);  // from the load of a course to its first race frame
bool race_drive_outside_race(uc_engine *uc);  // the course is shown without a race: camera flight, countdown, times after the finish
unsigned race_drive_race_progress(void);
int race_drive_race_lap(void);  // from 0
bool race_drive_boonta_tick_profile(void);
bool race_drive_boonta_tick_sampled(void);
bool race_drive_region_sampled(void);
bool race_drive_region_sampled_at(unsigned picture);
bool race_drive_menu_sampled(void);
bool race_drive_menu_outside(void);
int32_t race_drive_menu_sample_screen(void);
bool race_drive_boonta_live_enabled(void);
bool race_drive_boonta_native_connection(void);
bool race_drive_profile_initial_tick_checks(void);
bool race_drive_take_prerelease_tick(void);
#if VITA_GOG_WORLD_CULL
void race_drive_replay_distance(float factor);
void race_drive_replay_world_clip(bool trace, bool guest_clip);
void race_drive_world_view(uc_engine *uc, uint32_t viewport);
#endif
bool race_drive_menu_tick_trial(void);
bool race_drive_menu_tick_play(void);
bool race_drive_load_islands(void);
bool race_drive_load_models(void);
bool race_drive_load_tga(void);
bool race_drive_load_scene(void);
bool race_drive_load_free(void);
bool race_drive_load_settings(void);
bool race_drive_load_tick(void);
bool race_drive_load_sampled(void);
bool race_drive_keep_jit(void);                        // 11.43: the emulator keeps its translated code at a race transition
bool race_drive_first_menu(void);                     // 11.43: the first menu picture after a load on the paths of the menu
int32_t race_drive_first_menu_screen(uc_engine *uc);  // its screen; -1: a race runs or loads
bool race_drive_transition_trace(void);
bool race_drive_postrace_exit_ready(void);
bool race_drive_menu_cursor_buttons(uint32_t *buttons);
bool race_drive_menu_dpad_cursor(void);
bool race_drive_menu_gui(uc_engine *uc);
void race_drive_report_menu(uc_engine *uc, uint32_t key);
bool race_drive_ground_contact_trial(void);
bool race_drive_vector_length_trial(void);
bool race_drive_legacy_collision_dispatch(void);
bool race_drive_collision_replay(void);
void race_drive_count_sector_tick(void);
unsigned race_drive_take_graphics_capture(void);
bool race_drive_backbuffer_color(uc_engine *uc, uint32_t *rgb);
bool race_drive_benchmark_native_mesh(void);
bool race_drive_benchmark_wide_mesh(void);
bool race_drive_benchmark_draw_stream(void);
bool race_drive_benchmark_play(void);
bool race_drive_collision_reference(void);
bool race_drive_collision_bounds(void);
bool race_drive_benchmark_tick_cost(void);
unsigned race_drive_tick_cost_lap_window(void);
bool race_drive_benchmark_heap(void);
bool race_drive_frame_cost_active(void);
bool race_drive_quiet_frame(void);
void race_drive_note_swap(uint64_t elapsed);
void race_drive_report_frame_cost(uint64_t flip_us, uint64_t diagnostics_us, uint64_t win32_us);
unsigned race_drive_chain_benchmark(void);
unsigned race_drive_spline_benchmark(void);
uint32_t race_drive_autopilot_pod(void);
bool race_drive_benchmark_laps_started(void);
bool race_drive_auto_lap(void);
bool race_drive_headless_done(void);
bool race_drive_benchmark_list_memory(void);
bool race_drive_benchmark_port_paths(void);
bool race_drive_benchmark_preview_load(void);
bool race_drive_preview_arm_alloc(void);
bool race_drive_benchmark_vehicle(void);
bool race_drive_vehicle_original(void);
typedef enum { LINKED_VEHICLE_OFF, LINKED_VEHICLE_PAIR, LINKED_VEHICLE_POSES_REF, LINKED_VEHICLE_POSES_ARM } LinkedVehicleTest;
LinkedVehicleTest race_drive_linked_vehicle_test(void);
bool race_drive_replay_clock(uint32_t *milliseconds);
bool race_drive_indexed_wave_opens(void);
bool race_drive_audio_enabled(void);
bool race_drive_benchmark_mesh_reads(void);
bool race_drive_benchmark_projection(void);
bool race_drive_benchmark_mesh_pipeline(void);
enum { RACE_TRACK_GPU_FRAMES = 128 };
bool race_drive_benchmark_static_track(void);
bool race_drive_benchmark_mesh_profile(void);
#endif
#if VITA_GOG_VERIFY_VIEWPORT_MEMORY
bool race_drive_read_pod_state(uc_engine *uc, uint32_t state[5]);
#endif
#if VITA_GOG_RACE_SCENE
void race_drive_scene_finished(void);
#endif
#if VITA_GOG_RACE_HUD
void race_drive_scene_started(void);
void race_drive_hud_finished(void);
#endif
#if VITA_GOG_HUD_CAPTURE
unsigned race_drive_capture_frame(void);
#endif
#if VITA_GOG_RACE_LIST
void race_drive_list_phase(bool entering);
#endif

#endif
