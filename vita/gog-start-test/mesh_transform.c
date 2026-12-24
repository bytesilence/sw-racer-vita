#include "mesh_transform.h"
#include "stat_clock.h"
#if VITA_GOG_RACE_PLAY
#include "race_tick.h"
#endif
#if VITA_GOG_MESH_GROUP_WORKER
#include "mesh_face_batch.h"
#endif

#include <string.h>
#include <unicorn/x86.h>
#if VITA_GOG_WORLD_PROFILE || VITA_GOG_MESH_TRANSFORM_RANGE
#include <inttypes.h>
#endif
#if VITA_GOG_WORLD_PROFILE
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#endif

#include "cpu.h"

enum {
    MULTIPLY = 0x00492b70, DESTINATION = 0x00debce8,
    STACK_BEGIN = 0x1ff10000, STACK_END = 0x20010000,
    DATA_BEGIN = 0x004b2000, DATA_END = 0x00ecd61c,
    GATE_CODE = 0x1200c000, GATE_MODE = 0x1200d000, GATE_STRIDE = 32, PAGE = 4096,
    COEFFICIENTS = 12, MAX_POINTS = 2048, VALIDATION_CALLS = 128,
};

static const struct {uint32_t multiply_call, transform_return;} sites[] = {
    {0x0048f2a4, 0x0048f2bc}, {0x0048f2d8, 0x0048f2f0},
};

typedef struct {
    uint32_t return_to, result, camera, model;
} MatrixArgs;

typedef struct {
    unsigned checked;
    bool failed;
} Validation;

static FILE *report;
static ClipImage image, writable_data;
static MatrixArgs guest;
static float camera[COEFFICIENTS], model[COEFFICIENTS], composed[COEFFICIENTS];
static float source[MAX_POINTS][3], transformed[MAX_POINTS][3];
static void *output;
static uint32_t stack, vertices, input_end, output_end;
static size_t bytes;
static uint16_t expected_status;
static uint8_t gate_mode;
static Validation validation[sizeof(sites) / sizeof(sites[0])], *pending;
#if VITA_GOG_MESH_TRANSFORM_RANGE
static Validation wide_validation[sizeof(sites) / sizeof(sites[0])];
static bool wide_input;
static unsigned wide_native, wide_points, input_reads_failed, range_rejected, reported_inputs;
#endif
#if VITA_GOG_RACE_PLAY
static bool affine_mismatch[2];
static unsigned affine_verified[2], affine_calls, affine_wide_calls, affine_points;
#endif
static unsigned native_calls, fallback, native_points, max_points;
static bool race, hangar;

void L_00492B70(CPU *cpu);
void L_00493270(CPU *cpu);

void mesh_transform_matrix(float result[COEFFICIENTS], const float camera_matrix[COEFFICIENTS],
    const float model_matrix[COEFFICIENTS])
{
    uint32_t args[] = {0, 0, (uintptr_t)result, (uintptr_t)camera_matrix, (uintptr_t)model_matrix};
    CPU cpu = {.esp = (uintptr_t)&args[1]};
    L_00492B70(&cpu);
}

void mesh_transform_points(float matrix[COEFFICIENTS], const float (*points)[3], float (*result)[3], unsigned count)
{
    uint32_t args[] = {0, 0, (uintptr_t)matrix, (uintptr_t)points, (uintptr_t)result, count};
    CPU cpu = {.esp = (uintptr_t)&args[1]};
    L_00493270(&cpu);
}

