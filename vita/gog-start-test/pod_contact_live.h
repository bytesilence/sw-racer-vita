#ifndef VITA_GOG_POD_CONTACT_LIVE_H
#define VITA_GOG_POD_CONTACT_LIVE_H

#include "clip_geometry.h"
#include <stdio.h>

bool pod_contact_install(uc_engine *uc, FILE *log, ClipImage image);
void pod_contact_race_start(void);
void pod_contact_present(bool driving);

#endif
