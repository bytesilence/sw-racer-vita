#include "clip_race_replay.h"

#include "clip_geometry.h"

#include <inttypes.h>
#include <stddef.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <unicorn/x86.h>

enum {
    CLIP_ENTRY = 0x0049c9f0, CLIP_RETURN = 0x0049cd34, FACE_STATUS = 0x00dfaa04,
    COPY_AREA = 0x12000000, COPY_PAGE = 4096, CPU3_AFFINITY = 0x80000,
    MAX_JOBS = 512, MEASURED_FRAMES = 8,
};

typedef struct {
    ClipGeometry input;
    ClipResult original, replay;
} ClipJob;

static ClipJob jobs[MAX_JOBS];
static ClipStreams guest_output;
static FILE *report;
static uint64_t race_start_us, input_us, original_us, original_start_us;
static unsigned frame, accepted, unsupported, unreadable, excess;
static int worker_cpu;
static bool measuring, have_input;

static void on_entry(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!measuring) {
        return;
    }
    have_input = false;
    if (accepted == MAX_JOBS) {
        ++excess;
        return;
    }
    const uint64_t start = sceKernelGetSystemTimeWide();
    ClipJob *job = &jobs[accepted];
    uint32_t esp, args[4];
    uint16_t control, tags;
    ClipStreams input;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPTAG};
    void *values[] = {&esp, &control, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || uc_mem_read(uc, esp, args, sizeof(args)) != UC_ERR_OK
        || uc_mem_read(uc, args[2], &input, sizeof(input)) != UC_ERR_OK) {
        ++unreadable;
        return;
    }
    if ((control & 0x0f00) != 0x0200 || tags != 0xffff || input.count == 0 || input.count > CLIP_INPUT_LIMIT) {
        ++unsupported;
        return;
    }
    if (uc_mem_read(uc, args[1], job->input.plane, sizeof(job->input.plane)) != UC_ERR_OK
        || uc_mem_read(uc, args[3], &guest_output, sizeof(guest_output)) != UC_ERR_OK
        || !clip_read_geometry(uc, NULL, &input, &job->input, NULL)) {
        ++unreadable;
        return;
    }
    have_input = true;
    original_start_us = sceKernelGetSystemTimeWide();
    input_us += original_start_us - start;
}

static void on_return(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!have_input) {
        return;
    }
    have_input = false;
    const uint64_t elapsed = sceKernelGetSystemTimeWide() - original_start_us;
    ClipResult *out = &jobs[accepted].original;
    if (uc_reg_read(uc, UC_X86_REG_EAX, &out->count) != UC_ERR_OK || out->count > CLIP_OUTPUT_LIMIT
        || uc_mem_read(uc, FACE_STATUS, &out->status, sizeof(out->status)) != UC_ERR_OK
        || (out->count != 0 && (
            uc_mem_read(uc, guest_output.xyz, out->xyz, out->count * sizeof(out->xyz[0])) != UC_ERR_OK
            || uc_mem_read(uc, guest_output.uv, out->uv, out->count * sizeof(out->uv[0])) != UC_ERR_OK
            || uc_mem_read(uc, guest_output.light, out->light, out->count * sizeof(out->light[0])) != UC_ERR_OK))) {
        ++unreadable;
        return;
    }
    original_us += elapsed;
    ++accepted;
}

static void replay_jobs(unsigned first, unsigned step)
{
    for (unsigned i = first; i < accepted; i += step) {
        clip_lift(&jobs[i].input, &jobs[i].replay);
    }
}

static int worker_replay(SceSize size, void *args)
{
    (void)size;
    (void)args;
    SceKernelThreadInfo info = {.size = sizeof(info)};
    worker_cpu = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0 ? info.currentCpuId : -1;
    replay_jobs(1, 2);
    return 0;
}

static unsigned compare_results(unsigned pass)
{
    unsigned bad = 0;
    for (unsigned i = 0; i < accepted; ++i) {
        const ClipResult *x86 = &jobs[i].original, *arm = &jobs[i].replay;
        const size_t count = x86->count;
        const bool xyz = memcmp(x86->xyz, arm->xyz, count * sizeof(x86->xyz[0])) == 0;
        const bool uv = memcmp(x86->uv, arm->uv, count * sizeof(x86->uv[0])) == 0;
        const bool light = memcmp(x86->light, arm->light, count * sizeof(x86->light[0])) == 0;
        if (x86->count != arm->count || x86->status != arm->status || !xyz || !uv || !light) {
            if (bad++ == 0) {
                fprintf(report, "clip_race_mismatch frame=%u pass=%u job=%u vertices=%" PRIu32 "/%" PRIu32
                    " status=%" PRIu32 "/%" PRIu32 " xyz=%d uv=%d light=%d\n",
                    frame, pass, i, x86->count, arm->count, x86->status, arm->status, xyz, uv, light);
            }
        }
    }
    return bad;
}