#if VITA_GOG_RACE_PLAY
// GOG uses x87 double precision here. Keep the summation order of each output.
void mesh_transform_matrix_private(float out[12], const float m[12], const float b[12])
{
    out[0] = (float)(((double)b[0] * m[0] + (double)b[1] * m[3]) + (double)b[2] * m[6]);
    out[1] = (float)(((double)m[1] * b[0] + (double)m[7] * b[2]) + (double)m[4] * b[1]);
    out[2] = (float)(((double)m[2] * b[0] + (double)m[8] * b[2]) + (double)m[5] * b[1]);
    out[3] = (float)(((double)b[3] * m[0] + (double)b[5] * m[6]) + (double)b[4] * m[3]);
    out[4] = (float)(((double)b[4] * m[4] + (double)b[5] * m[7]) + (double)b[3] * m[1]);
    out[5] = (float)(((double)b[5] * m[8] + (double)m[5] * b[4]) + (double)b[3] * m[2]);
    out[6] = (float)(((double)b[6] * m[0] + (double)b[7] * m[3]) + (double)b[8] * m[6]);
    out[7] = (float)(((double)b[6] * m[1] + (double)b[7] * m[4]) + (double)b[8] * m[7]);
    out[8] = (float)(((double)b[8] * m[8] + (double)b[6] * m[2]) + (double)b[7] * m[5]);
    out[9] = (float)((((double)b[9] * m[0] + (double)b[10] * m[3]) + (double)b[11] * m[6]) + m[9]);
    out[10] = (float)((((double)b[9] * m[1] + (double)b[11] * m[7]) + (double)b[10] * m[4]) + m[10]);
    out[11] = (float)((((double)b[10] * m[5] + (double)b[9] * m[2]) + (double)b[11] * m[8]) + m[11]);
}

static void affine_vertices(const float m[12], const float (*points)[3], float (*out)[3], unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        const double x = points[i][0], y = points[i][1], z = points[i][2];
        out[i][0] = (float)(((m[3] * y + m[6] * z) + x * m[0]) + m[9]);
        out[i][1] = (float)(((m[1] * x + m[4] * y) + m[7] * z) + m[10]);
        out[i][2] = (float)(((m[2] * x + m[5] * y) + m[8] * z) + m[11]);
    }
}

void mesh_transform_native_kernel(float matrix[12], const float camera_matrix[12], const float model_matrix[12],
    const float (*points)[3], float (*result)[3], unsigned count)
{
    mesh_transform_matrix_private(matrix, camera_matrix, model_matrix);
    affine_vertices(matrix, points, result, count);
}

static void transform_affine(bool wide)
{
    enum { CHECK_MESHES = 128 };
    const bool check = affine_verified[wide] < CHECK_MESHES;
    uint32_t before = 0;
    if (wide && check) __asm__ volatile("vmrs %0, fpscr" : "=r"(before));
    mesh_transform_matrix_private(composed, camera, model);
    affine_vertices(composed, source, transformed, vertices);
    if (check) {
        float reference_matrix[12];
        static float reference_points[MAX_POINTS][3];
        uint32_t direct_status = 0, reference_status = 0;
        if (wide) {
            __asm__ volatile("vmrs %0, fpscr" : "=r"(direct_status));
            __asm__ volatile("vmsr fpscr, %0" : : "r"(before) : "memory");
        }
        mesh_transform_matrix(reference_matrix, camera, model);
        mesh_transform_points(reference_matrix, source, reference_points, vertices);
        if (wide) __asm__ volatile("vmrs %0, fpscr" : "=r"(reference_status));
        affine_mismatch[wide] = ((direct_status ^ reference_status) & UINT32_C(0x8f)) != 0
            || memcmp(composed, reference_matrix, sizeof(composed)) != 0
            || memcmp(transformed, reference_points, bytes) != 0;
        if (affine_mismatch[wide] || ++affine_verified[wide] == CHECK_MESHES) {
            fprintf(report, "native_affine_verify=%s meshes=%u wide=%u\n",
                affine_mismatch[wide] ? "FAIL" : "PASS", affine_verified[wide], wide);
        }
        if (affine_mismatch[wide]) {
            memcpy(composed, reference_matrix, sizeof(composed));
            memcpy(transformed, reference_points, bytes);
            return;
        }
    }
    ++affine_calls;
    affine_wide_calls += wide;
    affine_points += vertices;
}
#endif

#if VITA_GOG_WORLD_PROFILE
enum { REPLAY_JOBS = 512, REPLAY_POINTS = 8192, REPLAY_FINAL_FRAME = 48, CPU3_MASK = 0x80000 };
static const unsigned replay_frames[] = {8, 16, 24, 40};

typedef struct {
    float matrix[COEFFICIENTS];
    unsigned offset, count, lane;
} TransformJob;

