#include "world_scene_plan.h"

#include <math.h>

bool world_scene_camera_valid(const WorldSceneCamera *camera)
{
    for (unsigned i = 0; i < 12; ++i) {
        if (!isfinite(camera->matrix[i])) return false;
    }
    return isfinite(camera->near_plane) && camera->near_plane > 0.0f
        && isfinite(camera->far_plane) && camera->far_plane > camera->near_plane
        && isfinite(camera->min_x) && isfinite(camera->max_x) && camera->min_x < camera->max_x
        && isfinite(camera->min_z) && isfinite(camera->max_z) && camera->min_z < camera->max_z;
}

bool world_scene_box_valid(const WorldSceneBox *box)
{
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (!isfinite(box->lower[axis]) || !isfinite(box->upper[axis]) || box->lower[axis] > box->upper[axis])
            return false;
    }
    return true;
}

bool world_scene_depth_inside(const WorldSceneCamera *camera, const WorldSceneBox *box)
{
    const float *matrix = camera->matrix;
    double nearest = matrix[10], farthest = matrix[10];
    for (unsigned axis = 0; axis < 3; ++axis) {
        const double coefficient = matrix[1 + axis * 3];
        nearest += coefficient * (coefficient < 0 ? box->upper[axis] : box->lower[axis]);
        farthest += coefficient * (coefficient < 0 ? box->lower[axis] : box->upper[axis]);
    }
    return nearest > camera->near_plane + 0.25 && farthest < camera->far_plane - 0.25;
}

bool world_scene_outside_raster(const WorldSceneCamera *camera, const WorldSceneBox *box)
{
    const float *m = camera->matrix;
    bool beyond = true, left = true, right = true, bottom = true, top = true;
    for (unsigned i = 0; i < 8; ++i) {
        const double x = i & 1 ? box->upper[0] : box->lower[0];
        const double y = i & 2 ? box->upper[1] : box->lower[1];
        const double z = i & 4 ? box->upper[2] : box->lower[2];
        const double depth = x * m[1] + y * m[4] + z * m[7] + m[10];
        if (depth <= camera->near_plane + 0.5) return false;
        const double side = x * m[0] + y * m[3] + z * m[6] + m[9];
        const double height = x * m[2] + y * m[5] + z * m[8] + m[11];
        beyond &= depth > camera->far_plane + 0.5;
        left &= side < depth * camera->min_x - 0.5;
        right &= side > depth * camera->max_x + 0.5;
        bottom &= height < depth * camera->min_z - 0.5;
        top &= height > depth * camera->max_z + 0.5;
    }
    return beyond || left || right || bottom || top;
}

bool world_scene_pod_outside(const WorldSceneCamera *camera, const WorldSceneBox *box)
{
    const float *m = camera->matrix;
    // Require every corner to fail the same homogeneous clip plane.
    enum { NEAR = 1, FAR = 2, LEFT = 4, RIGHT = 8, BOTTOM = 16, TOP = 32 };
    unsigned outside = NEAR | FAR | LEFT | RIGHT | BOTTOM | TOP;
    for (unsigned i = 0; outside && i < 8; ++i) {
        const float x = i & 1 ? box->upper[0] : box->lower[0];
        const float y = i & 2 ? box->upper[1] : box->lower[1];
        const float z = i & 4 ? box->upper[2] : box->lower[2];
        const float depth = x * m[1] + y * m[4] + z * m[7] + m[10];
        const float side = x * m[0] + y * m[3] + z * m[6] + m[9];
        const float height = x * m[2] + y * m[5] + z * m[8] + m[11];
        if (!isfinite(depth) || !isfinite(side) || !isfinite(height)) return false;
        const float margin = 0.5f + 0.0001f * fabsf(depth);
        unsigned planes = 0;
        if (depth < camera->near_plane - margin) planes |= NEAR;
        if (depth > camera->far_plane + margin) planes |= FAR;
        if (side < depth * camera->min_x - margin) planes |= LEFT;
        if (side > depth * camera->max_x + margin) planes |= RIGHT;
        if (height < depth * camera->min_z - margin) planes |= BOTTOM;
        if (height > depth * camera->max_z + margin) planes |= TOP;
        outside &= planes;
    }
    return outside != 0;
}

