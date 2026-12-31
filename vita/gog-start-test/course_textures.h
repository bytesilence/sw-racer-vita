#ifndef VITA_GOG_COURSE_TEXTURES_H
#define VITA_GOG_COURSE_TEXTURES_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

#include "win32_draw.h"

// 11.91 (Punkt 79): the game loads a texture when it draws it for the first time. CPU2 cannot do that, so each new one cost a long picture:
// two dozen in the camera flight, 20 to 90 in a race, most of them the ten pictures of the sparks at a wall. Now the port calls the same
// function of the game (0x48aa80) while the course loads, for every texture of the loaded models. Without room for all of them nothing
// happens here, and the game loads them as before. Marker course-textures-off: as until 11.90.
enum { COURSE_TEXTURES_AT_ONCE = 64 };

typedef struct {
    uint32_t texture, format, source, bytes;  // tSystemTexture, format of its material, picture it is loaded from, size of the copy
} CourseTexture;

// Calls 0x48aa80 for each of them, at most COURSE_TEXTURES_AT_ONCE. False: it did not end as expected.
typedef bool (*CourseTexturesRun)(uc_engine *uc, void *owner, const CourseTexture *textures, unsigned count);

void course_textures_open(FILE *log);
// Game thread, when the game has converted all meshes of a course and drawn nothing of it yet. Before that it still changes the pictures.
void course_textures_load(uc_engine *uc, Win32Draw *draw, CourseTexturesRun run, void *owner, unsigned load);

#endif