typedef struct {
    TransformJob jobs[REPLAY_JOBS];
    float input[REPLAY_POINTS][3], expected[REPLAY_POINTS][3];
    unsigned jobs_used, points_used, excess;
    uint64_t capture_us;
} TransformReplay;

static TransformReplay replays[sizeof(replay_frames) / sizeof(replay_frames[0])], *capture;
static float replay_output[REPLAY_POINTS][3];
static unsigned profile_frame, rejected[2][4];
static uint64_t gate_us, original_us, original_started;
static int worker_cpu;

static void capture_transform(void)
{
    // Read the pointer once (10.65): in test runs the game thread sets it per picture (mesh_transform_present) while CPU2 builds
    // the scene. A second read after it became NULL crashed on Scrapper's Run (10.64, 16 December 2026, capture_us).
    TransformReplay *const replay = __atomic_load_n(&capture, __ATOMIC_ACQUIRE);
    if (!replay) {
        return;
    }
    if (replay->jobs_used == REPLAY_JOBS || vertices > REPLAY_POINTS - replay->points_used) {
        ++replay->excess;
        return;
    }
    const uint64_t start = sceKernelGetSystemTimeWide();
    TransformJob *job = &replay->jobs[replay->jobs_used++];
    job->offset = replay->points_used;
    job->count = vertices;
    memcpy(job->matrix, composed, sizeof(job->matrix));
    memcpy(replay->input + job->offset, source, bytes);
    memcpy(replay->expected + job->offset, transformed, bytes);
    replay->points_used += vertices;
    replay->capture_us += sceKernelGetSystemTimeWide() - start;
}

static void replay_transforms(TransformReplay *replay, int lane)
{
    for (unsigned i = 0; i < replay->jobs_used; ++i) {
        TransformJob *job = &replay->jobs[i];
        if (lane < 0 || job->lane == (unsigned)lane) {
            mesh_transform_points(job->matrix, replay->input + job->offset, replay_output + job->offset, job->count);
        }
    }
}

static int transform_worker(SceSize size, void *args)
{
    TransformReplay *replay;
    if (size != sizeof(replay)) {
        return -1;
    }
    memcpy(&replay, args, sizeof(replay));
    SceKernelThreadInfo info = {.size = sizeof(info)};
    worker_cpu = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) == 0 ? info.currentCpuId : -1;
    replay_transforms(replay, 1);
    return 0;
}

static bool measure_replay(TransformReplay *replay, unsigned measured_frame)
{
    if (replay->jobs_used == 0) {
        fprintf(report, "mesh_transform_replay=%u jobs=0\n", measured_frame);
        return true;
    }
    const size_t length = replay->points_used * sizeof(replay_output[0]);
    memset(replay_output, 0xcd, length);
    uint64_t start = sceKernelGetSystemTimeWide();
    replay_transforms(replay, -1);
    const uint64_t serial_us = sceKernelGetSystemTimeWide() - start;
    const bool serial_ok = memcmp(replay_output, replay->expected, length) == 0;
    unsigned load[2] = {0};
    for (unsigned i = 0; i < replay->jobs_used; ++i) {
        TransformJob *job = &replay->jobs[i];
        job->lane = load[0] > load[1];
        load[job->lane] += job->count;
    }
    memset(replay_output, 0xcd, length);
    worker_cpu = -1;
    start = sceKernelGetSystemTimeWide();
    const SceUID worker = sceKernelCreateThread("RacerMeshReplay", transform_worker,
        sceKernelGetThreadCurrentPriority(), 16 * 1024, 0, CPU3_MASK, NULL);
    const int launched = worker < 0 ? worker : sceKernelStartThread(worker, sizeof(replay), &replay);
    int joined = launched, worker_result = -1;
    if (launched >= 0) {
        replay_transforms(replay, 0);
        joined = sceKernelWaitThreadEnd(worker, &worker_result, NULL);
    }
    if (worker >= 0 && (launched < 0 || joined >= 0)) {
        sceKernelDeleteThread(worker);
    }
    const uint64_t parallel_us = sceKernelGetSystemTimeWide() - start;
    const bool safe = launched < 0 || joined >= 0;
    const bool parallel_ok = joined >= 0 && worker_result == 0 && worker_cpu == 3
        && memcmp(replay_output, replay->expected, length) == 0;
    fprintf(report, "mesh_transform_replay=%u jobs=%u points=%u excess=%u capture_us=%" PRIu64
        " serial_us=%" PRIu64 " parallel_us=%" PRIu64 " serial_ok=%d parallel_ok=%d"
        " worker_cpu=%d worker_result=%d load=%u/%u\n", measured_frame, replay->jobs_used,
        replay->points_used, replay->excess, replay->capture_us, serial_us, parallel_us, serial_ok,
        parallel_ok, joined >= 0 ? worker_cpu : -1, joined < 0 ? joined : worker_result, load[0], load[1]);
    return safe;
}
#endif

