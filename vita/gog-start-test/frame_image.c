#include "frame_image.h"
#include "stat_clock.h"
#include "worker_samples.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <arm_neon.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/dmac.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

// race_native.c: guest page -> host offset for reads and for writes of the translations on the game thread.
extern uintptr_t race_native_page[1u << 20], race_native_write_page[1u << 20];
extern uintptr_t race_native_worker_page[1u << 20];
extern uintptr_t race_tick_inline_reader;  // race_tick.h

enum { PAGE = 4096, MAX_SCENE_PAGES = 768, MAX_CHANGES = 24 * 1024, MAX_FOUND = 64,
    SCRUB_PAGES = 6, LEARN_PAGES = 120, LEARN_FRAMES = 60, SCRUB_SCENE_PAGES = 2 };
enum { TICK = 1, ONCE = 2 };
// scene_flag: CPU2 wrote the page in an earlier picture (its base is still to be taken), or in this one.
enum { KNOWN = 1, WRITTEN = 2 };

typedef struct {
    uint32_t address, base, value;
} Change;

bool frame_image_tracking;
// Marker frame-image-trace (11.40, diagnostics, slows the handoff down): which of the tick pages differ from the image at all, and
// which does CPU2 read? The list only grows during a course, and every page in it is copied for every picture (about 170 pages, 2.4 ms
// on Spice Mine Run, while both cores do nothing else). The first access of CPU2 to a page in a picture goes the slow way and is noted.
static bool trace_on;
static uint32_t trace_pictures, trace_page[FRAME_IMAGE_PAGES], trace_words[FRAME_IMAGE_PAGES], trace_reads[FRAME_IMAGE_PAGES];
static uint8_t trace_state[FRAME_IMAGE_PAGES];
static uint64_t trace_changed, trace_read, trace_needed, trace_asleep, trace_asleep_written;
enum { TRACE_READ = 2, TRACE_CHANGED = 4 };
static FILE *log_file;
static uint8_t *image, *bases;
static Change *changes;
static unsigned change_count;
static bool change_overflow, serial_writes;
static uint32_t generation;

static uint8_t tick_flag[FRAME_IMAGE_PAGES], scene_flag[FRAME_IMAGE_PAGES], local_flag[FRAME_IMAGE_PAGES], mapped_flag[FRAME_IMAGE_PAGES];
// 11.42: only what changed goes over. The list of tick pages only grows during a course; on Spice Mine Run 185 pages were copied for every
// picture, 102 of them had changed (marker frame-image-trace). After a handoff the first write to a page goes the slow way again and
// marks it (dirty_flag). always_flag: pages with writers that note nothing (code in the emulator, block pages of the old path); they are
// copied in every picture. A clean page is still compared now and then (CHECK): a difference shows such a writer.
// Marker frame-image-all: every tick page in every picture, as until 11.41.
static bool copy_all;
static uint8_t dirty_flag[FRAME_IMAGE_PAGES], always_flag[FRAME_IMAGE_PAGES];
static uint16_t copy_list[FRAME_IMAGE_PAGES];
static uint8_t copy_differs[FRAME_IMAGE_PAGES];  // by position in copy_list, written by the thread that compared
static unsigned check_at;
enum { CHECK = 0x8000, CHECK_PAGES = 8 };
// 11.54 (step 4a, states in frame_image.h): CPU2 never reads 45 to 54 of the 150 to 178 tick pages in a whole race. The tick changes 6 to
// 17 of them in every picture, 11 to 13 more have writers that note nothing and went over every time (frame-image-trace on three courses,
// 11.53), and each copy costs 14 us while both cores wait.
// Only pages that cost a copy in most pictures sleep; one that changes now and then (an effect, say) goes over with its change as before
// and is there when CPU2 wants it. A page read once is copied for the rest of the course, and pages CPU2 writes never sleep.
// A sleeping page is not used again, not even copied late: the tick may be writing it, and not every writer notes that. A picture that
// reads one is thrown away, the game thread draws the next one, and all pages wake up; after LOST_MOST of these pictures the course goes
// on without sleep. Marker image-copy-unread: every changed page goes over, as until 11.53.
enum { AWAKE, ASLEEP, LOST };
enum { SLEEP_AFTER = 256, LOST_MOST = 8, LATE_LOG = 32 };
uint32_t frame_image_closed_bits[(FRAME_IMAGE_PAGES + 31) / 32];
static bool sleep_on, sleep_here, wake_all, hold_awake;
static uint8_t asleep[FRAME_IMAGE_PAGES], read_seen[FRAME_IMAGE_PAGES];
static uint16_t busy[FRAME_IMAGE_PAGES];  // handoffs with a copy since awake_since
static unsigned closed_count;
static uint32_t awake_since[FRAME_IMAGE_PAGES];  // handoff
static const uint8_t *sleep_live[FRAME_IMAGE_PAGES];
static unsigned lost_here;
static struct {
    uint64_t pages, saved;  // sleeping pages at the handoffs, copies they saved
    unsigned fell, woken, off;
} sleep_totals;
typedef struct {
    uint32_t address, handoff;
} LateRead;
static LateRead late_log[LATE_LOG];
static unsigned late_count;
// 11.46: writes of the value a page holds already do not open it. Of 148 pages copied for a picture on Spice Mine Run 102 had changed
// (11.43, 11.40), of 61 pages CPU2 opened 44: a copy costs 15 us while both cores wait, a page of CPU2 41 us (base and comparison).
// Each skipped write takes the slow way, so a page gets only some of them per picture, then it opens as before. A page that opens after
// all in EQUAL_HOPELESS pictures in a row is tried again only once in EQUAL_RETRY pictures.
// Marker image-equal-writes-old: every write opens the page, as until 11.45.
enum { EQUAL_TICK_MOST = 16, EQUAL_SCENE_MOST = 32, EQUAL_HOPELESS = 8, EQUAL_RETRY = 64 };
typedef struct {
    uint8_t writes[FRAME_IMAGE_PAGES];  // in this picture, while the page is closed
    uint8_t wasted[FRAME_IMAGE_PAGES];  // pictures in a row in which the page opened after all
    uint16_t tried[FRAME_IMAGE_PAGES];
    unsigned count, picture;
    uint64_t skipped, kept, opened;     // writes, pages that stayed closed, pages that opened after equal writes
} EqualWrites;
static bool equal_on;
static EqualWrites equal_tick, equal_scene;
static uint16_t tick_list[FRAME_IMAGE_PAGES], once_list[FRAME_IMAGE_PAGES], scene_list[MAX_SCENE_PAGES], scene_slot[FRAME_IMAGE_PAGES];
static unsigned written_slots[MAX_SCENE_PAGES], written_count;
// Which pages are noted without a change (a read that asked for write access)? Each one costs a copy and a comparison.
static struct {
    unsigned noted, changed;
    uint32_t address, place;
} page_use[MAX_SCENE_PAGES];
static unsigned tick_count, once_count, scene_count, scene_overflow;
static unsigned scrub_at, learn_frames, learn_pages = LEARN_PAGES, scrub_pages = SCRUB_PAGES;
static uint64_t last_enter_us;
// 10.35: the last words both sides wrote (frame_image_join), for the menu reports.
enum { RECENT_CONFLICTS = 8 };
static uint32_t recent_conflicts[RECENT_CONFLICTS];
static unsigned recent_conflict_count;
// Pages CPU2 found changed in the live memory although the game thread never noted them.
static struct {
    uint16_t page, offset;
    char kind;  // which comparison: w base taken in this picture, h held base, u scene page without a write, o other page
} found[MAX_FOUND], missed_log[MAX_FOUND];
static unsigned found_count, missed_count;
static bool base_taken[MAX_SCENE_PAGES];
// Heap pages only CPU2 writes keep the base of the last time both memories were equal. Their changes go back word by word when
// the game thread draws a picture itself or starts to write the page.
static bool held[MAX_SCENE_PAGES];
static bool refresh_held;
static unsigned scrub_scene;

