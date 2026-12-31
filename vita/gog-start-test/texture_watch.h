#ifndef VITA_GOG_TEXTURE_WATCH_H
#define VITA_GOG_TEXTURE_WATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// 11.83 (Punkt 79): which textures were not loaded yet when CPU2 built a picture. The game loads a texture when it draws it for the first
// time (0x48aa80). CPU2 must not do that: it leaves these faces out, and the whole next picture is built on CPU1. Only to read and to
// count; everything stays in memory and is printed at the end of the session.
enum {
    TEXTURE_WATCH_RECORDS = 512, TEXTURE_WATCH_PENDING = 16, TEXTURE_WATCH_COURSES = 24, TEXTURE_WATCH_LOADS = 32,
    TEXTURE_WATCH_TABLE = 0xe93860, TEXTURE_WATCH_TABLE_COUNT = 0x6a4,  // where the game keeps each texture of the loaded models
};

typedef enum { TEXTURE_WATCH_MENU, TEXTURE_WATCH_BEFORE_START, TEXTURE_WATCH_RACE } TextureWatchPhase;

typedef struct {
    TextureWatchPhase phase;
    unsigned load, picture, progress_bp;  // load of a course in this session, picture of this phase, place of the player on the course
    int lap;
} TextureWatchMoment;

// Memory of the game, NULL if it is not there. Both functions are only called on CPU1.
typedef const void *(*TextureWatchRead)(uint32_t address, size_t bytes);

void texture_watch_open(TextureWatchRead read, TextureWatchMoment (*now)(void));
// CPU2, for each face it leaves out.
void texture_watch_missing(uint32_t material, uint32_t texture);
// CPU1 after the picture of CPU2.
void texture_watch_collect(void);
// CPU1, each picture shown.
void texture_watch_shown(void);
// CPU1, from CreateSurface to the end of Load for one texture (win32_draw.c); object: the texture the game gets. And its end.
void texture_watch_loaded(uint32_t object, uint32_t us, uint32_t bytes);
void texture_watch_released(void);
// CPU1: the game changes the picture of a texture (0x431cf0 and its neighbours, at the first draw of a mesh). A copy loaded before that
// would keep the old picture.
void texture_watch_edited(void);
void texture_watch_report(FILE *log);

#endif
