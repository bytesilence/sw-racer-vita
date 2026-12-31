// Runtime of the whole-function translations on the Vita (see race_native.h).
#include "gog_start.h"
#include "race_native.h"
#include "native_runtime.h"
#include "spline_hits.h"

#include <stdarg.h>
#include <inttypes.h>
#include <setjmp.h>
#include <stdlib.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>

void race_tick_read(uint32_t address, void *out, size_t bytes);
void race_tick_write(uint32_t address, const void *in, size_t bytes);
bool race_view_serial_guest_read(uint32_t address, void *value, size_t bytes);
bool race_view_serial_guest_write(uint32_t address, const void *value, size_t bytes);

extern const RaceNativeEntry race_native_table[], race_native_shadow_table[];
extern const unsigned race_native_count, race_native_shadow_count;

RaceNativeMode race_native_mode;
bool race_native_frame_on;
uint8_t race_native_entry_bits[(RACE_NATIVE_CODE_HIGH - RACE_NATIVE_CODE_LOW + 7) / 8];
uint8_t race_native_loop_bits[(RACE_NATIVE_CODE_HIGH - RACE_NATIVE_CODE_LOW + 7) / 8];
uint32_t race_native_await_eip, race_native_await_esp;
bool race_native_fiber_host;
uintptr_t race_native_page[1u << 20], race_native_write_page[1u << 20];
uint16_t race_native_x87_sticky, race_native_x87_control;
uint32_t race_native_loop_budget, race_native_call_depth;
bool race_base_colors;
unsigned race_base_counts[2];
void (*race_native_fail)(uint32_t address, unsigned reason);

enum { NOT_MAPPED = 1, SHADOW_PAGES = 256, PAGE = 4096, STACK_SLACK = 0x10000, FIRST_FAILS = 8 };

typedef struct {
    uint32_t calls, passes, fails, abandoned;
    uint64_t native_us, old_us;
    uint32_t native_calls, old_calls, old_seen;
} EntryStats;

// A timer read costs about 2 µs on the Vita, so only every 16th call of an
// entry is timed. Calls per frame come from the full counts.
enum { TIME_SAMPLE_MASK = 15 };

static FILE *native_log;
static EntryStats *stats;
static unsigned ftol_invalid, faults;
static uint64_t timer_cost_us_x1000;

// ---- fiber state (see "fibers" below) ----------------------------------------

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

enum { FIBERS = 128, FIBER_STACK = 512u << 10, FIBER_GAP = 256, FIBER_RESERVE = 48u << 10, FIBER_ARENA_GUARD = 16u << 10 };
static NxFiber fibers[FIBERS];
static unsigned fiber_count;
static NxFiber *fiber_running;
static uint8_t *fiber_stack;
static struct {
    uint64_t started, refused, old_calls, old_rests, resumes, leaks, direct_indirect;
    unsigned deepest;
    uintptr_t low;
} fiber_stats;

// Hand-over sites (diagnostics, 08.55): how often the translation hands over,
// per kind and address (callee of an old call, address of an old rest), with
// the first fiber entry seen there. Written once at the finish line.
enum { HANDOVER_SLOTS = 1024, HANDOVER_LINES = 80 };
static struct {
    uint32_t key, entry;
    uint64_t count;
} handovers[HANDOVER_SLOTS];
static uint64_t handover_dropped;

static void count_handover(uint32_t eip, unsigned kind, uint32_t entry)
{
    const uint32_t key = eip | (kind == 1 ? 0u : 0x80000000u);
    for (unsigned i = 0, at = (key * 2654435761u) >> 22; i < HANDOVER_SLOTS; ++i, at = (at + 1) % HANDOVER_SLOTS) {
        if (handovers[at].count && handovers[at].key != key) continue;
        if (!handovers[at].count) {
            handovers[at].key = key;
            handovers[at].entry = entry;
        }
        ++handovers[at].count;
        return;
    }
    ++handover_dropped;
}

static void report_handovers(FILE *report)
{
    uint64_t total = 0;
    unsigned used = 0;
    for (unsigned i = 0; i < HANDOVER_SLOTS; ++i) {
        total += handovers[i].count;
        used += handovers[i].count != 0;
    }
    fprintf(report, "race_native_handovers sites=%u total=%" PRIu64 " dropped=%" PRIu64 "\n",
        used, total, handover_dropped);
    // Largest first; the table is consumed (printed once at the finish line).
    for (unsigned line = 0; line < HANDOVER_LINES; ++line) {
        unsigned best = HANDOVER_SLOTS;
        for (unsigned i = 0; i < HANDOVER_SLOTS; ++i)
            if (handovers[i].count && (best == HANDOVER_SLOTS || handovers[i].count > handovers[best].count)) best = i;
        if (best == HANDOVER_SLOTS) break;
        fprintf(report, "race_native_handover kind=%s at=%08" PRIx32 " from=%08" PRIx32 " count=%" PRIu64 "\n",
            handovers[best].key >> 31 ? "rest" : "call", handovers[best].key & 0x7fffffffu, handovers[best].entry,
            handovers[best].count);
        handovers[best].count = 0;
    }
}

