#ifndef VITA_GOG_INVISIBLE_DRAW_H
#define VITA_GOG_INVISIBLE_DRAW_H

#include <stdbool.h>
#include <stdint.h>

// 11.76 (Punkt 77): the exhaust plumes of the player's pod (parts 0x43 and 0x44) never get less than an opacity of 1 in 255
// (0x472243): nobody sees them on a standing pod, but they write depth, and the cockpit is drawn after them. In the flight of the camera
// before the start a wedge of the pod was missing, the ground behind it showed. The game does the same on a PC with "Engine Exhaust" on.
// A blended draw no one can see is left out here, its depth with it. Marker invisible-draws-keep: drawn as until 11.75.
//
// texture_blend: VitaGraphicsState, 0 without a texture. In 1, 2 and 7 the opacity comes from the texture alone, in the others it is at
// most the one of the vertices (fragment shader in vita_graphics.c). diffuse: colour of the first vertex, stride bytes to the next one.
enum { INVISIBLE_OPACITY = 1, DRAW_BLEND_SOURCE_ALPHA = 5, DRAW_BLEND_INVERSE_ALPHA = 6 };

static inline bool invisible_draw(bool blend, unsigned source, unsigned destination, unsigned texture_blend, const uint32_t *diffuse,
    unsigned stride, unsigned count)
{
    if (!blend || !count || source != DRAW_BLEND_SOURCE_ALPHA || destination != DRAW_BLEND_INVERSE_ALPHA || texture_blend == 1
        || texture_blend == 2 || texture_blend == 7) return false;
    for (unsigned i = 0; i < count; ++i) {
        if (*(const uint32_t *)(const void *)((const uint8_t *)diffuse + i * stride) >> 24 > INVISIBLE_OPACITY) return false;
    }
    return true;
}

// The part of the screen inside the box around a draw: 0 to 1. xy: x and y of the first vertex on the screen, left to right and bottom.
static inline float invisible_draw_share(const float *xy, unsigned stride, unsigned count, float left, float right, float bottom)
{
    float low[2] = {right, bottom}, high[2] = {left, 0.0f};
    for (unsigned i = 0; i < count; ++i) {
        const float *const at = (const float *)(const void *)((const uint8_t *)xy + i * stride);
        for (unsigned k = 0; k < 2; ++k) {
            const float first = k ? 0.0f : left, last = k ? bottom : right, value = at[k] > first ? at[k] < last ? at[k] : last : first;
            if (value < low[k]) low[k] = value;
            if (value > high[k]) high[k] = value;
        }
    }
    const float width = high[0] - low[0], height = high[1] - low[1];
    return width > 0.0f && height > 0.0f ? width * height / ((right - left) * bottom) : 0.0f;
}

#endif
