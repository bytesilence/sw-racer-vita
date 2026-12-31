#ifndef VITA_MOVIE_START_H
#define VITA_MOVIE_START_H

#include "vita_graphics.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// 11.77 (Punkt 73, the user's decision of 28 December 2026): the three films before the main menu run while the game loads. A thread of
// its own plays them (movie_play), the render thread shows its pictures between two batches, and the pictures of the game are left out
// meanwhile. Before its first 3D picture the game waits for the end of the films. Marker movies-after-loading: the old order.
// For tests: movies-core2: as if the system refused core 3 (no CapUnlocker); movies-hang: the thread hangs after the first film.

// Game thread. After vita_graphics_open; false: the films come after the loading as before.
bool movie_start_begin(VitaGraphics *graphics, FILE *log, const char *root);
// At every import of the game. True: the films are over and the game's visible picture is to be shown again.
bool movie_start_poll(void);
void movie_start_repainted(void);
// Before the game draws a 3D picture (BeginScene): waits for the end of the films. The screen then stays black until the menu.
void movie_start_before_scene(void);
// Before the game shows a 3D picture: whatever happened to the films, it may be seen.
void movie_start_before_present(void);
typedef enum { MOVIE_START_UNKNOWN, MOVIE_START_SHOWN, MOVIE_START_NOT_SHOWN } MovieStartFilm;
// SmushPlay: UNKNOWN: this film was not played beside the loading, or once already.
MovieStartFilm movie_start_take(const char *name);
// Process time the films took beside the loading, up to now. It does not count as time of the loading: a cold first start of a player who
// watches everything would come close to the limit of the start.
uint64_t movie_start_us(void);
void movie_start_close(void);  // first of all when the game ends

// Render thread. next_batch waits for the next batch of the game thread and shows pictures of the films meanwhile, as long as no
// render target is open. False: the semaphore failed.
bool movie_start_next_batch(int ready, bool target_open);
bool movie_start_covers_game(void);  // true: leave out this picture of the game

#endif