WorldSceneCoverage world_scene_coverage(const WorldSceneCamera *camera, const WorldSceneBox *box)
{
    // Leave an explicit margin at every plane for the original clipping and depth calculation.
    const double margin = 0.25;
    const float *matrix = camera->matrix;
    bool contained = true, far = true;
    for (unsigned corner = 0; corner < 8; ++corner) {
        const double x = corner & 1 ? box->upper[0] : box->lower[0];
        const double y = corner & 2 ? box->upper[1] : box->lower[1];
        const double z = corner & 4 ? box->upper[2] : box->lower[2];
        const double depth = x * matrix[1] + y * matrix[4] + z * matrix[7] + matrix[10];
        far &= depth > camera->far_plane + margin;
        if (depth <= camera->near_plane + margin || depth >= camera->far_plane - margin) {
            contained = false;
            continue;
        }
        const double side = x * matrix[0] + y * matrix[3] + z * matrix[6] + matrix[9];
        const double height = x * matrix[2] + y * matrix[5] + z * matrix[8] + matrix[11];
        contained &= side > depth * camera->min_x + margin && side < depth * camera->max_x - margin
            && height > depth * camera->min_z + margin && height < depth * camera->max_z - margin;
    }
    return far ? WORLD_SCENE_BEYOND_FAR : contained ? WORLD_SCENE_CONTAINED : WORLD_SCENE_FALLBACK;
}

typedef struct { double x, z, depth; } ProjectedPoint;

static bool project(const WorldSceneCamera *camera, const float point[3], ProjectedPoint *out)
{
    const double x = point[0], y = point[1], z = point[2];
    const float *m = camera->matrix;
    const double depth = x * m[1] + y * m[4] + z * m[7] + m[10];
    if (!isfinite(depth) || depth <= camera->near_plane + 0.25 || depth >= camera->far_plane - 0.25)
        return false;
    *out = (ProjectedPoint){
        (x * m[0] + y * m[3] + z * m[6] + m[9]) / depth,
        (x * m[2] + y * m[5] + z * m[8] + m[11]) / depth,
        depth,
    };
    return isfinite(out->x) && isfinite(out->z);
}

static double side(ProjectedPoint a, ProjectedPoint b, ProjectedPoint c)
{
    return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
}

bool world_scene_hidden(const WorldSceneCamera *camera, const WorldSceneBox *box,
    const WorldSceneTriangle *wall)
{
    ProjectedPoint face[3];
    double farthest = 0;
    for (unsigned i = 0; i < 3; ++i) {
        if (!project(camera, wall->vertex[i], &face[i])) return false;
        farthest = fmax(farthest, face[i].depth);
    }
    const double area = side(face[0], face[1], face[2]);
    if (!isfinite(area) || fabs(area) < 0.0001) return false;
    const double winding = area > 0 ? 1 : -1;
    for (unsigned corner = 0; corner < 8; ++corner) {
        const float point[3] = {
            corner & 1 ? box->upper[0] : box->lower[0],
            corner & 2 ? box->upper[1] : box->lower[1],
            corner & 4 ? box->upper[2] : box->lower[2],
        };
        ProjectedPoint target;
        // Positive depth preserves the projected convex hull. A full unit of
        // separation excludes ties and discrepancies in legacy depth packing.
        if (!project(camera, point, &target) || target.depth <= farthest + 1.0) return false;
        for (unsigned i = 0; i < 3; ++i) {
            const ProjectedPoint a = face[i], b = face[(i + 1) % 3];
            const double margin = 0.004 * hypot(b.x - a.x, b.z - a.z);
            if (winding * side(a, b, target) <= margin) return false;
        }
    }
    return true;
}
