#include "matrix_recomp.h"

#include <inttypes.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <unicorn/x86.h>

#include "cpu.h"

enum {
    MATRIX_ENTRY = 0x00493270, MATRIX_BYTES = 159,
    GATE_CODE = 0x12000000, GATE_DATA = 0x12001000, GATE_PAGE = 4096,
    MATRIX_COORDINATES = 3, MATRIX_COEFFICIENTS = 12, MATRIX_VERTEX_LIMIT = 2048,
    VERIFIED_CALLS = 32, WARMUP_FRAMES = 2, MEASURED_FRAMES = 8, BLOCKS = 4,
    ARITHMETIC_FLAGS = 0x8d5,
};

typedef struct {
    uint32_t return_to, matrix, source, destination, count;
} MatrixCall;

typedef struct {
    uint32_t esp, eflags, eax, ecx, edx, esi;
    uint16_t control, status, tags;
} GuestState;

static FILE *report;
static uint64_t race_started, previous_present;
static unsigned block, present_count, checked, mismatches, lifted_calls, original_calls, lifted_vertices, max_vertices;
static bool comparing;
static bool benchmark_started;
static bool stopped;
static uint8_t gate_mode;
static MatrixCall comparison_call;
static GuestState comparison_expected;
static float coefficients[MATRIX_COEFFICIENTS];
static float input[MATRIX_VERTEX_LIMIT * MATRIX_COORDINATES];
static float output[MATRIX_VERTEX_LIMIT * MATRIX_COORDINATES];
static float reference[MATRIX_VERTEX_LIMIT * MATRIX_COORDINATES];

void L_00493270(CPU *cpu);

static bool read_state(uc_engine *uc, GuestState *state)
{
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_EFLAGS, UC_X86_REG_EAX, UC_X86_REG_ECX,
        UC_X86_REG_EDX, UC_X86_REG_ESI, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&state->esp, &state->eflags, &state->eax, &state->ecx,
        &state->edx, &state->esi, &state->control, &state->status, &state->tags};
    return uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK;
}

static size_t point_bytes(const MatrixCall *call)
{
    return call->count * MATRIX_COORDINATES * sizeof(float);
}

static bool overlaps(uint32_t a, size_t size_a, uint32_t b, size_t size_b)
{
    return (uint64_t)a < (uint64_t)b + size_b && (uint64_t)b < (uint64_t)a + size_a;
}

static bool supported_floats(const float *values, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        uint32_t bits;
        memcpy(&bits, values + i, sizeof(bits));
        unsigned exponent = (bits >> 23) & 0xff;
        // This admits zeros and normal values whose products and sums stay in range.
        if ((bits & UINT32_C(0x7fffffff)) != 0 && (exponent < 97 || exponent > 157)) {
            return false;
        }
    }
    return true;
}

static bool prepare_call(uc_engine *uc, MatrixCall *call, GuestState *state)
{
    if (!read_state(uc, state) || (state->control & 0x0f00) != 0x0200 || state->tags != 0xffff
        || uc_mem_read(uc, state->esp, call, sizeof(*call)) != UC_ERR_OK
        || call->count == 0 || call->count > MATRIX_VERTEX_LIMIT) {
        return false;
    }
    const size_t bytes = point_bytes(call);
    const size_t matrix_bytes = sizeof(coefficients);
    if (call->source > UINT32_MAX - bytes || call->destination > UINT32_MAX - bytes
        || call->matrix > UINT32_MAX - matrix_bytes
        || overlaps(call->destination, bytes, call->source, bytes)
        || overlaps(call->destination, bytes, call->matrix, matrix_bytes)
        || overlaps(call->destination, bytes, state->esp - 4, sizeof(*call) + 4)
        || uc_mem_read(uc, call->matrix, coefficients, matrix_bytes) != UC_ERR_OK
        || uc_mem_read(uc, call->source, input, bytes) != UC_ERR_OK) {
        return false;
    }
    return supported_floats(coefficients, MATRIX_COEFFICIENTS)
        && supported_floats(input, call->count * MATRIX_COORDINATES);
}

