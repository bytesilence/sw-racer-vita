#ifndef VITA_WIN32_DRAW_H
#define VITA_WIN32_DRAW_H

#include "surface_slots.h"
#include "vita_graphics.h"
#include "win32_callback.h"

#include <stdbool.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

enum {
    WIN32_DRAW_THUNK_BASE = 0x50002000,
    WIN32_DRAW_THUNK_STRIDE = 8,
    WIN32_DRAW_METHOD_SLOTS = 64,
    WIN32_DRAW_DEVICE_COUNT = 8,
    WIN32_DRAW_SURFACE_COUNT = 2048,
    WIN32_DRAW_DEPTH_KEPT = 188,
    WIN32_DRAW_SURFACE_SLABS = 208,
    WIN32_DRAW_PALETTE_COUNT = 4,
    WIN32_DRAW_PALETTE_ENTRIES = 256,
    WIN32_D3D_DEVICE_COUNT = 4,
    WIN32_D3D_VIEWPORT_COUNT = 4,
};

typedef enum {
    WIN32_DIRECTDRAW,
    WIN32_DIRECTDRAW4,
    WIN32_DIRECT3D3,
    WIN32_DIRECTDRAW_SURFACE4,
    WIN32_DIRECTDRAW_PALETTE,
    WIN32_D3D_DEVICE3,
    WIN32_D3D_VIEWPORT3,
    WIN32_D3D_TEXTURE2,
    WIN32_DRAW_INTERFACE_COUNT,
} Win32DrawInterface;

typedef struct {
    uint32_t references[WIN32_DIRECTDRAW_SURFACE4];
    uint32_t window;
    uint32_t cooperative_level;
    bool mode_set;
} Win32DrawDevice;

typedef struct {
    uint32_t references;
    uint32_t caps;
    unsigned generation;
    unsigned attached;
    unsigned buffer;
    unsigned width, height;
    unsigned format;
#if VITA_GOG_RACE_PLAY
    uint8_t texture_opacity;  // WIN32_TEXTURE_…, 0 not looked at yet
    uint32_t boonta_texture;
    // 11.91: a source picture whose copy was made while the course loaded: number + 1 and generation of that copy.
    uint16_t early_copy;
    unsigned early_generation;
#endif
    uint32_t texture;
    bool dirty;
    bool locked;
} Win32DrawSurface;

typedef struct {
    void *pixels;
    uint32_t address, bytes;
    // 11.50: a whole fill that nobody has read yet (win32_draw.c buffer_pixels).
    bool fill_waits;
    uint16_t fill_color;
    uint32_t fill_count;
} Win32DrawBuffer;

typedef struct {
    uint32_t references;
    uint32_t caps;
    uint32_t entries[WIN32_DRAW_PALETTE_ENTRIES];
} Win32DrawPalette;

typedef struct {
    uint32_t size, x, y, width, height;
    float clip_x, clip_y, clip_width, clip_height, min_depth, max_depth;
} Win32ViewportDesc;

typedef struct {
    uint32_t references;
    Win32ViewportDesc desc;
} Win32Viewport;

typedef struct {
    uint32_t references;
    unsigned parent, surface;
    uint32_t viewport;
    uint32_t texture;
    bool viewport_current;
    bool scene_open, scene_changed, frame_ready;
#if VITA_GOG_RACE_PLAY
    unsigned race_color_frame, race_color_clears;
#endif
    float transforms[3][16];
    VitaGraphicsTarget target;
    uint32_t render_state[64];
    uint32_t texture_stage[19];
} Win32Device3;