// Set while translated code runs (fiber or direct call); read by the region
// sampler on another core (diagnostics).
volatile uint8_t race_native_running;

// ---- page table ------------------------------------------------------------

void race_native_reset_pages(void)
{
    for (uint32_t i = 0; i < (1u << 20); ++i) race_native_page[i] = race_native_write_page[i] = NOT_MAPPED;
}

void race_native_map(uint32_t start, uint32_t size, uint8_t *bytes)
{
    // Whole pages only. An access that crosses a page boundary takes the slow
    // path (native_runtime.h), so the next page need not be contiguous.
    const uint32_t first = (start + PAGE - 1) / PAGE, end = (uint32_t)(((uint64_t)start + size) / PAGE);
    const uintptr_t offset = (uintptr_t)bytes - start;
    if (offset & 1) return;
    for (uint32_t page = first; page < end; ++page) race_native_page[page] = race_native_write_page[page] = offset;
}

void race_native_map_read(uint32_t start, uint32_t size, uint8_t *bytes)
{
    race_native_map(start, size, bytes);
    for (uint32_t page = (start + PAGE - 1) / PAGE; page < (uint32_t)(((uint64_t)start + size) / PAGE); ++page)
        race_native_write_page[page] = NOT_MAPPED;
}

// Slow accesses per guest page (open addressing, first pages only): shows
// which memory misses the page table.
enum { SLOW_SLOTS = 64 };
static struct {
    uint32_t page, count;
} slow_pages[SLOW_SLOTS];
static uint64_t slow_total;

static void count_slow(uint32_t address)
{
    ++slow_total;
    const uint32_t page = address >> 12;
    // 11.46: a full table was searched to its end for every other page, about 100 times per picture.
    for (unsigned i = 0, at = (page * 2654435761u) >> 26; i < 4; ++i, at = (at + 1) % SLOW_SLOTS) {
        if (slow_pages[at].count && slow_pages[at].page != page) continue;
        slow_pages[at].page = page;
        ++slow_pages[at].count;
        return;
    }
}

void race_native_read_slow(uint32_t address, void *out, size_t bytes)
{
    count_slow(address);
    race_tick_read(address, out, bytes);
}

void race_native_write_slow(uint32_t address, const void *in, size_t bytes)
{
    count_slow(address);
    race_tick_write(address, in, bytes);
}

void race_native_view_read(uint32_t address, void *out, size_t bytes)
{
    if (!race_view_serial_guest_read(address, out, bytes)) nx_read(address, out, bytes);
}

void race_native_view_write(uint32_t address, const void *in, size_t bytes)
{
    if (!race_view_serial_guest_write(address, in, bytes)) nx_write(address, in, bytes);
}

static int entry_index(const RaceNativeEntry *table, unsigned count, uint32_t address)
{
    unsigned low = 0, high = count;
    while (low < high) {
        const unsigned middle = (low + high) / 2;
        if (table[middle].address < address) low = middle + 1;
        else high = middle;
    }
    return low < count && table[low].address == address ? (int)low : -1;
}

// Event lines (faults, shadow failures and abandons) are kept for the final
// report: lines written during the race may not survive the report's RAM ring.
static char saved_events[48][176];
static unsigned saved_count;

static __attribute__((format(printf, 1, 2))) void event_line(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    if (saved_count < sizeof(saved_events) / sizeof(*saved_events)) {
        va_list copy;
        va_copy(copy, arguments);
        vsnprintf(saved_events[saved_count++], sizeof(*saved_events), format, copy);
        va_end(copy);
    }
    vfprintf(native_log, format, arguments);
    va_end(arguments);
}

// Shadow failure and abandon kinds (counted below).
static unsigned fail_kind_count, fail_kind_overflow, abandon_kind_count;

// Tick time per frame class.
static struct {
    uint64_t began, total[2];
    unsigned frames[2];
} tick_time;
// Mode chosen at start (a fault later switches race_native_mode off) and
// whether the race finished: the in-race report may only survive in part.
static RaceNativeMode started_mode;
static bool race_done;

// ---- shadow pages ------------------------------------------------------------

static struct {
    bool active, pending;
    jmp_buf stop;
    unsigned reason, depth;
    uint32_t stop_address;
    uint64_t began, total_us;
    int index;
    uint32_t pages[SHADOW_PAGES], used, ret, entry;
    uint8_t copies[SHADOW_PAGES][PAGE];
    CPU result;
    unsigned fail_logged;
} shadow;

// Guest page -> shadow slot + 1 (0: no copy yet), so a shadow access costs
// one table load instead of a scan over the copied pages.
static uint16_t shadow_slot[1u << 20];

static __attribute__((noreturn)) void shadow_stop(unsigned reason, uint32_t address)
{
    shadow.reason = reason;
    shadow.stop_address = address;
    longjmp(shadow.stop, 1);
}

