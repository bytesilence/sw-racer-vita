#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <psp2/kernel/threadmgr.h>
#include <unicorn/unicorn.h>
#include <unicorn/x86.h>

#include "cpu.h"

enum {
    CLIP_ENTRY = 0x0049c9f0, CLIP_GLOBALS = 0x00dfaa04,
    FIXTURE_BASE = 0x12000000, FIXTURE_PAGE = 4096,
    VERTICES = 4, MAX_OUTPUT = 8, CASES = 5, BATCH = 4096, STACK_ARGS = 16,
};

typedef struct {
    float xyz[MAX_OUTPUT][3], uv[MAX_OUTPUT][2], light[MAX_OUTPUT][4];
} ClipOutput;

typedef struct {
    float plane[2];
    uint32_t indices[VERTICES + 1];
    float xyz[VERTICES][3], uv[VERTICES][2], light[VERTICES][4];
    uint32_t input[6], destination[6];
    ClipOutput output;
    uint32_t frame[STACK_ARGS + 4];
} ClipFixture;

typedef struct {
    uint32_t vertices, face_status;
    ClipOutput output;
} ClipResult;

typedef struct {
    unsigned start;
    uint32_t checksum;
    int cpu;
} ClipBatch;

void L_0049C9F0(CPU *cpu, uint32_t scratch[9]);

static void init_fixture(ClipFixture *f, uint32_t address, unsigned kind)
{
    static const float depths[CASES][VERTICES] = {
        {2, 4, 3, 2}, {-2, 0, -1, 0}, {2, 4, 0, -1},
        {1, 4, 1, 0}, {0, 5, 0, 7},
    };
    *f = (ClipFixture){0};
    f->plane[1] = 1.0f;
    f->input[0] = VERTICES;
    for (unsigned i = 0; i < VERTICES; ++i) {
        f->indices[i] = i;
        f->xyz[i][0] = (float)i * 1.25f - 3.0f;
        f->xyz[i][1] = depths[kind][i];
        f->xyz[i][2] = (float)i * 0.5f;
        f->uv[i][0] = (float)i * 0.25f;
        f->uv[i][1] = (float)i * 0.125f;
        for (unsigned channel = 0; channel < 4; ++channel) {
            f->light[i][channel] = (float)(i + channel) * 0.125f;
        }
    }
    f->input[1] = address + offsetof(ClipFixture, indices);
    f->input[2] = f->input[1];
    f->input[3] = address + offsetof(ClipFixture, xyz);
    f->input[4] = address + offsetof(ClipFixture, uv);
    f->input[5] = address + offsetof(ClipFixture, light);
    f->destination[3] = address + offsetof(ClipFixture, output.xyz);
    f->destination[4] = address + offsetof(ClipFixture, output.uv);
    f->destination[5] = address + offsetof(ClipFixture, output.light);
    f->frame[STACK_ARGS + 0] = FIXTURE_BASE + FIXTURE_PAGE - 4;
    f->frame[STACK_ARGS + 1] = address + offsetof(ClipFixture, plane);
    f->frame[STACK_ARGS + 2] = address + offsetof(ClipFixture, input);
    f->frame[STACK_ARGS + 3] = address + offsetof(ClipFixture, destination);
}

static uint32_t lift_clip(ClipFixture *fixture, unsigned kind, uint32_t *face_status)
{
    init_fixture(fixture, (uintptr_t)fixture, kind);
    CPU cpu = {.esp = (uintptr_t)&fixture->frame[STACK_ARGS]};
    uint32_t scratch[9] = {0};
    L_0049C9F0(&cpu, scratch);
    *face_status = scratch[0];
    return cpu.eax;
}

static bool original_clip(uc_engine *uc, unsigned kind, ClipResult *result)
{
    ClipFixture fixture;
    init_fixture(&fixture, FIXTURE_BASE, kind);
    uint32_t sp = FIXTURE_BASE + offsetof(ClipFixture, frame) + STACK_ARGS * sizeof(uint32_t);
    const uint32_t end = fixture.frame[STACK_ARGS];
    uint16_t control = 0x0200, empty = 0xffff, status = 0;
    uint32_t ip, final_sp;
    return uc_mem_write(uc, FIXTURE_BASE, &fixture, sizeof(fixture)) == UC_ERR_OK
        && uc_reg_write(uc, UC_X86_REG_FPCW, &control) == UC_ERR_OK
        && uc_reg_write(uc, UC_X86_REG_FPTAG, &empty) == UC_ERR_OK
        && uc_reg_write(uc, UC_X86_REG_FPSW, &status) == UC_ERR_OK
        && uc_reg_write(uc, UC_X86_REG_ESP, &sp) == UC_ERR_OK
        && uc_emu_start(uc, CLIP_ENTRY, end, 0, 40000) == UC_ERR_OK
        && uc_reg_read(uc, UC_X86_REG_EIP, &ip) == UC_ERR_OK && ip == end
        && uc_reg_read(uc, UC_X86_REG_ESP, &final_sp) == UC_ERR_OK && final_sp == sp + 4
        && uc_reg_read(uc, UC_X86_REG_EAX, &result->vertices) == UC_ERR_OK
        && uc_mem_read(uc, CLIP_GLOBALS, &result->face_status, sizeof(result->face_status)) == UC_ERR_OK
        && uc_mem_read(uc, FIXTURE_BASE + offsetof(ClipFixture, output),
            &result->output, sizeof(result->output)) == UC_ERR_OK;
}

