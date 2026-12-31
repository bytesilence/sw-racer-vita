#ifndef VITA_GOG_MODEL_ANIMATION_H
#define VITA_GOG_MODEL_ANIMATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// 11.96: swrModel_UpdateAnimations (0x426660) in C, once per picture for all animated parts of the scene. A turning part calls sine and
// cosine seven times each, translated 2 to 3 ms per picture in every menu, 8 ms in Buy Parts, 0.5 to 1.1 ms in a race (11.37, 11.53).
enum { MODEL_ANIMATIONS = 300, MODEL_ANIMATION_BYTES = 0x128, MODEL_ANIMATION_PLACE = 0x40 };

typedef struct {
    unsigned calls, updated, turned;  // calls done here, animations and turning parts in them
    unsigned refused;                 // calls left to the game: something this code does not cover
    unsigned slow;                    // sines taken from the library because the quick one was too close to a rounding edge
} ModelAnimationCounts;
extern ModelAnimationCounts model_animation_counts;

// Memory of the game, NULL: not in one piece.
const void *model_animation_read(uint32_t address, size_t bytes);
void *model_animation_write(uint32_t address, size_t bytes);

typedef struct {
    double step;        // seconds of this picture (0xe22a40)
    float speed;        // for all animations (0x4b7fa8)
    unsigned count;     // 0x50b5ec
    const uint32_t *list;  // 0xe9edc0
} ModelAnimations;

// Finds everything the call will touch. False: nothing is changed, the original has to do it.
bool model_animations_prepare(const ModelAnimations *all);
void model_animations_run(void);  // after a successful prepare
// What the call changes, in pieces: for a comparison with the original. Returns the number of pieces.
unsigned model_animations_pieces(void);
void *model_animations_piece(unsigned index, size_t *bytes);

#endif
