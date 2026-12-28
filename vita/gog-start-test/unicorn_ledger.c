#include "unicorn_ledger.h"
#include "race_view_serial.h"

#include <inttypes.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unicorn/vita-profile.h>

typedef enum { START, MENU, LOAD, RACE, PHASES } Phase;
static const char *const phase_names[PHASES] = {"start", "menu", "load", "race"};
static const char *const cause_names[LEDGER_CAUSES] = {"main", "bridge", "callback", "check"};
enum { ENTRIES = 512, SHOWN = 12, SHOWN_MARKED = 80 };

typedef struct {
    uint32_t address, starts, blocks;
    uint8_t cause, region, phase;
    bool used;
    uint64_t us, host_us;
} Entry;
static Entry entries[ENTRIES];
static unsigned entries_lost;
static struct {
    uint64_t began, host;
    uint32_t address, blocks;
    uint8_t cause, region;
    bool counted;
} run;
static atomic_bool running;
static Phase phase = START;
static bool loaded;  // the first load has begun
static uc_engine *engine;
static FILE *report;
static const uint64_t *graphics_counter, *windows_counter;
static uint64_t extra_host_us;

// ---- marker unicorn-ledger ----------------------------------------------------
// Code of the game from 0x401000 on, one bit per address and part of the session. A block counts when the emulator translates it, which
// it does right before the first run. The code cache is emptied when the part changes, so each part shows its own blocks.
enum { CODE_LOW = 0x401000, CODE_BYTES = 0x4ac000 - 0x401000, PENDING = 16384, PENDING_PRINT = 1024, PER_LINE = 32,
    FUNCTIONS = 2048, REPORT_US = 30000000 };
static int marked = -1;
static uint8_t *seen[PHASES];
static uint32_t *pending, pending_count, blocks_lost, blocks_elsewhere;
static Phase cache_phase = START;
static struct {
    uint32_t address, samples[PHASES];
} functions[FUNCTIONS];
static unsigned functions_lost;
static SceUID sampler = -1;
static atomic_bool sampler_stop;
static atomic_uint in_hook;
static uint64_t hook_began, hook_us, reported_at;

bool unicorn_ledger_marked(void)
{
    if (marked < 0) marked = sceIoRemove("ux0:/data/SW_RACER/unicorn-ledger.txt") >= 0;
    return marked;
}

void unicorn_ledger_hook(bool enter)
{
    if (enter) {
        if (atomic_fetch_add_explicit(&in_hook, 1, memory_order_relaxed) == 0) hook_began = sceKernelGetSystemTimeWide();
    } else if (atomic_fetch_sub_explicit(&in_hook, 1, memory_order_relaxed) == 1) {
        hook_us += sceKernelGetSystemTimeWide() - hook_began;
    }
}

static void note_block(uint32_t pc)
{
    const uint32_t offset = pc - CODE_LOW;
    if (offset >= CODE_BYTES) {
        ++blocks_elsewhere;
        return;
    }
    uint8_t *const byte = &seen[phase][offset >> 3];
    if (*byte >> (offset & 7) & 1) return;
    if (pending_count == PENDING) {
        ++blocks_lost;
        return;
    }
    *byte |= (uint8_t)(1u << (offset & 7));
    pending[pending_count++] = (uint32_t)phase << 24 | pc;
}

static void on_block(uc_engine *uc, uc_tb *block, uc_tb *previous, void *user)
{
    (void)uc;
    (void)previous;
    (void)user;
    note_block((uint32_t)block->pc);
}

// Not from on_block: the emulator translates there.
static void print_blocks(void)
{
    for (unsigned p = 0; p < PHASES; ++p) {
        unsigned column = 0;
        for (unsigned i = 0; i < pending_count; ++i) {
            if (pending[i] >> 24 != p) continue;
            if (!column) fprintf(report, "unicorn_ledger_blocks part=%s", phase_names[p]);
            fprintf(report, "%c%" PRIx32, column ? ',' : ' ', pending[i] & UINT32_C(0xffffff));
            if (++column == PER_LINE) {
                fputc('\n', report);
                column = 0;
            }
        }
        if (column) fputc('\n', report);
    }
    pending_count = 0;
}