static uint8_t *shadow_page(uint32_t page)
{
    const uint16_t slot = shadow_slot[page];
    if (slot) return shadow.copies[slot - 1];
    const uintptr_t offset = race_native_page[page];
    if (offset == NOT_MAPPED) shadow_stop(6, page * PAGE);
    if (shadow.used == SHADOW_PAGES) shadow_stop(7, page * PAGE);
    shadow.pages[shadow.used] = page;
    shadow_slot[page] = (uint16_t)(shadow.used + 1);
    memcpy(shadow.copies[shadow.used], (const void *)((uintptr_t)page * PAGE + (offset & ~(uintptr_t)1)), PAGE);
    return shadow.copies[shadow.used++];
}

void race_native_shadow_read(uint32_t address, void *out, size_t bytes)
{
    uint8_t *target = out;
    while (bytes) {
        const uint32_t within = address & (PAGE - 1), part = PAGE - within < bytes ? PAGE - within : (uint32_t)bytes;
        memcpy(target, shadow_page(address / PAGE) + within, part);
        address += part;
        target += part;
        bytes -= part;
    }
}

void race_native_shadow_write(uint32_t address, const void *in, size_t bytes)
{
    const uint8_t *source = in;
    while (bytes) {
        const uint32_t within = address & (PAGE - 1), part = PAGE - within < bytes ? PAGE - within : (uint32_t)bytes;
        memcpy(shadow_page(address / PAGE) + within, source, part);
        address += part;
        source += part;
        bytes -= part;
    }
}

void race_native_shadow_view_read(uint32_t address, void *out, size_t bytes)
{
    uint8_t probe[8];
    if (bytes > sizeof(probe) || race_view_serial_guest_read(address, probe, bytes)) shadow_stop(4, address);
    race_native_shadow_read(address, out, bytes);
}

void race_native_shadow_view_write(uint32_t address, const void *in, size_t bytes)
{
    uint8_t probe[8];
    if (bytes > sizeof(probe) || race_view_serial_guest_read(address, probe, bytes)) shadow_stop(4, address);
    race_native_shadow_write(address, in, bytes);
}

// ---- faults ------------------------------------------------------------------

void race_native_fault(uint32_t address, unsigned reason)
{
    if (shadow.active) shadow_stop(10 + reason, address);
    ++faults;
    event_line("race_native_fault reason=%u address=%08" PRIx32 "\n", reason, address);
    race_native_mode = RACE_NATIVE_OFF;
    race_native_fail(address, reason);
    abort();
}

int64_t race_native_ftol_invalid(void)
{
    // x87 FISTP with the invalid exception masked stores the integer
    // indefinite and sets IE (and SF for an empty register).
    if (shadow.active) shadow_stop(3, 0);
    ++ftol_invalid;
    race_native_x87_sticky |= 0x01;
    return INT64_MIN;
}

// ---- start -------------------------------------------------------------------