static bool overlaps(uint32_t a, size_t a_size, uint32_t b, size_t b_size)
{
    return (uint64_t)a < (uint64_t)b + b_size && (uint64_t)b < (uint64_t)a + a_size;
}

#if VITA_GOG_MESH_TRANSFORM_RANGE
typedef enum { TRANSFORM_ORIGINAL, TRANSFORM_WIDE, TRANSFORM_REJECT } TransformRange;

static TransformRange input_range(const void *data, size_t size, const char *name, unsigned source_mask)
{
    const uint8_t *values = data;
    TransformRange result = TRANSFORM_ORIGINAL;
    for (size_t i = 0; i < size; i += sizeof(uint32_t)) {
        uint32_t bits;
        memcpy(&bits, values + i, sizeof(bits));
        const unsigned exponent = (bits >> 23) & 255;
        if ((bits & UINT32_C(0x7fffffff)) == 0 || (exponent >= 97 && exponent <= 157)) {
            continue;
        }
        const bool allowed = exponent != 0 && exponent <= 157;
        const unsigned report_mask = allowed ? source_mask : source_mask << 4;
        if (!(reported_inputs & report_mask)) {
            reported_inputs |= report_mask;
            fprintf(report, "mesh_transform_input=%s index=%u bits=%08" PRIx32 " wide=%d\n",
                name, (unsigned)(i / sizeof(bits)), bits, allowed);
            fflush(report);
        }
        if (!allowed) {
            return TRANSFORM_REJECT;
        }
        result = TRANSFORM_WIDE;
    }
    return result;
}
#else
static bool bounded(const void *data, size_t size)
{
    const uint8_t *values = data;
    for (size_t i = 0; i < size; i += sizeof(uint32_t)) {
        uint32_t bits;
        memcpy(&bits, values + i, sizeof(bits));
        const unsigned exponent = (bits >> 23) & 255;
        if ((bits & UINT32_C(0x7fffffff)) != 0 && (exponent < 97 || exponent > 157)) {
            return false;
        }
    }
    return true;
}
#endif