static int sample_functions(SceSize bytes, void *args)
{
    (void)bytes;
    (void)args;
    uint32_t random = (uint32_t)sceKernelGetSystemTimeWide();
    while (!atomic_load_explicit(&sampler_stop, memory_order_relaxed)) {
        random = random * UINT32_C(1664525) + UINT32_C(1013904223);
        sceKernelDelayThread(200 + (random >> 24));
        if (!atomic_load_explicit(&running, memory_order_relaxed) || atomic_load_explicit(&in_hook, memory_order_relaxed)) continue;
        const uint32_t pc = __atomic_load_n(&unicorn_vita_guest_pc, __ATOMIC_RELAXED);
        const uint32_t function = pc - CODE_LOW < CODE_BYTES ? race_tick_guest_function(pc) : pc & ~UINT32_C(0xfff);
        const Phase now = phase;
        unsigned at = (function >> 4 ^ function >> 13) % FUNCTIONS, tries = 0;
        while (functions[at].address && functions[at].address != function && ++tries < FUNCTIONS) at = (at + 1) % FUNCTIONS;
        if (tries == FUNCTIONS) {
            ++functions_lost;
            continue;
        }
        functions[at].address = function;
        ++functions[at].samples[now];
    }
    return 0;
}

static void open_marked(void)
{
    for (unsigned p = 0; p < PHASES; ++p) seen[p] = calloc(1, CODE_BYTES / 8 + 1);
    pending = malloc(PENDING * sizeof(*pending));
    uc_hook hook;
    if (!pending || !seen[START] || !seen[MENU] || !seen[LOAD] || !seen[RACE]
        || uc_hook_add(engine, &hook, UC_HOOK_EDGE_GENERATED, on_block, NULL, 1, 0) != UC_ERR_OK) {
        fputs("unicorn_ledger_error=blocks\n", report);
        for (unsigned p = 0; p < PHASES; ++p) free(seen[p]), seen[p] = NULL;
        free(pending);
        pending = NULL;
        marked = false;
        return;
    }
    unicorn_vita_sample_guest_pc = 1;
    sampler = sceKernelCreateThread("RacerLedger", sample_functions, sceKernelGetThreadCurrentPriority(), 16 * 1024, 0, 0x80000, NULL);
    if (sampler >= 0 && sceKernelStartThread(sampler, 0, NULL) < 0) {
        sceKernelDeleteThread(sampler);
        sampler = -1;
    }
}

// ---- table --------------------------------------------------------------------
static uint64_t host_time(uint64_t now)
{
    if (marked > 0) return hook_us + (atomic_load_explicit(&in_hook, memory_order_relaxed) ? now - hook_began : 0);
    return *graphics_counter + *windows_counter + extra_host_us;
}

// The part of the run since `began` goes to its entry.
static void account(uint64_t now)
{
    const uint64_t host = host_time(now);
    const uint32_t blocks = unicorn_vita_profile.translate.calls;
    const uint32_t key = run.address ^ (uint32_t)run.cause << 5 ^ (uint32_t)run.region << 9 ^ (uint32_t)phase << 13;
    unsigned at = (key * UINT32_C(2654435761)) >> 23, tries = 0;  // 512 entries
    for (; tries < ENTRIES; ++tries, at = (at + 1) % ENTRIES) {
        const Entry *entry = &entries[at];
        if (!entry->used || (entry->address == run.address && entry->cause == run.cause && entry->region == run.region
            && entry->phase == phase)) break;
    }
    if (tries == ENTRIES) {
        ++entries_lost;
    } else {
        Entry *entry = &entries[at];
        *entry = (Entry){.address = run.address, .cause = run.cause, .region = run.region, .phase = (uint8_t)phase, .used = true,
            .starts = entry->starts + !run.counted, .blocks = entry->blocks + (blocks - run.blocks),
            .us = entry->us + (now - run.began), .host_us = entry->host_us + (host - run.host)};
    }
    run.counted = true;
    run.began = now;
    run.host = host;
    run.blocks = blocks;
}

void unicorn_ledger_begin(LedgerCause cause, unsigned region, uint32_t address)
{
    if (!engine) return;
    if (marked > 0) {
        if (pending_count >= PENDING_PRINT) print_blocks();
        if (cache_phase != phase) {
            cache_phase = phase;
            race_view_guest_flush(engine);
        }
        note_block(address);  // the hook misses the very first block
    }
    const uint64_t now = sceKernelGetSystemTimeWide();
    run.address = address;
    run.cause = (uint8_t)cause;
    run.region = (uint8_t)region;
    run.counted = false;
    run.began = now;
    run.host = host_time(now);
    run.blocks = unicorn_vita_profile.translate.calls;
    atomic_store_explicit(&running, true, memory_order_relaxed);
}

void unicorn_ledger_end(void)
{
    if (!atomic_load_explicit(&running, memory_order_relaxed)) return;
    atomic_store_explicit(&running, false, memory_order_relaxed);
    account(sceKernelGetSystemTimeWide());
}

