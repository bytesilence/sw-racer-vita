// Clock for statistics only (10.76, 17 December 2026). One sceKernelGetSystemTimeWide costs ≈ 1.8 µs on the Vita (timer_cost,
// 10.73). CPU2 called it per mesh, per face list, per render command and per visibility test for statistics fields alone: the
// diagnosis 10.75 counted ≈ 1200 calls per picture on Scrapper's Run in a test run (≈ 2.2 ms), about half of them also in normal
// play. These places now take the time only with the marker timer-stats; otherwise stat_clock() returns 0, the code skips the
// difference and the statistics fields stay 0. Timings that decide something (waits, budgets, path trials) keep
// sceKernelGetSystemTimeWide.
#pragma once

#include <psp2/kernel/processmgr.h>
#include <stdbool.h>
#include <stdint.h>

extern bool gog_diagnostics;  // main.c, gog_start.h
extern bool stat_clock_on;  // gog_start.c, set from the marker timer-stats (race_drive.c)

static inline uint64_t stat_clock(void)
{
    return __builtin_expect(stat_clock_on, 0) ? sceKernelGetSystemTimeWide() : 0;
}

// 11.87: for clocks that run once or a few times per picture (about 50 on CPU2, 0.1 ms): in test runs and with log-full, otherwise 0. The
// difference of two of them is 0 then.
static inline uint64_t diagnostic_clock(void)
{
    return __builtin_expect(gog_diagnostics, 0) ? sceKernelGetSystemTimeWide() : 0;
}
