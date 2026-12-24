#include "track_cache.h"

#include "projection_math.h"

#include <inttypes.h>
#include <math.h>
#include <string.h>
#include <psp2/kernel/processmgr.h>

enum { CACHE_FACES = 1024, CACHE_BASE = 0x009630d0, MAX_GUEST_POSITIONS = 0x14000 };

typedef struct {
    unsigned frame;
    TrackFace face;
} Mark;

static Mark marks[CACHE_FACES];
static TrackDraw draw;
static float xyz[TRACK_DRAW_VERTICES][3];
static VitaGraphicsVertex projected[TRACK_DRAW_VERTICES];
static uint16_t offered_indices[TRACK_DRAW_INDICES];
static unsigned frame, collected, hits, uploads, offers, valid_draws, cached_vertices, total_vertices;
static uint64_t lookup_us, submit_us;
static bool driving, ready, accepted;

bool track_cache_recording(void)
{
    return track_cache_use();
}

bool track_cache_use(void)
{
    return driving && frame % 4 < 2;
}

static unsigned slot(uint32_t address)
{
    return (((address - CACHE_BASE) / 12) * UINT32_C(2654435761)) >> 22;
}

void track_cache_mark(const TrackFace *face)
{
    marks[slot(face->address)] = (Mark){frame, *face};
}

void track_cache_start_list(void)
{
    ready = false;
    accepted = track_cache_use();
    collected = draw.spans = 0;
}

bool track_cache_read_face(uint32_t address, unsigned count, uint32_t material)
{
    if (!accepted || count > TRACK_DRAW_VERTICES - collected) {
        return accepted = false;
    }
    const unsigned first = collected;
    collected += count;
    if (address < CACHE_BASE || address >= CACHE_BASE + MAX_GUEST_POSITIONS * 12) {
        return false;
    }
    const Mark *mark = &marks[slot(address)];
    if (mark->frame != frame || mark->face.address != address || mark->face.count != count
        || (draw.spans && memcmp(&draw.view, &mark->face.view, sizeof(draw.view)))) {
        return false;
    }
    draw.view = mark->face.view;
    draw.span[draw.spans++] = (TrackSpan){mark->face.mesh, mark->face.face, material, first, count};
    memcpy(xyz + first, mark->face.xyz, count * sizeof(xyz[0]));
    return true;
}

void track_cache_offer(const void *vertices, const uint16_t *indices, unsigned count,
    unsigned elements, float near)
{
    if (!accepted || count != collected || !draw.spans || elements > TRACK_DRAW_INDICES
        || !(near > 0 && near < 4096)) {
        return;
    }
    ++offers;
    const uint64_t start = sceKernelGetProcessTimeWide();
    memcpy(projected, vertices, count * sizeof(projected[0]));
    const TrackView *view = &draw.view;
    unsigned valid = 0;
    for (unsigned span = 0; span < draw.spans; ++span) {
        const TrackSpan face = draw.span[span];
        const unsigned end = face.first + face.count;
        unsigned i;
        for (i = face.first; i < end; ++i) {
            const float *point = xyz[i];
            float screen[3], world[3];
            uint32_t bits;
            memcpy(&bits, &point[1], sizeof(bits));
            bits = UINT32_C(0x7f000000) - bits;
            float estimate;
            memcpy(&estimate, &bits, sizeof(estimate));
            const double reciprocal = (2.0 - (double)point[1] * estimate) * estimate;
            // A cache entry is tied to the unchanged vertex order and to this camera.
            if (point[1] <= near || !project_square_point(point, view->focal, view->center, false, 0, screen)
                || screen[0] != projected[i].x || screen[1] != projected[i].y
                || (float)reciprocal != projected[i].reciprocal_w
                || (float)(1.0 - reciprocal * near) != projected[i].z) {
                break;
            }
            for (unsigned axis = 0; axis < 3; ++axis) {
                double value = 0;
                for (unsigned k = 0; k < 3; ++k) {
                    value += ((double)point[k] - view->matrix[9 + k]) * view->matrix[3 * axis + k];
                }
                world[axis] = (float)value;
            }
            draw.world[i] = (VitaGraphicsVertex){
                .x = world[0], .y = world[1], .z = world[2], .reciprocal_w = -1,
                .diffuse = projected[i].diffuse, .u = projected[i].u, .v = projected[i].v,
            };
        }
        if (i == end) {
            draw.span[valid++] = face;
        }
    }
    memcpy(offered_indices, indices, elements * sizeof(*indices));
    draw.near = near;
    draw.vertices = count;
    draw.indices = elements;
    draw.frame = frame;
    draw.spans = valid;
    ready = valid != 0;
    lookup_us += sceKernelGetProcessTimeWide() - start;
}

const TrackDraw *track_cache_take(const VitaGraphicsVertex *vertices, const uint16_t *indices,
    unsigned count, unsigned elements)
{
    if (!ready) {
        return NULL;
    }
    ready = false;
    if (count != draw.vertices || elements != draw.indices
        || memcmp(vertices, projected, count * sizeof(*vertices))
        || memcmp(indices, offered_indices, elements * sizeof(*indices))) {
        return NULL;
    }
    ++valid_draws;
    return &draw;
}

void track_cache_graphics_stats(unsigned reused, unsigned uploaded, unsigned vertices, uint64_t elapsed)
{
    hits += reused;
    uploads += uploaded;
    cached_vertices += vertices;
    submit_us += elapsed;
}

void track_cache_count(unsigned vertices)
{
    if (driving) {
        total_vertices += vertices;
    }
}

void track_cache_present(FILE *log, bool active)
{
    if (driving) {
        fprintf(log, "track_cache_frame enabled=%u seen=%u matched=%u cached=%u uploads=%u cached_vertices=%u"
            " total_vertices=%u prepare_us=%" PRIu64 " submit_us=%" PRIu64 "\n", track_cache_use(), offers,
            valid_draws, hits, uploads, cached_vertices, total_vertices, lookup_us, submit_us);
    }
    ++frame;
    offers = valid_draws = uploads = hits = 0;
    cached_vertices = total_vertices = 0;
    lookup_us = submit_us = 0;
    driving = active;
    ready = false;
}
