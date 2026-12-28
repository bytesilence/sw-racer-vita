#pragma once

#include "race_tick.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

// 11.41: the code of one race picture between the regions (build/analyse/hauptschleife-analyse.md). Until 11.40 the emulator ran it:
// four starts and about 3 ms of CPU1 per picture. The gap runs the same code translated (whole functions, block pages) and takes the
// place of the emulator at its call in execute_guest_range_inner (gog_start.c). Whatever it ends with looks as after the emulator:
// registers and EIP in the engine, a region reported by the same hooks. Each piece has its marker for the emulator:
//   frame-gap-off         all pieces
//   frame-gap-sound-off   end of the viewport to the outer lists (sound, debug keys)
//   frame-gap-camera-off  prelude to tick, tick to viewport (camera, clearing the picture, occlusion test)
//   frame-gap-flip-off    outer lists to prelude (Flip, message loop)
// Marker frame-gap-trace: counts the hooks and the host calls of a race picture by address, with and without the gap.
typedef enum {
    FRAME_GAP_NONE,     // the emulator goes on at *next
    FRAME_GAP_STOPPED,  // a hook stopped the game, as it would have stopped the emulator
    FRAME_GAP_FAILED,   // the game cannot go on
} FrameGapResult;

void frame_gap_open(uc_engine *uc, FILE *log);
// *racing: the player drives (also in the pause menu); the end of the picture inside the gap may change it. *next: the address the
// emulator would start at.
FrameGapResult frame_gap_run(uc_engine *uc, uint32_t *next, const bool *racing, RaceTickDraw draw, void *user);
void frame_gap_report(void);

// The gap runs game code right now (a hook called from it sees true as well).
bool frame_gap_running(void);

// race_tick.c: the dispatcher's side.
bool race_tick_gap_allowed(void);
bool race_tick_gap_menu_allowed(void);           // 11.44: a calm picture of a 3D menu
bool race_tick_gap_begin(uint32_t pc, bool menu);  // the registers of the engine; false: a state the translations do not take
bool race_tick_gap_due(void);                    // a translation waits for this return address
bool race_tick_gap_step(void);                   // false: no translated code at this address
void race_tick_gap_code(bool on);                // off while a hook or the emulator runs
bool race_tick_gap_to_engine(uint32_t pc);
bool race_tick_gap_from_engine(void);
void *race_tick_gap_cpu(void);                    // CPU of race_tick_cpu.h
void race_tick_gap_at(uint32_t pc);               // samples: the gap runs a hook or a host call itself
int race_tick_gap_guarded(int (*body)(void *), void *user);  // -1: memory access or call depth, already in the protocol