typedef struct {
    Win32DrawDevice devices[WIN32_DRAW_DEVICE_COUNT];
    Win32DrawSurface *surfaces;
    Win32DrawBuffer *buffers;
    void *surface_slabs[WIN32_DRAW_SURFACE_SLABS];
    int32_t surface_slab_blocks[WIN32_DRAW_SURFACE_SLABS];
    SurfaceSlots *slots;     // the places of the buffers
    SlotSet used_surfaces;
    unsigned surface_generation;
    unsigned live_surfaces, peak_surfaces, material_surface_borrows;
    Win32DrawPalette palettes[WIN32_DRAW_PALETTE_COUNT];
    Win32Device3 d3d_devices[WIN32_D3D_DEVICE_COUNT];
    Win32Viewport viewports[WIN32_D3D_VIEWPORT_COUNT];
    VitaGraphics *graphics;
    FILE *log;
    uint32_t attached_window;
    unsigned created_count;
    unsigned mode_callbacks;
    unsigned d3d_callbacks;
    unsigned mode_changes;
    unsigned created_surfaces;
    unsigned presented_frames;
    unsigned depth_callbacks;
    unsigned created_d3d_devices;
    unsigned active_viewports;
    unsigned render_state_changes;
    unsigned texture_stage_changes;
    unsigned surface_copies;
    bool fill_at_once;  // marker backbuffer-fill-old
    bool fill_keeps_frame;  // 11.64, marker fill-keeps-frame: see cover_frame
    unsigned frames_covered;
    unsigned fills_put_off, fills_made_good;
#if VITA_GOG_RACE_PLAY
    // 11.94 (point 85): the last whole fill of the back buffer that no 3D scene has taken over yet, see begin_menu_color.
    bool menu_clear_off, scene_fill_due;  // marker menu-clear-off
    unsigned scene_fill_surface, menu_color_clears;
    uint32_t scene_fill_rgb;
#endif
    unsigned loaded_textures;
    unsigned drawn_batches, drawn_triangles, gpu_frames;
#if VITA_GOG_RACE_PLAY
    struct {
        unsigned device, frame;
        unsigned tried, admitted, state, surfaces, target, fresh_target;
        uint32_t color;
        bool active, clear_color;
    } deferred_flip;
    bool probe_surface_heap;
    unsigned early_edits;  // 11.91: source pictures changed after their copy was made (win32_draw_early_texture)
    struct Win32TextureTrace *texture_trace;
    unsigned depth_mode, depth_frame;
    struct BoontaTextureCache *boonta_textures;
    unsigned boonta_capture, boonta_clear_gpu_frame, boonta_world_draws, boonta_hud_draws, boonta_mixed_draws;
    unsigned boonta_previous_world, boonta_previous_hud, boonta_previous_mixed, boonta_previous_draws;
    unsigned depth_captures, depth_sun_case[2];
    bool depth_ahead, depth_linear, depth_linear_audit;
    bool sun_depth_trace, depth_previous, depth_points_trace, depth_new_wait;
    unsigned depth_previous_hits, depth_previous_missing, depth_previous_stale, depth_new_pictures, depth_new_points, depth_unanswered;
    unsigned depth_kept_pictures, depth_kept_points;
    // 11.53: the last depth value each sun cell, pod and streak got, and in which picture (0: none), for a picture without a query.
    struct {
        const VitaGraphicsTarget *target;
        unsigned load, frame[WIN32_DRAW_DEPTH_KEPT];
        uint16_t value[WIN32_DRAW_DEPTH_KEPT];
    } depth_last;
    unsigned sun_trace_load, sun_trace_previous, sun_trace_state, sun_trace_streak;
    unsigned sun_trace_cases, sun_trace_capture;
    unsigned sun_trace_count, sun_trace_capture_record;
    struct {
        char source[256], consumer[256];
        unsigned frame;
        float pose[12], planes[2];
        bool valid_camera;
    } sun_trace_record[8];
    VitaDepthFrame depth_frames[2], *deferred_depth_frames;
    struct Win32DepthTrace {
        uint64_t began, elapsed, submit_wait, fence_wait;
        unsigned render_frame, depth_frame, framebuffer, points, source;
    } *depth_trace;
    unsigned depth_trace_count, deferred_depth_queued, deferred_depth_hits;
    unsigned depth_prepared, depth_hits, depth_different, depth_pending;
    uint64_t depth_prefetch_hit_us, depth_linear_issue_us, depth_linear_submit_wait_us, depth_linear_fence_wait_us;
    unsigned depth_linear_queued, depth_linear_hit, depth_linear_invalid, depth_linear_fallback;
    unsigned depth_linear_checks, depth_linear_different, depth_linear_reported_load;
#endif
    uint64_t last_primary_present_us;
    bool loading_bar_open;  // copies of the loading bar are not shown one by one
    unsigned primary_frames;
    VitaGraphicsVertex *vertices;
    uint16_t *indices;
    size_t vertex_capacity, index_capacity;
} Win32Draw;