static void compute_lifted(const MatrixCall *call, GuestState *state)
{
    uint32_t frame[] = {0, call->return_to, (uintptr_t)coefficients, (uintptr_t)input,
        (uintptr_t)output, call->count};
    CPU cpu = {.esp = (uintptr_t)&frame[1], .esi = state->esi};
    L_00493270(&cpu);
    // The generated function ran on host addresses; reconstruct its guest-visible registers.
    state->esp += 4;
    state->eax = call->matrix;
    state->ecx = call->source + point_bytes(call);
    state->edx = call->destination + point_bytes(call);
    state->esi = cpu.esi;
    state->eflags = (state->eflags & ~ARITHMETIC_FLAGS) | (cpu.cf << 0) | (cpu.pf << 2)
        | (cpu.af << 4) | (cpu.zf << 6) | (cpu.sf << 7) | (cpu.of << 11);
}

static bool output_writable(uc_engine *uc, const MatrixCall *call)
{
    uc_mem_region *regions;
    uint32_t count;
    if (uc_mem_regions(uc, &regions, &count) != UC_ERR_OK) {
        return false;
    }
    const uint32_t end = call->destination + point_bytes(call) - 1;
    bool writable = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (regions[i].begin <= call->destination && end <= regions[i].end) {
            writable = (regions[i].perms & UC_PROT_WRITE) != 0;
            break;
        }
    }
    uc_free(regions);
    return writable;
}

static bool set_gate_mode(uc_engine *uc, uint8_t mode)
{
    if (mode == gate_mode) {
        return true;
    }
    if (uc_mem_write(uc, GATE_DATA, &mode, sizeof(mode)) != UC_ERR_OK) {
        fputs("matrix_recomp_error=gate_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
        return false;
    }
    gate_mode = mode;
    return true;
}

static void on_matrix_entry(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (race_started == 0 || stopped || mismatches != 0) {
        set_gate_mode(uc, 0);
        return;
    }
    bool shadow = checked < VERIFIED_CALLS;
    bool use_lifted = benchmark_started && (block & 1) != 0;
    if (!shadow && !use_lifted) {
        set_gate_mode(uc, 0);
        ++original_calls;
        return;
    }
    MatrixCall call;
    GuestState state;
    if (!prepare_call(uc, &call, &state) || (use_lifted && !output_writable(uc, &call))) {
        set_gate_mode(uc, 0);
        ++original_calls;
        return;
    }
    compute_lifted(&call, &state);
    if (shadow) {
        set_gate_mode(uc, 0);
        comparison_call = call;
        comparison_expected = state;
        comparing = true;
        return;
    }

    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EFLAGS};
    void *values[] = {&state.eax, &state.ecx, &state.edx, &state.eflags};
    if (uc_mem_write(uc, call.destination, output, point_bytes(&call)) != UC_ERR_OK
        || uc_reg_write_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || !set_gate_mode(uc, 1)) {
        fputs("matrix_recomp_error=guest_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
        return;
    }
    ++lifted_calls;
    lifted_vertices += call.count;
    if (call.count > max_vertices) {
        max_vertices = call.count;
    }
}

static void on_matrix_return(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!comparing) {
        return;
    }
    comparing = false;
    GuestState actual = {0};
    const GuestState *expected = &comparison_expected;
    const size_t bytes = point_bytes(&comparison_call);
    // This hook runs before RET, so the guest's stack has not advanced past the return address.
    const bool state_ok = read_state(uc, &actual) && actual.esp == expected->esp - 4
        && actual.eax == expected->eax && actual.ecx == expected->ecx
        && actual.edx == expected->edx && actual.esi == expected->esi
        && ((actual.eflags ^ expected->eflags) & ARITHMETIC_FLAGS) == 0
        && actual.status == expected->status && actual.tags == expected->tags;
    const bool points_ok = uc_mem_read(uc, comparison_call.destination, reference, bytes) == UC_ERR_OK
        && memcmp(output, reference, bytes) == 0;
    ++checked;
    if (!state_ok || !points_ok) {
        ++mismatches;
        fprintf(report, "matrix_verify=FAIL case=%u vertices=%" PRIu32 " state=%d points=%d\n",
            checked, comparison_call.count, state_ok, points_ok);
    } else if (checked == VERIFIED_CALLS) {
        fprintf(report, "matrix_verify=PASS cases=%u control=0x%04x\n", checked, actual.control);
    } else {
        return;
    }
    fflush(report);
}

