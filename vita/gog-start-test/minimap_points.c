#include "minimap_points.h"

#include <math.h>
#include <string.h>

enum { POSITION = 0x10 / 4, HANDLE_IN = 0x28 / 4, HANDLE_OUT = 0x34 / 4, POINTS = 8, BRANCHES = 2 };

// One piece of the line, from a node to one that follows. The points hold for exactly these coordinates and this step, so a piece is
// used only if the line in the game's memory still reads the same: another course in the same memory, a restart or a line that moves
// needs no message from anywhere.
typedef struct {
    uint32_t source[9];  // x and y of both ends and both handles, step of the curve parameter
    uint32_t count;      // 0: nothing calculated yet
    float point[POINTS][2];
} Piece;

MinimapCounts minimap_counts;
static Piece pieces[MINIMAP_NODES][BRANCHES];
static uint8_t basis_used[MINIMAP_BASIS_BYTES];
static unsigned next_check;

// fcomp and a test of C0, or of C0 and C3: also true if one of the values is no number.
static inline bool below(double left, double right)
{
    return !(left >= right);
}

static inline bool above(double left, double right)
{
    return left > right;
}

// x and y of swrSpline_Interpolate (0x44e660, line type 1), with the original's order of the additions and its roundings: products and
// sums in double precision (the game's x87 setting), stored values in single.
static void curve_point(const float basis[4][4], const float from[4][2], float t, float point[2])
{
    const double squared = (double)t * t;
    const float square = (float)squared, cube = (float)(squared * t);
    double w[4];
    for (unsigned i = 0; i < 4; ++i)
        w[i] = (float)((((double)basis[2][i] * t + basis[3][i]) + (double)basis[1][i] * square) + (double)basis[0][i] * cube);
    point[0] = (float)(((from[3][0] * w[3] + from[1][0] * w[1]) + from[2][0] * w[2]) + from[0][0] * w[0]);
    point[1] = (float)(((from[3][1] * w[3] + from[0][1] * w[0]) + from[2][1] * w[2]) + from[1][1] * w[1]);
}

static bool calculate(Piece *piece, const uint32_t source[9], const uint8_t *basis_bytes)
{
    float basis[4][4], from[4][2], step;
    memcpy(basis, basis_bytes, sizeof(basis));
    memcpy(from, source, sizeof(from));
    memcpy(&step, source + 8, sizeof(step));
    memcpy(piece->source, source, sizeof(piece->source));
    piece->count = 0;
    float t = 0;
    unsigned count = 0;
    double sum;
    do {
        if (count == POINTS) return false;
        float *const point = piece->point[count++];
        curve_point(basis, from, t, point);
        if (!isfinite(point[0]) || !isfinite(point[1])) return false;  // a broken line: x87 and VFP write other bits for no number
        sum = (double)step + t;
        t = (float)sum;
    } while (below(sum, 1.0));
    piece->count = count;
    return true;
}

static const Piece *piece_of(const MinimapLine *line, unsigned node, unsigned branch, unsigned next, float step)
{
    const uint32_t *a = line->nodes[node], *b = line->nodes[next];
    uint32_t source[9] = {a[POSITION], a[POSITION + 1], a[HANDLE_OUT], a[HANDLE_OUT + 1], b[HANDLE_IN], b[HANDLE_IN + 1],
        b[POSITION], b[POSITION + 1]};
    memcpy(source + 8, &step, sizeof(step));
    Piece *const piece = &pieces[node][branch];
    if (__builtin_expect(!piece->count || memcmp(piece->source, source, sizeof(source)), false)) {
        ++minimap_counts.built;
        return calculate(piece, source, line->basis) ? piece : NULL;
    }
    // One piece of every picture is calculated again, a different one each time.
    if (minimap_counts.pieces == next_check) {
        Piece again;
        ++minimap_counts.checked;
        if (!calculate(&again, source, line->basis) || again.count != piece->count
            || memcmp(again.point, piece->point, piece->count * sizeof(*again.point))) {
            ++minimap_counts.stale;
            piece->count = 0;
            return NULL;
        }
    }
    return piece;
}

