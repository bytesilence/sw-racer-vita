#include "write_set.h"
#include "race_tick.h"

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

// One sample covers one frame: a copy of all shared guest memory at the scene start, then a comparison after each part.
enum { FIRST_FRAME = 200, FRAME_STEP = 61, MAX_SAMPLES = 60, BLOCK = 64, MAX_AREAS = 64, PAGE = 4096, MAX_LINES = 1500 };

typedef struct {
    uint32_t start, size;
    const uint8_t *live;
    uint8_t *copy;
    uint8_t *hits[WRITE_SET_KINDS];
} Area;

static FILE *log_file;
static bool enabled, sampling;
static Area areas[MAX_AREAS];
static unsigned area_count, samples, next_frame = FIRST_FRAME;
static WriteSetKind current;
static uint64_t changed_bytes[WRITE_SET_KINDS], cost_us;
static unsigned changed_pages[WRITE_SET_KINDS];
static uint32_t needed, dropped;
static const char *const names[] = {"scene", "lists", "tick"};

void write_set_configure(FILE *log)
{
    log_file = log;
    enabled = sceIoRemove("ux0:/data/SW_RACER/write-set.txt") >= 0;
    if (enabled) fputs("write_set=enabled\n", log);
}

static void *block_memory(const char *name, uint32_t bytes)
{
    void *memory = NULL;
    const SceUID id = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (bytes + PAGE - 1) & ~(PAGE - 1), NULL);
    return id >= 0 && sceKernelGetMemBlockBase(id, &memory) >= 0 ? memory : NULL;
}

static bool open_areas(void)
{
    uint32_t total = 0;
    uint32_t start, size;
    const uint8_t *bytes;
    for (unsigned i = 0; race_tick_shared_memory(i, &start, &size, &bytes); ++i) {
        // The heap grows in pieces that follow each other in both address spaces.
        Area *last = area_count ? &areas[area_count - 1] : NULL;
        if (last && start == last->start + last->size && bytes == last->live + last->size) {
            last->size += size & ~(BLOCK - 1);
            total += size & ~(BLOCK - 1);
            continue;
        }
        if (area_count == MAX_AREAS) {
            needed = 1;  // reported as samples=0 with all areas in use
            return false;
        }
        areas[area_count++] = (Area){.start = start, .size = size & ~(BLOCK - 1), .live = bytes};
        total += size & ~(BLOCK - 1);
    }
    // The newlib heap has less than 2 MB left in a race: both parts come from the free user memory.
    uint32_t counters;
    uint8_t *copy, *hits;
    for (;;) {
        counters = WRITE_SET_KINDS * (total / BLOCK + MAX_AREAS);
        needed = total + counters;
        copy = block_memory("RacerWriteSet", total + counters);
        if (copy || area_count <= 2) break;
        // Too much: leave out the last area and say so in the report (dropped_bytes).
        total -= areas[--area_count].size;
        dropped += areas[area_count].size;
    }
    if (!copy) return false;
    hits = copy + total;
    memset(hits, 0, counters);
    for (unsigned i = 0; i < area_count; ++i) {
        areas[i].copy = copy;
        copy += areas[i].size;
        for (unsigned kind = 0; kind < WRITE_SET_KINDS; ++kind) {
            areas[i].hits[kind] = hits;
            hits += areas[i].size / BLOCK;
        }
    }
    return true;
}

static void compare(WriteSetKind part)
{
    for (unsigned i = 0; i < area_count; ++i) {
        Area *area = &areas[i];
        for (uint32_t page = 0; page < area->size; page += PAGE) {
            const uint32_t bytes = area->size - page < PAGE ? area->size - page : PAGE;
            if (!memcmp(area->live + page, area->copy + page, bytes)) continue;
            ++changed_pages[part];
            for (uint32_t at = page; at < page + bytes; at += BLOCK) {
                if (!memcmp(area->live + at, area->copy + at, BLOCK)) continue;
                memcpy(area->copy + at, area->live + at, BLOCK);
                if (area->hits[part][at / BLOCK] < UINT8_MAX) ++area->hits[part][at / BLOCK];
                changed_bytes[part] += BLOCK;
            }
        }
    }
}

void write_set_begin(WriteSetKind part, unsigned race_frame)
{
    if (!enabled) return;
    if (!sampling && (part != WRITE_SET_SCENE || race_frame < next_frame || samples >= MAX_SAMPLES)) return;
    const uint64_t began = sceKernelGetSystemTimeWide();
    if (sampling) {
        if (part == current) return;
        compare(current);
        current = part;
        if (part == WRITE_SET_SCENE) {
            // A whole frame is complete.
            sampling = false;
            ++samples;
            next_frame = race_frame + FRAME_STEP;
        }
        cost_us += sceKernelGetSystemTimeWide() - began;
        return;
    }
    if (!area_count && !open_areas()) {
        enabled = false;
        return;
    }
    for (unsigned i = 0; i < area_count; ++i) memcpy(areas[i].copy, areas[i].live, areas[i].size);
    sampling = true;
    current = part;
    cost_us += sceKernelGetSystemTimeWide() - began;
}

void write_set_report(void)
{
    // Printed at the end: lines from the race itself may not survive the report's RAM ring.
    if (!needed) return;
    fprintf(log_file, "write_set_result samples=%u areas=%u memory_bytes=%" PRIu32 " copy=%u last_frame=%u dropped_bytes=%" PRIu32 "\n",
        samples, area_count, needed, area_count && areas[0].copy, next_frame, dropped);
    for (unsigned i = 0; i < area_count; ++i)
        fprintf(log_file, "write_set_area start=%08" PRIx32 " bytes=%" PRIu32 "\n", areas[i].start, areas[i].size);
    if (!samples) return;
    enabled = false;
    for (unsigned kind = 0; kind < WRITE_SET_KINDS; ++kind)
        fprintf(log_file, "write_set_summary part=%s samples=%u bytes_per_frame=%" PRIu64 " pages_per_frame=%u cost_us=%" PRIu64 "\n",
            names[kind], samples, changed_bytes[kind] / samples, changed_pages[kind] / samples, cost_us / samples);
    unsigned lines = 0;
    for (unsigned i = 0; i < area_count; ++i) {
        const Area *area = &areas[i];
        const uint32_t blocks = area->size / BLOCK;
        for (uint32_t at = 0; at < blocks;) {
            const unsigned scene = area->hits[0][at], lists = area->hits[1][at], tick = area->hits[2][at];
            if (!scene && !lists && !tick) {
                ++at;
                continue;
            }
            // Neighbours written by the same parts form one range; the counts are the highest of the range.
            uint32_t end = at;
            unsigned most[WRITE_SET_KINDS] = {0};
            while (end < blocks && !area->hits[0][end] == !scene && !area->hits[1][end] == !lists && !area->hits[2][end] == !tick) {
                for (unsigned kind = 0; kind < WRITE_SET_KINDS; ++kind)
                    if (area->hits[kind][end] > most[kind]) most[kind] = area->hits[kind][end];
                ++end;
            }
            if (lines++ < MAX_LINES)
                fprintf(log_file, "write_set_range start=%08" PRIx32 " bytes=%" PRIu32 " scene=%u lists=%u tick=%u\n",
                    area->start + at * BLOCK, (end - at) * BLOCK, most[0], most[1], most[2]);
            at = end;
        }
    }
    fprintf(log_file, "write_set_ranges=%u printed=%u\n", lines, lines < MAX_LINES ? lines : MAX_LINES);
    samples = 0;
}
