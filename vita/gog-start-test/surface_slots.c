#include "surface_slots.h"

#include <stddef.h>

unsigned slot_set_lowest(SlotSet *set)
{
    enum { WORDS = SURFACE_SLOTS / 32 };
    while (set->low < WORDS && set->used[set->low] == UINT32_MAX) ++set->low;
    return set->low == WORDS ? SURFACE_SLOTS : set->low * 32 + (unsigned)__builtin_ctz(~set->used[set->low]);
}

void slot_set_change(SlotSet *set, unsigned slot, bool used)
{
    const uint32_t bit = UINT32_C(1) << (slot & 31);
    if (used) {
        set->used[slot / 32] |= bit;
        return;
    }
    set->used[slot / 32] &= ~bit;
    if (slot / 32 < set->low) set->low = slot / 32;
}

SurfacePlaceResult surface_slots_find(SurfaceSlots *all, uint32_t bytes, SurfacePlace *place)
{
    const unsigned slot = slot_set_lowest(&all->used);
    if (!bytes || bytes > SURFACE_SLAB || slot == SURFACE_SLOTS) return SURFACE_PLACE_NO_SLOT;
    const unsigned size = 31u - (unsigned)__builtin_clz(bytes);
    const uint32_t least = UINT32_C(1) << size;
    uint16_t *const hint = &all->hints[size];
    unsigned after = *hint;
    uint32_t at = 0;
    unsigned slab = 0, next = all->first;
    if (after) {
        const SurfaceSlot *before = &all->slots[after - 1];
        at = before->offset + before->bytes;
        slab = (at - 1) / SURFACE_SLAB;
        next = before->next;
    }
    bool none = true;  // still no gap of this size class since the hint
    for (; slab < SURFACE_SLABS; ++slab, at = slab * SURFACE_SLAB) {
        const uint32_t end = (slab + 1) * SURFACE_SLAB;
        for (;;) {
            const SurfaceSlot *const following = next ? &all->slots[next - 1] : NULL;
            const bool last = !following || following->offset >= end;
            const uint32_t gap = (last ? end : following->offset) - at;
            if (gap >= bytes) {
                *place = (SurfacePlace){.slot = slot, .after = after, .offset = at};
                return SURFACE_PLACE_OK;
            }
            none &= gap < least;
            if (last) break;
            at = following->offset + following->bytes;
            after = next;
            next = following->next;
            if (none) *hint = (uint16_t)after;
        }
    }
    return SURFACE_PLACE_NO_GAP;
}

void surface_slots_take(SurfaceSlots *all, const SurfacePlace *place, uint32_t bytes)
{
    uint16_t *const link = place->after ? &all->slots[place->after - 1].next : &all->first;
    all->slots[place->slot] = (SurfaceSlot){.offset = place->offset, .bytes = bytes, .next = *link, .previous = (uint16_t)place->after};
    if (*link) all->slots[*link - 1].previous = (uint16_t)(place->slot + 1);
    *link = (uint16_t)(place->slot + 1);
    slot_set_change(&all->used, place->slot, true);
}

void surface_slots_give(SurfaceSlots *all, unsigned slot)
{
    SurfaceSlot *const gone = &all->slots[slot];
    const SurfaceSlot *const before = gone->previous ? &all->slots[gone->previous - 1] : NULL;
    SurfaceSlot *const behind = gone->next ? &all->slots[gone->next - 1] : NULL;
    const uint32_t slab = gone->offset / SURFACE_SLAB * SURFACE_SLAB;
    const uint32_t start = before && before->offset + before->bytes > slab ? before->offset + before->bytes : slab;
    const uint32_t end = behind && behind->offset < slab + SURFACE_SLAB ? behind->offset : slab + SURFACE_SLAB;
    for (unsigned size = 0; size < SURFACE_CLASSES; ++size) {
        const unsigned hint = all->hints[size];
        if (hint == slot + 1 || (hint && end - start >= UINT32_C(1) << size && all->slots[hint - 1].offset > gone->offset))
            all->hints[size] = gone->previous;
    }
    if (gone->previous) all->slots[gone->previous - 1].next = gone->next;
    else all->first = gone->next;
    if (behind) behind->previous = gone->previous;
    *gone = (SurfaceSlot){0};
    slot_set_change(&all->used, slot, false);
}