void race_native_start(FILE *report, uint32_t skip_entry)
{
    native_log = report;
    // The translator is the default for normal play; the old interpreter path stays
    // reachable through the one-shot marker native-off for comparisons.
    race_native_mode = RACE_NATIVE_ON;
    // 11.40: the shadow variant of the translations is built on request only (CMake option VITA_GOG_NATIVE_SHADOW).
    if (sceIoRemove("ux0:/data/SW_RACER/native-shadow.txt") >= 0) {
        if (race_native_shadow_count) race_native_mode = RACE_NATIVE_SHADOW;
        else fputs("race_native_shadow=not_built (VITA_GOG_NATIVE_SHADOW)\n", report);
    } else if (sceIoRemove("ux0:/data/SW_RACER/native-time.txt") >= 0) race_native_mode = RACE_NATIVE_TIME;
    else if (sceIoRemove("ux0:/data/SW_RACER/native-off.txt") >= 0) race_native_mode = RACE_NATIVE_OFF;
    else (void)sceIoRemove("ux0:/data/SW_RACER/native-on.txt");
    const uint32_t expected[9] = {sizeof(CPU), offsetof(CPU, eax), offsetof(CPU, edi), offsetof(CPU, cf),
        offsetof(CPU, st), offsetof(CPU, fpu_top), offsetof(CPU, fpu_valid), offsetof(CPU, fpu_sw),
        offsetof(CPU, fs_base)};
    if (memcmp(expected, race_native_layout, sizeof(expected)) || (race_native_shadow_count && race_native_count != race_native_shadow_count)) {
        fputs("race_native=FAIL layout\n", report);
        race_native_mode = RACE_NATIVE_OFF;
    }
    memset(race_native_entry_bits, 0, sizeof(race_native_entry_bits));
    memset(race_native_loop_bits, 0, sizeof(race_native_loop_bits));
    unsigned loop_entries = 0, yielding = 0;
    for (unsigned i = 0; i < race_native_count; ++i) {
        const uint32_t offset = race_native_table[i].address - RACE_NATIVE_CODE_LOW;
        bool bridged = false;
        for (unsigned b = 0; b < race_native_bridged_count; ++b)
            bridged |= race_native_table[i].address == race_native_bridged[b];
        yielding += !!(race_native_table[i].flags & RACE_NATIVE_MAY_YIELD);
        if (race_native_table[i].address == skip_entry || bridged) continue;
        if (race_native_table[i].flags & RACE_NATIVE_ENTRY_SITE) {
            race_native_loop_bits[offset >> 3] |= (uint8_t)(1u << (offset & 7));
            ++loop_entries;
        } else {
            race_native_entry_bits[offset >> 3] |= (uint8_t)(1u << (offset & 7));
        }
    }
    if (!fiber_stack) {
        // 08.53: the fiber stacks lie inside the calling thread's own stack
        // (its unused low end; main.c enlarges the main thread stack). All
        // three crashes of 08.50-08.52 stopped the game thread from outside
        // while it ran on a heap fiber stack (stop reason 0x10006, no abort).
        extern unsigned int sceUserMainThreadStackSize;
        fprintf(report, "race_native_main_stack_param=%u\n", sceUserMainThreadStackSize);
        SceKernelThreadInfo info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        const uintptr_t here = (uintptr_t)&info;
        const bool known = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0;
        const uintptr_t base = (uintptr_t)info.stack, size = known ? (uintptr_t)info.stackSize : 0;
        if (known && here > base && here < base + size
            && here - base > FIBER_ARENA_GUARD + FIBER_STACK + (1u << 20)) {
            fiber_stack = (uint8_t *)(base + FIBER_ARENA_GUARD);
            fprintf(report, "race_native_fiber_arena=thread name=%s stack=%08" PRIxPTR " size=%u arena=%08" PRIxPTR
                " sp_free=%u\n", info.name, base, (unsigned)size, (uintptr_t)fiber_stack,
                (unsigned)(here - base - FIBER_ARENA_GUARD - FIBER_STACK));
        } else {
            fiber_stack = malloc(FIBER_STACK);
            fprintf(report, "race_native_fiber_arena=heap name=%s stack=%08" PRIxPTR " size=%u sp=%08" PRIxPTR "\n",
                info.name, base, (unsigned)size, here);
        }
    }
    if (!fiber_stack) race_native_mode = RACE_NATIVE_OFF;
    race_native_fibers_reset();
    memset(&fiber_stats, 0, sizeof(fiber_stats));
    memset(handovers, 0, sizeof(handovers));
    handover_dropped = 0;
    fiber_stats.low = fiber_stack ? (uintptr_t)fiber_stack + FIBER_STACK : 0;
    free(stats);
    stats = calloc(race_native_count, sizeof(*stats));
    if (!stats) race_native_mode = RACE_NATIVE_OFF;
    started_mode = race_native_mode;
    // Point 10 (08.91): translated functions also in the menus and before the first race tick. Until 08.90 the
    // switch was first set by the first race tick and then stayed on, so only menus after a race used the
    // translations (main menu 82 ms before, 46 ms after the first race). Marker native-menu-off: old behaviour.
    race_native_frame_on = race_native_mode == RACE_NATIVE_ON
        && sceIoRemove("ux0:/data/SW_RACER/native-menu-off.txt") < 0;
    fprintf(report, "race_native_menu=%s\n", race_native_frame_on ? "on" : "off");
    race_done = false;
    saved_count = 0;
    slow_total = 0;
    fail_kind_count = fail_kind_overflow = abandon_kind_count = 0;
    memset(slow_pages, 0, sizeof(slow_pages));
    memset(&tick_time, 0, sizeof(tick_time));
    ftol_invalid = faults = 0;
    memset(&shadow, 0, offsetof(typeof(shadow), pages));
    shadow.fail_logged = 0;
    const uint64_t began = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < 1000; ++i) (void)sceKernelGetSystemTimeWide();
    timer_cost_us_x1000 = sceKernelGetSystemTimeWide() - began;
    fprintf(report, "race_native mode=%s functions=%u loop_entries=%u yielding=%u timer_ns=%" PRIu64 "\n",
        (const char *[]){"off", "shadow", "time", "on"}[race_native_mode], race_native_count, loop_entries, yielding,
        timer_cost_us_x1000);
}

// ---- native and timed calls --------------------------------------------------

static struct {
    bool pending, sampled;
    unsigned depth;
    int index;
    uint64_t began;
} old_timing;

// ---- fibers -------------------------------------------------------------------
//
// A translation that may hand over to the old path runs on its own stack. A
// hand-over saves its registers and switches back to the dispatcher, which runs
// the old path and switches into the fiber again at the awaited return. Fibers
// nest strictly: one that starts while others wait takes the stack below the
// innermost waiting one and ends before that one resumes.


