#include "guest_pc_profile.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdatomic.h>

#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <unicorn/vita-profile.h>

static struct {
    uint32_t elapsed_us, address;
#if VITA_GOG_BUDGET_PROFILE
    GuestPcDomain domain;
#endif
} samples[8192];
static atomic_uint published;
static atomic_bool stop_requested;
static unsigned reported;
static SceUID thread = -1;
static SceKernelThreadInfo worker_info;
static int worker_info_status;
static uint64_t guest_start;

#if VITA_GOG_BUDGET_PROFILE
static atomic_uint current_domain;

void guest_pc_profile_set_domain(GuestPcDomain domain)
{
    atomic_store_explicit(&current_domain, domain, memory_order_relaxed);
}
#endif

static int sample_guest_pc(SceSize argc, void *args)
{
    (void)argc;
    (void)args;
    worker_info.size = sizeof(worker_info);
    worker_info_status = sceKernelGetThreadInfo(sceKernelGetThreadId(), &worker_info);
    uint32_t random = (uint32_t)sceKernelGetProcessTimeWide();
    for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        random = random * UINT32_C(1664525) + UINT32_C(1013904223);
#if VITA_GOG_BUDGET_PROFILE
        sceKernelDelayThread(3500 + (random >> 19));
#else
        sceKernelDelayThread(26000 + (random >> 17));
#endif
        if (atomic_load_explicit(&stop_requested, memory_order_relaxed)) {
            break;
        }
        samples[i].elapsed_us = (uint32_t)(sceKernelGetProcessTimeWide() - guest_start);
        // The translated ARM block publishes its x86 entry via an aligned word store.
        samples[i].address = __atomic_load_n(&unicorn_vita_guest_pc, __ATOMIC_RELAXED);
#if VITA_GOG_BUDGET_PROFILE
        samples[i].domain = atomic_load_explicit(&current_domain, memory_order_relaxed);
#endif
        atomic_store_explicit(&published, i + 1, memory_order_release);
    }
    return 0;
}

void configure_guest_pc_profile(void)
{
    // 09.02: marker menu-outside also needs the x86 block entries; the JIT emits the store only for blocks translated
    // while this is set, so it is decided before Unicorn opens (race_drive removes the marker later).
    SceIoStat stat;
    unicorn_vita_sample_guest_pc = VITA_GOG_SAMPLE_GUEST_PC
        || sceIoGetstat("ux0:/data/SW_RACER/menu-outside.txt", &stat) >= 0;
}

void start_guest_pc_profile(FILE *log, uint64_t guest_started)
{
    if (!VITA_GOG_SAMPLE_GUEST_PC || !unicorn_vita_sample_guest_pc || thread >= 0) {
        return;
    }
    guest_start = guest_started;
    // CapUnlocker allows the system core to be requested by this worker.
    const int system_core_mask = 0x80000;
    const int priority = sceKernelGetThreadCurrentPriority();
    thread = sceKernelCreateThread("RacerPcSampler", sample_guest_pc, priority, 16 * 1024,
        0, system_core_mask, NULL);
    const int system_core_status = thread < 0 ? thread : 0;
    if (thread < 0) {
        thread = sceKernelCreateThread("RacerPcSampler", sample_guest_pc, priority, 16 * 1024,
            0, SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT, NULL);
    }
    const int status = thread < 0 ? thread : sceKernelStartThread(thread, 0, NULL);
    if (status < 0 && thread >= 0) {
        sceKernelDeleteThread(thread);
        thread = -1;
    }
    fprintf(log, "guest_pc_sampler status=%d cpu3_request_status=%d\n", status, system_core_status);
}

void report_guest_pc_profile(FILE *log)
{
    const unsigned count = atomic_load_explicit(&published, memory_order_acquire);
    if (count != 0 && reported == 0) {
        fprintf(log, "guest_pc_worker thread_info_status=%d cpu=%d affinity=0x%08" PRIx32 "\n",
            worker_info_status, worker_info_status < 0 ? -1 : worker_info.currentCpuId,
            (uint32_t)worker_info.currentCpuAffinityMask);
    }
    while (reported < count) {
        fprintf(log, "guest_pc_sample_us=%" PRIu32 " address=0x%08" PRIx32,
            samples[reported].elapsed_us, samples[reported].address);
#if VITA_GOG_BUDGET_PROFILE
        fprintf(log, " domain=%u", (unsigned)samples[reported].domain);
#endif
        fputc('\n', log);
        ++reported;
    }
}

void stop_guest_pc_profile(FILE *log)
{
    if (thread >= 0) {
        atomic_store_explicit(&stop_requested, true, memory_order_relaxed);
        if (sceKernelWaitThreadEnd(thread, NULL, NULL) >= 0) {
            sceKernelDeleteThread(thread);
            thread = -1;
        }
        report_guest_pc_profile(log);
    }
}
