#ifndef VITA_GOG_UNICORN_LEDGER_H
#define VITA_GOG_UNICORN_LEDGER_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

// 11.44: what still runs on the emulator (step S0 on the way to a build without it). Every start is counted by the part of the session,
// the cause and the address it begins at, with its time; two readings of the clock each. The table comes after every load and at the end.
// Marker unicorn-ledger (slower): also the blocks the emulator ran and samples of the function it is in, for
// tools/auswertung/unicorn-rest.py.
typedef enum { LEDGER_MAIN, LEDGER_BRIDGE, LEDGER_CALLBACK, LEDGER_CHECK, LEDGER_CAUSES } LedgerCause;

bool unicorn_ledger_marked(void);
// After the last hook, before the first guest code. The counters of gog_start.c: time of the calls to Windows.
void unicorn_ledger_open(uc_engine *uc, FILE *log, const uint64_t *graphics_us, const uint64_t *windows_us);
void unicorn_ledger_close(void);
// Around one run of the emulator on the game thread; runs do not nest. region: RaceRegion of a bridge, else 0.
void unicorn_ledger_begin(LedgerCause cause, unsigned region, uint32_t address);
void unicorn_ledger_end(void);
// Host time inside a run that the two counters do not hold (the end of a picture behind the flip).
void unicorn_ledger_host(uint64_t us);
// Every hook in marked mode (frame_gap.c).
void unicorn_ledger_hook(bool enter);
void unicorn_ledger_load(void);              // a load begins: the start of the game (load 1), a course, the way back
void unicorn_ledger_picture(bool racing);    // a presented picture

// race_tick.c
const char *race_tick_region_name(unsigned region);
unsigned race_tick_region_now(void);         // the region that asks for the bridge
uint32_t race_tick_guest_function(uint32_t pc);

#endif
