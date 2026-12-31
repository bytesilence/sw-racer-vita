// 11.55 (point 61, step B stage 1): the scene tree of the original (rdModel_AddNodeToScene 44d7c0, rdModel_AddTransformedNodeToScene
// 44d240) as C on CPU2, for the three kinds of nodes that make up 94 to 97 percent of the visits: branches (5064), pivots (d065) and mesh
// groups (3064). See scene_walk.c.
//
// 11.61 (stage 2): the mesh groups themselves (rdModel_AddMeshGroupToScene 44ca00) with clip matrix, entries of the scene list and
// materials. The hooks get their values as arguments instead of from the stack of the game.
#pragma once

#include <stdbool.h>
#include <stdint.h>

// After the C hook of a node has declined it, with g->esp at its return address as at the entry of 44d7c0. True: the node and all below it
// are done, g->esp is back at its caller's (the return address popped). False: nothing has happened, the translation runs.
bool scene_walk_node(void *g, uint32_t node);

// race_tick.c: the hooks of the translations at the same places. g->esp has to be the height of the original there: the pod walk tells by
// it whether a node still belongs to the pod.
bool race_scene_walk_hook(void *g, uint32_t node);  // true: the port has taken the node over
unsigned race_scene_walk_subtrees(void *g, uint32_t branch, unsigned children, unsigned first);  // the child to go on with

// race_tick.c, for every picture: mesh groups as C. Off without a course (menus), with marker scene-group-old and with diagnostics that
// change the group.
extern bool race_scene_walk_groups;

typedef struct {
    unsigned groups, visible, taken;  // called; not hidden; of these drawn by the port instead
    unsigned matrices, entries, meshes, converted;  // clip matrices made, entries written, meshes set up for drawing, first conversions
    unsigned declined;  // frustum tests left to the translation (checks at the start of a race)
} SceneWalkCounts;
extern SceneWalkCounts race_scene_walk_counts;

// The clip matrix of the frustum tests (e37480) and whether its values are ordinary numbers. The walk keeps the last one.
typedef enum { SCENE_CLIP_NONE, SCENE_CLIP_NEW, SCENE_CLIP_VALID, SCENE_CLIP_INVALID } SceneWalkClipState;
typedef struct {
    float values[4][4];
    SceneWalkClipState state;
} SceneWalkClip;

void race_scene_walk_clip_ready(void *g, uint32_t group);  // before the frustum test of a group
// 0 outside, 1 partly, 2 inside (only with whole), -1 declined: the translation decides.
int race_scene_walk_cull(void *g, uint32_t address, const float box[2][3], SceneWalkClip *clip, bool whole);
bool race_scene_walk_replaces(void *g, uint32_t group, unsigned visibility, bool bounds);  // true: the port draws the group
// True: the mesh is beyond the view limit or the port draws it.
bool race_scene_walk_mesh(void *g, uint32_t group, uint32_t mesh, unsigned index, uint32_t converted, bool bounds);
