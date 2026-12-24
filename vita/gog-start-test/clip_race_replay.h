#ifndef VITA_GOG_CLIP_RACE_REPLAY_H
#define VITA_GOG_CLIP_RACE_REPLAY_H

#include <stdbool.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

bool clip_race_replay_install(uc_engine *uc, FILE *log);
void clip_race_replay_start(void);
void clip_race_replay_presented(uc_engine *uc);

#endif
