#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// Point 11, stage B (ENTWURF-PARALLELBILD.md): CPU2's own image of the game's changing memory. While the game thread runs the
// input and tick of frame N+1 on the live memory, CPU2 builds the whole picture of frame N from this image.
//
// Covered: the data section of the game and a window at the start of its heap (objects, nodes, matrices). Fixed track and
// model data behind the window is read live. Pages are 4 KB.
//   tick pages:  written by the game thread; copied live -> image at each handoff
//   scene pages: written by CPU2; the changed words go back to the live memory at the join, unless the tick changed them too
//   local pages: the large arrays the renderer fills anew in each frame; they stay in the image
enum {
    FRAME_IMAGE_DATA_START = 0x004ac000, FRAME_IMAGE_DATA_END = 0x00ed0000,
    FRAME_IMAGE_HEAP_START = 0x61000000, FRAME_IMAGE_HEAP_BYTES = 8 * 1024 * 1024,
    FRAME_IMAGE_DATA_PAGES = (FRAME_IMAGE_DATA_END - FRAME_IMAGE_DATA_START) / 4096,
    FRAME_IMAGE_PAGES = FRAME_IMAGE_DATA_PAGES + FRAME_IMAGE_HEAP_BYTES / 4096,
};

// Set while the game thread's writes are noted.
extern bool frame_image_tracking;

bool frame_image_open(FILE *log);
// Index of the covered page that holds the address, -1 for other memory.
static inline int frame_image_page(uint32_t address)
{
    if (address - FRAME_IMAGE_DATA_START < FRAME_IMAGE_DATA_END - FRAME_IMAGE_DATA_START)
        return (int)((address - FRAME_IMAGE_DATA_START) >> 12);
    if (address - FRAME_IMAGE_HEAP_START < FRAME_IMAGE_HEAP_BYTES)
        return (int)(FRAME_IMAGE_DATA_PAGES + ((address - FRAME_IMAGE_HEAP_START) >> 12));
    return -1;
}

// Image memory of a covered range; NULL if it is not covered or runs past the end of its area. It may be out of date on a closed page:
// CPU2 asks frame_image_closed and frame_image_uncover first (race_tick.c view_image).
void *frame_image_pointer(uint32_t address, size_t bytes);
// 11.54 (point 61, step 4a): pages of the tick CPU2 has not read since the course began are closed: bit 0 of race_native_worker_page sends
// its first read here. A page that stays closed for SLEEP_AFTER pictures and cost a copy in most of them sleeps: the handoff leaves it out,
// its image is out of date.
//   closed, awake:   the image is right, uncover only notes the read; the page never sleeps in this course
//   closed, asleep:  the picture cannot be right any more, all pages wake up at the next handoff
// One bit per page. The bits belong to CPU2 during its picture and to the game thread at the handoff, when CPU2 stands still.
extern uint32_t frame_image_closed_bits[(FRAME_IMAGE_PAGES + 31) / 32];
static inline bool frame_image_closed(uint32_t address, size_t bytes)
{
    const int first = frame_image_page(address), last = frame_image_page(address + (uint32_t)bytes - 1);
    for (int page = first; page >= 0 && page <= last; page = (page | 31) + 1) {
        uint32_t bits = frame_image_closed_bits[page >> 5] >> (page & 31);
        if (page >> 5 == last >> 5) bits &= UINT32_MAX >> (31 - (last - page));
        if (bits) return true;
    }
    return false;
}
bool frame_image_uncover(uint32_t address, size_t bytes);  // false: one of the pages was asleep
// Shrinks the covered range [*lo, *hi] around address so that no closed page lies inside.
void frame_image_open_span(uint32_t address, uint32_t *lo, uint32_t *hi);
uint32_t frame_image_generation(void);
bool frame_image_tracing(void);  // marker frame-image-trace: no range of the image may be resolved ahead
bool frame_image_page_writable(int page);  // scene or local page: CPU2 may write without a note

// Game thread.
void frame_image_enter(void);    // copies everything and starts noting
void frame_image_leave(void);
void frame_image_forget(void);  // the page lists of the last course, only while the image is left    // stops noting; the live memory is complete after the last join
void frame_image_protect(void);  // after the page table of the translations was rebuilt
void frame_image_note_tick(uint32_t address, size_t bytes);
// 11.46: a slow write of the value the memory holds already. True: nothing to write and nothing to note, the page stays closed. scene: CPU2
// on the image, otherwise the game thread on the live memory (only while frame_image_tracking).
bool frame_image_same_value(uint32_t address, const void *in, size_t bytes, bool scene);
void frame_image_serial(bool serial);  // the next writes belong to a picture the game thread builds itself
void frame_image_settle(void);  // before frame_image_handoff
void frame_image_stay_awake(void);    // the next handoff lets no page fall asleep and counts from there (before the start of a race)
void frame_image_open_handoff(void);  // the other cores may copy
bool frame_image_handoff(void);       // copies along and returns when every page is over
bool frame_image_join(void);
void frame_image_report(void);
// 10.35 (menus, race_tick.c menu_image): forget also the data pages the tick wrote (a race after a menu and back), scrub more pages
// in the next pictures after an enter, the time of the last enter, and counters for the reports of one menu page.
void frame_image_forget_all(void);  // only while the image is left
void frame_image_learn(unsigned frames, unsigned pages, unsigned scrub);  // after frame_image_enter, until the next enter
uint64_t frame_image_last_enter_us(void);
typedef struct {
    uint64_t missed, conflicts, enters;
} FrameImageCounters;
void frame_image_counters(FrameImageCounters *out);
unsigned frame_image_recent_conflicts(uint32_t *out, unsigned most);  // the last words both sides wrote, then forgotten

// 11.86: rdModel_AddMeshGroupToScene (0x44ca00) stores two pointers into the matrix ring in every mesh group it visits. They change in
// every picture, and just for them CPU2 saved and compared 20 to 29 pages of the heap (frame_image_heap ring_only=, 11.85). Now it stores
// them in the image and in the live memory at once: both sides hold the same new value, the page stays closed, nothing has to go back.
// Nobody but the scene reads them, and the tick never writes them. Marker group-matrix-old: as until 11.85.
// frame_image_early is on during a race picture of CPU2 (race_tick.c worker_begin_job). store_early returns the words that need the
// ordinary way, bit 0 the first and bit 1 the second one: their page is open already, not covered or out of date.
extern bool frame_image_early;
unsigned frame_image_store_early(uint32_t address, uint32_t first, uint32_t second);

// CPU2.
void frame_image_help_handoff(void);
void frame_image_note_scene(uint32_t address, size_t bytes);
void frame_image_scene_begin(void);
// Marker scene-parallel-check: the same picture twice, the first one is thrown away. begin after frame_image_scene_begin, store after
// the first run (before the page states change), restore instead of frame_image_scene_end, compare after the second run.
bool frame_image_check_open(void);
bool frame_image_check_begin(void);
void frame_image_check_store(void);
void frame_image_check_restore(void);
unsigned frame_image_check_compare(const char *name, unsigned race);  // words and local pages that differ
void frame_image_scene_end(bool complete);  // not complete: nothing of the picture goes back to the game