static struct {
    uint64_t enters, handoffs, joins, tick_pages, once_pages, scene_pages, changes, conflicts, missed, handoff_us, join_us, enter_us,
        begin_us, end_us, written, copied, checked, unnoted;
    unsigned most_tick, most_scene, most_changes;
} totals;

// 11.85, diagnostics only: which heap pages CPU2 opens just because rdModel_AddMeshGroupToScene (0x44ca00) stores two pointers into the
// matrix ring in every mesh group. Pages compared, pages with a change, pages in which every changed word is such a pointer, and the other
// changed words with some of their addresses (build/analyse/abbild-entwurf.md).
enum { MATRIX_RING = 0xe37c00, MATRIX_RING_END = 0xe67c00, HEAP_OTHER = 24 };
static struct {
    uint64_t pages, changed, ring_only, other_words;
    Change other[HEAP_OTHER];  // one per page
    unsigned other_count;
} heap_use;

static bool ring_pointer(uint32_t value)
{
    return value >= MATRIX_RING && value < MATRIX_RING_END;
}

// The loader leaves 0 in a group nobody has drawn yet.
static bool ring_change(const Change *change)
{
    return ring_pointer(change->value) && (!change->base || ring_pointer(change->base));
}

static void note_heap_page(unsigned first)
{
    unsigned other = 0;
    const Change *example = NULL;
    for (unsigned i = first; i < change_count; ++i) {
        if (ring_change(&changes[i])) continue;
        if (!other++) example = &changes[i];
    }
    ++heap_use.pages;
    heap_use.changed += change_count != first;
    heap_use.ring_only += change_count != first && !other;
    heap_use.other_words += other;
    for (unsigned i = 0; example && i < heap_use.other_count; ++i)
        if (heap_use.other[i].address >> 12 == example->address >> 12) example = NULL;
    if (example && heap_use.other_count < HEAP_OTHER) heap_use.other[heap_use.other_count++] = *example;
}

// 11.86 (frame_image.h). The heap window lies in one piece in the live memory: its offset is taken when the image is entered, because the
// game thread may be building its page table while CPU2 draws.
bool frame_image_early;
static uintptr_t early_live;
static uint32_t early_bytes;  // from the start of the window on
static struct {
    uint64_t words, open, refused;
} early_totals;

static bool store_early(uint32_t address, uint32_t value)
{
    const uintptr_t mine = race_native_worker_page[address >> 12];
    if (!(mine & 3)) {
        ++early_totals.open;  // the comparison at the end of the picture finds the word
        return false;
    }
    // 2: waits for the first write of CPU2. With 1 as well the page is closed or not in the table.
    if ((mine & 3) == 2 && !(address & 3) && address - FRAME_IMAGE_HEAP_START < early_bytes) {
        uint32_t *const copy = (uint32_t *)((uintptr_t)address + (mine & ~(uintptr_t)2));
        uint32_t *const live = (uint32_t *)((uintptr_t)address + early_live);
        if (*live == *copy) {
            *copy = value;
            *live = value;
            ++early_totals.words;
            return true;
        }
    }
    ++early_totals.refused;
    return false;
}

unsigned frame_image_store_early(uint32_t address, uint32_t first, uint32_t second)
{
    const unsigned left = !store_early(address, first);
    return left | (unsigned)!store_early(address + 4, second) << 1;
}

// Counters the picture resets. The handoff has reset the live ones already, the tick counts on from there (see race_tick.c).
static const uint32_t never_back[] = {0x0050c750, 0x0050c758, 0x0050c764, 0x0050cd10, 0x0050cb7c};

static uint32_t page_address(unsigned page)
{
    return page < FRAME_IMAGE_DATA_PAGES ? FRAME_IMAGE_DATA_START + page * PAGE
        : FRAME_IMAGE_HEAP_START + (page - FRAME_IMAGE_DATA_PAGES) * PAGE;
}

static uint8_t *live_page(unsigned page)
{
    const uint32_t address = page_address(page);
    return (uint8_t *)((uintptr_t)address + (race_native_page[address >> 12] & ~(uintptr_t)1));
}

// ---- page copies -------------------------------------------------------------
// Pages and bases are 4 KB aligned, the pages of the game as well since 0.9.0-beta.3 (gog_start.c load_gog_pe). Which way is fastest
// depends on the memory, so the start measures them once.
static void copy_libc(void *to, const void *from) { memcpy(to, from, PAGE); }
static void copy_clib(void *to, const void *from) { sceClibMemcpy(to, from, PAGE); }

#define COPY_NEON(name, distance) \
static void name(void *to, const void *from) \
{ \
    const uint8_t *in = from; \
    uint8_t *out = to; \
    unsigned left = PAGE / 64; \
    if (__builtin_expect(((uintptr_t)from | (uintptr_t)to) & 15, 0)) {  /* the hint :128 faults on any other address */ \
        memcpy(to, from, PAGE); \
        return; \
    } \
    __asm__ volatile("1:\n" \
        "pld [%0, #" #distance "]\n" \
        "pld [%0, #" #distance " + 32]\n" \
        "vld1.64 {d0-d3}, [%0 :128]!\n" \
        "vld1.64 {d4-d7}, [%0 :128]!\n" \
        "subs %2, %2, #1\n" \
        "vst1.64 {d0-d3}, [%1 :128]!\n" \
        "vst1.64 {d4-d7}, [%1 :128]!\n" \
        "bne 1b\n" \
        : "+r"(in), "+r"(out), "+r"(left) : : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "cc", "memory"); \
}
COPY_NEON(copy_neon_128, 128)
COPY_NEON(copy_neon_256, 256)
COPY_NEON(copy_neon_448, 448)

// Reads the first bytes of every line of a block before copying it: the memory sees one direction at a time.
static void copy_blocks(void *to, const void *from)
{
    enum { BLOCK = 1024 };
    for (unsigned at = 0; at < PAGE; at += BLOCK) {
        const uint8_t *in = (const uint8_t *)from + at;
        for (unsigned line = 0; line < BLOCK; line += 32) __builtin_prefetch(in + line);
        uint8_t *out = (uint8_t *)to + at;
        for (unsigned i = 0; i < BLOCK; i += 64) {
            const uint8x16x2_t a = {{vld1q_u8(in + i), vld1q_u8(in + i + 16)}};
            const uint8x16x2_t b = {{vld1q_u8(in + i + 32), vld1q_u8(in + i + 48)}};
            vst1q_u8(out + i, a.val[0]);
            vst1q_u8(out + i + 16, a.val[1]);
            vst1q_u8(out + i + 32, b.val[0]);
            vst1q_u8(out + i + 48, b.val[1]);
        }
    }
}
static void copy_dma(void *to, const void *from) { sceDmacMemcpy(to, from, PAGE); }
static bool same_256(const uint32_t *a, const uint32_t *b);
// Both sides hold nearly the same (a few words of a page change per picture): reads both and writes only blocks that differ.
static void copy_changed(void *to, const void *from)
{
    uint32_t *out = to;
    const uint32_t *in = from;
    for (unsigned word = 0; word < PAGE / 4; word += 64) {
        if (same_256(in + word, out + word)) continue;
        for (unsigned i = 0; i < 64; i += 16) {
            const uint32x4x2_t a = {{vld1q_u32(in + word + i), vld1q_u32(in + word + i + 4)}};
            const uint32x4x2_t b = {{vld1q_u32(in + word + i + 8), vld1q_u32(in + word + i + 12)}};
            vst1q_u32(out + word + i, a.val[0]);
            vst1q_u32(out + word + i + 4, a.val[1]);
            vst1q_u32(out + word + i + 8, b.val[0]);
            vst1q_u32(out + word + i + 12, b.val[1]);
        }
    }
}

static void (*copy_page)(void *to, const void *from) = copy_libc;

