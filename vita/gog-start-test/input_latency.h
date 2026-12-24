#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <psp2/ctrl.h>
#include <unicorn/unicorn.h>

void input_latency_sample(const SceCtrlData *pad, uint32_t now_ms);
void input_latency_present(uc_engine *uc, int32_t screen, uint32_t pod);
void input_latency_drain(FILE *log);
void input_latency_benchmark(FILE *log, unsigned frame, bool immediate);
