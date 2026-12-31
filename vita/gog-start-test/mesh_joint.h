// 11.63 (Punkt 62): joints of figures. A raw mesh with a count at +3e belongs to two parts of a figure: its first points (1 to 12) follow
// the mesh group at +28, the part it is joined to, all others its own group. rdModel3_DrawMesh (48f210) transforms all points with the
// matrix of the mesh and then the first ones once more with that of the other group (entry +f0 count, +f4 matrix). A resident mesh has
// one matrix, so its joint points are moved into the space of the mesh: other matrix times inverse of the own one.
//
// Matrices as in the game: three rows and a translation, points are rows (p * M).
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

// False: no inverse, the original has to draw the mesh.
static inline bool mesh_joint_relative(float out[12], const float own[12], const float other[12])
{
    const double a = own[0], b = own[1], c = own[2], d = own[3], e = own[4], f = own[5], g = own[6], h = own[7], i = own[8];
    const double inverse[9] = {e * i - f * h, c * h - b * i, b * f - c * e, f * g - d * i, a * i - c * g, c * d - a * f,
        d * h - e * g, b * g - a * h, a * e - b * d};
    const double determinant = a * inverse[0] + b * inverse[3] + c * inverse[6];
    double size = 0;
    for (unsigned k = 0; k < 9; ++k) size = fmax(size, fabs((double)own[k]));
    // Relative to the size of the matrix: figures are scaled, 0.2 to 2.5.
    if (!(fabs(determinant) > 1e-6 * size * size * size)) return false;
    for (unsigned row = 0; row < 4; ++row) {
        double p[3];
        for (unsigned k = 0; k < 3; ++k) p[k] = (double)other[3 * row + k] - (row == 3 ? (double)own[9 + k] : 0.0);
        for (unsigned k = 0; k < 3; ++k) {
            out[3 * row + k] = (float)((p[0] * inverse[k] + p[1] * inverse[3 + k] + p[2] * inverse[6 + k]) / determinant);
            if (!isfinite(out[3 * row + k])) return false;
        }
    }
    return true;
}

static inline void mesh_joint_point(float out[3], const float relative[12], const float point[3])
{
    for (unsigned k = 0; k < 3; ++k)
        out[k] = point[0] * relative[k] + point[1] * relative[3 + k] + point[2] * relative[6 + k] + relative[9 + k];
}
