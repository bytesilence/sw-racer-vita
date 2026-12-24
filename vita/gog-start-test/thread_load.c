#include "thread_load.h"

#include <inttypes.h>
#include <string.h>

// 18. Dezember 2026 (Punkt 61): which share of a race each thread of the port computes, and on which core. The threads note
// themselves when they are created; race_drive.c takes the run clocks (SceKernelThreadInfo.runClocks, microseconds) when a race
// starts (race_manual_active=1) and reports the difference when it ends, in the normal game as well. One line per thread:
//   thread_load name=… core=… affinity=… run_ms=… share=…   (share: run time / wall time of the race)
enum { THREADS = 24 };
static struct {
    SceUID id;
    char name[24];
    uint64_t clocks;
} threads[THREADS];
static unsigned thread_count;
static uint64_t began;

void thread_load_note(const char *name, SceUID thread)
{
    if (thread < 0) return;
    for (unsigned i = 0; i < thread_count; ++i)
        if (threads[i].id == thread) return;
    if (thread_count == THREADS) return;
    threads[thread_count].id = thread;
    strncpy(threads[thread_count].name, name, sizeof(threads[thread_count].name) - 1);
    ++thread_count;
}

static uint64_t run_clocks(SceUID thread, int *cpu, uint32_t *affinity)
{
    SceKernelThreadInfo info = {.size = sizeof(info)};
    if (sceKernelGetThreadInfo(thread, &info) < 0) return UINT64_MAX;
    if (cpu) *cpu = info.currentCpuId;
    if (affinity) *affinity = (uint32_t)info.currentCpuAffinityMask;
    return info.runClocks;
}

void thread_load_begin(void)
{
    began = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < thread_count; ++i) threads[i].clocks = run_clocks(threads[i].id, NULL, NULL);
}

void thread_load_report(FILE *log)
{
    if (!began || !log) return;
    const uint64_t wall = sceKernelGetSystemTimeWide() - began;
    began = 0;
    if (!wall) return;
    for (unsigned i = 0; i < thread_count; ++i) {
        int cpu = -1;
        uint32_t affinity = 0;
        const uint64_t now = run_clocks(threads[i].id, &cpu, &affinity);
        if (now == UINT64_MAX || threads[i].clocks == UINT64_MAX || now < threads[i].clocks) continue;
        const uint64_t run = now - threads[i].clocks;
        fprintf(log, "thread_load name=%s core=%d affinity=0x%05" PRIx32 " run_ms=%.1f share=%.1f\n", threads[i].name, cpu,
            affinity, (double)run / 1000.0, 100.0 * (double)run / (double)wall);
    }
    fprintf(log, "thread_load_race wall_ms=%.1f threads=%u\n", (double)wall / 1000.0, thread_count);
}