static void choose_copy(void)
{
    static const struct {
        const char *name;
        void (*run)(void *to, const void *from);
    } ways[] = {
        {"libc", copy_libc}, {"clib", copy_clib}, {"neon128", copy_neon_128}, {"neon256", copy_neon_256}, {"neon448", copy_neon_448},
        {"blocks", copy_blocks}, {"dma", copy_dma},
        {"changed", copy_changed},  // measured on equal pages: the ways before it have copied them
    };
    enum { PAGES = 384, ROUNDS = 3 };
    uint64_t best = UINT64_MAX;
    fputs("frame_image_copy", log_file);
    for (unsigned way = 0; way < sizeof(ways) / sizeof(*ways); ++way) {
        const uint64_t began = sceKernelGetSystemTimeWide();
        for (unsigned round = 0; round < ROUNDS; ++round)
            // Scattered like the tick pages: every third page.
            for (unsigned page = 0; page < PAGES; ++page) ways[way].run(image + (2048 + page * 3) * PAGE, image + page * 3 * PAGE);
        const uint64_t us = sceKernelGetSystemTimeWide() - began;
        fprintf(log_file, " %s=%.2f", ways[way].name, (double)us / (PAGES * ROUNDS));
        if (us < best) {
            best = us;
            copy_page = ways[way].run;
        }
    }
    fputs(" us_per_page\n", log_file);
}

// One word is moved from NEON to the ARM side per 256 bytes: that move stalls the Cortex-A9.
static bool same_256(const uint32_t *a, const uint32_t *b)
{
    __builtin_prefetch(a + 64);
    __builtin_prefetch(b + 64);
    __builtin_prefetch(a + 72);
    __builtin_prefetch(b + 72);
    uint32x4_t any = vdupq_n_u32(0);
    for (unsigned i = 0; i < 64; i += 16) {
        __builtin_prefetch(a + i + 80);
        __builtin_prefetch(b + i + 80);
        __builtin_prefetch(a + i + 88);
        __builtin_prefetch(b + i + 88);
        any = vorrq_u32(any, veorq_u32(vld1q_u32(a + i), vld1q_u32(b + i)));
        any = vorrq_u32(any, veorq_u32(vld1q_u32(a + i + 4), vld1q_u32(b + i + 4)));
        any = vorrq_u32(any, veorq_u32(vld1q_u32(a + i + 8), vld1q_u32(b + i + 8)));
        any = vorrq_u32(any, veorq_u32(vld1q_u32(a + i + 12), vld1q_u32(b + i + 12)));
    }
    const uint32x2_t half = vorr_u32(vget_low_u32(any), vget_high_u32(any));
    return !(vget_lane_u64(vreinterpret_u64_u32(half), 0));
}

static bool same_page(const void *a, const void *b)
{
    const uint32_t *left = a, *right = b;
    for (unsigned word = 0; word < PAGE / 4; word += 64)
        if (!same_256(left + word, right + word)) return false;
    return true;
}

bool frame_image_open(FILE *log)
{
    log_file = log;
    if (image) return true;
    const uint32_t image_bytes = FRAME_IMAGE_PAGES * PAGE, base_bytes = MAX_SCENE_PAGES * PAGE;
    const uint32_t bytes = (image_bytes + base_bytes + MAX_CHANGES * sizeof(Change) + PAGE - 1) & ~(uint32_t)(PAGE - 1);
    void *memory = NULL;
    const SceUID block = sceKernelAllocMemBlock("RacerFrameImage", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, bytes, NULL);
    if (block < 0 || sceKernelGetMemBlockBase(block, &memory) < 0) {
        fprintf(log, "frame_image=FAIL bytes=%" PRIu32 " status=0x%08x\n", bytes, (unsigned)block);
        return false;
    }
    image = memory;
    bases = image + image_bytes;
    changes = (Change *)(bases + base_bytes);
    // Face records, streams, triangle buffers and the matrix ring: only pages that hold nothing else.
    static const struct {
        uint32_t start, end;
    } arrays[] = {
        {0x005330c0, 0x006830c8}, {0x006830c8, 0x006930c8}, {0x006930d0, 0x00a530d0}, {0x00a530d8, 0x00af30d8},
        {0x00af30e8, 0x00b6b0e8}, {0x00b6b0e8, 0x00bab0e8}, {0x00e37c00, 0x00e67c00},
    };
    for (unsigned i = 0; i < sizeof(arrays) / sizeof(*arrays); ++i)
        for (uint32_t at = (arrays[i].start + PAGE - 1) & ~(uint32_t)(PAGE - 1); at + PAGE <= arrays[i].end; at += PAGE)
            local_flag[frame_image_page(at)] = 1;
    fprintf(log, "frame_image=ready bytes=%" PRIu32 " pages=%u\n", bytes, FRAME_IMAGE_PAGES);
    trace_on = sceIoRemove("ux0:/data/SW_RACER/frame-image-trace.txt") >= 0;
    copy_all = sceIoRemove("ux0:/data/SW_RACER/frame-image-all.txt") >= 0;
    equal_on = sceIoRemove("ux0:/data/SW_RACER/image-equal-writes-old.txt") < 0;
    sleep_on = sceIoRemove("ux0:/data/SW_RACER/image-copy-unread.txt") < 0 && !copy_all;
    fprintf(log, "frame_image_pages=%s equal_writes=%s unread=%s\n", copy_all ? "all" : "changed", equal_on ? "skipped" : "noted",
        sleep_on ? "sleep" : "copied");
    choose_copy();
    return true;
}

uint32_t frame_image_generation(void)
{
    return generation;
}

bool frame_image_tracing(void)
{
    return trace_on;
}

// CPU2 reads a sleeping page: the picture is lost. The page is brought up to this moment all the same, C that reads it runs on until the
// picture stops, and pointers in a page from minutes ago may lead anywhere.
static void lose_page(unsigned page, uint32_t address)
{
    if (asleep[page] == LOST) return;
    asleep[page] = LOST;
    copy_page(image + page * PAGE, sleep_live[page]);
    if (late_count < LATE_LOG) late_log[late_count] = (LateRead){address, (uint32_t)totals.handoffs};
    ++late_count;
    lost_here += !wake_all;  // pictures, not pages
    wake_all = true;
}

bool frame_image_uncover(uint32_t address, size_t bytes)
{
    const int first = frame_image_page(address), last = frame_image_page(address + (uint32_t)bytes - 1);
    bool right = true;
    for (int page = first; page >= 0 && page <= last; ++page) {
        const uint32_t bit = UINT32_C(1) << (page & 31);
        if (!(frame_image_closed_bits[page >> 5] & bit)) continue;
        read_seen[page] = 1;
        trace_state[page] |= TRACE_READ;
        if (asleep[page]) {
            lose_page((unsigned)page, page == first ? address : page_address((unsigned)page));
            right = false;
            continue;
        }
        frame_image_closed_bits[page >> 5] &= ~bit;
        --closed_count;
        uintptr_t *const entry = &race_native_worker_page[page_address((unsigned)page) >> 12];
        if (*entry != 1) *entry &= ~(uintptr_t)1;  // 1: no page of the table at all
    }
    return right;
}

void frame_image_open_span(uint32_t address, uint32_t *lo, uint32_t *hi)
{
    const int page = frame_image_page(address), first = frame_image_page(*lo), last = frame_image_page(*hi);
    if (!closed_count || page < 0 || first < 0 || last < 0) return;
    uint32_t bits = frame_image_closed_bits[page >> 5] & (UINT32_MAX >> (31 - (page & 31)));
    for (int word = page >> 5; ; bits = frame_image_closed_bits[word]) {
        if (bits) {
            const int closed = word * 32 + 31 - __builtin_clz(bits);
            if (closed >= first) *lo = page_address((unsigned)closed) + PAGE;
            break;
        }
        if (--word < first >> 5) break;
    }
    bits = frame_image_closed_bits[page >> 5] & (UINT32_MAX << (page & 31));
    for (int word = page >> 5; ; bits = frame_image_closed_bits[word]) {
        if (bits) {
            const int closed = word * 32 + __builtin_ctz(bits);
            if (closed <= last) *hi = page_address((unsigned)closed) - 1;
            break;
        }
        if (++word > last >> 5) break;
    }
}