bool win32_draw_setup(uc_engine *uc, Win32Draw *draw);
void win32_draw_close(Win32Draw *draw);
#if VITA_GOG_RACE_PLAY
// Fog of the device's current render states (colour, start, end; off without table fog).
void win32_draw_fog(const Win32Device3 *device, VitaGraphicsState *state);
bool win32_draw_fog_reported(void);
// Strips beside the 4:3 picture in the front end: FLAT_PAGE_ALWAYS black (a flat page is on), FLAT_PAGE_WATCH black as long as the
// picture still draws a flat page over the whole 4:3 area, FLAT_PAGE_OFF shown.
typedef enum { FLAT_PAGE_OFF, FLAT_PAGE_WATCH, FLAT_PAGE_ALWAYS } FlatPageMode;
void win32_draw_flat_page(FlatPageMode mode);
// Diagnostic (marker dust-test): log the draw states that use these Direct3D texture objects (at most 80 lines).
void win32_draw_watch_textures(const uint32_t *objects, unsigned count);
bool win32_draw_texture_watched(uint32_t object);  // one of these: the ground dust
// Marker ground-dust-off: draws with the watched textures are left out.
void win32_draw_hide_watched(bool hide);
void win32_draw_soften_watched(bool soften);
void win32_draw_watched_depth_off(bool off);
void win32_draw_log_watched(bool log);
// Host memory of surface pixels at a guest address; NULL for other addresses.
void *win32_draw_surface_bytes(uint32_t address, size_t bytes);
void win32_draw_abandon_picture(void);
bool win32_draw_world_texture(Win32Draw *draw, uint32_t object, uint32_t *texture);
// 11.91 (course_textures.c): a copy the game made before its first drawing goes to the GPU at once. If the game changes the source picture
// after that, the copy follows, as if it had been made at the first drawing.
bool win32_draw_early_texture(Win32Draw *draw, uint32_t source, uint32_t copy);
bool win32_draw_retained_texture(const Win32Draw *draw, uint32_t object, uint32_t texture);
enum { WIN32_TEXTURE_OPAQUE = 1, WIN32_TEXTURE_HOLES, WIN32_TEXTURE_GRADED };
bool win32_draw_retained_opaque(Win32Draw *draw, uint32_t object);
bool win32_draw_retained_cutout(Win32Draw *draw, uint32_t object);
bool win32_draw_boonta_texture_pass(Win32Draw *draw, unsigned pass);
void win32_draw_boonta_texture_report(Win32Draw *draw, unsigned pass);
bool win32_draw_boonta_begin(Win32Draw *draw);
bool win32_draw_boonta_present(Win32Draw *draw, unsigned image);
bool win32_draw_deferred_flip_begin(uc_engine *uc, Win32Draw *draw);
bool win32_draw_show_primary(Win32Draw *draw);  // true: the visible surface is on the screen
void win32_draw_deferred_flip_commit(Win32Draw *draw);
void win32_draw_deferred_flip_end(Win32Draw *draw);
void win32_draw_deferred_flip_report(const Win32Draw *draw);
#endif
const char *win32_draw_interface_name(unsigned interface);
const char *win32_draw_method_name(unsigned interface, unsigned slot);
unsigned win32_draw_method_args(unsigned interface, unsigned slot);
uint32_t win32_draw_enumerate(uc_engine *uc, const uint32_t *args, Win32GuestCallback *callback);
uint32_t win32_draw_create(uc_engine *uc, Win32Draw *draw, const uint32_t *args);
uint32_t win32_draw_call(uc_engine *uc, Win32Draw *draw, unsigned interface, unsigned slot,
    uint32_t return_to, const uint32_t *args, Win32GuestCallback *callback);

#endif
