#ifndef VITA_GOG_GPU_TIMING_H
#define VITA_GOG_GPU_TIMING_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

enum { GPU_TIMING_DISPLAY_CAPACITY = 32768 };

bool gpu_timing_configure(FILE *log);
void gpu_timing_start(FILE *log);
bool gpu_timing_no_vblank(void);
void gpu_timing_swap_begin(void);
void gpu_timing_swap_end(void);
bool gpu_timing_memory_every_swap(void);  // marker gpu-memory-every-picture
void gpu_timing_note_memory(uint32_t vram, uint32_t ram);  // CPU0: used bytes, for the lines gpu_swap
void gpu_timing_report(FILE *log);
uint32_t gpu_timing_last_fragment(void);
unsigned gpu_timing_input_frame(void);
bool gpu_timing_capture_active_enabled(void);
void gpu_timing_capture_active(FILE *log, unsigned render_frame, unsigned image);
unsigned gpu_timing_game_frame(void);
unsigned gpu_timing_resolve_input_frame(unsigned frame);
bool gpu_timing_input_scanout(unsigned frame, uint64_t *at_us, int32_t *vcount);
void gpu_timing_jit_load(FILE *log, unsigned load);
void gpu_timing_visible_race(FILE *log, unsigned load, unsigned frame);
uint32_t gpu_timing_completed_fragment(void);

#endif