static bool prepare_data(uc_engine *uc, unsigned site, uint32_t base, uint32_t source_address,
    bool native_affine, bool native_wide_affine)
{
    if (vertices == 0 || vertices > MAX_POINTS || guest.return_to != sites[site].multiply_call + 5
        || base < STACK_BEGIN + 0x70 || base > STACK_END || guest.result != base - 0x70) {
#if VITA_GOG_WORLD_PROFILE
        ++rejected[site][0];
#endif
        return false;
    }
    bytes = vertices * sizeof(source[0]);
    if (source_address > UINT32_MAX - bytes || guest.camera > UINT32_MAX - sizeof(camera)
        || guest.model > UINT32_MAX - sizeof(model)
        || overlaps(guest.result, sizeof(composed), guest.camera, sizeof(camera))
        || overlaps(guest.result, sizeof(composed), guest.model, sizeof(model))
        || overlaps(guest.result, sizeof(composed), source_address, bytes)
        || overlaps(guest.result, sizeof(composed), stack - 4, sizeof(guest) + 4)
        || overlaps(DESTINATION, bytes, source_address, bytes)
        || overlaps(DESTINATION, bytes, guest.camera, sizeof(camera))
        || overlaps(DESTINATION, bytes, guest.model, sizeof(model))) {
#if VITA_GOG_WORLD_PROFILE
        ++rejected[site][1];
#endif
        return false;
    }
#if VITA_GOG_RACE_PLAY
    const bool scene = race_tick_scene_tail_producer();
    output = scene ? race_tick_mapped_write(DESTINATION, bytes) : clip_image_pointer(&writable_data, DESTINATION, bytes);
#else
    output = clip_image_pointer(&writable_data, DESTINATION, bytes);
#endif
    if (!output || !clip_read_guest(uc, &image, guest.camera, camera, sizeof(camera))
        || !clip_read_guest(uc, &image, guest.model, model, sizeof(model))
        || !clip_read_guest(uc, &image, source_address, source, bytes)) {
#if VITA_GOG_MESH_TRANSFORM_RANGE
        ++input_reads_failed;
#endif
#if VITA_GOG_WORLD_PROFILE
        ++rejected[site][2];
#endif
        return false;
    }
#if VITA_GOG_MESH_TRANSFORM_RANGE
    const TransformRange camera_range = input_range(camera, sizeof(camera), "camera", 1u);
    const TransformRange model_range = input_range(model, sizeof(model), "model", 2u);
    const TransformRange point_range = input_range(source, bytes, "points", 4u);
    if (camera_range == TRANSFORM_REJECT || model_range == TRANSFORM_REJECT || point_range == TRANSFORM_REJECT) {
        ++range_rejected;
        return false;
    }
    wide_input = camera_range == TRANSFORM_WIDE || model_range == TRANSFORM_WIDE || point_range == TRANSFORM_WIDE;
    if (wide_input && wide_validation[site].failed) {
        ++range_rejected;
        return false;
    }
#else
    if (!bounded(camera, sizeof(camera)) || !bounded(model, sizeof(model)) || !bounded(source, bytes)) {
#if VITA_GOG_WORLD_PROFILE
        ++rejected[site][2];
#endif
        return false;
    }
#endif
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (fpscr & UINT32_C(0x00c00000)) {
#if VITA_GOG_WORLD_PROFILE
        ++rejected[site][3];
#endif
        return false;
    }

#if VITA_GOG_MESH_TRANSFORM_RANGE
    if (wide_input) {
        if (fpscr & UINT32_C(0x00009f00)) {
            ++range_rejected;
            return false;
        }
        const uint32_t cleared = fpscr & ~UINT32_C(0x0100009f);
        __asm__ volatile("vmsr fpscr, %0" : : "r"(cleared) : "memory");
    }
#endif
#if VITA_GOG_RACE_PLAY
#if VITA_GOG_MESH_TRANSFORM_RANGE
    const bool wide = wide_input;
#else
    const bool wide = false;
#endif
#if VITA_GOG_MESH_GROUP_WORKER
    const bool eligible = site == 0 && !wide && native_affine;
    const bool from_prepared = eligible
        && mesh_group_prepared_transform(camera, model, source, vertices, composed, transformed, NULL, NULL, false, 0);
    const uint64_t reference_start = eligible && mesh_group_transform_calibrating() ? sceKernelGetSystemTimeWide() : 0;
    if (!from_prepared) {
#endif
    if ((wide ? native_wide_affine : native_affine) && !affine_mismatch[wide]) {
        transform_affine(wide);
    } else
#else
    (void)native_affine;
    (void)native_wide_affine;
#endif
    {
        mesh_transform_matrix(composed, camera, model);
        mesh_transform_points(composed, source, transformed, vertices);
    }
#if VITA_GOG_MESH_GROUP_WORKER && VITA_GOG_RACE_PLAY
    }
#endif
#if VITA_GOG_MESH_TRANSFORM_RANGE
    if (wide_input) {
        uint32_t observed;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(observed) : : "memory");
        __asm__ volatile("vmsr fpscr, %0" : : "r"(fpscr) : "memory");
        // Do not commit results that raised invalid, overflow, underflow or input-denormal flags.
        if (observed & UINT32_C(0x8f)) {
            ++range_rejected;
            return false;
        }
    }
#endif
#if VITA_GOG_MESH_GROUP_WORKER && VITA_GOG_RACE_PLAY
    if (reference_start) {
        const uint64_t elapsed = sceKernelGetSystemTimeWide() - reference_start;
        mesh_group_prepared_transform(camera, model, source, vertices, NULL, NULL, composed, transformed, true, elapsed);
    }
