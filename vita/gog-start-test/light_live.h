#ifndef VITA_GOG_LIGHT_LIVE_H
#define VITA_GOG_LIGHT_LIVE_H

#include "clip_geometry.h"

#include <stdio.h>

bool light_live_install(uc_engine *uc, FILE *log, ClipImage image);
void light_live_start(void);
void light_live_present(bool driving);

#endif
