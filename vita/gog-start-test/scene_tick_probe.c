#include "scene_tick_probe.h"
#include "gog_start.h"

#include <inttypes.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unicorn/x86.h>

enum {
    WORLD_ENTRY = 0x0044db70, WORLD_RETURN = 0x00483b92,
    OPAQUE_COUNT = 0x006930c8, ALPHA_COUNT = 0x00af30d8,
    OPAQUE_CACHE = 0x005330c0, ALPHA_CACHE = 0x006830c8,
    MAX_REGIONS = 256, MAX_SNAPSHOT_BYTES = 64 * 1024 * 1024, X86_INSTRUCTIONS = 5000000,
    REPLAY_TCG_BYTES = 4 * 1024 * 1024,
};

typedef struct {
    uint32_t address, size;
    SceUID block;
    void *memory;
} CloneRegion;

typedef struct {
    unsigned error, pc, host_stop, opaque, alpha, hash;
    uint64_t begin, end;
    int cpu;
} WorldRun;

static FILE *report;
static uc_engine *clone;
static uc_context *original_context;
static CloneRegion regions[MAX_REGIONS];
static unsigned region_count, snapshot_bytes, frame, host_stop;
static WorldRun reference, result;
static SceUID worker = -1, work = -1, done = -1;
static bool configured, tick_ready, tick_active;
static atomic_bool stopping;
static uint64_t scene_begin, scene_elapsed, trial_begin, tick_begin;

static void stop_at_host(uc_engine *uc, uint64_t pc, uint32_t size, void *unused)
{
    (void)size;
    (void)unused;
    host_stop = (uint32_t)pc;
    uc_emu_stop(uc);
}

static void reset_clone(void)
{
    if (original_context) uc_context_free(original_context);
    if (clone) uc_close(clone);
    for (unsigned i = 0; i < region_count; ++i) sceKernelFreeMemBlock(regions[i].block);
    original_context = NULL;
    clone = NULL;
    region_count = snapshot_bytes = 0;
}

static bool make_clone(uc_engine *source)
{
    uc_mem_region *source_regions = NULL;
    uint32_t count;
    if (uc_open(UC_ARCH_X86, UC_MODE_32, &clone) != UC_ERR_OK
        || uc_ctl_set_tcg_buffer_size(clone, (uint32_t)REPLAY_TCG_BYTES) != UC_ERR_OK) return false;
    fprintf(report, "scene_tick_stage frame=%u prepare=tcg cache_bytes=%u\n", frame, REPLAY_TCG_BYTES);
    fflush(report);
    if (uc_context_alloc(source, &original_context) != UC_ERR_OK
        || uc_context_save(source, original_context) != UC_ERR_OK
        || uc_mem_regions(source, &source_regions, &count) != UC_ERR_OK) return false;
    bool okay = true;
    for (unsigned i = 0; i < count && okay; ++i) {
        const uc_mem_region *area = &source_regions[i];
        const uint64_t size = area->end + 1 - area->begin;
        if (!(area->perms & UC_PROT_READ)) continue;
        if (area->begin > UINT32_MAX || region_count == MAX_REGIONS || size > MAX_SNAPSHOT_BYTES - snapshot_bytes) {
            okay = false;
            break;
        }
        const SceUID block = sceKernelAllocMemBlock("RacerSceneProbe", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, NULL);
        if (block < 0) {
            okay = false;
            break;
        }
        CloneRegion *region = &regions[region_count++];
        *region = (CloneRegion){.address = area->begin, .size = size, .block = block};
        okay = sceKernelGetMemBlockBase(block, &region->memory) >= 0
            && uc_mem_map_ptr(clone, region->address, region->size, area->perms, region->memory) == UC_ERR_OK;
        snapshot_bytes += region->size;
    }
    uc_free(source_regions);
    uc_hook hook;
    return okay && uc_hook_add(clone, &hook, UC_HOOK_CODE, stop_at_host, NULL, 0x50000000, 0x5fffffff) == UC_ERR_OK;
}

static bool reset_input(uc_engine *source)
{
    for (unsigned i = 0; i < region_count; ++i) {
        const CloneRegion *region = &regions[i];
        if (uc_mem_read(source, region->address, region->memory, region->size) != UC_ERR_OK) return false;
    }
    // These mapped pages select native hooks in the live engine. The private
    // engine takes their displaced original x86 branches and owns no device.
    for (uint32_t mode = 0x12001000; mode <= 0x1201f000; mode += 0x2000) {
        const uint8_t original = 0;
        if (uc_mem_write(clone, mode, &original, sizeof(original)) != UC_ERR_OK) continue;
    }
    return uc_context_restore(clone, original_context) == UC_ERR_OK;
}

