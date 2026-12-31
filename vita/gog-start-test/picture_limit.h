#ifndef VITA_GOG_PICTURE_LIMIT_H
#define VITA_GOG_PICTURE_LIMIT_H

#include <stdint.h>

// 11.94 (point 86): at most one picture per refresh of the screen (59.94 Hz). The menus and light courses drew up to 80, and nobody
// sees more than 60. Below 60 nothing waits, this is no VSync. A picture that comes a little late may be made up for by the next one,
// so a course around 60 keeps its rate.
enum { PICTURE_LIMIT_US = 16683, PICTURE_LIMIT_DEBT_US = PICTURE_LIMIT_US / 2 };

typedef struct {
    uint64_t due;       // when the present picture may be over
    uint32_t inputs;
    uint32_t pictures, waits;
    uint64_t waited_us;
} PictureLimit;

// After a picture, game thread, before the game reads time and input for the next one. inputs: number of input reads so far; a picture
// without one belongs to a loading screen and never waits. Returns how long to wait.
uint32_t picture_limit_wait(PictureLimit *limit, uint64_t now, uint32_t inputs);

#endif
