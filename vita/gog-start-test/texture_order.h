#ifndef VITA_GOG_TEXTURE_ORDER_H
#define VITA_GOG_TEXTURE_ORDER_H

#include <stddef.h>
#include <stdint.h>

// 11.99: the game's list of its textures in the order of their last use (0x48ba20 appends, 0x48ba90 takes out), and what CPU2's pictures
// do to it: 0x48ace0 for a texture that is already loaded. The order decides only what goes first when the memory for textures is full
// (0x48bb50). Until 11.98 an entry that did not fit ended the game: Fire Mountain Rally, first picture of the camera flight, 29 December.
// Now such a texture keeps its place, and the first ones are described in the log.
// 12.01: that entry was whole. Its three words lay across the end of a piece of the heap (0x61bbfffc), and a range across it has no
// address in one piece (resolve, race_tick.c). Where the heap puts a texture depends on what was loaded before. So: word by word.
enum { TEXTURE_LIST_HEAD = 0x0052e630, TEXTURE_LIST_TAIL = 0x0052e634, TEXTURE_LIST_COUNT = 0x0052e62c,
    TEXTURE_COPY = 0x80, TEXTURE_FRAME = 0x88, TEXTURE_PREV = 0x8c, TEXTURE_NEXT = 0x90, TEXTURE_LIST_LIMIT = 4096 };

typedef enum { TEXTURE_MOVED, TEXTURE_GONE, TEXTURE_MISPLACED } TextureOrder;  // gone: released since CPU2 used it
typedef void *(*TextureOrderAt)(uint32_t address, size_t bytes);

typedef struct {
    uint32_t copy, prev, next, prev_next, next_prev, head, tail, tail_next, count;
    unsigned length;   // textures from the head on, TEXTURE_LIST_LIMIT: the list runs in a circle
    int place;         // of the texture in it, -1: not in it
} TextureOrderState;

static inline uint32_t texture_order_word(TextureOrderAt at, uint32_t address)
{
    const uint32_t *word = at(address, sizeof(*word));
    return word ? *word : UINT32_MAX;
}

static inline TextureOrder texture_order_touch(TextureOrderAt at, uint32_t address)
{
    uint32_t *head = at(TEXTURE_LIST_HEAD, sizeof(*head)), *tail = at(TEXTURE_LIST_TAIL, sizeof(*tail));
    uint32_t *copy = at(address + TEXTURE_COPY, sizeof(*copy)), *used = at(address + TEXTURE_FRAME, sizeof(*used));
    uint32_t *prev_at = at(address + TEXTURE_PREV, sizeof(*prev_at)), *next_at = at(address + TEXTURE_NEXT, sizeof(*next_at));
    if (!head || !tail || !copy || !used || !prev_at || !next_at) return TEXTURE_MISPLACED;
    const uint32_t prev = *prev_at, next = *next_at;
    if (!*copy && !prev && !next && *head != address) return TEXTURE_GONE;
    uint32_t *prev_next = prev ? at(prev + TEXTURE_NEXT, sizeof(*prev_next)) : NULL;
    uint32_t *next_prev = next ? at(next + TEXTURE_PREV, sizeof(*next_prev)) : NULL;
    if ((prev && (!prev_next || *prev_next != address)) || (!prev && *head != address)
        || (next && (!next_prev || *next_prev != address)) || (!next && *tail != address)) return TEXTURE_MISPLACED;
    if (next) {
        uint32_t *last_next = *tail ? at(*tail + TEXTURE_NEXT, sizeof(*last_next)) : NULL;
        if (!last_next || *last_next) return TEXTURE_MISPLACED;
        if (prev_next) *prev_next = next;
        else *head = next;
        *next_prev = prev;
        *prev_at = *tail;
        *next_at = 0;
        *last_next = address;
        *tail = address;
    }
    *used = 0;
    return TEXTURE_MOVED;
}

// Only reads.
static inline TextureOrderState texture_order_state(TextureOrderAt at, uint32_t address)
{
    TextureOrderState state = {.copy = texture_order_word(at, address + TEXTURE_COPY), .prev = texture_order_word(at, address + TEXTURE_PREV),
        .next = texture_order_word(at, address + TEXTURE_NEXT), .head = texture_order_word(at, TEXTURE_LIST_HEAD),
        .tail = texture_order_word(at, TEXTURE_LIST_TAIL), .count = texture_order_word(at, TEXTURE_LIST_COUNT), .place = -1};
    state.prev_next = state.prev ? texture_order_word(at, state.prev + TEXTURE_NEXT) : 0;
    state.next_prev = state.next ? texture_order_word(at, state.next + TEXTURE_PREV) : 0;
    state.tail_next = state.tail ? texture_order_word(at, state.tail + TEXTURE_NEXT) : 0;
    for (uint32_t texture = state.head; texture && texture != UINT32_MAX && state.length < TEXTURE_LIST_LIMIT; ++state.length) {
        if (texture == address && state.place < 0) state.place = (int)state.length;
        texture = texture_order_word(at, texture + TEXTURE_NEXT);
    }
    return state;
}

#endif