void *frame_image_pointer(uint32_t address, size_t bytes)
{
    const uint32_t data = address - FRAME_IMAGE_DATA_START, heap = address - FRAME_IMAGE_HEAP_START;
    if (data < FRAME_IMAGE_DATA_END - FRAME_IMAGE_DATA_START)
        return bytes <= FRAME_IMAGE_DATA_END - FRAME_IMAGE_DATA_START - data ? image + data : NULL;
    if (heap < FRAME_IMAGE_HEAP_BYTES && bytes <= FRAME_IMAGE_HEAP_BYTES - heap)
        return image + FRAME_IMAGE_DATA_PAGES * PAGE + heap;
    return NULL;
}

bool frame_image_page_writable(int page)
{
    return page >= 0 && mapped_flag[page] && (scene_flag[page] == WRITTEN || local_flag[page]);
}

// CPU2's own changes return to the live memory for pages both sides write and for the data section. Heap pages only CPU2
// writes (cached mesh conversions, node flags) stay in the image until the game thread draws a picture itself.
static bool shared_page(unsigned page)
{
    return page < FRAME_IMAGE_DATA_PAGES || tick_flag[page] == TICK;
}

// A tick page nobody has written since the last handoff.
static bool clean_tick_page(unsigned page)
{
    return tick_flag[page] == TICK && !dirty_flag[page] && !always_flag[page] && !copy_all;
}

// The translations on the game thread write fast only to pages that are already noted.
void frame_image_protect(void)
{
    if (!frame_image_tracking) return;
    for (unsigned page = 0; page < FRAME_IMAGE_PAGES; ++page)
        if (mapped_flag[page] && !local_flag[page] && (!tick_flag[page] || clean_tick_page(page)))
            race_native_write_page[page_address(page) >> 12] = 1;
}

static void note_tick_page(unsigned page);

void frame_image_enter(void)
{
    const uint64_t began = sceKernelGetSystemTimeWide();
    for (unsigned page = 0; page < FRAME_IMAGE_PAGES; ++page) {
        mapped_flag[page] = !(race_native_page[page_address(page) >> 12] & 1);
        if (mapped_flag[page]) copy_page(image + page * PAGE, live_page(page));
    }
    early_live = race_native_page[FRAME_IMAGE_HEAP_START >> 12];
    early_bytes = 0;
    while (early_bytes < FRAME_IMAGE_HEAP_BYTES && race_native_page[(FRAME_IMAGE_HEAP_START + early_bytes) >> 12] == early_live
        && !(early_live & 1)) early_bytes += PAGE;
    for (unsigned i = 0; i < once_count; ++i) tick_flag[once_list[i]] &= (uint8_t)~ONCE;
    once_count = 0;
    memset(dirty_flag, 0, sizeof(dirty_flag));
    memset(asleep, 0, sizeof(asleep));
    memset(frame_image_closed_bits, 0, sizeof(frame_image_closed_bits));
    closed_count = 0;
    memset(busy, 0, sizeof(busy));
    for (unsigned i = 0; i < tick_count; ++i) awake_since[tick_list[i]] = (uint32_t)totals.handoffs;
    sleep_here = sleep_on && lost_here < LOST_MOST;
    wake_all = false;
    refresh_held = false;
    for (unsigned i = 0; i < scene_count; ++i)
        if (held[i]) copy_page(bases + i * PAGE, image + scene_list[i] * PAGE);
    serial_writes = false;
    frame_image_tracking = true;
    learn_frames = LEARN_FRAMES;
    learn_pages = LEARN_PAGES;
    scrub_pages = SCRUB_PAGES;
    {
        // Measured on Boonta (write-set, 09.65): data pages the input and the tick change in every race.
        static const uint32_t known[] = {0x4b4, 0x4c3, 0x4c5, 0x4c8, 0x4d6, 0x50b, 0x50c, 0x50f, 0xdeb, 0xdf7, 0xdfb, 0xe22, 0xe25,
            0xe29, 0xe2c, 0xe34, 0xe68, 0xe98, 0xe9a, 0xec8, 0xecc,
            // Found later on all three courses (frame_image_missed, 09.74): written by code that does not note its pages.
            0x4c2, 0x4d4, 0x4eb, 0x52f, 0xe67, 0x61000, 0x61010, 0x61011, 0x61012};
        for (unsigned i = 0; i < sizeof(known) / sizeof(*known); ++i) {
            const unsigned page = (unsigned)frame_image_page(known[i] << 12);
            always_flag[page] = 1;
            note_tick_page(page);
        }
    }
    ++generation;
    frame_image_protect();
    ++totals.enters;
    last_enter_us = sceKernelGetSystemTimeWide() - began;
    totals.enter_us += last_enter_us;
}

uint64_t frame_image_last_enter_us(void)
{
    return last_enter_us;
}

// A menu changes other pages than a race, and more of its code runs emulated (writes the notes miss): the whole image is scrubbed
// within the first pictures, and faster than in a race afterwards.
void frame_image_learn(unsigned frames, unsigned pages, unsigned scrub)
{
    learn_frames = frames;
    learn_pages = pages;
    scrub_pages = scrub;
    sleep_here = false;  // a menu page is not open long enough to know what CPU2 never reads
}

void frame_image_leave(void)
{
    if (!frame_image_tracking) return;
    frame_image_tracking = false;
    for (unsigned page = 0; page < FRAME_IMAGE_PAGES; ++page) {
        const uint32_t guest = page_address(page) >> 12;
        race_native_write_page[guest] = race_native_page[guest];
    }
}

// Another course: its objects lie elsewhere in the heap. Until 09.95 the lists of every race of a session were kept, Ando as the
// third one copied 324 instead of 140 tick pages for each picture (3.3 instead of 1.8 ms). Data pages stay, they are the same.
void frame_image_forget(void)
{
    unsigned kept = 0;
    for (unsigned i = 0; i < tick_count; ++i) {
        if (tick_list[i] < FRAME_IMAGE_DATA_PAGES) tick_list[kept++] = tick_list[i];
        else tick_flag[tick_list[i]] = dirty_flag[tick_list[i]] = always_flag[tick_list[i]] = 0;
    }
    tick_count = kept;
    for (unsigned i = 0; i < scene_count; ++i) scene_flag[scene_list[i]] = 0;
    memset(held, 0, sizeof(held));
    memset(base_taken, 0, sizeof(base_taken));
    memset(page_use, 0, sizeof(page_use));
    memset(equal_tick.wasted, 0, sizeof(equal_tick.wasted));
    memset(equal_scene.wasted, 0, sizeof(equal_scene.wasted));
    memset(read_seen, 0, sizeof(read_seen));
    lost_here = 0;
    scene_count = written_count = scene_overflow = found_count = scrub_scene = 0;
    refresh_held = false;
}

// 10.35: also the data pages. A menu writes other ones than a race; kept, each picture of the other one would copy them.
void frame_image_forget_all(void)
{
    frame_image_forget();
    for (unsigned i = 0; i < tick_count; ++i) tick_flag[tick_list[i]] = dirty_flag[tick_list[i]] = always_flag[tick_list[i]] = 0;
    tick_count = 0;
}

static void release_held(unsigned slot)
{
    const unsigned page = scene_list[slot];
    uint32_t *live = (uint32_t *)live_page(page);
    const uint32_t *now = (const uint32_t *)(image + page * PAGE), *base = (const uint32_t *)(bases + slot * PAGE);
    for (unsigned word = 0; word < PAGE / 4; word += 8) {
        if (!memcmp(now + word, base + word, 32)) continue;
        for (unsigned at = word; at < word + 8; ++at)
            if (now[at] != base[at] && live[at] == base[at]) live[at] = now[at];
    }
}

void frame_image_serial(bool serial)
{
    if (serial && !serial_writes) {
        for (unsigned i = 0; i < scene_count; ++i)
            if (held[i]) release_held(i);
        refresh_held = true;
    }
    serial_writes = serial;
}

