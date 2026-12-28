#ifndef SURFACE_SLOTS_H
#define SURFACE_SLOTS_H

#include <stdbool.h>
#include <stdint.h>

// 11.45: where a new DirectDraw surface goes (win32_draw.c). A load creates 400 to 700 textures while 1370 live; until 11.44 each of them
// searched the surfaces, the buffers and the list of all buffers from the start. The places are the same as before: the lowest free
// number and the first gap that is large enough, never across the border of two slabs. An all-zero struct is empty.
enum { SURFACE_SLOTS = 2048, SURFACE_SLABS = 208, SURFACE_SLAB = 1024 * 1024, SURFACE_CLASSES = 21 };

typedef struct {
    uint32_t used[SURFACE_SLOTS / 32];
    unsigned low;  // no free number in the words before it
} SlotSet;

unsigned slot_set_lowest(SlotSet *set);  // SURFACE_SLOTS: none is free
void slot_set_change(SlotSet *set, unsigned slot, bool used);

typedef struct {
    uint32_t offset, bytes;     // from the start of the surface memory
    uint16_t next, previous;    // neighbours by address, number + 1, 0: none
} SurfaceSlot;

typedef struct {
    SurfaceSlot slots[SURFACE_SLOTS];
    SlotSet used;
    uint16_t first;
    // By size, 2^n to 2^(n + 1) - 1 bytes: no gap of 2^n bytes or more lies before the end of this slot (number + 1, 0: the start).
    uint16_t hints[SURFACE_CLASSES];
} SurfaceSlots;

typedef struct {
    unsigned slot, after;  // after: the slot before it by address, number + 1
    uint32_t offset;
} SurfacePlace;

typedef enum { SURFACE_PLACE_OK, SURFACE_PLACE_NO_SLOT, SURFACE_PLACE_NO_GAP } SurfacePlaceResult;

SurfacePlaceResult surface_slots_find(SurfaceSlots *all, uint32_t bytes, SurfacePlace *place);  // changes no place
void surface_slots_take(SurfaceSlots *all, const SurfacePlace *place, uint32_t bytes);
void surface_slots_give(SurfaceSlots *all, unsigned slot);

#endif
