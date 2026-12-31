// Whole-function translations in the race dispatcher (prototype).
//
// Modes, chosen by a marker at race start:
//   off     the old path only (no marker)
//   shadow  every eligible call runs first natively on copies of the touched
//           pages, then on the old path; registers, x87 and the touched pages
//           are compared at the return
//   time    frames alternate between native and old; tick time per class and
//           time per top-level function are recorded
//   on      native whenever eligible
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef enum { RACE_NATIVE_OFF, RACE_NATIVE_SHADOW, RACE_NATIVE_TIME, RACE_NATIVE_ON } RaceNativeMode;

enum { RACE_NATIVE_CODE_LOW = 0x401000, RACE_NATIVE_CODE_HIGH = 0x004AB800 };

// Entry flags (generate_native_functions.py): the dispatcher handles the entry
// address itself and enters the translation afterwards; the translation may
// hand over to the old path and then runs in a fiber.
enum { RACE_NATIVE_ENTRY_SITE = 1, RACE_NATIVE_MAY_YIELD = 2 };

// Result of a native call or resume. OLD_CALL: the old path runs a call of the
// translation (return address pushed, eip = callee); OLD_REST: it runs the rest
// of a translated function from eip. Both resume the fiber at the await.
typedef enum {
    RACE_NATIVE_NOT_RUN, RACE_NATIVE_RETURNED, RACE_NATIVE_OLD_CALL, RACE_NATIVE_OLD_REST
} RaceNativeResult;

extern RaceNativeMode race_native_mode;
extern bool race_native_frame_on;
// 11.59: base colours in the loading pass (native_runtime.h nx_base_colors): meshes converted, those with a base colour.
extern bool race_base_colors;
extern unsigned race_base_counts[2];
extern uint8_t race_native_entry_bits[(RACE_NATIVE_CODE_HIGH - RACE_NATIVE_CODE_LOW + 7) / 8];
extern uint8_t race_native_loop_bits[(RACE_NATIVE_CODE_HIGH - RACE_NATIVE_CODE_LOW + 7) / 8];
// Await of the innermost waiting fiber (0: none).
extern uint32_t race_native_await_eip, race_native_await_esp;
// Set by the dispatcher while its main loop steps a block: only there may a
// fiber start, since only that loop checks the awaits.
extern bool race_native_fiber_host;
// Set while translated code runs (fiber or direct call); the region sampler
// reads it from another core (diagnostics).
extern volatile uint8_t race_native_running;

static inline bool race_native_is_entry(uint32_t address)
{
    const uint32_t offset = address - RACE_NATIVE_CODE_LOW;
    return offset < RACE_NATIVE_CODE_HIGH - RACE_NATIVE_CODE_LOW
        && (race_native_entry_bits[offset >> 3] >> (offset & 7) & 1);
}

// Translations with a special entry: the dispatcher enters them after its handling.
static inline bool race_native_is_loop_entry(uint32_t address)
{
    const uint32_t offset = address - RACE_NATIVE_CODE_LOW;
    return offset < RACE_NATIVE_CODE_HIGH - RACE_NATIVE_CODE_LOW
        && (race_native_loop_bits[offset >> 3] >> (offset & 7) & 1);
}

static inline bool race_native_resume_due(uint32_t eip, uint32_t esp)
{
    return eip == race_native_await_eip && esp > race_native_await_esp;
}

// Race start: reads the mode marker, checks the CPU layout, fills the entry bits.
void race_native_start(FILE *report, uint32_t skip_entry);
void race_native_reset_pages(void);
void race_native_map(uint32_t start, uint32_t size, uint8_t *bytes);
void race_native_map_read(uint32_t start, uint32_t size, uint8_t *bytes);  // 11.37: writes keep the slow path

// The CPU arguments are the race tick's CPU; its layout is checked at start.
// Runs a call at its entry (return address on the stack). RETURNED: the CPU is
// at the return address. *sticky receives new x87 exception bits; both
// pointers stay in use while the fiber waits.
RaceNativeResult race_native_call(void *cpu, uint32_t target, uint16_t *sticky, uint16_t *control);
// Resumes the innermost waiting fiber (race_native_resume_due holds).
RaceNativeResult race_native_resume(void);
// Entry address of the innermost waiting fiber (sampling).
uint32_t race_native_fiber_entry(void);
// Number of fibers started and not yet finished (diagnostics).
unsigned race_native_fiber_depth(void);
// Tick start: no fiber may still wait; counts and drops leftovers.
void race_native_fibers_reset(void);
void race_native_fibers_drop(void);
// Shadow mode: run natively on page copies before the old path takes the call.
void race_native_shadow_begin(const void *cpu, uint32_t target, unsigned depth, uint16_t sticky, uint16_t control);
// After the dispatcher has taken a return down to depth.
void race_native_shadow_return(const void *cpu, unsigned depth);
bool race_native_shadow_pending(void);
void race_native_shadow_cancel(void);
// Time mode, old frames: the dispatcher reports eligible calls and returns.
void race_native_old_call(uint32_t target, unsigned depth);
void race_native_old_return(unsigned depth);

void race_native_tick_begin(unsigned frame);
void race_native_tick_end(void);
void race_native_report(FILE *report);
// Final cumulative report at the finish line, written after the race report
// left its RAM ring; tick times stop counting afterwards.
void race_native_race_finished(FILE *report);
// Hand-overs to the old path so far (old calls and old rests), for per-scene counts (marker scene-counters).
uint64_t race_native_handover_total(void);

// Set by race_tick.c: ends the region after a fault outside shadow mode.
extern void (*race_native_fail)(uint32_t address, unsigned reason);
