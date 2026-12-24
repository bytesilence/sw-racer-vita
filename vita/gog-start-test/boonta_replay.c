#include "boonta_replay.h"

#include <inttypes.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { PAGE = 4096, FRAMES = 8, MAX_BLOCKS = 62, BLOCK_SIZE = 1024 * 1024 };

typedef struct {
    uint32_t address;
    const uint8_t *state[FRAMES];
    bool written;
} ReplayPage;

typedef struct {
    SceUID uid;
    uint8_t *memory;
} ReplayBlock;

static FILE *report;
static ReplayPage *pages;
static uc_context *contexts[FRAMES];
static ReplayBlock blocks[MAX_BLOCKS];
static unsigned first, recorded, page_count, used_pages, block_count;
static unsigned target_count, targets[FRAMES];
static bool sparse;
static unsigned previous = FRAMES;
static uint8_t scratch[PAGE];

bool boonta_replay_begin(FILE *log, unsigned first_frame)
{
    if (!first_frame || report) return false;
    report = log;
    first = first_frame;
    target_count = FRAMES;
    for (unsigned i = 0; i < target_count; ++i) targets[i] = first + i;
    fprintf(report, "boonta_record first=%u count=%u source=pre_viewport_guest_pages\n", first, FRAMES);
    return true;
}

bool boonta_replay_begin_sparse(FILE *log, unsigned count)
{
    if (!count || count > FRAMES || report) return false;
    report = log;
    sparse = true;
    target_count = count;
    fprintf(report, "boonta_record_sparse count=%u source=pre_viewport_guest_pages\n", count);
    return true;
}

bool boonta_replay_select(unsigned frame)
{
    if (!sparse || !frame || recorded == target_count || targets[recorded]
        || (recorded && frame <= targets[recorded - 1])) return false;
    targets[recorded] = frame;
    return true;
}

static unsigned frame_index(unsigned frame)
{
    for (unsigned i = 0; i < target_count; ++i) if (frame && targets[i] == frame) return i;
    return FRAMES;
}

static bool enumerate(uc_engine *uc)
{
    uc_mem_region *regions;
    uint32_t count;
    if (uc_mem_regions(uc, &regions, &count) != UC_ERR_OK) return false;
    uint64_t total = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if ((regions[i].perms & (UC_PROT_READ | UC_PROT_WRITE)) != (UC_PROT_READ | UC_PROT_WRITE)) continue;
        if (regions[i].begin % PAGE || (regions[i].end + 1) % PAGE || regions[i].end > UINT32_MAX) {
            uc_free(regions);
            return false;
        }
        total += (regions[i].end - regions[i].begin + 1) / PAGE;
    }
    if (!total || total > (uint64_t)MAX_BLOCKS * BLOCK_SIZE / PAGE) {
        fprintf(report, "boonta_record_error=page_limit pages=%" PRIu64 "\n", total);
        uc_free(regions);
        return false;
    }
    pages = calloc(total, sizeof(*pages));
    if (!pages) {
        uc_free(regions);
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if ((regions[i].perms & (UC_PROT_READ | UC_PROT_WRITE)) != (UC_PROT_READ | UC_PROT_WRITE)) continue;
        for (uint64_t address = regions[i].begin; address <= regions[i].end; address += PAGE) {
            pages[page_count++].address = (uint32_t)address;
        }
    }
    uc_free(regions);
    fprintf(report, "boonta_record_pages count=%u bytes=%u\n", page_count, page_count * PAGE);
    return true;
}

static uint8_t *allocate_page(void)
{
    const unsigned block = used_pages / (BLOCK_SIZE / PAGE);
    const unsigned offset = (used_pages % (BLOCK_SIZE / PAGE)) * PAGE;
    if (block == MAX_BLOCKS) return NULL;
    if (block == block_count) {
        const SceUID uid = sceKernelAllocMemBlock("BoontaReplay", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, BLOCK_SIZE, NULL);
        if (uid < 0) return NULL;
        void *memory;
        if (sceKernelGetMemBlockBase(uid, &memory) < 0) {
            sceKernelFreeMemBlock(uid);
            return NULL;
        }
        blocks[block_count++] = (ReplayBlock){uid, memory};
    }
    ++used_pages;
    return blocks[block].memory + offset;
}

bool boonta_replay_selected(unsigned frame)
{
    return frame_index(frame) != FRAMES;
}

