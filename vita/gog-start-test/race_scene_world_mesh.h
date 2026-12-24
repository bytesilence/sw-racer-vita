#ifndef RACE_SCENE_WORLD_MESH_H
#define RACE_SCENE_WORLD_MESH_H

#include "race_scene_model.h"

enum {
    RACE_SCENE_MESH_MATERIAL = 0x00432580,
    RACE_SCENE_MESH_MATERIAL_RETURN = 0x0044cd48,
    RACE_SCENE_MESH_COLORS = 0x00432b80,
    RACE_SCENE_MESH_COLORS_RETURN = 0x0044ce37,
};

// Match the exact caller before using either helper, then perform a cdecl
// RET on success. The two verified callers overwrite EAX, ECX, EDX and
// arithmetic flags before use. The original routines preserve EBX, EBP,
// ESI and EDI. All outputs must resolve to private writable mesh storage,
// all inputs must remain stable for the duration of the call, and a
// rejected resolution must have no guest-visible side effects.
bool race_scene_world_mesh_material(uint32_t mesh, uint32_t material,
    RaceSceneResolve *read, RaceSceneResolve *write, unsigned *faces);

// For the color call additionally require an empty x87 stack and the
// original 53-bit, round-to-nearest control mode. The helper leaves the
// caller's x87 stack and status unchanged, like the generated ARM block.
bool race_scene_world_mesh_colors(uint32_t mesh, uint32_t raw_mesh,
    RaceSceneResolve *read, RaceSceneResolve *write, unsigned *vertices);

#endif
