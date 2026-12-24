#ifndef RACER_RACE_VIEW_SERIAL_H
#define RACER_RACE_VIEW_SERIAL_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>
#include "world_renderer.h"
#include "race_tick.h"

typedef bool (*RaceViewExecute)(uc_engine *, void *, uint32_t, uint32_t, uint32_t *);

bool race_view_serial_open(uc_engine *guest, FILE *log, RaceViewExecute execute, void *owner);
bool race_view_serial_pending(void);
uc_err race_view_guest_execute(uc_engine *guest, uint32_t start, uint32_t end, size_t limit);
uc_err race_view_guest_invalidate(uc_engine *guest, uint64_t start, uint64_t end);
uc_err race_view_guest_flush(uc_engine *guest);
bool race_view_serial_run(uint32_t *resume);
bool race_view_serial_boundary(uint32_t pc);
bool race_view_serial_stop_flip(uc_engine *guest, uint32_t thunk, uint32_t caller);
bool race_view_serial_active(void);
bool race_view_serial_original_bridge(uc_engine *guest, uint32_t pc);
const WorldViewPods *race_view_serial_pods(unsigned load);
void race_view_serial_pods_used(void);
bool race_view_serial_replay(unsigned frame);
void race_view_serial_trace_rng(uc_engine *guest, uint32_t stack, bool arm);
void race_view_serial_trace_tick(uc_engine *guest, bool enter);
void race_view_serial_logical_flip(unsigned rendered_frame);
void race_view_serial_note_bridge(RaceRegion region, uint32_t pc, uint32_t next, unsigned native);
void race_view_serial_note_scene(bool entering);
bool race_view_serial_direct_devices(void);
bool race_view_serial_private_stack(void);
void race_view_serial_note_device(unsigned interface, unsigned method);
extern bool race_view_memory_enabled;
bool race_view_memory_sampling(void);
bool race_view_fast_owner_enabled(void);
static inline uintptr_t race_view_tls_key(void)
{
#if defined(__arm__)
    uintptr_t key;
    __asm__ volatile ("mrc p15, 0, %0, c13, c0, 3" : "=r"(key));
    return key;
#else
    return 0;
#endif
}
void race_view_memory_count(uint32_t address, size_t bytes, bool write);
// 11.34 (main list step 2): the access counter of marker race-view-memory-trace only in builds with RACE_VIEW_MEMORY_HOOK=1.
#ifndef RACE_VIEW_MEMORY_HOOK
#define RACE_VIEW_MEMORY_HOOK 0
#endif
static inline void race_view_memory_access(uint32_t address, size_t bytes, bool write)
{
#if RACE_VIEW_MEMORY_HOOK
    if (__builtin_expect(race_view_memory_enabled, false)) race_view_memory_count(address, bytes, write);
#else
    (void)address;
    (void)bytes;
    (void)write;
#endif
}
void race_view_serial_close(void);

#endif