static void publish_await(void)
{
    const NxFiber *const top = fiber_count ? &fibers[fiber_count - 1] : NULL;
    race_native_await_eip = top && !top->done && top != fiber_running ? top->await_eip : 0;
    race_native_await_esp = top ? top->await_esp : 0;
}

__attribute__((noreturn, noinline)) static void fiber_main(void)
{
    NxFiber *const f = fiber_running;
    race_native_table[f->index].run(f->g);
    f->done = true;
    nx_switch(&f->self, &f->host);
    __builtin_unreachable();
}

// Runs the innermost fiber until it hands over or returns.
static RaceNativeResult fiber_enter(NxFiber *f)
{
    fiber_running = f;
    race_native_x87_sticky = *f->sticky;
    race_native_x87_control = *f->control;
    race_native_await_eip = 0;
    const uint8_t was_running = race_native_running;
    race_native_running = 1;
    nx_switch(&f->host, &f->self);
    race_native_running = was_running;
    fiber_running = NULL;
    *f->sticky = race_native_x87_sticky;
    RaceNativeResult result = f->kind == 1 ? RACE_NATIVE_OLD_CALL : RACE_NATIVE_OLD_REST;
    if (f->done) {
        f->g->eip = f->ret;
        --fiber_count;
        result = RACE_NATIVE_RETURNED;
    }
    publish_await();
    return result;
}

void race_native_yield(CPU *g, uint32_t eip, uint32_t await_eip, uint32_t await_esp, unsigned kind)
{
    NxFiber *const f = fiber_running;
    if (!f) race_native_fault(eip, 22);
    const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    if (sp < fiber_stats.low) fiber_stats.low = sp;
    g->eip = eip;
    f->await_eip = await_eip;
    f->await_esp = await_esp;
    f->kind = kind;
    ++*(kind == 1 ? &fiber_stats.old_calls : &fiber_stats.old_rests);
    count_handover(eip, kind, f->entry);
    nx_switch(&f->self, &f->host);
    // Resumed: the dispatcher reached the await; the caller syncs g back in.
}

RaceNativeResult race_native_resume(void)
{
    ++fiber_stats.resumes;
    return fiber_enter(&fibers[fiber_count - 1]);
}

uint32_t race_native_fiber_entry(void)
{
    return fiber_count ? fibers[fiber_count - 1].entry : 0;
}

unsigned race_native_fiber_depth(void)
{
    return fiber_count;
}

void race_native_fibers_reset(void)
{
    if (fiber_count) {
        fiber_stats.leaks += fiber_count;
        event_line("race_native_fiber_leak count=%u entry=%08" PRIx32 " await=%08" PRIx32 "\n",
            fiber_count, fibers[fiber_count - 1].entry, fibers[fiber_count - 1].await_eip);
    }
    fiber_count = 0;
    fiber_running = NULL;
    race_native_await_eip = race_native_await_esp = 0;
}

// CPU2 (or the old path) finishes the function that waits here, so nobody resumes it. Left waiting, the next region's
// guest calls would take its await as their end and run a whole frame on x86 (09.61: every second frame, 310 ms).
void race_native_fibers_drop(void)
{
    if (fiber_running) return;
    fiber_count = 0;
    race_native_await_eip = race_native_await_esp = 0;
}

static RaceNativeResult fiber_start(int index, CPU *g, uint32_t target, uint16_t *sticky, uint16_t *control)
{
    uintptr_t top = fiber_count ? fibers[fiber_count - 1].self.core[8] - FIBER_GAP
                                : (uintptr_t)fiber_stack + FIBER_STACK;
    top &= ~(uintptr_t)15;
    if (!race_native_fiber_host || fiber_running || fiber_count == FIBERS
        || top < (uintptr_t)fiber_stack + FIBER_RESERVE) {
        ++fiber_stats.refused;
        return RACE_NATIVE_NOT_RUN;
    }
    NxFiber *const f = &fibers[fiber_count++];
    *f = (NxFiber){.g = g, .sticky = sticky, .control = control, .entry = target, .ret = rd32(g->esp),
        .index = index};
    f->self.core[8] = (uint32_t)top;
    f->self.core[9] = (uint32_t)(uintptr_t)fiber_main;
    ++fiber_stats.started;
    if (fiber_count > fiber_stats.deepest) fiber_stats.deepest = fiber_count;
    ++stats[index].calls;
    return fiber_enter(f);
}

RaceNativeResult race_native_call(void *cpu, uint32_t target, uint16_t *sticky, uint16_t *control)
{
    const int index = entry_index(race_native_table, race_native_count, target);
    if (index < 0) return RACE_NATIVE_NOT_RUN;
    CPU *const g = cpu;
    if (race_native_table[index].flags & RACE_NATIVE_MAY_YIELD)
        return fiber_start(index, g, target, sticky, control);
    const uint32_t ret = rd32(g->esp);
    race_native_x87_sticky = *sticky;
    race_native_x87_control = *control;
    const bool timed = race_native_mode == RACE_NATIVE_TIME && !(stats[index].calls & TIME_SAMPLE_MASK);
    const uint64_t began = timed ? sceKernelGetSystemTimeWide() : 0;
    const uint8_t was_running = race_native_running;
    race_native_running = 1;
    race_native_table[index].run(g);
    race_native_running = was_running;
    if (timed) {
        stats[index].native_us += sceKernelGetSystemTimeWide() - began;
        ++stats[index].native_calls;
    }
    ++stats[index].calls;
    g->eip = ret;
    *sticky = race_native_x87_sticky;
    return RACE_NATIVE_RETURNED;
}