static unsigned hash_faces(uint32_t base, unsigned count, unsigned hash)
{
    uint32_t bytes[16];
    for (unsigned i = 0; i < count; ++i, base += sizeof(bytes)) {
        if (uc_mem_read(clone, base, bytes, sizeof(bytes)) != UC_ERR_OK) return 0;
        for (unsigned j = 0; j < 16; ++j) hash = (hash ^ bytes[j]) * UINT32_C(16777619);
        const unsigned vertices = bytes[2];
        if (vertices < 3 || vertices > 24) return 0;
        static const unsigned widths[] = {3, 2, 4};
        for (unsigned stream = 0; stream < 3; ++stream) {
            uint32_t values[4 * 24];
            const unsigned words = vertices * widths[stream];
            if (uc_mem_read(clone, bytes[4 + stream], values, words * sizeof(*values)) != UC_ERR_OK) return 0;
            for (unsigned j = 0; j < words; ++j) hash = (hash ^ values[j]) * UINT32_C(16777619);
        }
    }
    return hash;
}

static WorldRun run_world(void)
{
    SceKernelThreadInfo info = {.size = sizeof(info)};
    const bool core = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0;
    WorldRun run = {.cpu = core ? info.currentCpuId : -1};
    host_stop = 0;
    run.begin = sceKernelGetSystemTimeWide();
    run.error = uc_emu_start(clone, WORLD_ENTRY, WORLD_RETURN, 0, X86_INSTRUCTIONS);
    run.end = sceKernelGetSystemTimeWide();
    uc_reg_read(clone, UC_X86_REG_EIP, &run.pc);
    run.host_stop = host_stop;
    if (uc_mem_read(clone, OPAQUE_COUNT, &run.opaque, sizeof(run.opaque)) != UC_ERR_OK
        || uc_mem_read(clone, ALPHA_COUNT, &run.alpha, sizeof(run.alpha)) != UC_ERR_OK
        || run.opaque > 1024 || run.alpha > 1024) return run;
    const unsigned hash = hash_faces(OPAQUE_CACHE, run.opaque, UINT32_C(2166136261));
    run.hash = hash ? hash_faces(ALPHA_CACHE, run.alpha, hash) : 0;
    return run;
}

static int world_worker(SceSize size, void *argument)
{
    (void)size;
    (void)argument;
    while (sceKernelWaitSema(work, 1, NULL) >= 0) {
        if (atomic_load_explicit(&stopping, memory_order_acquire)) return 0;
        result = run_world();
        sceKernelSignalSema(done, 1);
    }
    return -1;
}

void scene_tick_probe_configure(FILE *log)
{
    if (!gog_isolated_saves || !gog_headless_benchmark
        || sceIoRemove("ux0:/data/SW_RACER/scene-tick-probe.txt") < 0) return;
    report = log;
    work = sceKernelCreateSema("WorldTickStart", 0, 0, 1, NULL);
    done = sceKernelCreateSema("WorldTickDone", 0, 0, 1, NULL);
    if (work >= 0 && done >= 0) {
        worker = sceKernelCreateThread("RacerWorldReplay", world_worker,
            sceKernelGetThreadCurrentPriority(), 0x20000, 0, 0x40000, NULL);
        if (worker >= 0 && sceKernelStartThread(worker, 0, NULL) < 0) {
            sceKernelDeleteThread(worker);
            worker = -1;
        }
    }
    configured = worker >= 0;
    fprintf(log, "scene_tick_probe=%s world=private_original_x86 tick=live_arm frames=16,80\n",
        configured ? "enabled" : "no_worker");
}

bool scene_tick_probe_wants(unsigned number)
{
    return configured && !clone && number != frame && (number == 16 || number == 80);
}

