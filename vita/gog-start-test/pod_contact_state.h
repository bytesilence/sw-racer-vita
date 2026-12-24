#ifndef VITA_GOG_POD_CONTACT_STATE_H
#define VITA_GOG_POD_CONTACT_STATE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const uint8_t *constants;
    double delta;
    float slope_angle;
    bool has_event;
} PodContactState;

#endif