// NX_ICALL (08.56): the translation of an indirect call target, if the old
// path would run it as a translation at its entry; NULL hands the call over.
void (*race_native_indirect(uint32_t target))(CPU *)
{
    if (!race_native_is_entry(target)) return NULL;
    const int index = entry_index(race_native_table, race_native_count, target);
    if (index < 0) return NULL;
    ++fiber_stats.direct_indirect;
    ++stats[index].calls;
#if VITA_GOG_RACE_PLAY
    // 11.74: during a course line of a load, the stored answers of its rays stand in front (spline_hits.h).
    if (__builtin_expect(target == SPLINE_HITS_SAMPLE, false))
        return (void (*)(CPU *))spline_hits_translation((void (*)(void *))race_native_table[index].run);
#endif
    return race_native_table[index].run;
}

void race_native_old_call(uint32_t target, unsigned depth)
{
    if (old_timing.pending) return;
    const int index = entry_index(race_native_table, race_native_count, target);
    if (index < 0) return;
    // Calls nested in an outer entry stay part of it, as on native frames.
    const bool sampled = !(stats[index].old_seen++ & TIME_SAMPLE_MASK);
    old_timing = (typeof(old_timing)){true, sampled, depth, index, sampled ? sceKernelGetSystemTimeWide() : 0};
}

void race_native_old_return(unsigned depth)
{
    if (!old_timing.pending || depth > old_timing.depth) return;
    old_timing.pending = false;
    if (depth < old_timing.depth || !old_timing.sampled) return;
    stats[old_timing.index].old_us += sceKernelGetSystemTimeWide() - old_timing.began;
    ++stats[old_timing.index].old_calls;
}

// ---- shadow ------------------------------------------------------------------

enum { ABANDON_KINDS = 64 };
static struct {
    int index;
    unsigned reason;
    uint32_t count;
} abandon_kinds[ABANDON_KINDS];

// Reasons: shadow_stop codes, 100 return not reached as expected, 101 sticky
// x87 exception bits changed, 102 region ended with the check pending.
static void count_abandon(int index, unsigned reason)
{
    ++stats[index].abandoned;
    for (unsigned i = 0; i < abandon_kind_count; ++i) {
        if (abandon_kinds[i].index == index && abandon_kinds[i].reason == reason) {
            ++abandon_kinds[i].count;
            return;
        }
    }
    if (abandon_kind_count < ABANDON_KINDS) abandon_kinds[abandon_kind_count++] = (typeof(abandon_kinds[0])){index, reason, 1};
}

bool race_native_shadow_pending(void)
{
    return shadow.pending;
}

void race_native_shadow_cancel(void)
{
    if (shadow.pending) count_abandon(shadow.index, 102);
    shadow.pending = false;
}

void race_native_shadow_begin(const void *cpu, uint32_t target, unsigned depth, uint16_t sticky, uint16_t control)
{
    if (shadow.pending) return;
    const int index = entry_index(race_native_shadow_table, race_native_shadow_count, target);
    if (index < 0) return;
    // Every call is checked at first; after 512 calls of an entry, every 4th.
    if (++stats[index].calls > 512 && (stats[index].calls & 3)) return;
    const CPU *const c = cpu;
    shadow.began = sceKernelGetSystemTimeWide();
    for (uint32_t i = 0; i < shadow.used; ++i) shadow_slot[shadow.pages[i]] = 0;
    shadow.used = 0;
    shadow.index = index;
    shadow.entry = target;
    shadow.depth = depth;
    shadow.result = *c;
    race_native_x87_sticky = sticky;
    race_native_x87_control = control;
    shadow.active = true;
    race_native_loop_budget = 20000000;
    race_native_call_depth = 0;
    if (setjmp(shadow.stop)) {
        shadow.active = false;
        shadow.total_us += sceKernelGetSystemTimeWide() - shadow.began;
        count_abandon(index, shadow.reason);
        if (shadow.fail_logged < FIRST_FAILS * 4 && (stats[index].abandoned == 1 || shadow.reason >= 18)) {
            ++shadow.fail_logged;
            event_line("race_native_shadow_abandon entry=%08" PRIx32 " reason=%u at=%08" PRIx32 "\n",
                target, shadow.reason, shadow.stop_address);
        }
        return;
    }
    race_native_shadow_read(c->esp, &shadow.ret, sizeof(shadow.ret));
    race_native_shadow_table[index].run(&shadow.result);
    shadow.active = false;
    shadow.total_us += sceKernelGetSystemTimeWide() - shadow.began;
    if (race_native_x87_sticky != sticky) {
        count_abandon(index, 101);
        return;
    }
    shadow.pending = true;
}

