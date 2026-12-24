#ifndef VITA_GOG_FONT_PAGES_H
#define VITA_GOG_FONT_PAGES_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

// Punkt 52 (18. Dezember 2026, marker font-smooth): the game's bitmap fonts at twice the size with smoothed edges.
void font_pages_load(uc_engine *uc, FILE *log);
// A 64 × 128 ARGB4444 texture that is a font page: the smoothed 128 × 256 page (kept for the session), otherwise NULL.
const uint16_t *font_pages_replace(const uint16_t *pixels, unsigned width, unsigned height, unsigned *out_width,
    unsigned *out_height);

#endif