static int collect(const MinimapLine *line, const float centre[2], float range, float step, unsigned limit, float (*out)[2])
{
    const float least = -range;
    unsigned found = 0;
    for (unsigned node = 0; node < line->count; ++node) {
        unsigned branches = line->nodes[node][0] & 0xffff;
        if (line->cut) {
            // The original's special cases, by node number.
            if (node == 1) branches = 1;
            else if ((line->cut == 1 && node >= 0x63 && node <= 0x71) || (line->cut == 2 && node >= 0x67 && node <= 0x73)
                || (line->cut == 3 && node >= 0x84 && node <= 0x90)) continue;
        }
        if (branches > BRANCHES) return -1;
        float a[2], b[2];
        memcpy(a, line->nodes[node] + POSITION, sizeof(a));
        float ax = (float)((double)a[0] - centre[0]), ay = (float)((double)a[1] - centre[1]);
        for (unsigned branch = 0; branch < branches; ++branch) {
            const unsigned next = line->nodes[node][1] >> 16 * branch & 0xffff;
            if (next >= line->count) return -1;
            memcpy(b, line->nodes[next] + POSITION, sizeof(b));
            const double bx = (double)b[0] - centre[0];
            const float by = (float)((double)b[1] - centre[1]);
            if ((below(ax, least) && below(bx, least)) || (above(ax, range) && above(bx, range))
                || (below(ay, least) && below(by, least)) || (above(ay, range) && above(by, range))) continue;
            const Piece *const piece = piece_of(line, node, branch, next, step);
            if (!piece) return -1;
            ++minimap_counts.pieces;
            for (unsigned i = 0; i < piece->count; ++i) {
                const double exact = (double)piece->point[i][0] - centre[0];
                const float dx = (float)exact, dy = (float)((double)piece->point[i][1] - centre[1]);
                // The original keeps both in the variables of the node's place: at a fork, the second branch is tested against the
                // last point of the first one.
                ax = dx;
                ay = dy;
                if (!below(exact, range) || !below(-dx, range) || !below(dy, range) || !below(-dy, range)) continue;
                if (found < limit) {
                    out[found][0] = dx;
                    out[found][1] = dy;
                }
                ++found;
            }
        }
    }
    return (int)found;
}

int minimap_points_collect(const MinimapLine *line, const float centre[2], float range, float density, unsigned limit, float (*out)[2])
{
    if (line->count > MINIMAP_NODES) {
        ++minimap_counts.refused;
        return -1;
    }
    if (memcmp(basis_used, line->basis, sizeof(basis_used))) {
        memcpy(basis_used, line->basis, sizeof(basis_used));
        memset(pieces, 0, sizeof(pieces));
    }
    const unsigned before = minimap_counts.pieces;
    static unsigned turn, last = 1;
    next_check = before + turn++ % last;
    const int found = collect(line, centre, range, (float)(1.0 / (double)density), limit, out);
    if (minimap_counts.pieces > before) last = minimap_counts.pieces - before;
    if (found < 0) {
        ++minimap_counts.refused;
        return -1;
    }
    ++minimap_counts.pictures;
    minimap_counts.points += (unsigned)found;
    return found;
}

// The conversion of the original (0x49ed20) keeps the lower half of the number. A dot that does not fit is left to it.
static bool add_dot(MinimapDots *dots, unsigned kind, double x, double y)
{
    if (!(x > -32769.0 && x < 32768.0 && y > -32769.0 && y < 32768.0)) return false;
    if (dots->count < MINIMAP_DOTS) {
        dots->at[dots->count][0] = (int16_t)(int32_t)x;
        dots->at[dots->count][1] = (int16_t)(int32_t)y;
        dots->kind[dots->count++] = (uint8_t)kind;
    }
    return true;
}

// The middle of the map on the 320 x 240 picture and its half width there.
#define MAP_X 264.0
#define MAP_Y 82.0
#define MAP_HALF 25.0

// The game calculates in double precision and rounds only what it stores in between; the same here.
bool minimap_dots_course(MinimapDots *dots, const MinimapView *view, const float (*points)[2], unsigned count)
{
    const double across = view->direction[0], ahead = view->direction[1];
    for (unsigned i = 0; i < count; ++i) {
        const double x = points[i][0] * MAP_HALF / view->signed_range, y = points[i][1] * MAP_HALF / view->range;
        if (!add_dot(dots, 0, MAP_X + (x * ahead - y * across), MAP_Y - (x * across + y * ahead))) return false;
    }
    return true;
}

bool minimap_dots_add(MinimapDots *dots, const MinimapView *view, unsigned kind, double dx, double dy, bool start_line)
{
    const double across = view->direction[0], ahead = view->direction[1];
    const double x = dx * MAP_HALF / view->signed_range, y = dy * MAP_HALF / view->range;
    const double turned = x * ahead - y * across;
    const float right = (float)turned, up = (float)((float)x * across + (start_line ? (float)y : y) * ahead);
    // Tests of C0: a value that is no number counts as inside, and add_dot leaves it to the original.
    if (turned >= MAP_HALF || -right >= MAP_HALF || up >= MAP_HALF || -up >= MAP_HALF) return true;
    return add_dot(dots, kind, MAP_X + right, MAP_Y - up);
}