#endif
    input_end = source_address + bytes;
    output_end = DESTINATION + bytes;
    return true;
}

static bool prepare(uc_engine *uc, unsigned site)
{
    uint32_t source_address, base;
    uint16_t control, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_EBP, UC_X86_REG_EDI, UC_X86_REG_EBX,
        UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&stack, &base, &source_address, &vertices, &control, &expected_status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(*regs)) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff || stack < STACK_BEGIN + 4 || stack > STACK_END - sizeof(guest)
        || uc_mem_read(uc, stack, &guest, sizeof(guest)) != UC_ERR_OK) {
#if VITA_GOG_WORLD_PROFILE
        ++rejected[site][0];
#endif
        return false;
    }
    return prepare_data(uc, site, base, source_address, false, false);
}

static void publish_transform(void)
{
    memcpy(output, transformed, bytes);
#if VITA_GOG_MESH_TRANSFORM_RANGE
    if (wide_input) {
        ++wide_native;
        wide_points += vertices;
    }
#endif
    ++native_calls;
    native_points += vertices;
    if (vertices > max_points) {
        max_points = vertices;
    }
}

#if VITA_GOG_RACE_SCENE
bool mesh_transform_recompiled(uc_engine *uc, MeshTransformCall *call, MeshTransformView *view)
{
    const unsigned site = call->call == sites[1].multiply_call;
    if ((!race && !hangar) || call->call != sites[site].multiply_call || validation[site].failed
        || call->stack < STACK_BEGIN + 8 || call->stack > STACK_END - (sizeof(guest) - sizeof(guest.return_to))) {
        return false;
    }
#if VITA_GOG_WORLD_PROFILE
    const uint64_t started = stat_clock();
#endif
    uint32_t args[3];
#if VITA_GOG_RACE_PLAY
    const bool scene = race_tick_scene_tail_producer();
    if (scene) {
        const void *input = race_tick_mapped_read(call->stack, sizeof(args));
        if (!input) return false;
        memcpy(args, input, sizeof(args));
    } else
#endif
    if (uc_mem_read(uc, call->stack, args, sizeof(args)) != UC_ERR_OK) {
        return false;
    }
    stack = call->stack - 4;
    vertices = call->points;
    expected_status = call->status;
    guest = (MatrixArgs){.return_to = call->call + 5, .result = args[0], .camera = args[1], .model = args[2]};
    if (!prepare_data(uc, site, call->frame, call->source, call->native_affine, call->native_wide_affine)) {
        return false;
    }
    const Validation *state = &validation[site];
#if VITA_GOG_MESH_TRANSFORM_RANGE
    if (wide_input) {
        state = &wide_validation[site];
    }
#endif
    if (state->failed || state->checked < VALIDATION_CALLS) return false;
#if VITA_GOG_RACE_PLAY
    if (scene) {
        void *matrix = race_tick_mapped_write(guest.result, sizeof(composed));
        if (!matrix) return false;
        memcpy(matrix, composed, sizeof(composed));
    } else
#endif
    if (uc_mem_write(uc, guest.result, composed, sizeof(composed)) != UC_ERR_OK) return false;
    call->resume = sites[site].transform_return;
    call->result = guest.result;
    call->source_end = input_end;
    call->output_end = output_end;
    publish_transform();
    if (view) {
        *view = (MeshTransformView){transformed, call->source, vertices};
    }
#if VITA_GOG_WORLD_PROFILE
    if (started) gate_us += sceKernelGetSystemTimeWide() - started;
    capture_transform();
#endif
    return true;
}
#endif

static void stop_on_error(uc_engine *uc, const char *reason)
{
    fprintf(report, "mesh_transform_error=%s\n", reason);
    fflush(report);
    uc_emu_stop(uc);
}

static bool set_gate(uc_engine *uc, uint8_t mode)
{
    if (mode != gate_mode && uc_mem_write(uc, GATE_MODE, &mode, sizeof(mode)) != UC_ERR_OK) {
        stop_on_error(uc, "gate_write");
        return false;
    }
    gate_mode = mode;
    return true;
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)size;
    (void)unused;
    const unsigned site = (address - GATE_CODE) / GATE_STRIDE;
    Validation *state = &validation[site];
