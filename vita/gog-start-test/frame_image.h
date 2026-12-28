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

// Image memory of a covered range; NULL if it is not covered or runs past the end of its area.
void *frame_image_pointer(uint32_t address, size_t bytes);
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
