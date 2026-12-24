#ifndef VITA_GOG_MODEL_COLOR_H
#define VITA_GOG_MODEL_COLOR_H

#include "clip_geometry.h"

#include <stdio.h>

bool model_color_install(uc_engine *uc, FILE *log, ClipImage image);
void model_color_race_start(void);
void model_color_present(bool driving);

#endif
