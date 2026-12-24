#ifndef VITA_GOG_COLLISION_GEOMETRY_H
#define VITA_GOG_COLLISION_GEOMETRY_H

#include <stdint.h>

typedef struct {
    uint32_t found, node;
    float distance, point[3], normal[3];
} CollisionHit;

typedef struct {
    uint32_t accept_front, accept_back, mesh;
    float minimum[3], maximum[3], ray[7];
    CollisionHit hit;
} CollisionState;

#endif
