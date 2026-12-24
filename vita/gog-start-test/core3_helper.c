#include "core3_helper.h"
#include "frame_image.h"
#include "thread_load.h"
#include "world_renderer.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <psp2/kernel/threadmgr.h>

// 18. Dezember 2026 (Punkt 61): see core3_helper.h. The helper sleeps on a semaphore; core3_helper_wake sets the work bits and
// signals it. Signals while it works only make it look once more. Priority 0x10000109: below RacerRender (0x10000108) where it
// has to share core 0, above the report writer (0x10000110) on core 3.
enum { CORE3_MASK = 0x80000, CORE0_MASK = 0x10000, HELPER_PRIORITY = 0x10000109, HELPER_STACK = 16 * 1024 };

static SceUID helper = -1, wake = -1;
static atomic_uint pending;
static atomic_bool stopping;
static int helper_core = -1;
static unsigned requested_mask;
static atomic_uint wakes, pod_light_rounds, handoff_rounds;

static int helper_main(SceSize size, void *unused)
{
    (void)size;
    (void)unused;
    SceKernelThreadInfo info = {.size = sizeof(info)};
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0) helper_core = info.currentCpuId;
    while (sceKernelWaitSema(wake, 1, NULL) >= 0) {
        if (atomic_load_explicit(&stopping, memory_order_acquire)) break;
        atomic_fetch_add_explicit(&wakes, 1, memory_order_relaxed);
        for (;;) {
            const unsigned work = atomic_exchange_explicit(&pending, 0, memory_order_acq_rel);
            if (!work) break;
            if (work & CORE3_HELPER_HANDOFF) {
                frame_image_help_handoff();
                atomic_fetch_add_explicit(&handoff_rounds, 1, memory_order_relaxed);
            }
            if (work & CORE3_HELPER_POD_LIGHT) {
                world_renderer_pod_light_help();
                atomic_fetch_add_explicit(&pod_light_rounds, 1, memory_order_relaxed);
            }
        }
    }
    return 0;
}

bool core3_helper_start(FILE *log)
{
    if (helper >= 0) return true;
    // The semaphore counts every wake; its limit only has to stay out of reach.
    wake = sceKernelCreateSema("RacerHelperWake", 0, 0, 1 << 20, NULL);
    if (wake < 0) {
        if (log) fprintf(log, "core3_helper status=no_semaphore error=%08x\n", (unsigned)wake);
        return false;
    }
    requested_mask = CORE3_MASK;
    helper = sceKernelCreateThread("RacerHelper", helper_main, HELPER_PRIORITY, HELPER_STACK, 0, CORE3_MASK, NULL);
    const int core3_status = helper < 0 ? helper : 0;
    if (helper < 0) {
        requested_mask = CORE0_MASK;
        helper = sceKernelCreateThread("RacerHelper", helper_main, HELPER_PRIORITY, HELPER_STACK, 0, CORE0_MASK, NULL);
    }
    const int status = helper < 0 ? helper : sceKernelStartThread(helper, 0, NULL);
    if (status < 0) {
        if (helper >= 0) sceKernelDeleteThread(helper);
        sceKernelDeleteSema(wake);
        helper = wake = -1;
    } else {
        thread_load_note("RacerHelper", helper);
    }
    if (log) fprintf(log, "core3_helper status=%d core3_request=%d mask=0x%05x priority=0x%08x\n", status, core3_status,
        requested_mask, HELPER_PRIORITY);
    return helper >= 0;
}

bool core3_helper_running(void)
{
    return helper >= 0;
}

int core3_helper_core(void)
{
    return helper >= 0 ? (requested_mask == CORE3_MASK ? 3 : 0) : -1;
}

void core3_helper_wake(unsigned work)
{
    if (helper < 0 || !work) return;
    atomic_fetch_or_explicit(&pending, work, memory_order_release);
    sceKernelSignalSema(wake, 1);
}

void core3_helper_report(FILE *log)
{
    if (!log || helper < 0) return;
    fprintf(log, "core3_helper_use core=%d first_cpu=%d wakes=%u pod_light_rounds=%u handoff_rounds=%u\n", core3_helper_core(),
        helper_core, atomic_load(&wakes), atomic_load(&pod_light_rounds), atomic_load(&handoff_rounds));
}
