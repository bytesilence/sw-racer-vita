#include "spline_matrix_live.h"
#include "spline_matrix_state.h"
#if VITA_GOG_RACE_PLAY
#include "race_tick.h"
#endif

#include <inttypes.h>
#include <string.h>
#include <psp2/kernel/processmgr.h>
#include <unicorn/x86.h>

#include "cpu.h"
#include "spline_curve.h"

enum {
    ENTRY = 0x0044ed80, EXIT = 0x0044eea6,
    CONSTANTS = 0x004ac000, BASIS = 0x004c3c38, DELTA = 0x00e22a40,
    GATE = 0x1201c000, MODE = 0x1201d000, PAGE = 4096,
    X87_FLAGS = 0x4700, CPU_FLAGS = 0x08d5, TIMING_INTERVAL = 16,
    CURSOR_WORDS = 0x30 / 4, PATHS = 2,
};

#if !VITA_GOG_RACE_PLAY
typedef struct {
    uint32_t stack, params[3], cursor[CURSOR_WORDS], matrix[16];
    uint32_t eax, ecx, edx, flags;
    uint16_t status;
    unsigned path;
    unsigned variant;
    bool used_segment;
} SplineMatrixCall;
#endif

typedef struct {
    uint64_t arm_us, x86_us;
    unsigned arm, x86, crossings;
} SplineTiming;

static FILE *report;
static ClipImage image;
static SplineMatrixState source;
static SplineMatrixCall call;
static SplineTiming timing[PATHS];
static uint64_t reference_started;
static unsigned checked[PATHS], sample_counter[PATHS], rejected;
static const unsigned verify_calls[PATHS] = {128, 32};
static bool driving, pending, failed[PATHS];
static uint8_t gate_mode;

void L_0044ED80(CPU *cpu, SplineMatrixState *state);

static bool valid_range(uint32_t address, size_t size)
{
    return address && !(address & 3) && (uint64_t)address + size <= UINT32_MAX;
}

static bool overlaps(uint32_t a, size_t a_size, uint32_t b, size_t b_size)
{
    return (uint64_t)a + a_size > b && (uint64_t)b + b_size > a;
}

static bool read_spline(uc_engine *uc, const ClipImage *mapped_image, bool mapped_reads,
    uint32_t address, void *target, size_t bytes)
{
#if VITA_GOG_RACE_PLAY
    if (mapped_reads) {
        const void *source = race_tick_mapped_read(address, bytes);
        if (!source) return false;
        memcpy(target, source, bytes);
        return true;
    }
#else
    (void)mapped_reads;
#endif
    return clip_read_guest(uc, mapped_image, address, target, bytes);
}

bool spline_matrix_points(SplineMatrixState *state, uint32_t *cursor)
{
    memcpy(state->point_ids, cursor + 4, sizeof(state->point_ids));
    for (unsigned i = 0; i < state->node_count; ++i) {
        const uint32_t node = state->point_ids[i];
        if (node >= state->count) return false;
        if (state->mapped_points) continue;
        const uint64_t address = (uint64_t)state->points + (uint64_t)node * sizeof(state->nodes[i]);
        if (address > UINT32_MAX || !valid_range(address, sizeof(state->nodes[i]))
            || !read_spline(state->uc, state->image, state->mapped_reads, address, state->nodes[i], sizeof(state->nodes[i]))) {
            return false;
        }
        cursor[4 + i] = i;
    }
    return true;
}

uint16_t spline_matrix_point_word(SplineMatrixState *state, uint32_t address, unsigned limit)
{
    uint16_t value = 0;
    const unsigned stride = sizeof(state->nodes[0]);
    const uint32_t offset = address - state->points;
    if (address < state->points || offset / stride >= state->count || offset % stride >= 16
        || (address & 1) || !read_spline(state->uc, state->image, state->mapped_reads, address, &value, sizeof(value))
        || (limit && value > limit)) {
        state->rejected = true;
    }
    return value;
}