bool boonta_replay_before(uc_engine *uc, unsigned frame)
{
    if (!boonta_replay_selected(frame)) return true;
    const unsigned index = frame_index(frame);
    if (index != recorded || (!page_count && !enumerate(uc))) return false;
    enum { OPAQUE_FACE_COUNT = 0x006930c8, ALPHA_FACE_COUNT = 0x00af30d8 };
    uint32_t opaque, alpha;
    if (uc_mem_read(uc, OPAQUE_FACE_COUNT, &opaque, sizeof(opaque)) != UC_ERR_OK
        || uc_mem_read(uc, ALPHA_FACE_COUNT, &alpha, sizeof(alpha)) != UC_ERR_OK) return false;
    fprintf(report, "boonta_record_input frame=%u opaque_faces=%" PRIu32 " alpha_faces=%" PRIu32 "\n",
        frame, opaque, alpha);
    const uint64_t began = sceKernelGetSystemTimeWide();
    if (uc_context_alloc(uc, &contexts[index]) != UC_ERR_OK || uc_context_save(uc, contexts[index]) != UC_ERR_OK) return false;
    const unsigned before = used_pages;
    for (unsigned i = 0; i < page_count; ++i) {
        ReplayPage *page = &pages[i];
        if (uc_mem_read(uc, page->address, scratch, sizeof(scratch)) != UC_ERR_OK) return false;
        if (index && !memcmp(page->state[index - 1], scratch, PAGE)) {
            page->state[index] = page->state[index - 1];
        } else {
            uint8_t *stored = allocate_page();
            if (!stored) {
                fprintf(report, "boonta_record_error=allocation frame=%u pages=%u\n", frame, used_pages);
                return false;
            }
            memcpy(stored, scratch, PAGE);
            page->state[index] = stored;
        }
    }
    fprintf(report, "boonta_record_frame=%u new_pages=%u bytes=%u capture_us=%" PRIu64 "\n",
        frame, used_pages - before, (used_pages - before) * PAGE, sceKernelGetSystemTimeWide() - began);
    return true;
}

bool boonta_replay_after(uc_engine *uc, unsigned frame)
{
    if (!boonta_replay_selected(frame)) return true;
    const unsigned index = frame_index(frame);
    if (index != recorded) return false;
    unsigned newly_written = 0;
    for (unsigned i = 0; i < page_count; ++i) {
        ReplayPage *page = &pages[i];
        if (page->written) continue;
        if (uc_mem_read(uc, page->address, scratch, sizeof(scratch)) != UC_ERR_OK) return false;
        if (memcmp(page->state[index], scratch, PAGE)) {
            page->written = true;
            ++newly_written;
        }
    }
    ++recorded;
    fprintf(report, "boonta_record_write_set frame=%u new_written_pages=%u\n", frame, newly_written);
    return true;
}

unsigned boonta_replay_reference_image(unsigned frame)
{
    return boonta_replay_selected(frame) ? 5000 + frame : 0;
}

unsigned boonta_replay_frames(void)
{
    return recorded == target_count ? recorded : 0;
}

unsigned boonta_replay_frame(unsigned index)
{
    return targets[index];
}

bool boonta_replay_restore(uc_engine *uc, unsigned index)
{
    if (recorded != target_count || index >= recorded) return false;
    const uint64_t began = sceKernelGetSystemTimeWide();
    unsigned restored = 0;
    for (unsigned i = 0; i < page_count; ++i) {
        const ReplayPage *page = &pages[i];
        if (previous != FRAMES && !page->written && page->state[index] == page->state[previous]) continue;
        if (uc_mem_write(uc, page->address, page->state[index], PAGE) != UC_ERR_OK) return false;
        ++restored;
    }
    previous = index;
    fprintf(report, "boonta_restore frame=%u pages=%u bytes=%u restore_us=%" PRIu64 "\n",
        targets[index], restored, restored * PAGE, sceKernelGetSystemTimeWide() - began);
    return uc_context_restore(uc, contexts[index]) == UC_ERR_OK;
}

void boonta_replay_close(void)
{
    if (!report) return;
    fprintf(report, "boonta_record_storage frames=%u input_bytes=%u allocated_bytes=%u metadata_bytes=%u\n",
        recorded, used_pages * PAGE, block_count * BLOCK_SIZE, (unsigned)(page_count * sizeof(*pages)));
    for (unsigned i = 0; i < FRAMES; ++i) if (contexts[i]) uc_context_free(contexts[i]);
    for (unsigned i = 0; i < block_count; ++i) sceKernelFreeMemBlock(blocks[i].uid);
    free(pages);
    report = NULL;
}