#if VITA_GOG_WORLD_PROFILE
    const uint64_t started = profile_frame > 0 ? sceKernelGetSystemTimeWide() : 0;
#endif
    pending = NULL;
    if ((!race && !hangar) || state->failed || !prepare(uc, site)) {
        ++fallback;
        set_gate(uc, 0);
#if VITA_GOG_WORLD_PROFILE
        original_started = started ? sceKernelGetSystemTimeWide() : 0;
        gate_us += started ? original_started - started : 0;
#endif
        return;
    }
#if VITA_GOG_MESH_TRANSFORM_RANGE
    if (wide_input) {
        state = &wide_validation[site];
    }
#endif
    if (state->checked < VALIDATION_CALLS) {
        ++fallback;
        if (set_gate(uc, 0)) {
            pending = state;
        }
        return;
    }
    if (!set_gate(uc, 1)) {
        return;
    }
    // The caller drops the transform arguments immediately and overwrites the arithmetic flags.
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX};
    void *values[] = {&guest.result, &input_end, &output_end};
    if (uc_reg_write_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || uc_mem_write(uc, guest.result, composed, sizeof(composed)) != UC_ERR_OK) {
        stop_on_error(uc, "guest_write");
        return;
    }
    publish_transform();
#if VITA_GOG_WORLD_PROFILE
    if (started) {
        gate_us += sceKernelGetSystemTimeWide() - started;
    }
    capture_transform();
#endif
}

static void on_reference(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
#if VITA_GOG_WORLD_PROFILE
    if (original_started) {
        original_us += sceKernelGetSystemTimeWide() - original_started;
        original_started = 0;
    }
#endif
    if (!pending) {
        return;
    }
    Validation *state = pending;
    pending = NULL;
    uint32_t eax, ecx, edx, sp;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_ESP,
        UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&eax, &ecx, &edx, &sp, &status, &tags};
    const bool read = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK;
    const bool registers = read && eax == guest.result && ecx == input_end && edx == output_end && sp == stack
        && status == expected_status && tags == 0xffff;
    float observed[COEFFICIENTS];
    const bool matrix_ok = uc_mem_read(uc, guest.result, observed, sizeof(observed)) == UC_ERR_OK
        && memcmp(observed, composed, sizeof(composed)) == 0;
    bool points_ok = memcmp(output, transformed, bytes) == 0;
#if VITA_GOG_MESH_TRANSFORM_RANGE
    const unsigned site = state - (wide_input ? wide_validation : validation);
    const char *label = wide_input ? "mesh_transform_wide_verify" : "mesh_transform_verify";
#else
    const unsigned site = state - validation;
    const char *label = "mesh_transform_verify";
#endif
    if (!registers || !matrix_ok || !points_ok) {
        state->failed = true;
        fprintf(report, "%s=FAIL site=%u cases=%u registers=%d matrix=%d points=%d x87=%04x/%04x\n",
            label, site, state->checked, registers, matrix_ok, points_ok, status, expected_status);
        fflush(report);
    } else if (++state->checked == VALIDATION_CALLS) {
        fprintf(report, "%s=PASS site=%u cases=%u\n", label, site, state->checked);
        fflush(report);
    }
}