static bool prepare_data(uc_engine *uc, SplineMatrixCall *candidate, bool mapped_reads)
{
    const uint32_t cursor = candidate->params[1], matrix = candidate->params[2];
    if (!valid_range(cursor, sizeof(candidate->cursor)) || !valid_range(matrix, sizeof(candidate->matrix))
        || overlaps(cursor, sizeof(candidate->cursor), matrix, sizeof(candidate->matrix))
        || overlaps(cursor, sizeof(candidate->cursor), candidate->stack - 512, 512 + sizeof(candidate->params))
        || overlaps(matrix, sizeof(candidate->matrix), candidate->stack - 512, 512 + sizeof(candidate->params))
        || !read_spline(uc, &image, mapped_reads, cursor, candidate->cursor, sizeof(candidate->cursor))
        || !read_spline(uc, &image, mapped_reads, matrix, candidate->matrix, sizeof(candidate->matrix))) {
        return false;
    }

    uint32_t spline[4], nodes[4][SPLINE_POINT_WORDS], work_cursor[CURSOR_WORDS];
    SplineMatrixState state = source;
    if (!valid_range(candidate->cursor[0], sizeof(spline))
        || !read_spline(uc, &image, mapped_reads, candidate->cursor[0], spline, sizeof(spline))
        || (spline[0] & 0xffff) > 2
        || !read_spline(uc, &image, mapped_reads, DELTA, &state.delta, sizeof(state.delta))
        || !(state.delta >= 0 && state.delta <= 0.25)) {
        return false;
    }
    state.uc = uc;
    state.mapped_reads = mapped_reads;
    state.curve_math = mapped_reads && candidate->variant >= 2;
    state.direct_orientation = mapped_reads && candidate->variant >= 3;
    state.image = &image;
    state.points = spline[3];
    state.count = spline[1];
    state.nodes = nodes;
    state.node_count = (spline[0] & 0xffff) == 1 ? 2 : 4;
#if VITA_GOG_SPLINE_TRANSITIONS
    state.allow_transitions = candidate->cursor[10] <= INT32_MAX
        && state.points && !(state.points & 3) && state.count <= INT16_MAX
        && (uint64_t)state.points + (uint64_t)state.count * sizeof(nodes[0]) <= UINT32_MAX;
#endif
#if VITA_GOG_RACE_PLAY
    if (mapped_reads && candidate->variant && state.points && !(state.points & 3)
        && state.count && (uint64_t)state.points + (uint64_t)state.count * sizeof(nodes[0]) <= UINT32_MAX) {
        state.mapped_points = race_tick_mapped_read(state.points, state.count * sizeof(nodes[0]));
    }
#endif
    memcpy(work_cursor, candidate->cursor, sizeof(work_cursor));
    if (!spline_matrix_points(&state, work_cursor)) {
        return false;
    }
    spline[3] = (uintptr_t)(state.mapped_points ? state.mapped_points : nodes);
    work_cursor[0] = (uintptr_t)spline;

    CPU cpu = {.fpu_sw = candidate->status & X87_FLAGS};
    float segment_matrix[16];
    candidate->used_segment = mapped_reads && candidate->variant == 4
        && spline_curve_in_segment(&state, spline, work_cursor, segment_matrix, &cpu);
    if (candidate->used_segment) {
        memcpy(candidate->matrix, segment_matrix, sizeof(segment_matrix));
        cpu.edx = candidate->matrix[13];
        cpu.ecx = candidate->matrix[14];
    } else {
        uint32_t stack[128 + 3] = {0};
        uint32_t *frame = stack + 128;
        frame[0] = candidate->params[0];
        frame[1] = (uintptr_t)work_cursor;
        frame[2] = (uintptr_t)candidate->matrix;
        cpu.esp = (uintptr_t)frame;
        L_0044ED80(&cpu, &state);
        if (state.rejected || cpu.esp != (uintptr_t)(frame + 1) || cpu.fpu_top
            || cpu.eax != (uintptr_t)&candidate->matrix[12]) {
            return false;
        }
    }
    candidate->path = state.transitions != 0;
    if (!mapped_reads) timing[candidate->path].crossings += state.transitions != 0;
    memcpy(candidate->cursor + 2, work_cursor + 2, sizeof(candidate->cursor) - 2 * sizeof(uint32_t));
    memcpy(candidate->cursor + 4, state.point_ids, sizeof(state.point_ids));
    candidate->eax = matrix + 48;
    candidate->ecx = cpu.ecx;
    candidate->edx = cpu.edx;
    candidate->status = (candidate->status & ~X87_FLAGS) | (cpu.fpu_sw & X87_FLAGS);
    // Final guest instruction before ret is add esp, 0x54.
    flags_add32(&cpu, candidate->stack - 0x54, 0x54);
    candidate->flags = (candidate->flags & ~CPU_FLAGS) | (eflags_pack(&cpu) & CPU_FLAGS);
    return true;
}