static void run_batch(ClipBatch *batch)
{
    ClipFixture fixture;
    SceKernelThreadInfo info = {.size = sizeof(info)};
    const int info_status = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info);
    batch->cpu = info_status == 0 ? info.currentCpuId : -1;
    uint32_t checksum = 0;
    for (unsigned i = 0; i < BATCH; ++i) {
        uint32_t marker;
        uint32_t vertices = lift_clip(&fixture, (batch->start + i) % CASES, &marker);
        uint32_t output_bits;
        memcpy(&output_bits, &fixture.output.xyz[0][0], sizeof(output_bits));
        checksum = checksum * UINT32_C(16777619) ^ vertices ^ marker ^ output_bits;
    }
    batch->checksum = checksum;
}

static int worker_batch(SceSize size, void *args)
{
    if (size != sizeof(ClipBatch *)) {
        return -1;
    }
    ClipBatch *batch;
    memcpy(&batch, args, sizeof(batch));
    run_batch(batch);
    return 0;
}

static bool benchmark_cpu3(FILE *log)
{
    ClipBatch serial[] = {{.start = 0}, {.start = BATCH}};
    static ClipBatch concurrent[] = {{.start = 0, .cpu = -1}, {.start = BATCH, .cpu = -1}};
    const uint64_t serial_start = sceKernelGetSystemTimeWide();
    run_batch(&serial[0]);
    run_batch(&serial[1]);
    const uint64_t serial_us = sceKernelGetSystemTimeWide() - serial_start;

    const SceUID worker = sceKernelCreateThread("RacerClipWorker", worker_batch,
        sceKernelGetThreadCurrentPriority(), 16 * 1024, 0, 0x80000, NULL);
    if (worker < 0) {
        fprintf(log, "clip_cpu3=unavailable error=0x%08" PRIx32 "\n", (uint32_t)worker);
        return false;
    }
    ClipBatch *arguments = &concurrent[1];
    const uint64_t parallel_start = sceKernelGetSystemTimeWide();
    const int started = sceKernelStartThread(worker, sizeof(arguments), &arguments);
    int finished = started;
    int worker_exit = -1;
    if (started >= 0) {
        run_batch(&concurrent[0]);
        finished = sceKernelWaitThreadEnd(worker, &worker_exit, NULL);
    }
    const uint64_t parallel_us = sceKernelGetSystemTimeWide() - parallel_start;
    if (started < 0 || finished >= 0) {
        sceKernelDeleteThread(worker);
    }
    const bool matches = concurrent[0].checksum == serial[0].checksum
        && concurrent[1].checksum == serial[1].checksum;
    fprintf(log, "clip_parallel cases=%d serial_us=%" PRIu64 " parallel_us=%" PRIu64
        " main_cpu=%d worker_cpu=%d start=%d wait=%d exit=%d matches=%d\n",
        2 * BATCH, serial_us, parallel_us, concurrent[0].cpu, concurrent[1].cpu,
        started, finished, worker_exit, matches);
    return finished >= 0 && worker_exit == 0 && concurrent[1].cpu == 3 && matches;
}

bool run_clip_recomp_test(uc_engine *uc, FILE *log)
{
    if (uc_mem_map(uc, FIXTURE_BASE, FIXTURE_PAGE, UC_PROT_READ | UC_PROT_WRITE) != UC_ERR_OK) {
        fputs("error=clip_fixture_map\n", log);
        return false;
    }
    bool passed = true;
    for (unsigned i = 0; i < CASES; ++i) {
        ClipResult reference = {0};
        ClipFixture fixture;
        uint32_t status;
        const uint32_t vertices = lift_clip(&fixture, i, &status);
        const bool ran = original_clip(uc, i, &reference);
        const bool output_ok = memcmp(&fixture.output, &reference.output, sizeof(fixture.output)) == 0;
        const bool matches = ran && vertices == reference.vertices && status == reference.face_status && output_ok;
        fprintf(log, "clip_verify case=%u result=%s x86_ran=%d output=%d"
            " vertices=%" PRIu32 "/%" PRIu32 " status=%" PRIu32 "/%" PRIu32 "\n",
            i, matches ? "PASS" : "FAIL", ran, output_ok,
            vertices, reference.vertices, status, reference.face_status);
        passed = passed && matches;
    }
    fflush(log);
    return passed && benchmark_cpu3(log);
}