void unicorn_ledger_host(uint64_t us)
{
    extra_host_us += us;
}

static void print_table(bool final)
{
    const unsigned limit = marked > 0 ? SHOWN_MARKED : SHOWN;
    for (unsigned p = 0; p < PHASES; ++p) {
        uint32_t starts = 0, blocks = 0;
        unsigned used = 0;
        uint64_t us = 0, host_us = 0;
        for (unsigned i = 0; i < ENTRIES; ++i) {
            if (!entries[i].used || entries[i].phase != p) continue;
            ++used;
            starts += entries[i].starts;
            blocks += entries[i].blocks;
            us += entries[i].us;
            host_us += entries[i].host_us;
        }
        if (!used) continue;
        fprintf(report, "unicorn_ledger part=%s final=%u marked=%d starts=%" PRIu32 " us=%" PRIu64 " host_us=%" PRIu64 " blocks=%" PRIu32
            " entries=%u lost=%u\n", phase_names[p], final, marked, starts, us, host_us, blocks, used, entries_lost);
        uint64_t below = UINT64_MAX;
        unsigned last = ENTRIES;  // order: time, then place
        for (unsigned line = 0; line < limit; ++line) {
            unsigned best = ENTRIES;
            for (unsigned i = 0; i < ENTRIES; ++i) {
                const Entry *e = &entries[i];
                if (!e->used || e->phase != p || e->us > below || (e->us == below && (last == ENTRIES || i <= last))) continue;
                if (best == ENTRIES || e->us > entries[best].us) best = i;
            }
            if (best == ENTRIES) break;
            const Entry *e = &entries[best];
            below = e->us;
            last = best;
            fprintf(report, "unicorn_ledger_entry part=%s cause=%s region=%s address=%08" PRIx32 " starts=%" PRIu32 " us=%" PRIu64
                " host_us=%" PRIu64 " blocks=%" PRIu32 "\n", phase_names[p], cause_names[e->cause],
                e->region ? race_tick_region_name(e->region) : "-", e->address, e->starts, e->us, e->host_us, e->blocks);
        }
    }
    if (marked <= 0) return;
    print_blocks();
    fprintf(report, "unicorn_ledger_functions blocks_lost=%" PRIu32 " blocks_elsewhere=%" PRIu32 " functions_lost=%u\n", blocks_lost,
        blocks_elsewhere, functions_lost);
    for (unsigned i = 0; i < FUNCTIONS; ++i) {
        if (!functions[i].address) continue;
        const uint32_t *const s = functions[i].samples;
        fprintf(report, "unicorn_ledger_function address=%08" PRIx32 " start=%" PRIu32 " menu=%" PRIu32 " load=%" PRIu32 " race=%" PRIu32 "\n",
            functions[i].address, s[START], s[MENU], s[LOAD], s[RACE]);
    }
}

static void set_phase(Phase next)
{
    if (phase == next) return;
    if (atomic_load_explicit(&running, memory_order_relaxed)) account(sceKernelGetSystemTimeWide());
    phase = next;
}

void unicorn_ledger_load(void)
{
    if (!engine) return;
    if (loaded) set_phase(LOAD);
    loaded = true;
}

void unicorn_ledger_picture(bool racing)
{
    if (!engine || !loaded) return;
    const Phase before = phase;
    set_phase(racing ? RACE : MENU);
    const uint64_t now = marked > 0 ? sceKernelGetSystemTimeWide() : 0;
    if (before == START || before == LOAD || (marked > 0 && now - reported_at > REPORT_US)) {
        reported_at = now;
        print_table(false);
    }
}

void unicorn_ledger_open(uc_engine *uc, FILE *log, const uint64_t *graphics_us, const uint64_t *windows_us)
{
    engine = uc;
    report = log;
    graphics_counter = graphics_us;
    windows_counter = windows_us;
    if (unicorn_ledger_marked()) open_marked();
    fprintf(log, "unicorn_ledger=%s sampler=%d\n", marked > 0 ? "marked" : "on", sampler >= 0);
}

void unicorn_ledger_close(void)
{
    if (!engine) return;
    unicorn_ledger_end();
    if (sampler >= 0) {
        atomic_store_explicit(&sampler_stop, true, memory_order_relaxed);
        sceKernelWaitThreadEnd(sampler, NULL, NULL);
        sceKernelDeleteThread(sampler);
        sampler = -1;
    }
    print_table(true);
    engine = NULL;
}
