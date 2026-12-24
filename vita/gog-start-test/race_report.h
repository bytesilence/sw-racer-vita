#ifndef RACER_RACE_REPORT_H
#define RACER_RACE_REPORT_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

FILE *race_report_open(FILE *disk);
bool race_report_close(FILE *log);
void race_report_begin(void);
void race_report_play(bool on);  // normal play: leave out the lines that come with every picture
void race_report_end(void);
bool race_report_compact(void);
void race_report_periodic_flush(FILE *log);
void race_report_guest_exit(void);
bool race_report_track(unsigned frame, int lap, unsigned progress, int node, unsigned segment,
    uint64_t at_us, uint64_t frame_us);

#endif