// Game thread, before the tick pages are copied: both memories are idle.
void frame_image_settle(void)
{
    for (unsigned i = 0; i < scene_count; ++i) {
        if (!held[i]) continue;
        const unsigned page = scene_list[i];
        if (tick_flag[page] == TICK) {
            release_held(i);
            held[i] = false;
        } else if (refresh_held) {
            copy_page(image + page * PAGE, live_page(page));
            copy_page(bases + i * PAGE, image + page * PAGE);
        }
    }
    refresh_held = false;
}

static void note_tick_page(unsigned page)
{
    if (tick_flag[page] == TICK && !dirty_flag[page]) {
        dirty_flag[page] = 1;
        const uint32_t guest = page_address(page) >> 12;
        race_native_write_page[guest] = race_native_page[guest];
        return;
    }
    if (tick_flag[page] || local_flag[page] || !mapped_flag[page]) return;
    dirty_flag[page] = 1;
    if (serial_writes) {
        tick_flag[page] = ONCE;
        once_list[once_count++] = (uint16_t)page;
    } else {
        tick_flag[page] = TICK;
        tick_list[tick_count++] = (uint16_t)page;
        awake_since[page] = (uint32_t)totals.handoffs;
        busy[page] = 0;
    }
    const uint32_t guest = page_address(page) >> 12;
    race_native_write_page[guest] = race_native_page[guest];
}

void frame_image_note_tick(uint32_t address, size_t bytes)
{
    if (!frame_image_tracking || !bytes) return;
    const int first = frame_image_page(address), last = frame_image_page(address + (uint32_t)bytes - 1);
    if (first < 0 || last < first) {
        if (first >= 0) note_tick_page((unsigned)first);
        if (last >= 0) note_tick_page((unsigned)last);
        return;
    }
    for (int page = first; page <= last; ++page) note_tick_page((unsigned)page);
}

static bool same_bytes(const void *a, const void *b, size_t bytes)
{
    if (bytes == 4) {
        uint32_t left, right;
        __builtin_memcpy(&left, a, 4);
        __builtin_memcpy(&right, b, 4);
        return left == right;
    }
    return memcmp(a, b, bytes) == 0;
}

bool frame_image_same_value(uint32_t address, const void *in, size_t bytes, bool scene)
{
    if (!equal_on || (address & (PAGE - 1u)) + bytes > PAGE) return false;
    const uint32_t guest = address >> 12;
    uintptr_t offset = scene ? race_native_worker_page[guest] : race_native_page[guest];
    // Only pages that wait for their first write: CPU2 may read them, the translations on the game thread may not write to them.
    if (scene ? (offset & 3) != 2 : (offset & 1) || !(race_native_write_page[guest] & 1)) return false;
    offset &= ~(uintptr_t)2;
    const int page = frame_image_page(address);
    // The very first write always counts: from it the lists know that both sides use the page (shared_page). A page missing there would
    // keep the changes of CPU2 away from the game.
    if (page < 0 || (scene ? scene_flag[page] != KNOWN : tick_flag[page] != TICK)
        || !same_bytes((const void *)((uintptr_t)address + offset), in, bytes)) return false;
    EqualWrites *const side = scene ? &equal_scene : &equal_tick;
    uint8_t *const writes = &side->writes[page];
    if (!*writes) {
        if (side->wasted[page] >= EQUAL_HOPELESS && (side->picture + (unsigned)page) % EQUAL_RETRY) return false;
        side->tried[side->count++] = (uint16_t)page;
    }
    if (*writes == (scene ? EQUAL_SCENE_MOST : EQUAL_TICK_MOST)) return false;
    ++*writes;
    ++side->skipped;
    return true;
}

// After a picture of this side, before its page states change.
static void equal_picture_end(EqualWrites *side, const uint8_t *flags, uint8_t opened)
{
    for (unsigned i = 0; i < side->count; ++i) {
        const unsigned page = side->tried[i];
        side->writes[page] = 0;
        if (flags[page] == opened) {
            ++side->opened;
            if (side->wasted[page] < UINT8_MAX) ++side->wasted[page];
        } else {
            ++side->kept;
            side->wasted[page] = 0;
        }
    }
    side->count = 0;
    ++side->picture;
}

// The tick pages go over in small portions to the game thread and CPU2, whoever has time. A helper on core 0 as the third one made it
// slower (09.82-09.86: 1.82 instead of 1.47 ms), the memory is the limit. Closed hands out nothing to a thread that wakes up late.
enum { COPY_PORTION = 4, COPY_CLOSED = 1u << 30 };
static atomic_uint copy_next = COPY_CLOSED, copy_done;
static unsigned copy_limit;

static void copy_portions(void)
{
    for (;;) {
        const unsigned first = atomic_fetch_add_explicit(&copy_next, COPY_PORTION, memory_order_acquire);
        if (first >= copy_limit) return;
        const unsigned end = first + COPY_PORTION < copy_limit ? first + COPY_PORTION : copy_limit;
        for (unsigned i = first; i < end; ++i) {
            const unsigned page = copy_list[i] & (CHECK - 1u);
            uint8_t *const to = image + page * PAGE;
            const uint8_t *const from = live_page(page);
            if (copy_list[i] & CHECK) {
                if (same_page(from, to)) continue;
                copy_differs[i] = 1;
            }
            copy_page(to, from);
        }
        atomic_fetch_add_explicit(&copy_done, end - first, memory_order_release);
    }
}

void frame_image_help_handoff(void)
{
    copy_portions();
}

static void trace_handoff(void)
{
    ++trace_pictures;
    for (unsigned i = 0; i < tick_count; ++i) {
        const unsigned page = tick_list[i];
        // The picture before this one.
        const uint8_t state = trace_state[page];
        trace_read += !!(state & TRACE_READ);
        trace_reads[page] += !!(state & TRACE_READ);
        trace_needed += (state & (TRACE_READ | TRACE_CHANGED)) == (TRACE_READ | TRACE_CHANGED);
        trace_state[page] = 0;
        if (asleep[page]) {
            // Its image is out of date: what changed since the last handoff is not known, only whether the tick noted a write.
            ++trace_asleep;
            trace_asleep_written += dirty_flag[page];
            continue;
        }
        const uint32_t *const live = (const uint32_t *)live_page(page), *const copy = (const uint32_t *)(image + page * PAGE);
        if (same_page(live, copy)) continue;
        trace_state[page] |= TRACE_CHANGED;
        ++trace_page[page];
        ++trace_changed;
        for (unsigned word = 0; word < PAGE / 4; ++word) trace_words[page] += live[word] != copy[word];
    }
}

static void trace_report(void)
{
    if (!trace_pictures) return;
    unsigned always = 0, often = 0, rare = 0, never = 0;
    for (unsigned i = 0; i < tick_count; ++i) {
        const uint32_t share = trace_page[tick_list[i]] * 100u / trace_pictures;
        if (share >= 95) ++always;
        else if (share >= 25) ++often;
        else if (share) ++rare;
        else ++never;
    }
    fprintf(log_file, "frame_image_trace pictures=%" PRIu32 " listed=%u changed=%.1f read=%.1f needed=%.1f always=%u often=%u rare=%u never=%u"
        " asleep=%.1f asleep_written=%.1f\n",
        trace_pictures, tick_count, (double)trace_changed / trace_pictures, (double)trace_read / trace_pictures,
        (double)trace_needed / trace_pictures, always, often, rare, never, (double)trace_asleep / trace_pictures,
        (double)trace_asleep_written / trace_pictures);
    for (unsigned i = 0; i < tick_count; ++i)
        fprintf(log_file, "frame_image_trace_page page=%05" PRIx32 " changed=%" PRIu32 " words=%.1f read=%" PRIu32 "\n",
            page_address(tick_list[i]) >> 12, trace_page[tick_list[i]],
            trace_page[tick_list[i]] ? (double)trace_words[tick_list[i]] / trace_page[tick_list[i]] : 0.0, trace_reads[tick_list[i]]);
}

