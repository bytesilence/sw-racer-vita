#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>

void scene_tick_probe_configure(FILE *log);
bool scene_tick_probe_wants(unsigned frame);
void scene_tick_probe_capture(uc_engine *source, unsigned frame);
void scene_tick_probe_scene_end(void);
void scene_tick_probe_tick(bool enter);
void scene_tick_probe_close(void);
