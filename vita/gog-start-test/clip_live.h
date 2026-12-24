#ifndef VITA_GOG_CLIP_LIVE_H
#define VITA_GOG_CLIP_LIVE_H

#include "clip_geometry.h"

#include <stdio.h>

bool clip_live_install(uc_engine *uc, FILE *log, ClipImage image);
void clip_live_race_start(void);
void clip_live_presented(void);
bool clip_live_active(void);

#endif