// The page changed although nobody noted it: from now on it is copied in every picture.
static void note_unnoted_writer(unsigned page, char kind)
{
    if (always_flag[page]) return;
    always_flag[page] = 1;
    if (totals.unnoted++ < 64)
        fprintf(log_file, "frame_image_unnoted page=%05" PRIx32 " kind=%c handoff=%" PRIu64 "\n", page_address(page) >> 12, kind, totals.handoffs);
}

void frame_image_stay_awake(void)
{
    hold_awake = true;
}

// Which tick pages sleep from this handoff on, and which ones CPU2 finds closed. A page that wakes up counts as written: its image is
// older than the last handoff.
static void sleep_handoff(void)
{
    static uint32_t before[sizeof(frame_image_closed_bits) / sizeof(*frame_image_closed_bits)];
    memcpy(before, frame_image_closed_bits, sizeof(before));
    const uint32_t now = (uint32_t)totals.handoffs;
    if (sleep_here && lost_here >= LOST_MOST) {
        sleep_here = false;
        ++sleep_totals.off;
    }
    memset(frame_image_closed_bits, 0, sizeof(frame_image_closed_bits));
    closed_count = 0;
    for (unsigned i = 0; i < tick_count; ++i) {
        const unsigned page = tick_list[i];
        const bool may = sleep_here && !scene_flag[page];
        if (asleep[page] && (wake_all || !may)) {
            asleep[page] = AWAKE;
            dirty_flag[page] = 1;
            ++sleep_totals.woken;
        }
        const bool copied = dirty_flag[page] || always_flag[page];
        const bool over = now - awake_since[page] >= SLEEP_AFTER;
        if (over && may && !asleep[page] && !read_seen[page] && busy[page] >= SLEEP_AFTER / 2) {
            asleep[page] = ASLEEP;
            sleep_live[page] = live_page(page);
            ++sleep_totals.fell;
        }
        if (wake_all || hold_awake || over) {
            awake_since[page] = now;
            busy[page] = 0;
        }
        busy[page] += copied;
        if (asleep[page]) {
            ++sleep_totals.pages;
            sleep_totals.saved += copied;
        }
        if (!trace_on && (!sleep_here || read_seen[page])) continue;
        frame_image_closed_bits[page >> 5] |= UINT32_C(1) << (page & 31);
        ++closed_count;
    }
    wake_all = hold_awake = false;
    // CPU2 sets the bit in its table at the start of its picture (the table may be built anew until then) and takes it away with the first
    // read. Pages that are open again without one: a late read that was lost, sleep switched off.
    for (unsigned word = 0; word < sizeof(before) / sizeof(*before); ++word)
        for (uint32_t bits = before[word] & ~frame_image_closed_bits[word]; bits; bits &= bits - 1) {
            uintptr_t *const entry = &race_native_worker_page[page_address(word * 32 + (unsigned)__builtin_ctz(bits)) >> 12];
            if (*entry != 1) *entry &= ~(uintptr_t)1;
        }
}

static bool checked_page(unsigned page)
{
    return !asleep[page] && clean_tick_page(page);
}

// Before the other cores are called.
void frame_image_open_handoff(void)
{
    if (trace_on) trace_handoff();
    equal_picture_end(&equal_tick, dirty_flag, 1);
    sleep_handoff();
    unsigned count = 0, clean = 0;
    for (unsigned i = 0; i < tick_count; ++i) {
        if (asleep[tick_list[i]]) continue;
        if (clean_tick_page(tick_list[i])) ++clean;
        else copy_list[count++] = tick_list[i];
    }
    totals.copied += count;
    // Some of the clean ones are compared, in the first pictures after an enter all of them.
    const unsigned checks = learn_frames || clean < CHECK_PAGES ? clean : CHECK_PAGES;
    for (unsigned done = 0, steps = 0; done < checks && steps < tick_count; ++steps) {
        check_at = (check_at + 1) % tick_count;
        if (!checked_page(tick_list[check_at])) continue;
        copy_differs[count] = 0;
        copy_list[count++] = (uint16_t)(tick_list[check_at] | CHECK);
        ++done;
    }
    totals.checked += checks;
    copy_limit = count;
    atomic_store_explicit(&copy_done, 0, memory_order_relaxed);
    atomic_store_explicit(&copy_next, 0, memory_order_release);
}

bool frame_image_handoff(void)
{
    const uint64_t began = diagnostic_clock();
    copy_portions();
    while (atomic_load_explicit(&copy_done, memory_order_acquire) < copy_limit) sceKernelDelayThread(10);
    atomic_store_explicit(&copy_next, COPY_CLOSED, memory_order_release);
    for (unsigned i = copy_limit; i-- > 0 && copy_list[i] & CHECK;)
        if (copy_differs[i]) note_unnoted_writer(copy_list[i] & (CHECK - 1u), 'c');
    if (!copy_all) {
        for (unsigned i = 0; i < tick_count; ++i) {
            const unsigned page = tick_list[i];
            dirty_flag[page] = 0;
            if (!always_flag[page]) race_native_write_page[page_address(page) >> 12] = 1;
        }
    }
    for (unsigned i = 0; i < once_count; ++i) {
        const unsigned page = once_list[i];
        copy_page(image + page * PAGE, live_page(page));
        tick_flag[page] = dirty_flag[page] = 0;
        race_native_write_page[page_address(page) >> 12] = 1;
    }
    ++totals.handoffs;
    totals.tick_pages += tick_count;
    totals.once_pages += once_count;
    if (tick_count > totals.most_tick) totals.most_tick = tick_count;
    once_count = 0;
    serial_writes = false;
    change_count = 0;
    change_overflow = false;
    totals.handoff_us += diagnostic_clock() - began;
    return !scene_overflow;
}

static void note_scene_page(unsigned page, uint32_t address)
{
    if (scene_flag[page] == WRITTEN || local_flag[page] || !mapped_flag[page]) return;
    unsigned slot = scene_slot[page];
    if (!scene_flag[page]) {
        if (scene_count == MAX_SCENE_PAGES) {
            ++scene_overflow;
            return;
        }
        scene_slot[page] = (uint16_t)(slot = scene_count);
        scene_list[scene_count++] = (uint16_t)page;
        held[slot] = !shared_page(page);
    }
    // Right before CPU2's first write to the page in this picture.
    base_taken[slot] = !held[slot];
    if (base_taken[slot]) written_slots[written_count++] = slot;
    ++page_use[slot].noted;
    if (!page_use[slot].changed) {
        page_use[slot].address = address;
#if RACE_WORKER_SAMPLES
        page_use[slot].place = race_worker_where;
#endif
    }
    copy_page(bases + slot * PAGE, image + page * PAGE);
    scene_flag[page] = WRITTEN;
    race_native_worker_page[page_address(page) >> 12] &= ~(uintptr_t)2;
}

void frame_image_note_scene(uint32_t address, size_t bytes)
{
    if (!bytes) return;
    const int first = frame_image_page(address), last = frame_image_page(address + (uint32_t)bytes - 1);
    if (first < 0 || last < first) return;
    for (int page = first; page <= last; ++page) note_scene_page((unsigned)page, address);
}

void frame_image_scene_begin(void)
{
    const uint64_t began = diagnostic_clock();
    written_count = 0;
    equal_picture_end(&equal_scene, scene_flag, WRITTEN);
    for (unsigned i = 0; i < scene_count; ++i) {
        base_taken[i] = false;
        if (held[i]) continue;
        const unsigned page = scene_list[i];
        scene_flag[page] = KNOWN;
        race_native_worker_page[page_address(page) >> 12] |= 2;
    }
    for (unsigned word = 0; word < sizeof(frame_image_closed_bits) / sizeof(*frame_image_closed_bits); ++word)
        for (uint32_t bits = frame_image_closed_bits[word]; bits; bits &= bits - 1) {
            uintptr_t *const entry = &race_native_worker_page[page_address(word * 32 + (unsigned)__builtin_ctz(bits)) >> 12];
            if (!(*entry & 1)) *entry |= 1;
        }
    totals.begin_us += diagnostic_clock() - began;
}

