#include "light_replay.h"

#include "light_geometry.h"

#include <inttypes.h>
#include <string.h>

#include <psp2/kernel/threadmgr.h>
#include <unicorn/x86.h>

enum {
    COPY_AREA = 0x12004000, CPU3_MASK = 0x80000, MEASURED_FRAMES = 8,
#if VITA_GOG_LIGHT_FULL_FRAME
    MAX_MESHES = 384, MIN_VERTICES = 1,
#else
    MAX_MESHES = 48, MIN_VERTICES = 8,
#endif
};

static LightMesh meshes[MAX_MESHES];
static ClipImage image;
static FILE *report;
static LightCall pending_call;
static uint64_t copy_us, x86_us, original_started;
static unsigned frame, accepted, skipped, excess, vertices;
static int worker_cpu;
static bool collecting, pending;

static void on_entry(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!collecting) {
        return;
    }
    pending = false;
    if (accepted == MAX_MESHES) {
        ++excess;
        return;
    }
    const uint64_t start = sceKernelGetSystemTimeWide();
    uint32_t sp;
    uint16_t control, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPTAG};
    void *values[] = {&sp, &control, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff
        || uc_mem_read(uc, sp, &pending_call, sizeof(pending_call)) != UC_ERR_OK || pending_call.count < MIN_VERTICES
        || !light_read_mesh(uc, &image, &pending_call, &meshes[accepted])) {
        ++skipped;
        return;
    }
    pending = true;
    original_started = sceKernelGetSystemTimeWide();
    copy_us += original_started - start;
}

static void on_return(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!pending) {
        return;
    }
    pending = false;
    const uint64_t elapsed = sceKernelGetSystemTimeWide() - original_started;
    LightMesh *mesh = &meshes[accepted];
    if (!clip_read_guest(uc, &image, pending_call.out, mesh->original, mesh->count * sizeof(mesh->original[0]))) {
        ++skipped;
        return;
    }
    x86_us += elapsed;
    vertices += mesh->count;
    ++accepted;
}

static void render_subset(unsigned owner)
{
    for (unsigned i = 0; i < accepted; ++i) {
        if (meshes[i].owner == owner) {
            light_render_mesh(&meshes[i], 0);
        }
    }
}

static int worker_render(SceSize size, void *args)
{
    (void)size;
    (void)args;
    SceKernelThreadInfo info = {.size = sizeof(info)};
    worker_cpu = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0 ? info.currentCpuId : -1;
    render_subset(1);
    return 0;
}

static unsigned compare_meshes(void)
{
    unsigned mismatches = 0;
    for (unsigned i = 0; i < accepted; ++i) {
        const LightMesh *mesh = &meshes[i];
        if (memcmp(mesh->original, mesh->native, mesh->count * sizeof(mesh->original[0])) != 0) {
            ++mismatches;
        }
    }
    return mismatches;
}

static bool measure(uc_engine *uc)
{
    const uint64_t serial_start = sceKernelGetSystemTimeWide();
    for (unsigned i = 0; i < accepted; ++i) {
        light_render_mesh(&meshes[i], 0);
    }
    const uint64_t serial_us = sceKernelGetSystemTimeWide() - serial_start;
    const unsigned serial_bad = compare_meshes();

    unsigned work[2] = {0};
    for (unsigned i = 0; i < accepted; ++i) {
        LightMesh *mesh = &meshes[i];
        mesh->owner = work[0] > work[1];
        work[mesh->owner] += mesh->count * mesh->light_count;
        memset(mesh->native, 0xcd, mesh->count * sizeof(mesh->native[0]));
    }
    worker_cpu = -1;
    const uint64_t parallel_start = sceKernelGetSystemTimeWide();
    const SceUID worker = sceKernelCreateThread("RacerLightReplay", worker_render,
        sceKernelGetThreadCurrentPriority(), 16 * 1024, 0, CPU3_MASK, NULL);
    const int started = worker < 0 ? worker : sceKernelStartThread(worker, 0, NULL);
    int stopped = started, exit_status = -1;
    if (started >= 0) {
        render_subset(0);
        stopped = sceKernelWaitThreadEnd(worker, &exit_status, NULL);
    }
    if (worker >= 0 && (started < 0 || stopped >= 0)) {
        sceKernelDeleteThread(worker);
    }
    const uint64_t parallel_us = sceKernelGetSystemTimeWide() - parallel_start;
    const bool worker_ok = stopped >= 0 && exit_status == 0 && worker_cpu == 3;
    const unsigned parallel_bad = worker_ok ? compare_meshes() : 0;
    const uint64_t output_start = sceKernelGetSystemTimeWide();
    bool output_ok = worker_ok;
    for (unsigned i = 0; output_ok && i < accepted; ++i) {
        const LightMesh *mesh = &meshes[i];
        output_ok = uc_mem_write(uc, COPY_AREA, mesh->native, mesh->count * sizeof(mesh->native[0])) == UC_ERR_OK;
    }
    const uint64_t output_us = sceKernelGetSystemTimeWide() - output_start;
    fprintf(report, "light_replay_frame=%u meshes=%u vertices=%u skipped=%u excess=%u"
        " x86_us=%" PRIu64 " copy_in_us=%" PRIu64 " copy_out_us=%" PRIu64
        " serial_us=%" PRIu64 " parallel_us=%" PRIu64 " serial_bad=%u parallel_bad=%u"
        " worker_cpu=%d worker_result=%d copied=%d work=%u/%u\n",
        frame, accepted, vertices, skipped, excess, x86_us, copy_us, output_us, serial_us, parallel_us,
        serial_bad, parallel_bad, worker_ok ? worker_cpu : -1, stopped, output_ok, work[0], work[1]);
    fflush(report);
    return stopped >= 0 || started < 0;
}

bool light_replay_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    image = mapped_image;
    report = log;
    uc_hook entry, exit;
    return uc_mem_map(uc, COPY_AREA, sizeof(meshes[0].native), UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_entry, NULL, LIGHT_ENTRY, LIGHT_ENTRY) == UC_ERR_OK
        && uc_hook_add(uc, &exit, UC_HOOK_CODE, on_return, NULL, LIGHT_RETURN, LIGHT_RETURN) == UC_ERR_OK;
}

void light_replay_present(uc_engine *uc, bool driving)
{
    if (!driving || frame == MEASURED_FRAMES) {
        return;
    }
    if (!collecting) {
        collecting = true;
        return;
    }
    ++frame;
    const bool safe = measure(uc);
    if (!safe || frame == MEASURED_FRAMES) {
        collecting = false;
        frame = MEASURED_FRAMES;
        fprintf(report, "light_replay_result=%s\n", safe ? "complete" : "worker_error");
        fflush(report);
    }
    accepted = skipped = excess = vertices = 0;
    copy_us = x86_us = 0;
}