void scene_tick_probe_capture(uc_engine *source, unsigned number)
{
    frame = number;
    const uint64_t start = sceKernelGetSystemTimeWide();
    if (!make_clone(source) || !reset_input(source)) {
        fprintf(report, "scene_tick_capture frame=%u result=failed regions=%u bytes=%u\n", frame, region_count, snapshot_bytes);
        reset_clone();
        configured = false;
        return;
    }
    const uint64_t first_copy = sceKernelGetSystemTimeWide() - start;
    fprintf(report, "scene_tick_stage frame=%u prepare=mapped bytes=%u regions=%u\n", frame, snapshot_bytes, region_count);
    fflush(report);
    if (sceKernelSignalSema(work, 1) < 0 || sceKernelWaitSema(done, 1, NULL) < 0 || !reset_input(source)) {
        reset_clone();
        configured = false;
        return;
    }
    const uint64_t warmup_us = result.end - result.begin;
    fprintf(report, "scene_tick_stage frame=%u prepare=warm status=%u pc=%08" PRIx32 "\n", frame, result.error, result.pc);
    fflush(report);
    if (sceKernelSignalSema(work, 1) < 0 || sceKernelWaitSema(done, 1, NULL) < 0) {
        reset_clone();
        configured = false;
        return;
    }
    reference = result;
    const uint64_t reset = sceKernelGetSystemTimeWide();
    tick_ready = reset_input(source);
    fprintf(report, "scene_tick_capture frame=%u regions=%u bytes=%u setup_copy_us=%" PRIu64
        " reset_us=%" PRIu64 " warmup_us=%" PRIu64 " serial_us=%" PRIu64
        " cpu=%d status=%u stop=%08" PRIx32 " host=%08" PRIx32 " opaque=%u alpha=%u hash=%08" PRIx32 "\n",
        frame, region_count, snapshot_bytes, first_copy, sceKernelGetSystemTimeWide() - reset, warmup_us,
        reference.end - reference.begin, reference.cpu, reference.error, reference.pc,
        reference.host_stop, reference.opaque, reference.alpha, reference.hash);
    if (!tick_ready) {
        reset_clone();
        configured = false;
    }
    scene_begin = sceKernelGetSystemTimeWide();
}

void scene_tick_probe_scene_end(void)
{
    if (!scene_begin) return;
    scene_elapsed = sceKernelGetSystemTimeWide() - scene_begin;
    scene_begin = 0;
}

void scene_tick_probe_tick(bool enter)
{
    if (enter) {
        if (!tick_ready) return;
        tick_ready = false;
        trial_begin = sceKernelGetSystemTimeWide();
        tick_active = sceKernelSignalSema(work, 1) >= 0;
        tick_begin = sceKernelGetSystemTimeWide();
        return;
    }
    if (!tick_active) return;
    const uint64_t tick_end = sceKernelGetSystemTimeWide();
    const bool finished = sceKernelWaitSema(done, 1, NULL) >= 0;
    const uint64_t joined = sceKernelGetSystemTimeWide();
    tick_active = false;
    if (finished) {
        const uint64_t overlap_begin = tick_begin > result.begin ? tick_begin : result.begin;
        const uint64_t overlap_end = tick_end < result.end ? tick_end : result.end;
        const bool complete = !reference.error && !result.error && reference.pc == WORLD_RETURN
            && result.pc == WORLD_RETURN && !reference.host_stop && !result.host_stop;
        SceKernelThreadInfo info = {.size = sizeof(info)};
        const bool core = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0;
        fprintf(report, "scene_tick_parallel frame=%u completed_scene=%u identical=%u cpu=%d tick_cpu=%d"
            " serial_scene_us=%" PRIu64 " parallel_scene_us=%" PRIu64 " live_scene_us=%" PRIu64
            " live_tick_us=%" PRIu64 " overlap_us=%" PRIu64 " late_wait_us=%" PRIu64 " elapsed_us=%" PRIu64
            " status=%u stop=%08" PRIx32 " host=%08" PRIx32 " opaque=%u alpha=%u hash=%08" PRIx32 "\n",
            frame, complete, reference.pc == result.pc && reference.host_stop == result.host_stop
                && reference.hash && reference.hash == result.hash && reference.opaque == result.opaque
                && reference.alpha == result.alpha,
            result.cpu, core ? info.currentCpuId : -1,
            reference.end - reference.begin, result.end - result.begin, scene_elapsed,
            tick_end - tick_begin, overlap_end > overlap_begin ? overlap_end - overlap_begin : 0,
            joined - tick_end, joined - trial_begin,
            result.error, result.pc, result.host_stop, result.opaque, result.alpha, result.hash);
    }
    reset_clone();
}

void scene_tick_probe_close(void)
{
    if (worker >= 0) {
        atomic_store_explicit(&stopping, true, memory_order_release);
        sceKernelSignalSema(work, 1);
        sceKernelWaitThreadEnd(worker, NULL, NULL);
        sceKernelDeleteThread(worker);
    }
    reset_clone();
    if (work >= 0) sceKernelDeleteSema(work);
    if (done >= 0) sceKernelDeleteSema(done);
}