// CPU2, after its picture: pages neither side noted must be equal. The tick may be writing right now, but a page it writes
// belongs to the tick pages anyway: every difference is a writer the notes miss (x86 code of the game, direct operands of
// the old path, whose pages are profile-trained and stay unchanged).
static void note_found(unsigned page, unsigned offset, char kind)
{
    if (found_count == MAX_FOUND) return;
    found[found_count].page = (uint16_t)page;
    found[found_count].kind = kind;
    found[found_count++].offset = (uint16_t)offset;
}

static unsigned first_difference(const void *a, const void *b)
{
    const uint32_t *left = a, *right = b;
    unsigned at = 0;
    while (at < PAGE / 4 - 1 && left[at] == right[at]) ++at;
    return at * 4;
}

static void check_pages(void)
{
    for (unsigned n = 0; n < SCRUB_SCENE_PAGES && n < scene_count; ++n) {
        const unsigned slot = scrub_scene = (scrub_scene + 1) % scene_count, page = scene_list[slot];
        if (tick_flag[page]) continue;
        // The base is what the live memory held at the handoff, an untouched page still holds it itself. A difference is an
        // unnoted writer on the game thread.
        const uint8_t *live = live_page(page);
        const bool base = base_taken[slot] || held[slot];
        const uint8_t *other = base ? bases + slot * PAGE : image + page * PAGE;
        if (!same_page(live, other)) note_found(page, first_difference(live, other), held[slot] ? 'h' : base ? 'w' : 'u');
    }
    const unsigned pages = learn_frames ? learn_pages : scrub_pages;
    if (learn_frames) --learn_frames;
    for (unsigned checked = 0, steps = 0; checked < pages && steps < FRAME_IMAGE_PAGES && found_count < MAX_FOUND; ++steps) {
        const unsigned page = scrub_at;
        scrub_at = (scrub_at + 1) % FRAME_IMAGE_PAGES;
        if (!mapped_flag[page] || local_flag[page] || tick_flag[page] || scene_flag[page]) continue;
        ++checked;
        const uint32_t *live = (const uint32_t *)live_page(page), *copy = (const uint32_t *)(image + page * PAGE);
        if (!same_page(live, copy)) note_found(page, first_difference(live, copy), 'o');
    }
}

void frame_image_scene_end(bool complete)
{
    const uint64_t began = diagnostic_clock();
    if (!complete) {
        // A stopped picture leaves counters and stacks of the renderer in the middle (09.68: the pod's shadow came back).
        for (unsigned i = 0; i < written_count; ++i)
            copy_page(image + scene_list[written_slots[i]] * PAGE, bases + written_slots[i] * PAGE);
        return;
    }
    for (unsigned i = 0; i < written_count; ++i) {
        const unsigned slot = written_slots[i];
        const uint32_t *now = (const uint32_t *)(image + scene_list[slot] * PAGE), *base = (const uint32_t *)(bases + slot * PAGE);
        const uint32_t address = page_address(scene_list[slot]);
        const unsigned before = change_count;
        for (unsigned word = 0; word < PAGE / 4; word += 64) {
            if (same_256(now + word, base + word)) continue;
            for (unsigned at = word; at < word + 64; ++at) {
                if (now[at] == base[at]) continue;
                bool keep = true;
                for (unsigned n = 0; n < sizeof(never_back) / sizeof(*never_back); ++n) keep &= address + at * 4 != never_back[n];
                if (!keep) continue;
                if (change_count == MAX_CHANGES) {
                    change_overflow = true;
                    return;
                }
                changes[change_count++] = (Change){address + at * 4, base[at], now[at]};
            }
        }
        page_use[slot].changed += change_count != before;
        if (gog_diagnostics && scene_list[slot] >= FRAME_IMAGE_DATA_PAGES) note_heap_page(before);
    }
    check_pages();
    totals.written += written_count;
    totals.end_us += diagnostic_clock() - began;
}

// ---- comparison of two builds of the same picture -------------------------------------
static struct {
    Change *words;
    uint32_t *local;
    uint16_t held_copy[MAX_SCENE_PAGES];  // slot -> page of the copy area, 0 none
    unsigned word_count, printed;
} check;

bool frame_image_check_open(void)
{
    if (!check.words) check.words = malloc(MAX_CHANGES * sizeof(*check.words));
    if (!check.local) check.local = malloc(FRAME_IMAGE_DATA_PAGES * sizeof(*check.local));
    return check.words && check.local;
}

// Held pages keep an older base, so their content at the start of the picture goes to the unused end of the base area.
bool frame_image_check_begin(void)
{
    memset(check.held_copy, 0, sizeof(check.held_copy));
    unsigned at = MAX_SCENE_PAGES;
    for (unsigned i = 0; i < scene_count; ++i) {
        if (!held[i]) continue;
        if (at - 1 < scene_count + 64) return false;
        check.held_copy[i] = (uint16_t)--at;
        copy_page(bases + at * PAGE, image + scene_list[i] * PAGE);
    }
    return true;
}

static const uint32_t *check_reference(unsigned slot)
{
    return (const uint32_t *)(bases + (check.held_copy[slot] ? check.held_copy[slot] : slot) * PAGE);
}

static uint32_t page_hash(const uint32_t *words)
{
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < PAGE / 4; ++i) hash = (hash ^ words[i]) * 16777619u;
    return hash;
}

static unsigned collect_words(Change *out, unsigned limit)
{
    unsigned count = 0;
    for (unsigned slot = 0; slot < scene_count; ++slot) {
        if (scene_flag[scene_list[slot]] != WRITTEN) continue;
        const uint32_t *now = (const uint32_t *)(image + scene_list[slot] * PAGE), *before = check_reference(slot);
        const uint32_t address = page_address(scene_list[slot]);
        for (unsigned word = 0; word < PAGE / 4; ++word)
            if (now[word] != before[word] && count < limit) out[count++] = (Change){address + word * 4, before[word], now[word]};
    }
    return count;
}

void frame_image_check_store(void)
{
    check.word_count = collect_words(check.words, MAX_CHANGES);
    for (unsigned page = 0; page < FRAME_IMAGE_DATA_PAGES; ++page)
        check.local[page] = local_flag[page] && mapped_flag[page] ? page_hash((const uint32_t *)(image + page * PAGE)) : 0;
}

void frame_image_check_restore(void)
{
    for (unsigned slot = 0; slot < scene_count; ++slot)
        if (scene_flag[scene_list[slot]] == WRITTEN) copy_page(image + scene_list[slot] * PAGE, check_reference(slot));
}

unsigned frame_image_check_compare(const char *name, unsigned race)
{
    unsigned differ = 0, a = 0;
    // The change list of this picture is filled later (frame_image_scene_end).
    const unsigned count = collect_words(changes, MAX_CHANGES);
    for (unsigned b = 0; a < check.word_count || b < count;) {
        const Change *first = a < check.word_count ? &check.words[a] : NULL, *second = b < count ? &changes[b] : NULL;
        const bool same = first && second && first->address == second->address;
        if (same && first->value == second->value) {
            ++a;
            ++b;
            continue;
        }
        // Both lists follow the slots; a word only one side changed is found by looking ahead in the other list.
        bool only_first = false;
        if (first && second && !same) {
            unsigned ahead = 0;
            while (ahead < 64 && b + ahead < count && changes[b + ahead].address != first->address) ++ahead;
            only_first = ahead == 64 || b + ahead == count;
        }
        const Change *shown = same || only_first || !second ? first : second;
        if (check.printed < 120) {
            ++check.printed;
            fprintf(log_file, "frame_image_check_word mode=%s race=%u address=%08" PRIx32 " before=%08" PRIx32 " first=%08" PRIx32
                " second=%08" PRIx32 "\n", name, race, shown->address, shown->base, shown == first ? first->value : shown->base,
                same ? second->value : shown == second ? second->value : shown->base);
        }
        ++differ;
        a += same || shown == first;
        b += same || shown == second;
    }
    for (unsigned page = 0; page < FRAME_IMAGE_DATA_PAGES; ++page) {
        if (!local_flag[page] || !mapped_flag[page] || check.local[page] == page_hash((const uint32_t *)(image + page * PAGE))) continue;
        ++differ;
        if (check.printed < 120) {
            ++check.printed;
            fprintf(log_file, "frame_image_check_local mode=%s race=%u page=%05" PRIx32 "\n", name, race, page_address(page) >> 12);
        }
    }
    return differ;
}

