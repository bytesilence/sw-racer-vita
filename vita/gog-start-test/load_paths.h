#ifndef LOAD_PATHS_H
#define LOAD_PATHS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// 11.45: parts of the loaders in C. The dispatcher of race_tick.c asks at every address it reaches in a menu or a load.
//
// default.mat: the game makes every material by loading data/default.mat with its 16 x 16 texture; the two makers of materials with
// their own picture (0x445cd0, 0x445ee0) then release that texture at once. 662 times at the start, 374 per course, 509 on the way back.
// The short way fills the material as the loader does and leaves the texture out.
// TGA: a tile of a picture is cut out of it (0x418a80) and converted to 16 bit (0x445ee0), pixel by pixel.
// Markers load-materials-old and load-tga-convert-old: as until 11.44.

// Where load_paths_step has something to do. race_tick.c puts them into its fixed sites (DISPATCH_FIXED_SITES): its loop runs block after
// block without asking anyone else until it reaches such a site. 11.45 left them out: the short way asked for its memory, the return of
// daAlloc went on in the original loader with a foreign frame, and that cleared the heap up to its end (workshop, first vehicle).
// 0x00... makes generate_native_functions.py leave the translation there: the entry of rdMaterial_LoadEntry, the return of the malloc
// for a tile, and the first instruction of the two conversion loops. All other addresses are written without the leading zeros.
enum {
    LOAD_MATERIAL_ENTRY = 0x0048e6d0, LOAD_TILE_ALLOCATED = 0x00418aa5, LOAD_CONVERT_BGR24 = 0x004468c0,
    LOAD_CONVERT_BGRA32 = 0x00446820, LOAD_MATERIAL_ALLOCATED = 0x48e845,
};
#define LOAD_PATHS_SITES(SITE) \
    SITE(LOAD_MATERIAL_ENTRY) \
    SITE(LOAD_MATERIAL_ALLOCATED) \
    SITE(LOAD_TILE_ALLOCATED) \
    SITE(LOAD_CONVERT_BGR24) \
    SITE(LOAD_CONVERT_BGRA32)

void load_paths_start(FILE *log);
bool load_paths_step(void *cpu);  // the CPU of the dispatcher; true: a part is done, it is at the address after it
void load_paths_report(void);

// Without the guest, also for tools/auswertung/ladewege-pruefen.py.
// 0x4468c0 (3 bytes per pixel: 1-5-5-5, alpha set) and 0x446820 (4 bytes: 4-4-4-4), each with the edge the game adds: the last pixel of
// a row up to out_width, then rows from the pixels one picture width before.
void load_paths_convert(const uint8_t *pixels, unsigned pixel_bytes, uint32_t width, uint32_t height, uint16_t *out, uint32_t out_width,
    uint32_t out_height);

enum { LOAD_MATERIAL_WORDS = 0x94 / 4, LOAD_MATERIAL_TEXTURE = 0x90 / 4 };
// The material struct rdMaterial_LoadEntry (0x48e6d0) builds from the file, texture array at LOAD_MATERIAL_TEXTURE not set. False: not a
// plain file with one texture.
bool load_paths_material(const uint8_t *file, uint32_t size, const char *name, uint32_t material[LOAD_MATERIAL_WORDS]);

#endif
