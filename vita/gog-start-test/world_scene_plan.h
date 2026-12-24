#ifndef VITA_WORLD_SCENE_PLAN_H
#define VITA_WORLD_SCENE_PLAN_H

#include <stdbool.h>

typedef struct {
    float lower[3], upper[3];
} WorldSceneBox;

typedef struct {
    float matrix[12];
    float near_plane, far_plane;
    float min_x, max_x, min_z, max_z;
} WorldSceneCamera;

typedef struct {
    float vertex[3][3];
} WorldSceneTriangle;

typedef enum {
    WORLD_SCENE_FALLBACK,
    WORLD_SCENE_CONTAINED,
    WORLD_SCENE_BEYOND_FAR,
} WorldSceneCoverage;

bool world_scene_camera_valid(const WorldSceneCamera *camera);
bool world_scene_box_valid(const WorldSceneBox *box);
bool world_scene_depth_inside(const WorldSceneCamera *camera, const WorldSceneBox *box);
bool world_scene_pod_outside(const WorldSceneCamera *camera, const WorldSceneBox *box);
bool world_scene_outside_raster(const WorldSceneCamera *camera, const WorldSceneBox *box);
WorldSceneCoverage world_scene_coverage(const WorldSceneCamera *camera, const WorldSceneBox *box);

bool world_scene_hidden(const WorldSceneCamera *camera, const WorldSceneBox *box,
    const WorldSceneTriangle *wall);

#endif
