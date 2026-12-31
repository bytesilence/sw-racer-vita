#ifndef VITA_GOG_STUCK_PILOT_H
#define VITA_GOG_STUCK_PILOT_H

#include <stdbool.h>
#include <stdlib.h>

// 11.84: test drives only (marker race-tempo). The autopilot follows the racing line, and on Zugga Challenge one branch of it runs
// through a wall (node 108 to 105): the pod stood there for 30 minutes. The game frees a pod that stands for 5 seconds, but only those of the
// computer (0x46d170). Here the pod of the player gets the same: first the game's own reset, as by the button of the player (0x46a990).
// It puts the pod back on the line at the same place. If that is where it stands again, half a segment further on (0x46d1d4).
enum {
    STUCK_PILOT_SECONDS = 10, STUCK_PILOT_PLACE = 10, STUCK_PILOT_SAME_PLACE = 100,  // places in 1/10000 of a lap
    STUCK_PILOT_RESPAWN = 0x1000, STUCK_PILOT_AHEAD = 0x20000,  // bits of pod + 0x60
};

typedef struct {
    bool known, reset;
    int place, reset_place;
    float since, reset_at;
    unsigned resets;
} StuckPilot;

// Once per picture of a race. seconds: the clock of the race, it stands in a pause. place: lap * 10000 + place on the lap. Returns the bits
// to set, 0 for nothing. At the start line the place jumps back by almost a lap; only standing counts, not the direction.
static inline unsigned stuck_pilot_step(StuckPilot *pilot, float seconds, int place)
{
    if (!pilot->known || seconds < pilot->since) *pilot = (StuckPilot){.known = true, .place = place, .since = seconds};
    if (abs(place - pilot->place) >= STUCK_PILOT_PLACE) {
        pilot->place = place;
        pilot->since = seconds;
        return 0;
    }
    if (seconds - pilot->since < STUCK_PILOT_SECONDS) return 0;
    const bool again = pilot->reset && abs(place - pilot->reset_place) < STUCK_PILOT_SAME_PLACE
        && seconds - pilot->reset_at < 6 * STUCK_PILOT_SECONDS;
    pilot->reset = true;
    pilot->reset_place = pilot->place = place;
    pilot->reset_at = pilot->since = seconds;
    ++pilot->resets;
    return again ? STUCK_PILOT_AHEAD : STUCK_PILOT_RESPAWN;
}

#endif
