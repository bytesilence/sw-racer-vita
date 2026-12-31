#ifndef RACER_VITA_GRAPHICS_H
#define RACER_VITA_GRAPHICS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    float x, y, z, reciprocal_w;
    uint32_t diffuse;
    uint32_t specular;
    float u, v;
} VitaGraphicsVertex;

typedef struct {
    uint32_t color_program;
    uint32_t screen_texture;
    int32_t inverse_extent, screen_offset;
    int32_t texture_blend, alpha_function, alpha_reference;
#if VITA_GOG_TRACK_CACHE || VITA_GOG_RACE_PLAY
    int32_t track_world, track_rows, track_projection;
#if VITA_GOG_RACE_PLAY
    int32_t world_far, world_uv_bias;
#endif
#endif
    unsigned width;
    unsigned height;
} VitaGraphics;

// Widescreen (08.44): the game keeps its 640 × 480 coordinates. The D3D device
// target is 960 × 544; game coordinates are scaled uniformly by 544/480 and
// centred, so the game's 640 × 480 sits inside a wider virtual screen of
// VITA_WIDE_VIRTUAL_WIDTH × 480 game pixels. The port widens the game's view so
// the side strips show the scene (see wide_view.c).
#define VITA_WIDE_TARGET_WIDTH 960u
#define VITA_WIDE_TARGET_HEIGHT 544u
#define VITA_WIDE_VIRTUAL_WIDTH (960.0f * 480.0f / 544.0f)
#define VITA_WIDE_OFFSET ((VITA_WIDE_VIRTUAL_WIDTH - 640.0f) * 0.5f)

// width × height: pixels of the wide target (960 × 544 native; smaller sizes are
// stretched to the full screen, both sides multiples of 32).
void vita_graphics_set_widescreen(bool enabled, unsigned width, unsigned height);
bool vita_graphics_widescreen(void);
// Game pixels added on each side of the 640-pixel game screen (0 in 4:3).
float vita_graphics_wide_margin(void);
// Black side strips (10.10): the main menu and its pages are full 640 × 480 pictures. The original hides the 3D scene behind
// them; the wide target would show that scene to the left and right.
void vita_graphics_side_strips(bool black);
bool vita_graphics_side_strips_black(void);
void vita_graphics_present_strips(bool black);  // render thread: the value that belongs to the picture it shows next

typedef struct {
    uint32_t framebuffer;
    uint32_t color;
    uint32_t depth;
    // Set before vita_graphics_target_open: a 640 × 480 game target becomes 960 × 544.
    bool wide;
    unsigned pixel_width, pixel_height;
#if VITA_GOG_RACE_PLAY
    uint32_t depth_view;
    bool depth_verified, depth_cpu, depth_invert_y, depth_linear;
#endif
} VitaGraphicsTarget;

#if VITA_GOG_MESH_STATIC_CACHE
typedef struct {
    float position[3], uv[2], shade;
} VitaMeshCacheVertex;

typedef struct {
    float matrix[12], focal, center[2];
} VitaMeshCacheView;

void vita_graphics_mesh_cache_probe(FILE *log, const VitaMeshCacheVertex *vertices, unsigned count,
    const VitaMeshCacheVertex *reference[2], const VitaMeshCacheView views[2]);
#endif

typedef enum {
    VITA_PIXELS_RGB565,
    VITA_PIXELS_ARGB1555,
    VITA_PIXELS_ARGB4444,
    VITA_PIXELS_ARGB8888,
} VitaPixelFormat;

typedef struct {
    uint32_t texture;
    unsigned depth_func, alpha_func, alpha_ref, cull;
    unsigned src_blend, dst_blend, texture_blend, address_u, address_v, min_filter, mag_filter;
    // Linear fog over the view depth (Direct3D table fog): none at fog_start, full at fog_end; fog_end 0: no fog.
    uint32_t fog_color;
    float fog_start, fog_end;
    bool depth_test, depth_write, blend;
    bool plume;  // the exhaust of the own pod before the start: only for the photos of vita_graphics.c, changes nothing in the picture
} VitaGraphicsState;

bool vita_graphics_open(VitaGraphics *graphics, FILE *log);
#if VITA_GOG_LIVE_INDEX_CACHE
void vita_graphics_index_present(FILE *log, bool driving);
void vita_graphics_index_close(void);
#endif
bool vita_graphics_present(VitaGraphics *graphics, FILE *log, const uint16_t *pixels,
    unsigned width, unsigned height);
bool vita_graphics_target_open(VitaGraphicsTarget *target, FILE *log, unsigned width, unsigned height);
void vita_graphics_target_close(VitaGraphicsTarget *target);
void vita_graphics_texture_close(uint32_t texture);
bool vita_graphics_texture_upload(uint32_t *texture, VitaPixelFormat format, const void *pixels,
    unsigned width, unsigned height);
#if VITA_GOG_RACE_PLAY
uint32_t vita_graphics_texture_room(void);  // bytes free for textures, after everything the game thread asked for before
#endif
bool vita_graphics_target_begin(const VitaGraphicsTarget *target, unsigned width, unsigned height);
bool vita_graphics_target_end(void);
#if VITA_GOG_RACE_PLAY
bool vita_graphics_clear_active_target(void);
bool vita_graphics_clear_race_color(const VitaGraphicsTarget *target, uint32_t rgb);
// Diagnostic (marker flicker-watch): reads every watched race image back on the
// render thread and reports background-colored areas that last one or two images.
void vita_graphics_flicker_watch_enable(FILE *log);
void vita_graphics_flicker_watch_note(bool active, int lap, unsigned progress_bp, unsigned race_frame);
#endif
bool vita_graphics_target_present(const VitaGraphics *graphics, FILE *log, const VitaGraphicsTarget *target,
    unsigned width, unsigned height);
