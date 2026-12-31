#ifndef VITA_GOG_MINIMAP_POINTS_H
#define VITA_GOG_MINIMAP_POINTS_H

#include <stdbool.h>
#include <stdint.h>

// 11.68: the points of the course line on the minimap (swrSpline_CollectNearbyPoints 0x480170, called once per picture from the race
// HUD at 0x45f9f1). The game evaluates the curve anew for every point of every picture, 1.2 to 2.2 ms on CPU1 (11.53).
enum { MINIMAP_NODE_WORDS = 0x54 / 4, MINIMAP_NODES = 256, MINIMAP_BASIS_BYTES = 64 };

typedef struct {
    const uint32_t (*nodes)[MINIMAP_NODE_WORDS];
    unsigned count;
    const uint8_t *basis;  // curve weights of the line type 1 (0x4c3cf8)
    uint32_t cut;          // 0x50cb58: courses 1 to 3 of planet 1 leave out a part of their line
} MinimapLine;

typedef struct {
    unsigned pictures, points;         // answers from here and the points in them
    unsigned pieces, built;            // pieces of the line in reach, and how many of them had to be calculated
    unsigned checked, stale, refused;  // pieces calculated again for comparison, of those different, and pictures left to the game
} MinimapCounts;

extern MinimapCounts minimap_counts;

// The number of points in reach as the original counts them, at most `limit` of them in `out`; -1: the original has to do it.
int minimap_points_collect(const MinimapLine *line, const float centre[2], float range, float density, unsigned limit, float (*out)[2]);

// 11.71: the dots of the minimap from these points, the start line, the opponents and the player's pod (0x45f9f6 to 0x45fdf1).
enum { MINIMAP_DOTS = 190 };  // as many as the game keeps, 0xbe at 0x44fef5

typedef struct {
    float signed_range, range;   // from the centre to the edge; the first one is negative on a mirrored course
    float direction[2], centre[2];
} MinimapView;

typedef struct {
    unsigned count;
    int16_t at[MINIMAP_DOTS][2];
    uint8_t kind[MINIMAP_DOTS];  // 0 course, 1 start line, 2 and 3 opponent, 4 player
} MinimapDots;

// Both false: a dot lies where the original has to say what becomes of it.
bool minimap_dots_course(MinimapDots *dots, const MinimapView *view, const float (*points)[2], unsigned count);
// dx, dy: from the centre. Outside the map: no dot. The start line rounds one value more than the pods.
bool minimap_dots_add(MinimapDots *dots, const MinimapView *view, unsigned kind, double dx, double dy, bool start_line);

#endif