bool frame_image_join(void)
{
    const uint64_t began = diagnostic_clock();
    for (unsigned i = 0; i < change_count; ++i) {
        const Change *change = &changes[i];
        uint32_t *live = (uint32_t *)((uintptr_t)change->address + (race_native_page[change->address >> 12] & ~(uintptr_t)1));
        if (*live == change->base) {
            *live = change->value;
            continue;
        }
        // Both wrote the word: the tick is newer. A page nobody noted on this side has a writer the notes miss.
        ++totals.conflicts;
        recent_conflicts[recent_conflict_count++ % RECENT_CONFLICTS] = change->address;
        const unsigned page = (unsigned)frame_image_page(change->address);
        if (!dirty_flag[page]) note_unnoted_writer(page, 'j');
        note_tick_page(page);
    }
    totals.changes += change_count;
    if (change_count > totals.most_changes) totals.most_changes = change_count;
    totals.scene_pages += scene_count;
    if (scene_count > totals.most_scene) totals.most_scene = scene_count;
    ++totals.joins;
    for (unsigned i = 0; i < found_count; ++i) {
        ++totals.missed;
        if (missed_count < MAX_FOUND) missed_log[missed_count++] = found[i];
        note_unnoted_writer(found[i].page, 'm');
        note_tick_page(found[i].page);
    }
    found_count = 0;
    totals.join_us += diagnostic_clock() - began;
    return !change_overflow;
}

void frame_image_counters(FrameImageCounters *out)
{
    out->missed = totals.missed;
    out->conflicts = totals.conflicts;
    out->enters = totals.enters;
}

unsigned frame_image_recent_conflicts(uint32_t *out, unsigned most)
{
    const unsigned stored = recent_conflict_count < RECENT_CONFLICTS ? recent_conflict_count : RECENT_CONFLICTS;
    unsigned count = 0;
    for (unsigned i = 0; i < stored && count < most; ++i)
        out[count++] = recent_conflicts[(recent_conflict_count - 1 - i) % RECENT_CONFLICTS];
    recent_conflict_count = 0;
    return count;
}

void frame_image_report(void)
{
    if (!totals.handoffs) return;
    const uint64_t n = totals.handoffs, j = totals.joins ? totals.joins : 1;
    fprintf(log_file, "frame_image_summary enters=%" PRIu64 " handoffs=%" PRIu64 " joins=%" PRIu64 " tick_pages=%" PRIu64 " most=%u"
        " once_pages=%" PRIu64 " scene_pages=%" PRIu64 " most=%u changes=%" PRIu64 " most=%u conflicts=%" PRIu64 " missed=%" PRIu64
        " handoff_us=%" PRIu64 " join_us=%" PRIu64 " enter_us=%" PRIu64 " written=%" PRIu64 " begin_us=%" PRIu64 " end_us=%" PRIu64
        " scene_overflow=%u copied=%" PRIu64 " checked=%" PRIu64 " unnoted=%" PRIu64 "\n",
        totals.enters, totals.handoffs, totals.joins, totals.tick_pages / n, totals.most_tick, totals.once_pages,
        totals.scene_pages / j, totals.most_scene, totals.changes / j, totals.most_changes, totals.conflicts, totals.missed,
        totals.handoff_us / n, totals.join_us / j, totals.enters ? totals.enter_us / totals.enters : 0, totals.written / j, totals.begin_us / j,
        totals.end_us / j, scene_overflow, totals.copied / n, totals.checked / n, totals.unnoted);
    // Per picture: equal writes, pages they left closed (copies saved, pages of CPU2 saved), pages that opened all the same.
    fprintf(log_file, "frame_image_equal tick_writes=%.1f tick_kept=%.1f tick_opened=%.1f"
        " scene_writes=%.1f scene_kept=%.1f scene_opened=%.1f\n",
        (double)equal_tick.skipped / n, (double)equal_tick.kept / n, (double)equal_tick.opened / n, (double)equal_scene.skipped / j,
        (double)equal_scene.kept / j, (double)equal_scene.opened / j);
    if (gog_diagnostics) {
        fprintf(log_file, "frame_image_heap pages=%.1f changed=%.1f ring_only=%.1f other_words=%.1f", (double)heap_use.pages / j,
            (double)heap_use.changed / j, (double)heap_use.ring_only / j, (double)heap_use.other_words / j);
        for (unsigned i = 0; i < heap_use.other_count; ++i)
            fprintf(log_file, " %08" PRIx32 ":%08" PRIx32 ">%08" PRIx32, heap_use.other[i].address, heap_use.other[i].base,
                heap_use.other[i].value);
        fputc('\n', log_file);
    }
    // 11.86, per picture: pointers stored in both memories, pointers on pages that were open already, refused ones.
    fprintf(log_file, "frame_image_early words=%.1f open=%.1f refused=%.2f window=%" PRIx32 "\n", (double)early_totals.words / j,
        (double)early_totals.open / j, (double)early_totals.refused / j, early_bytes);
    // Per picture: sleeping pages and copies they saved. In all: pages that fell asleep and woke up, sleeping pages CPU2 read (their
    // pictures: late_stops in frame_image_jobs), courses that went on without sleep.
    fprintf(log_file, "frame_image_sleep=%s asleep=%.1f saved=%.1f fell=%u woken=%u late_reads=%u switched_off=%u\n",
        sleep_on ? "on" : "off", (double)sleep_totals.pages / n, (double)sleep_totals.saved / n, sleep_totals.fell, sleep_totals.woken,
        late_count, sleep_totals.off);
    for (unsigned i = 0; i < late_count && i < LATE_LOG; ++i)
        fprintf(log_file, "frame_image_late address=%08" PRIx32 " handoff=%" PRIu32 "\n", late_log[i].address, late_log[i].handoff);
    fputs("frame_image_asleep_pages", log_file);
    for (unsigned i = 0; i < tick_count; ++i)
        if (asleep[tick_list[i]]) fprintf(log_file, " %05" PRIx32, page_address(tick_list[i]) >> 12);
    fputc('\n', log_file);
    fputs("frame_image_missed", log_file);
    for (unsigned i = 0; i < missed_count; ++i)
        fprintf(log_file, " %08" PRIx32 "%c", page_address(missed_log[i].page) + missed_log[i].offset, missed_log[i].kind);
    fputc('\n', log_file);
    for (unsigned i = 0; i < scene_count; ++i)
        if (page_use[i].noted > n / 20)
            fprintf(log_file, "frame_image_page page=%05" PRIx32 " tick=%u held=%u noted=%u changed=%u address=%08" PRIx32
                " place=%08" PRIx32 "\n", page_address(scene_list[i]) >> 12, tick_flag[scene_list[i]], held[i],
                page_use[i].noted, page_use[i].changed, page_use[i].address, page_use[i].place);
    trace_report();
    fputs("frame_image_tick_pages", log_file);
    for (unsigned i = 0; i < tick_count; ++i) fprintf(log_file, " %05" PRIx32, page_address(tick_list[i]) >> 12);
    fputs("\nframe_image_scene_pages", log_file);
    for (unsigned i = 0; i < scene_count; ++i) fprintf(log_file, " %05" PRIx32, page_address(scene_list[i]) >> 12);
    fputc('\n', log_file);
}