bool mesh_transform_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    writable_data = (ClipImage){clip_image_pointer(&image, DATA_BEGIN, DATA_END - DATA_BEGIN), DATA_BEGIN, DATA_END - DATA_BEGIN};
    if (!writable_data.bytes || uc_mem_map(uc, GATE_CODE, PAGE, UC_PROT_READ | UC_PROT_EXEC) != UC_ERR_OK
        || uc_mem_map(uc, GATE_MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) != UC_ERR_OK) {
        return false;
    }
    for (unsigned i = 0; i < sizeof(sites) / sizeof(sites[0]); ++i) {
        const uint32_t address = GATE_CODE + i * GATE_STRIDE;
        uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 6, 0x9d, 0xe9, 0, 0, 0, 0,
            0x9d, 0xe9, 0, 0, 0, 0};
        const uint32_t mode = GATE_MODE, original_jump = MULTIPLY - (address + 16);
        const uint32_t skip_jump = sites[i].transform_return - (address + sizeof(gate));
        const uint32_t call_end = sites[i].multiply_call + 5;
        const uint32_t target = address - call_end, expected = MULTIPLY - call_end;
        uint8_t original[5], call[] = {0xe8, 0, 0, 0, 0};
        memcpy(gate + 3, &mode, sizeof(mode));
        memcpy(gate + 12, &original_jump, sizeof(original_jump));
        memcpy(gate + 18, &skip_jump, sizeof(skip_jump));
        memcpy(call + 1, &target, sizeof(target));
        uc_hook entry, exit;
        if (uc_mem_read(uc, sites[i].multiply_call, original, sizeof(original)) != UC_ERR_OK
            || original[0] != 0xe8 || memcmp(original + 1, &expected, sizeof(expected)) != 0
            || uc_mem_write(uc, address, gate, sizeof(gate)) != UC_ERR_OK
            || uc_mem_write(uc, sites[i].multiply_call, call, sizeof(call)) != UC_ERR_OK
            || uc_hook_add(uc, &entry, UC_HOOK_CODE, on_gate, NULL, address, address) != UC_ERR_OK
            || uc_hook_add(uc, &exit, UC_HOOK_CODE, on_reference, NULL, sites[i].transform_return,
                sites[i].transform_return) != UC_ERR_OK) {
            return false;
        }
    }
    return true;
}

void mesh_transform_hangar(bool active)
{
    hangar = active;
}

bool mesh_transform_preview_check_complete(void)
{
    return validation[0].failed || validation[0].checked >= VALIDATION_CALLS;
}

void mesh_transform_race_start(void)
{
    race = true;
}

void mesh_transform_present(bool driving)
{
#if VITA_GOG_RACE_PLAY
    if (driving && affine_calls) {
        fprintf(report, "native_affine_frame calls=%u points=%u wide=%u\n",
            affine_calls, affine_points, affine_wide_calls);
    }
    affine_calls = affine_points = affine_wide_calls = 0;
#endif
    if (driving) {
        fprintf(report, "mesh_transform_frame native=%u fallback=%u vertices=%u max_vertices=%u checked=%u/%u\n",
            native_calls, fallback, native_points, max_points, validation[0].checked, validation[1].checked);
#if VITA_GOG_MESH_TRANSFORM_RANGE
        fprintf(report, "mesh_transform_range native=%u points=%u read_failed=%u rejected=%u checked=%u/%u\n",
            wide_native, wide_points, input_reads_failed, range_rejected, wide_validation[0].checked, wide_validation[1].checked);
#endif
#if VITA_GOG_WORLD_PROFILE
        ++profile_frame;
        fprintf(report, "mesh_transform_profile=%u gate_us=%" PRIu64 " fallback_us=%" PRIu64
            " reject=%u/%u/%u/%u,%u/%u/%u/%u\n", profile_frame, gate_us, original_us,
            rejected[0][0], rejected[0][1], rejected[0][2], rejected[0][3],
            rejected[1][0], rejected[1][1], rejected[1][2], rejected[1][3]);
        gate_us = original_us = 0;
        memset(rejected, 0, sizeof(rejected));
#if !VITA_GOG_MESH_PREPARE_PROBE
        TransformReplay *next = NULL;
        for (unsigned i = 0; i < sizeof(replay_frames) / sizeof(replay_frames[0]); ++i) {
            if (profile_frame + 1 == replay_frames[i]) {
                next = &replays[i];
            }
        }
        __atomic_store_n(&capture, next, __ATOMIC_RELEASE);
#endif
#endif
    }
#if VITA_GOG_MESH_TRANSFORM_RANGE
    wide_native = wide_points = input_reads_failed = range_rejected = 0;
#endif
    native_calls = fallback = native_points = max_points = 0;
}

#if VITA_GOG_WORLD_PROFILE
void mesh_transform_replay(void)
{
    if (profile_frame != REPLAY_FINAL_FRAME) {
        return;
    }
    for (unsigned i = 0; i < sizeof(replay_frames) / sizeof(replay_frames[0]); ++i) {
        if (!measure_replay(&replays[i], replay_frames[i])) {
            break;
        }
    }
}
#endif
