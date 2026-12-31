#ifndef VITA_GOG_START_H
#define VITA_GOG_START_H

#include <stdbool.h>
#include <stdio.h>

#if VITA_GOG_RACE_PLAY
extern bool gog_headless_benchmark;
extern bool gog_benchmark_play_defaults;
extern bool gog_isolated_saves;
// 11.87: counters, their clocks and the lines of every picture. On in test runs and with the marker log-full. A normal game keeps a short
// log: start, loads, the self-checks of the port, errors, one line in 64 pictures and the summaries at the end.
extern bool gog_diagnostics;
#endif

bool run_gog_start(FILE *exe, FILE *log, const char *executable_path);

#endif