static bool prepare_reference(uc_engine *uc)
{
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPTAG,
        UC_X86_REG_FPSW, UC_X86_REG_EFLAGS};
    uint16_t control, tags;
    void *values[] = {&call.stack, &control, &tags, &call.status, &call.flags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(*regs)) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff || (call.status & 0x3800)
        || call.stack < 512 || !valid_range(call.stack, sizeof(call.params))
        || uc_mem_read(uc, call.stack, call.params, sizeof(call.params)) != UC_ERR_OK) {
        return false;
    }

    return prepare_data(uc, &call, false);
}

#if VITA_GOG_RACE_PLAY
void spline_map_xy(const uint8_t *basis, const uint32_t (*nodes)[21], unsigned first, unsigned next,
    float fraction, float xy[2])
{
    const uint32_t ids[4] = {first, next, 0, 0};
    float sample[12];
    spline_curve_sample(basis, nodes, ids, 1, 1, fraction, sample);
    memcpy(xy, sample, sizeof(float[2]));
}

bool spline_matrix_recompiled(uc_engine *uc, SplineMatrixCall *candidate)
{
    if (candidate->stack < 512 || !valid_range(candidate->stack, sizeof(candidate->params))) return false;
    return read_spline(uc, &image, true, candidate->stack, candidate->params, sizeof(candidate->params))
        && prepare_data(uc, candidate, true);
}
#endif

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    pending = false;
    reference_started = 0;
    const uint64_t started = driving ? sceKernelGetProcessTimeWide() : 0;
    const bool ready = driving && prepare_reference(uc) && !failed[call.path];
    const unsigned path = call.path;
    const bool sample = ready && checked[path] >= verify_calls[path] && ++sample_counter[path] % TIMING_INTERVAL == 0;
    const uint8_t native = ready && checked[path] >= verify_calls[path] && !sample;
    if (native != gate_mode && uc_mem_write(uc, MODE, &native, 1) != UC_ERR_OK) {
        goto error;
    }
    gate_mode = native;
    if (!native) {
        pending = ready;
        if (sample) {
            reference_started = sceKernelGetProcessTimeWide();
        }
        rejected += driving && !ready;
        return;
    }
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_FPSW, UC_X86_REG_EFLAGS};
    void *values[] = {&call.eax, &call.ecx, &call.edx, &call.status, &call.flags};
    if (uc_reg_write_batch(uc, regs, values, sizeof(regs) / sizeof(*regs)) != UC_ERR_OK
        || uc_mem_write(uc, call.params[1], call.cursor, sizeof(call.cursor)) != UC_ERR_OK
        || uc_mem_write(uc, call.params[2], call.matrix, sizeof(call.matrix)) != UC_ERR_OK) {
        goto error;
    }
    ++timing[path].arm;
    timing[path].arm_us += sceKernelGetProcessTimeWide() - started;
    return;

error:
    fputs("spline_matrix_error=state_write\n", report);
    fflush(report);
    uc_emu_stop(uc);
}

