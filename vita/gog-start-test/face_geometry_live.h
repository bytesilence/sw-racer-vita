#ifndef VITA_GOG_FACE_GEOMETRY_LIVE_H
#define VITA_GOG_FACE_GEOMETRY_LIVE_H

#include "clip_geometry.h"

#include <stdio.h>

bool face_geometry_install(uc_engine *uc, FILE *log, ClipImage image);
void face_geometry_race_start(void);
void face_geometry_present(bool driving);

#endif