static bool copy_replay_output(uc_engine *uc)
{
    // Model copying the results back across the Unicorn boundary on a separate guest page.
    for (unsigned i = 0; i < accepted; ++i) {
        const ClipResult *out = &jobs[i].replay;
        if (out->count > CLIP_OUTPUT_LIMIT
            || (out->count != 0 && (
                uc_mem_write(uc, COPY_AREA + offsetof(ClipResult, xyz), out->xyz, out->count * sizeof(out->xyz[0])) != UC_ERR_OK
                || uc_mem_write(uc, COPY_AREA + offsetof(ClipResult, uv), out->uv, out->count * sizeof(out->uv[0])) != UC_ERR_OK
                || uc_mem_write(uc, COPY_AREA + offsetof(ClipResult, light), out->light, out->count * sizeof(out->light[0])) != UC_ERR_OK))
            || uc_mem_write(uc, COPY_AREA + offsetof(ClipResult, status), &out->status, sizeof(out->status)) != UC_ERR_OK) {
            return false;
        }
    }
    return true;
}

static bool measure_frame(uc_engine *uc)
{
    for (unsigned i = 0; i < accepted; ++i) {
        memset(&jobs[i].replay, 0xcd, sizeof(jobs[i].replay));
    }
    const uint64_t serial_start = sceKernelGetSystemTimeWide();
    replay_jobs(0, 1);
    const uint64_t serial_us = sceKernelGetSystemTimeWide() - serial_start;
    const unsigned serial_bad = compare_results(1);

    for (unsigned i = 0; i < accepted; ++i) {
        memset(&jobs[i].replay, 0xcd, sizeof(jobs[i].replay));
    }
    worker_cpu = -1;
    const uint64_t parallel_start = sceKernelGetSystemTimeWide();
    SceUID worker = sceKernelCreateThread("RacerClipReplay", worker_replay,
        sceKernelGetThreadCurrentPriority(), 16 * 1024, 0, CPU3_AFFINITY, NULL);
    const int started = worker < 0 ? worker : sceKernelStartThread(worker, 0, NULL);
    int worker_result = -1;
    int joined = started;
    if (started >= 0) {
        replay_jobs(0, 2);
        joined = sceKernelWaitThreadEnd(worker, &worker_result, NULL);
    }
    if (worker >= 0 && (started < 0 || joined >= 0)) {
        sceKernelDeleteThread(worker);
    }
    const uint64_t parallel_us = sceKernelGetSystemTimeWide() - parallel_start;
    const bool worker_ok = joined >= 0 && worker_result == 0 && worker_cpu == 3;
    const unsigned parallel_bad = worker_ok ? compare_results(2) : 0;
    const uint64_t copy_start = sceKernelGetSystemTimeWide();
    const bool copied = worker_ok && copy_replay_output(uc);
    const uint64_t output_us = sceKernelGetSystemTimeWide() - copy_start;

    fprintf(report, "clip_race_frame=%u calls=%u unsupported=%u unreadable=%u excess=%u"
        " x86_us=%" PRIu64 " copy_in_us=%" PRIu64 " serial_us=%" PRIu64 " parallel_us=%" PRIu64
        " copy_out_us=%" PRIu64 " serial_bad=%u parallel_bad=%u worker_cpu=%d worker_ok=%d copied=%d\n",
        frame, accepted, unsupported, unreadable, excess, original_us, input_us, serial_us, parallel_us,
        output_us, serial_bad, parallel_bad, worker_ok ? worker_cpu : -1, worker_ok, copied);
    fflush(report);
    return joined >= 0 || started < 0;
}

bool clip_race_replay_install(uc_engine *uc, FILE *log)
{
    uc_hook entry, exit;
    report = log;
    return uc_mem_map(uc, COPY_AREA, COPY_PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_entry, NULL, CLIP_ENTRY, CLIP_ENTRY) == UC_ERR_OK
        && uc_hook_add(uc, &exit, UC_HOOK_CODE, on_return, NULL, CLIP_RETURN, CLIP_RETURN) == UC_ERR_OK;
}

void clip_race_replay_start(void)
{
    if (race_start_us == 0) {
        race_start_us = sceKernelGetProcessTimeWide();
    }
}

void clip_race_replay_presented(uc_engine *uc)
{
    if (race_start_us == 0 || frame >= MEASURED_FRAMES
        || sceKernelGetProcessTimeWide() - race_start_us < UINT64_C(75000000)) {
        return;
    }
    if (!measuring) {
        measuring = true;
        return;
    }
    ++frame;
    const bool worker_safe = measure_frame(uc);
    if (!worker_safe || frame == MEASURED_FRAMES) {
        measuring = false;
        have_input = false;
        fprintf(report, "clip_race_replay=%s frames=%u\n", worker_safe ? "complete" : "worker_error", frame);
        frame = MEASURED_FRAMES;
        fflush(report);
        return;
    }
    accepted = unsupported = unreadable = excess = 0;
    input_us = original_us = 0;
}