static void on_reference(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    if (!pending) {
        return;
    }
    pending = false;
    const unsigned path = call.path;
    if (reference_started) {
        ++timing[path].x86;
        timing[path].x86_us += sceKernelGetProcessTimeWide() - reference_started;
    }
    uint32_t cursor[CURSOR_WORDS] = {0}, matrix[16] = {0}, eax = 0, ecx = 0, edx = 0, flags = 0;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_FPSW,
        UC_X86_REG_FPTAG, UC_X86_REG_EFLAGS};
    void *values[] = {&eax, &ecx, &edx, &status, &tags, &flags};
    const bool registers = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(*regs)) == UC_ERR_OK
        && eax == call.eax && ecx == call.ecx && edx == call.edx && status == call.status
        && tags == 0xffff && !((flags ^ call.flags) & CPU_FLAGS);
    const bool same_cursor = clip_read_guest(uc, &image, call.params[1], cursor, sizeof(cursor))
        && !memcmp(cursor, call.cursor, sizeof(cursor));
    const bool same_matrix = clip_read_guest(uc, &image, call.params[2], matrix, sizeof(matrix))
        && !memcmp(matrix, call.matrix, sizeof(matrix));
    if (!registers || !same_cursor || !same_matrix) {
        failed[path] = true;
        fprintf(report, "spline_matrix_verify=FAIL path=%u checked=%u caller=%08" PRIx32
            " cursor=%d matrix=%d eax=%08" PRIx32 "/%08" PRIx32 " ecx=%08" PRIx32 "/%08" PRIx32
            " edx=%08" PRIx32 "/%08" PRIx32 " x87=%04x/%04x flags=%03" PRIx32 "/%03" PRIx32 "\n",
            path, checked[path], call.params[0], same_cursor, same_matrix, eax, call.eax, ecx, call.ecx,
            edx, call.edx, status, call.status, flags & CPU_FLAGS, call.flags & CPU_FLAGS);
        for (unsigned i = 0; i < 16; ++i) {
            if (matrix[i] != call.matrix[i]) {
                fprintf(report, "spline_matrix_difference column=%u row=%u actual=%08" PRIx32
                    " expected=%08" PRIx32 "\n", i / 4, i % 4, matrix[i], call.matrix[i]);
                break;
            }
        }
        fflush(report);
    } else if (++checked[path] == verify_calls[path]) {
        fprintf(report, "spline_matrix_verify=PASS path=%u checked=%u\n", path, checked[path]);
        fflush(report);
    }
}

bool spline_matrix_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    source.constants = clip_image_pointer(&image, CONSTANTS, 0x1000);
    source.basis = clip_image_pointer(&image, BASIS, 6 * 64);
    const uint8_t displaced[] = {0x83, 0xec, 0x54, 0x8d, 0x44, 0x24, 0x24};
    uint8_t original[sizeof(displaced)], jump[] = {0xe9, 0, 0, 0, 0};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 13, 0x9d,
        0, 0, 0, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0, 0x9d, 0xc3};
    const uint32_t mode = MODE, to_gate = GATE - (ENTRY + sizeof(jump));
    const uint32_t to_original = ENTRY + sizeof(displaced) - (GATE + 23);
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 11, displaced, sizeof(displaced));
    memcpy(gate + 19, &to_original, sizeof(to_original));
    memcpy(jump + 1, &to_gate, sizeof(to_gate));
    uc_hook hook;
    return source.constants && source.basis
        && uc_mem_read(uc, ENTRY, original, sizeof(original)) == UC_ERR_OK
        && !memcmp(original, displaced, sizeof(displaced))
        && uc_mem_map(uc, GATE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, ENTRY, jump, sizeof(jump)) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_gate, NULL, GATE, GATE) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_reference, NULL, EXIT, EXIT) == UC_ERR_OK;
}

void spline_matrix_present(bool active, bool detailed)
{
    if (driving && detailed) {
        for (unsigned path = 0; path < PATHS; ++path) {
            const SplineTiming *t = &timing[path];
            fprintf(report, "spline_matrix_frame path=%u arm=%u x86=%u arm_us=%" PRIu64 " x86_us=%" PRIu64
                " checked=%u crossings=%u\n", path, t->arm, t->x86, t->arm_us, t->x86_us, checked[path], t->crossings);
        }
        fprintf(report, "spline_matrix_rejected=%u\n", rejected);
    }
    driving = active;
    memset(timing, 0, sizeof(timing));
    rejected = 0;
}