// Every failed comparison is classified completely: which registers, x87
// state, x87 values and memory differ. Counts per entry and kind.
enum { FAIL_KINDS = 64 };
static struct {
    int index;
    uint8_t registers, x87, st, memory;
    uint32_t count;
} fail_kinds[FAIL_KINDS];

static void count_fail(int index, uint8_t registers, uint8_t x87, uint8_t st, uint8_t memory)
{
    ++stats[index].fails;
    for (unsigned i = 0; i < fail_kind_count; ++i) {
        if (fail_kinds[i].index == index && fail_kinds[i].registers == registers && fail_kinds[i].x87 == x87
            && fail_kinds[i].st == st && fail_kinds[i].memory == memory) {
            ++fail_kinds[i].count;
            return;
        }
    }
    if (fail_kind_count == FAIL_KINDS) {
        ++fail_kind_overflow;
        return;
    }
    fail_kinds[fail_kind_count++] = (typeof(fail_kinds[0])){index, registers, x87, st, memory, 1};
}

static void shadow_fail(const char *what, uint32_t address, uint32_t expected, uint32_t actual)
{
    if (shadow.fail_logged >= FIRST_FAILS * 4) return;
    ++shadow.fail_logged;
    event_line("race_native_shadow_fail entry=%08" PRIx32 " what=%s at=%08" PRIx32 " old=%08" PRIx32
        " native=%08" PRIx32 "\n", shadow.entry, what, address, expected, actual);
}

void race_native_shadow_return(const void *cpu, unsigned depth)
{
    if (!shadow.pending || depth > shadow.depth) return;
    shadow.pending = false;
    const CPU *const c = cpu, *const n = &shadow.result;
    if (depth < shadow.depth || c->eip != shadow.ret) {
        count_abandon(shadow.index, 100);
        return;
    }
    // The first difference of each kind is logged with its values.
    const unsigned logged_before = shadow.fail_logged;
    const uint32_t *old_regs = &c->eax, *new_regs = &n->eax;
    uint8_t registers = 0, x87 = 0, st = 0, memory = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (old_regs[i] == new_regs[i]) continue;
        if (!registers) shadow_fail("register", i, old_regs[i], new_regs[i]);
        registers |= (uint8_t)(1u << i);
    }
    if (c->fpu_top != n->fpu_top || c->fpu_valid != n->fpu_valid || ((c->fpu_sw ^ n->fpu_sw) & 0x4700)) {
        shadow_fail("x87", 0, (uint32_t)c->fpu_top << 16 | c->fpu_valid << 8 | (c->fpu_sw >> 8),
            (uint32_t)n->fpu_top << 16 | n->fpu_valid << 8 | (n->fpu_sw >> 8));
        x87 = 1;
    }
    for (unsigned i = 0; i < 8; ++i) {
        if ((c->fpu_valid >> i & 1) && memcmp(&c->st[i], &n->st[i], sizeof(double))) {
            uint64_t a, b;
            memcpy(&a, &c->st[i], sizeof(a));
            memcpy(&b, &n->st[i], sizeof(b));
            if (!st) shadow_fail("st", i, (uint32_t)(a >> 32), (uint32_t)(b >> 32));
            st |= (uint8_t)(1u << i);
        }
    }
    // Stack memory just below the final esp is dead after the return.
    const uint32_t dead_low = c->esp - STACK_SLACK, dead_high = c->esp;
    for (uint32_t p = 0; p < shadow.used && !memory; ++p) {
        const uint32_t base = shadow.pages[p] * PAGE;
        const uint8_t *real = (const uint8_t *)((uintptr_t)base + (race_native_page[shadow.pages[p]] & ~(uintptr_t)1));
        if (!memcmp(real, shadow.copies[p], PAGE)) continue;
        for (uint32_t i = 0; i < PAGE; ++i) {
            const uint32_t address = base + i;
            if (address - dead_low < dead_high - dead_low) continue;
            if (real[i] != shadow.copies[p][i]) {
                shadow_fail("memory", address, real[i], shadow.copies[p][i]);
                memory = 1;
                break;
            }
        }
    }
    if (!(registers | x87 | st | memory)) {
        ++stats[shadow.index].passes;
        return;
    }
    // Keep the value lines to kinds not seen before.
    bool known = false;
    for (unsigned i = 0; i < fail_kind_count; ++i)
        known |= fail_kinds[i].index == shadow.index && fail_kinds[i].registers == registers && fail_kinds[i].x87 == x87
            && fail_kinds[i].st == st && fail_kinds[i].memory == memory;
    if (known) shadow.fail_logged = logged_before;
    count_fail(shadow.index, registers, x87, st, memory);
}

// ---- tick time per frame class -----------------------------------------------

