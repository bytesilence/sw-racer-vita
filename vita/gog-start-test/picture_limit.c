#include "picture_limit.h"

uint32_t picture_limit_wait(PictureLimit *limit, uint64_t now, uint32_t inputs)
{
    const int played = inputs != limit->inputs;
    limit->inputs = inputs;
    limit->due += PICTURE_LIMIT_US;
    if (!played || now > limit->due + PICTURE_LIMIT_DEBT_US || limit->due > now + PICTURE_LIMIT_US) {
        limit->due = now;  // a loading screen, a slow picture, the first one
        return 0;
    }
    ++limit->pictures;
    if (now >= limit->due) return 0;
    const uint32_t wait = (uint32_t)(limit->due - now);
    ++limit->waits;
    limit->waited_us += wait;
    return wait;
}
