#pragma once

#include "vita_graphics.h"

enum { TRACK_FACE_VERTICES = 16, TRACK_DRAW_VERTICES = 192, TRACK_DRAW_INDICES = 360 };

typedef struct {
    float matrix[12], center[2], focal;
} TrackView;

typedef struct {
    uint32_t address, mesh, face;
    unsigned count;
    TrackView view;
    float xyz[TRACK_FACE_VERTICES][3];
} TrackFace;

typedef struct {
    uint32_t mesh, face, material;
    unsigned first, count;
} TrackSpan;

typedef struct {
    TrackView view;
    float near;
    unsigned vertices, indices, spans, frame;
    TrackSpan span[TRACK_DRAW_VERTICES / 3];
    VitaGraphicsVertex world[TRACK_DRAW_VERTICES];
} TrackDraw;

bool track_cache_recording(void);
bool track_cache_use(void);
void track_cache_mark(const TrackFace *face);
void track_cache_start_list(void);
bool track_cache_read_face(uint32_t address, unsigned count, uint32_t material);
void track_cache_offer(const void *vertices, const uint16_t *indices, unsigned count,
    unsigned elements, float near);
const TrackDraw *track_cache_take(const VitaGraphicsVertex *vertices, const uint16_t *indices,
    unsigned count, unsigned elements);
void track_cache_present(FILE *log, bool driving);
void track_cache_graphics_stats(unsigned hits, unsigned uploads, unsigned vertices, uint64_t submit_us);
void track_cache_count(unsigned vertices);