void race_native_tick_begin(unsigned frame)
{
    race_native_fibers_reset();
    race_native_frame_on = race_native_mode == RACE_NATIVE_ON
        || (race_native_mode == RACE_NATIVE_TIME && (frame & 1) && !race_done);
    tick_time.began = sceKernelGetSystemTimeWide();
}

void race_native_tick_end(void)
{
    race_native_shadow_cancel();
    old_timing.pending = false;
    if (race_done) return;
    const unsigned kind = race_native_frame_on;
    tick_time.total[kind] += sceKernelGetSystemTimeWide() - tick_time.began;
    ++tick_time.frames[kind];
    // Cumulative report; the race may end with a forced close. 285 lines: the next picture took 1.5 to 5 ms longer. Tests only since 11.87.
    if (gog_diagnostics && (tick_time.frames[0] + tick_time.frames[1]) % 600 == 0) race_native_report(native_log);
}

uint64_t race_native_handover_total(void)
{
    return fiber_stats.old_calls + fiber_stats.old_rests;
}

void race_native_race_finished(FILE *report)
{
    if (started_mode == RACE_NATIVE_OFF || race_done) return;
    race_native_report(report);
    report_handovers(report);
    for (unsigned i = 0; i < saved_count; ++i) fprintf(report, "race_native_saved %s", saved_events[i]);
    race_done = true;
    fputs("race_native_final\n", report);
}

void race_native_report(FILE *report)
{
    if (started_mode == RACE_NATIVE_OFF || !stats) return;
    fprintf(report, "race_native_summary mode=%s tick_old_us=%" PRIu64 " frames_old=%u tick_native_us=%" PRIu64
        " frames_native=%u ftol_invalid=%u faults=%u timer_ns=%" PRIu64 " shadow_us=%" PRIu64 "\n",
        (const char *[]){"off", "shadow", "time", "on"}[race_native_mode], tick_time.total[0], tick_time.frames[0],
        tick_time.total[1], tick_time.frames[1], ftol_invalid, faults, timer_cost_us_x1000, shadow.total_us);
    fprintf(report, "race_native_slow total=%" PRIu64 "\n", slow_total);
    extern uint64_t race_tick_native_await_steps, race_tick_native_view_due;
    fprintf(report, "race_native_fibers started=%" PRIu64 " refused=%" PRIu64 " old_calls=%" PRIu64
        " old_rests=%" PRIu64 " resumes=%" PRIu64 " leaks=%" PRIu64 " direct_indirect=%" PRIu64 " await_steps=%" PRIu64
        " view_due=%" PRIu64 " deepest=%u stack_used=%u\n",
        fiber_stats.started, fiber_stats.refused, fiber_stats.old_calls, fiber_stats.old_rests, fiber_stats.resumes,
        fiber_stats.leaks, fiber_stats.direct_indirect, race_tick_native_await_steps, race_tick_native_view_due, fiber_stats.deepest,
        fiber_stack ? (unsigned)((uintptr_t)fiber_stack + FIBER_STACK - fiber_stats.low) : 0u);
    for (unsigned i = 0; i < fail_kind_count; ++i)
        fprintf(report, "race_native_fail_kind entry=%08" PRIx32 " registers=%02x x87=%u st=%02x memory=%u count=%" PRIu32 "\n",
            race_native_table[fail_kinds[i].index].address, fail_kinds[i].registers, fail_kinds[i].x87,
            fail_kinds[i].st, fail_kinds[i].memory, fail_kinds[i].count);
    if (fail_kind_overflow) fprintf(report, "race_native_fail_kind overflow=%u\n", fail_kind_overflow);
    for (unsigned i = 0; i < abandon_kind_count; ++i)
        fprintf(report, "race_native_abandon_kind entry=%08" PRIx32 " reason=%u count=%" PRIu32 "\n",
            race_native_table[abandon_kinds[i].index].address, abandon_kinds[i].reason, abandon_kinds[i].count);
    for (unsigned i = 0; i < SLOW_SLOTS; ++i)
        if (slow_pages[i].count) fprintf(report, "race_native_slow_page %05" PRIx32 "000 count=%" PRIu32 "\n",
            slow_pages[i].page, slow_pages[i].count);
    for (unsigned i = 0; i < race_native_count; ++i) {
        const EntryStats *s = &stats[i];
        if (!s->calls && !s->passes && !s->fails && !s->abandoned && !s->old_seen) continue;
        fprintf(report, "race_native_entry %08" PRIx32 " calls=%" PRIu32 " pass=%" PRIu32 " fail=%" PRIu32
            " abandoned=%" PRIu32 " native_calls=%" PRIu32 " native_us=%" PRIu64 " old_calls=%" PRIu32
            " old_us=%" PRIu64 " old_seen=%" PRIu32 "\n", race_native_table[i].address, s->calls, s->passes, s->fails,
            s->abandoned, s->native_calls, s->native_us, s->old_calls, s->old_us, s->old_seen);
    }
}
