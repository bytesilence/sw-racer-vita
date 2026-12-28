// The translations on CPU2 (point 11, 09.65): while the game thread runs the next tick, the scene worker draws HUD and
// final lists with its own set of the translated functions. Own page table, x87 state and fibers; see race_native.h.
#pragma once

#include "race_native.h"

// Await of the innermost waiting fiber (0: none), as race_native_await_eip for the game thread.
extern uint32_t race_native_worker_await_eip, race_native_worker_await_esp;
// x87 state of the running translation; the fiber copies it back when it stops.
extern uint16_t race_native_worker_x87_sticky, race_native_worker_x87_control;
// Set while the worker's dispatcher loop steps a block: only there may a fiber start.
extern bool race_native_worker_host;
// Guest page -> host offset; bit 0: use race_tick_read/race_tick_write, bit 1: read only.
extern uintptr_t race_native_worker_page[1u << 20];

static inline bool race_native_worker_due(uint32_t eip, uint32_t esp)
{
    return eip == race_native_worker_await_eip && esp > race_native_worker_await_esp;
}

// Called once on the worker thread: its fibers use the low end of that thread's own stack.
bool race_native_worker_start(FILE *report);
void race_native_worker_reset(void);
RaceNativeResult race_native_worker_call(void *cpu, uint32_t target, uint16_t *sticky, uint16_t *control);
RaceNativeResult race_native_worker_resume(void);
void race_native_worker_report(FILE *report);
size_t race_native_worker_stack_left(void);  // 11.46: bytes the running fiber has left, 0 outside a fiber
