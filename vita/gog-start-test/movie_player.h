#ifndef VITA_MOVIE_PLAYER_H
#define VITA_MOVIE_PLAYER_H

#include "smush.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// 10.27: the port plays the game's films itself. movie_play holds the clock, the sound ring and the skip button and runs on the
// Mac too, with a dummy for MoviePlatform and the voices of vita_audio.h.
typedef struct {
    uint64_t (*now)(void); // microseconds; may jump forward in standby
    void (*wait)(uint32_t microseconds);
    bool (*show)(const uint16_t *pixels, unsigned width, unsigned height);
    uint32_t (*buttons)(void); // the buttons that skip, as far as they are down
} MoviePlatform;

typedef enum { MOVIE_FINISHED, MOVIE_SKIPPED, MOVIE_NOT_OPENED, MOVIE_DAMAGED, MOVIE_NO_PICTURE } MovieEnd;

typedef struct {
    MovieEnd end;
    smush_status status;
    unsigned frames, total, shown, dropped;
    unsigned sound_gaps, resyncs, pauses;
    bool sound;
    size_t memory;
    uint64_t decode_us, decode_max_us, duration_us;
} MovieReport;

MovieReport movie_play(const MoviePlatform *platform, smush_read_fn read, void *file, float gain);

#ifdef __vita__
#include "vita_graphics.h"

void movie_player_configure(FILE *log);
bool movie_player_enabled(void);
void movie_player_volume(uint32_t volume); // 0 to 127, as in SmushSetVolume
// root: folder with data/anims. False: nothing was shown, and the log names the reason.
bool movie_player_play(VitaGraphics *graphics, FILE *log, const char *root, const char *name);
#endif

#endif
