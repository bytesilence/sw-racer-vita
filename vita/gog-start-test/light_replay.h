#ifndef VITA_GOG_LIGHT_REPLAY_H
#define VITA_GOG_LIGHT_REPLAY_H

#include "clip_geometry.h"

#include <stdio.h>

bool light_replay_install(uc_engine *uc, FILE *log, ClipImage image);
void light_replay_present(uc_engine *uc, bool driving);

#endif
