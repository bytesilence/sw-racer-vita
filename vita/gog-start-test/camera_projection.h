#ifndef VITA_GOG_CAMERA_PROJECTION_H
#define VITA_GOG_CAMERA_PROJECTION_H

#include "clip_geometry.h"

#include <stdio.h>

bool camera_projection_install(uc_engine *uc, FILE *log, ClipImage image);
void camera_projection_race_start(void);
void camera_projection_present(bool driving);

#endif
