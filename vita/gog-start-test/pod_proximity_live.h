#ifndef VITA_GOG_POD_PROXIMITY_LIVE_H
#define VITA_GOG_POD_PROXIMITY_LIVE_H

#include "clip_geometry.h"
#include <stdio.h>

bool pod_proximity_install(uc_engine *uc, FILE *log, ClipImage image);
void pod_proximity_race_start(void);
void pod_proximity_present(bool driving);

#endif
