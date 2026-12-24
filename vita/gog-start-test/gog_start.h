#ifndef VITA_GOG_START_H
#define VITA_GOG_START_H

#include <stdbool.h>
#include <stdio.h>

#if VITA_GOG_RACE_PLAY
extern bool gog_headless_benchmark;
extern bool gog_benchmark_play_defaults;
extern bool gog_isolated_saves;
#endif

bool run_gog_start(FILE *exe, FILE *log, const char *executable_path);

#endif