#if VITA_GOG_HUD_CAPTURE
void vita_graphics_hud_backdrop(void);
void vita_graphics_target_capture(FILE *log, const VitaGraphicsTarget *target,
    unsigned width, unsigned height, const char *mode, unsigned frame);
#endif
unsigned vita_graphics_render_raster_updates(void);
bool vita_graphics_draw(const VitaGraphics *graphics, const VitaGraphicsState *state, unsigned width,
    unsigned height, const VitaGraphicsVertex *vertices, unsigned vertex_count, const uint16_t *indices, unsigned count);
#if VITA_GOG_RACE_PLAY
#include <stdatomic.h>
enum { VITA_DEPTH_SAMPLES = 256 };
typedef struct {
    uint16_t x, y;
} VitaDepthPoint;

typedef struct {
    VitaDepthPoint points[VITA_DEPTH_SAMPLES];
    uint16_t values[VITA_DEPTH_SAMPLES];
    uint8_t ids[VITA_DEPTH_SAMPLES]; // Which sun cell, pod, streak or sprite a point belongs to.
    atomic_int status;
    unsigned frame, count;
    uint64_t elapsed;
    const VitaGraphicsTarget *source;
    const volatile uint8_t *packed_row;
    uint32_t packed_fence;
    bool packed, eligible;
} VitaDepthFrame;

bool vita_graphics_depth_enable(const VitaGraphics *graphics, VitaGraphicsTarget *target, FILE *log,
    unsigned width, unsigned height, bool linear);
bool vita_graphics_depth_submit(const VitaGraphicsTarget *target, unsigned width, unsigned height, VitaDepthFrame *frame);
bool vita_graphics_depth_collect(const VitaDepthFrame *frame, uint16_t *depth, uint64_t *submission_wait, uint64_t *fence_wait);
bool vita_graphics_depth_sample(const VitaGraphicsTarget *target, unsigned width, unsigned height,
    const VitaDepthPoint *points, uint16_t *depth, unsigned count);
void vita_graphics_depth_close(void);
void vita_graphics_stream_close(void);
void vita_graphics_note_stage(int32_t screen, unsigned race_load, bool driving);
void vita_graphics_report_runtime(FILE *log);
void vita_graphics_set_vsync(FILE *log, bool enabled);
// 09.38, marker shader-photo-pairs: race photo pairs 95NN/96NN compare shader variants with the former program.
bool vita_graphics_shader_photo_pairs(void);
void vita_graphics_capture_frame(FILE *log, const VitaGraphicsTarget *target,
    unsigned width, unsigned height, unsigned frame);
typedef struct {
    uint32_t vertices, indices, colors;
    unsigned count, vertex_count;
} VitaRetainedMesh;

typedef struct {
    float matrix[12], focal, center[2], near_plane;
    float far_plane, uv_bias[2];
    bool world_clip, reciprocal_depth;
} VitaMeshProjection;

typedef struct {
    float rows[12], focal, center[2], near_plane, far_plane;
    bool direct_gxm, reciprocal_depth;
} VitaWorldProjection;

typedef struct {
    VitaRetainedMesh mesh;
    VitaGraphicsState state;
    uint32_t group;
} VitaWorldDraw;

bool vita_graphics_retain_mesh(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count,
    const uint16_t *indices, unsigned elements);
bool vita_graphics_retain_static_mesh(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count,
    const uint16_t *indices, unsigned elements);
bool vita_graphics_retain_colored_mesh(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count,
    const uint16_t *indices, unsigned elements, bool colors);
bool vita_graphics_update_mesh_vertices(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count);
// 11.63: new positions for a mesh with a colour stream of its own; the function above then only takes the colours.
bool vita_graphics_update_mesh_positions(const VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count);
bool vita_graphics_mesh_colors_possible(unsigned vertex_count);
bool vita_graphics_update_mesh_colors(const VitaRetainedMesh *mesh, const uint32_t *colors, unsigned count);
bool vita_graphics_mesh_batch_begin(void);
bool vita_graphics_mesh_batch_end(const VitaGraphics *graphics);
bool vita_graphics_draw_mesh(const VitaGraphics *graphics, const VitaGraphicsState *state, unsigned width,
    unsigned height, const VitaRetainedMesh *mesh, const VitaMeshProjection *projection);
bool vita_graphics_draw_mesh_range(const VitaGraphics *graphics, const VitaGraphicsState *state, unsigned width,
    unsigned height, const VitaRetainedMesh *mesh, const VitaMeshProjection *projection, unsigned first, unsigned count);
void vita_graphics_world_batch_begin(const VitaGraphics *graphics, unsigned width, unsigned height,
    const VitaWorldProjection *projection);
bool vita_graphics_world_batch_mesh(const VitaGraphics *graphics, const VitaGraphicsState *state,
    unsigned width, unsigned height, const VitaRetainedMesh *mesh, bool direct_gxm);
void vita_graphics_world_batch_end(const VitaGraphics *graphics);
void vita_graphics_release_mesh(VitaRetainedMesh *mesh);
void vita_graphics_world_gpu_finish(void);
void vita_graphics_world_gpu_report(FILE *log);
#endif
#if VITA_GOG_TRACK_CACHE
void vita_graphics_track_close(void);
#endif

#endif