bool matrix_recomp_install(uc_engine *uc, FILE *log)
{
    // The gate preserves the flags while selecting the original or native result.
    // This routine has only internal relative branches and can be copied intact.
    uint8_t prefix[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x0f, 0x85, 0, 0, 0, 0, 0x9d};
    const uint8_t native_return[] = {0x9d, 0xc3};
    uint8_t original[MATRIX_BYTES];
    uint8_t jump[] = {0xe9, 0, 0, 0, 0};
    const uint32_t gate_data = GATE_DATA, skip_original = MATRIX_BYTES + 1;
    const uint32_t entry_jump = GATE_CODE - (MATRIX_ENTRY + sizeof(jump));
    const uint32_t original_start = GATE_CODE + sizeof(prefix);
    const uint32_t original_return = original_start + sizeof(original) - 1;
    memcpy(prefix + 3, &gate_data, sizeof(gate_data));
    memcpy(prefix + 10, &skip_original, sizeof(skip_original));
    memcpy(jump + 1, &entry_jump, sizeof(entry_jump));
    uc_hook entry, exit;
    report = log;
    return uc_mem_read(uc, MATRIX_ENTRY, original, sizeof(original)) == UC_ERR_OK && original[MATRIX_BYTES - 1] == 0xc3
        && uc_mem_map(uc, GATE_CODE, GATE_PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, GATE_DATA, GATE_PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE_CODE, prefix, sizeof(prefix)) == UC_ERR_OK
        && uc_mem_write(uc, original_start, original, sizeof(original)) == UC_ERR_OK
        && uc_mem_write(uc, original_return + 1, native_return, sizeof(native_return)) == UC_ERR_OK
        && uc_mem_write(uc, MATRIX_ENTRY, jump, sizeof(jump)) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_matrix_entry, NULL, GATE_CODE, GATE_CODE) == UC_ERR_OK
        && uc_hook_add(uc, &exit, UC_HOOK_CODE, on_matrix_return, NULL, original_return, original_return) == UC_ERR_OK;
}

void matrix_recomp_race_start(void)
{
    race_started = sceKernelGetProcessTimeWide();
}

void matrix_recomp_presented(void)
{
    if (race_started == 0 || stopped) {
        return;
    }
    uint64_t now = sceKernelGetProcessTimeWide();
    if (!benchmark_started) {
        // Allow the initial camera, countdown and competitors to pass the start position.
        if (now - race_started < UINT64_C(75000000)) {
            return;
        }
        if (checked != VERIFIED_CALLS || mismatches) {
            fprintf(report, "matrix_benchmark=unavailable verified=%u mismatches=%u\n", checked, mismatches);
            fflush(report);
            stopped = true;
            return;
        }
        benchmark_started = true;
    } else {
        ++present_count;
        if (present_count > WARMUP_FRAMES) {
            fprintf(report, "matrix_frame mode=%s block=%u elapsed_us=%" PRIu64
                " original=%u lifted=%u vertices=%u max_vertices=%u\n",
                (block & 1) != 0 ? "arm" : "x86", block + 1, now - previous_present,
                original_calls, lifted_calls, lifted_vertices, max_vertices);
            if (present_count == WARMUP_FRAMES + MEASURED_FRAMES) {
                present_count = 0;
                if (++block == BLOCKS) {
                    fputs("matrix_benchmark=complete\n", report);
                    stopped = true;
                }
            }
            fflush(report);
        }
    }
    original_calls = lifted_calls = lifted_vertices = max_vertices = 0;
    previous_present = now;
}
