// Runtime of the translations on CPU2 (see race_native_worker.h). Same machine as race_native.c without its diagnostics.
#define RACE_NATIVE_WORKER 1
#include "race_native_worker.h"
#include "native_runtime.h"

#include <inttypes.h>
#include <stdlib.h>

#include <psp2/kernel/threadmgr.h>

void race_tick_read(uint32_t address, void *out, size_t bytes);
void race_tick_write(uint32_t address, const void *in, size_t bytes);
void race_tick_stop_late(void);

extern const RaceNativeEntry race_native_worker_table[];
extern const unsigned race_native_worker_count;

uintptr_t race_native_worker_page[1u << 20];
uint16_t race_native_worker_x87_sticky, race_native_worker_x87_control;
uint32_t race_native_worker_await_eip, race_native_worker_await_esp;
bool race_native_worker_host;

// AAPCS callee-saved state: r4-r11, sp, lr and d8-d15.
typedef struct {
    uint32_t core[10];
    double vfp[8];
} NxContext;

__attribute__((naked, noinline)) static void nx_switch(NxContext *save, const NxContext *load)
{
    __asm__ volatile(
        "mov r2, sp\n\t"
        "stmia r0!, {r4-r11}\n\t"
        "str r2, [r0], #4\n\t"
        "str lr, [r0], #4\n\t"
        "vstmia r0, {d8-d15}\n\t"
        "ldmia r1!, {r4-r11}\n\t"
        "ldr r2, [r1], #4\n\t"
        "ldr lr, [r1], #4\n\t"
        "vldmia r1, {d8-d15}\n\t"
        "mov sp, r2\n\t"
        "bx lr\n\t");
}

typedef struct {
    NxContext self, host;
    CPU *g;
    uint16_t *sticky, *control;
    uint32_t entry, ret, await_eip, await_esp;
    unsigned kind;
    int index;
    bool done;
} NxFiber;

enum { FIBERS = 64, FIBER_STACK = 512u << 10, FIBER_GAP = 256, FIBER_RESERVE = 48u << 10, FIBER_ARENA_GUARD = 16u << 10,
    SLOW_SLOTS = 1024 };
static NxFiber fibers[FIBERS];
static unsigned fiber_count;
static NxFiber *fiber_running;
static uint8_t *fiber_stack;
static uint64_t started, refused, direct, yields, resumes, faults, slow_reads, slow_writes;
static unsigned deepest;

// Slow accesses per guest page (first pages only): shows which memory misses the worker's page table.
static struct {
    uint32_t page, count;
} slow_pages[SLOW_SLOTS];

static void count_slow(uint32_t address)
{
    const uint32_t page = address >> 12;
    for (unsigned i = 0, at = (page * 2654435761u) >> 22; i < 16; ++i, at = (at + 1) % SLOW_SLOTS) {
        if (slow_pages[at].count && slow_pages[at].page != page) continue;
        slow_pages[at].page = page;
        ++slow_pages[at].count;
        return;
    }
}

void race_native_worker_read_slow(uint32_t address, void *out, size_t bytes)
{
    ++slow_reads;
    count_slow(address);
    race_tick_read(address, out, bytes);
    race_tick_stop_late();
}

void race_native_worker_write_slow(uint32_t address, const void *in, size_t bytes)
{
    ++slow_writes;
    count_slow(address);
    race_tick_stop_late();  // before anything reaches memory outside of the image
    race_tick_write(address, in, bytes);
    race_tick_stop_late();
}

void race_native_worker_fault(uint32_t address, unsigned reason)
{
    ++faults;
    race_native_fail(address, reason);  // ends the worker's job (longjmp)
    abort();
}

int64_t race_native_worker_ftol_invalid(void)
{
    race_native_worker_x87_sticky |= 0x01;
    return INT64_MIN;
}

bool race_native_worker_start(FILE *report)
{
    // 11.40: only the call trees of scene, HUD and face lists (WORKER_ROOTS in generate_native_functions.py).
    if (!race_native_worker_count) {
        fputs("race_native_worker=FAIL table\n", report);
        return false;
    }
    SceKernelThreadInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    const uintptr_t here = (uintptr_t)&info;
    const bool known = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0;
    const uintptr_t base = (uintptr_t)info.stack, size = known ? (uintptr_t)info.stackSize : 0;
    if (!known || here <= base || here >= base + size || here - base <= FIBER_ARENA_GUARD + FIBER_STACK + (128u << 10)) {
        fprintf(report, "race_native_worker=FAIL stack=%08" PRIxPTR " size=%u\n", base, (unsigned)size);
        return false;
    }
    fiber_stack = (uint8_t *)(base + FIBER_ARENA_GUARD);
    race_native_worker_reset();
    fprintf(report, "race_native_worker=on functions=%u stack=%u\n", race_native_worker_count, (unsigned)size);
    return true;
}

void race_native_worker_reset(void)
{
    fiber_count = 0;
    fiber_running = NULL;
    race_native_worker_host = false;
    race_native_worker_await_eip = race_native_worker_await_esp = 0;
}

static void publish_await(void)
{
    const NxFiber *const top = fiber_count ? &fibers[fiber_count - 1] : NULL;
    race_native_worker_await_eip = top && !top->done && top != fiber_running ? top->await_eip : 0;
    race_native_worker_await_esp = top ? top->await_esp : 0;
}

__attribute__((noreturn, noinline)) static void fiber_main(void)
{
    NxFiber *const f = fiber_running;
    race_native_worker_table[f->index].run(f->g);
    f->done = true;
    nx_switch(&f->self, &f->host);
    __builtin_unreachable();
}

