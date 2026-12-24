#pragma once

#include "clip_geometry.h"
#include <stdio.h>

bool race_rotation_install(uc_engine *uc, FILE *log, ClipImage image);
void race_rotation_present(bool driving, bool detailed);