static RaceNativeResult fiber_enter(NxFiber *f)
{
    fiber_running = f;
    race_native_worker_x87_sticky = *f->sticky;
    race_native_worker_x87_control = *f->control;
    race_native_worker_await_eip = 0;
    nx_switch(&f->host, &f->self);
    fiber_running = NULL;
    *f->sticky = race_native_worker_x87_sticky;
    RaceNativeResult result = f->kind == 1 ? RACE_NATIVE_OLD_CALL : RACE_NATIVE_OLD_REST;
    if (f->done) {
        f->g->eip = f->ret;
        --fiber_count;
        result = RACE_NATIVE_RETURNED;
    }
    publish_await();
    return result;
}

// Bytes the running fiber can still use; the start of a fiber keeps FIBER_RESERVE for it.
size_t race_native_worker_stack_left(void)
{
    const uintptr_t here = (uintptr_t)__builtin_frame_address(0), low = (uintptr_t)fiber_stack;
    return fiber_running && here > low && here - low < FIBER_STACK ? here - low : 0;
}

void race_native_worker_yield(CPU *g, uint32_t eip, uint32_t await_eip, uint32_t await_esp, unsigned kind)
{
    NxFiber *const f = fiber_running;
    if (!f) race_native_worker_fault(eip, 22);
    g->eip = eip;
    f->await_eip = await_eip;
    f->await_esp = await_esp;
    f->kind = kind;
    ++yields;
    nx_switch(&f->self, &f->host);
}

RaceNativeResult race_native_worker_resume(void)
{
    ++resumes;
    return fiber_enter(&fibers[fiber_count - 1]);
}

static int entry_index(uint32_t address)
{
    unsigned low = 0, high = race_native_worker_count;
    while (low < high) {
        const unsigned middle = (low + high) / 2;
        if (race_native_worker_table[middle].address < address) low = middle + 1;
        else high = middle;
    }
    return low < race_native_worker_count && race_native_worker_table[low].address == address ? (int)low : -1;
}

// Translated for the game thread, but not in the variant of CPU2: the call runs as blocks. Expected: none.
static struct { uint32_t address; uint32_t count; } missing[8];

static void note_missing(uint32_t address)
{
    if (!race_native_is_entry(address) && !race_native_is_loop_entry(address)) return;
    for (unsigned i = 0; i < sizeof(missing) / sizeof(*missing); ++i) {
        if (missing[i].count && missing[i].address != address) continue;
        missing[i].address = address;
        ++missing[i].count;
        return;
    }
}

RaceNativeResult race_native_worker_call(void *cpu, uint32_t target, uint16_t *sticky, uint16_t *control)
{
    const int index = entry_index(target);
    if (index < 0) {
        note_missing(target);
        return RACE_NATIVE_NOT_RUN;
    }
    CPU *const g = cpu;
    if (!(race_native_worker_table[index].flags & RACE_NATIVE_MAY_YIELD)) {
        const uint32_t ret = rd32(g->esp);
        race_native_worker_x87_sticky = *sticky;
        race_native_worker_x87_control = *control;
        race_native_worker_table[index].run(g);
        g->eip = ret;
        *sticky = race_native_worker_x87_sticky;
        ++direct;
        return RACE_NATIVE_RETURNED;
    }
    uintptr_t top = fiber_count ? fibers[fiber_count - 1].self.core[8] - FIBER_GAP : (uintptr_t)fiber_stack + FIBER_STACK;
    top &= ~(uintptr_t)15;
    if (!race_native_worker_host || fiber_running || fiber_count == FIBERS || top < (uintptr_t)fiber_stack + FIBER_RESERVE) {
        ++refused;
        return RACE_NATIVE_NOT_RUN;
    }
    NxFiber *const f = &fibers[fiber_count++];
    *f = (NxFiber){.g = g, .sticky = sticky, .control = control, .entry = target, .ret = rd32(g->esp), .index = index};
    f->self.core[8] = (uint32_t)top;
    f->self.core[9] = (uint32_t)(uintptr_t)fiber_main;
    ++started;
    if (fiber_count > deepest) deepest = fiber_count;
    return fiber_enter(f);
}

void (*race_native_worker_indirect(uint32_t target))(CPU *)
{
    if (!race_native_is_entry(target)) return NULL;
    const int index = entry_index(target);
    if (index < 0) note_missing(target);
    return index < 0 ? NULL : race_native_worker_table[index].run;
}

void race_native_worker_report(FILE *report)
{
    if (!fiber_stack) return;
    fprintf(report, "race_native_worker_summary fibers=%" PRIu64 " direct=%" PRIu64 " refused=%" PRIu64 " yields=%" PRIu64
        " resumes=%" PRIu64 " deepest=%u faults=%" PRIu64 " slow_reads=%" PRIu64 " slow_writes=%" PRIu64 "\n",
        started, direct, refused, yields, resumes, deepest, faults, slow_reads, slow_writes);
    for (unsigned i = 0; i < sizeof(missing) / sizeof(*missing) && missing[i].count; ++i)
        fprintf(report, "race_native_worker_missing entry=%08" PRIx32 " count=%" PRIu32 "\n", missing[i].address, missing[i].count);
    for (unsigned i = 0; i < SLOW_SLOTS; ++i)
        if (slow_pages[i].count >= 2000) fprintf(report, "race_native_worker_slow_page %05" PRIx32 "000 count=%" PRIu32 "\n",
            slow_pages[i].page, slow_pages[i].count);
}
