#include "clip_live.h"

#include <inttypes.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <unicorn/x86.h>

enum {
    CLIP_CALL = 0x00493da9, CLIP_ENTRY = 0x0049c9f0, CLIP_RETURN = 0x0049cd34,
    DATA_BEGIN = 0x004b2000, DATA_END = 0x00ecd61c, SCRATCH = 0x00dfaa04,
    GATE_CODE = 0x12000000, GATE_MODE = 0x12001000, PAGE = 4096,
    X87_COMPARE_FLAGS = 0x4500, VALIDATION_CALLS = 2048,
    BLOCKS = 4, WARMUP_FRAMES = 2, MEASURED_FRAMES = 6,
};

typedef struct {
    void *data;
    const void *value;
    ClipRange range;
} ClipWrite;

typedef enum { REJECT_STATE, REJECT_INPUT, REJECT_ALIAS, REJECT_OUTPUT } RejectReason;

static ClipImage guest_image, writable_data;
static ClipGeometry geometry;
static ClipResult result;
static uint32_t scratch[9];
static uint32_t *guest_scratch;
static uint16_t expected_x87;
static ClipWrite writes[3];
static FILE *report;
static uint64_t race_started, previous_present;
static uint8_t gate_mode;
static unsigned verified, rejected, arm_calls, x86_calls, block, frames;
static unsigned reported_rejections;
static bool activate, validating, pending, measuring, failed;

static bool reject_call(RejectReason reason)
{
    const unsigned bit = 1u << reason;
    if ((reported_rejections & bit) == 0) {
        static const char *const names[] = {"state", "input", "alias", "output"};
        fprintf(report, "clip_live_fallback=%s\n", names[reason]);
        reported_rejections |= bit;
    }
    return false;
}

static bool set_gate(uc_engine *uc, uint8_t mode)
{
    if (gate_mode == mode) {
        return true;
    }
    if (uc_mem_write(uc, GATE_MODE, &mode, sizeof(mode)) != UC_ERR_OK) {
        fputs("clip_live_error=gate_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
        return false;
    }
    gate_mode = mode;
    return true;
}

static bool bounded_floats(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; i += sizeof(uint32_t)) {
        uint32_t bits;
        memcpy(&bits, bytes + i, sizeof(bits));
        const unsigned exponent = (bits >> 23) & 255;
        if ((bits & UINT32_C(0x7fffffff)) != 0 && (exponent < 107 || exponent > 147)) {
            return false;
        }
    }
    return true;
}

static ClipRange range(uint32_t address, size_t size)
{
    return (ClipRange){address, (uint64_t)address + size};
}

static bool overlaps(ClipRange a, ClipRange b)
{
    return a.start < b.end && b.start < a.end;
}

static bool prepare_writes(const ClipStreams *output, const ClipRange *sources, size_t source_count)
{
    const uint32_t addresses[] = {output->xyz, output->uv, output->light};
    const size_t strides[] = {sizeof(result.xyz[0]), sizeof(result.uv[0]), sizeof(result.light[0])};
    const void *values[] = {result.xyz, result.uv, result.light};
    for (unsigned i = 0; i < 3; ++i) {
        const size_t bytes = result.count * strides[i];
        writes[i] = (ClipWrite){clip_image_pointer(&writable_data, addresses[i], bytes), values[i], range(addresses[i], bytes)};
        if (result.count == 0) {
            continue;
        }
        if (!writes[i].data) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (overlaps(writes[i].range, writes[j].range)) {
                return false;
            }
        }
        for (size_t j = 0; j < source_count; ++j) {
            if (overlaps(writes[i].range, sources[j])) {
                return false;
            }
        }
    }
    return true;
}

static bool prepare_call(uc_engine *uc)
{
    uint32_t esp, args[4];
    uint16_t control, status, tags;
    ClipStreams input, output;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&esp, &control, &status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff
        || uc_mem_read(uc, esp, args, sizeof(args)) != UC_ERR_OK || args[0] != CLIP_CALL + 5
        || !clip_read_guest(uc, &guest_image, args[1], geometry.plane, sizeof(geometry.plane))
        || !clip_read_guest(uc, &guest_image, args[2], &input, sizeof(input))
        || !clip_read_guest(uc, &guest_image, args[3], &output, sizeof(output))) {
        return reject_call(REJECT_STATE);
    }
    const size_t index_bytes = input.count * sizeof(uint32_t);
    ClipRange sources[] = {{.start = UINT64_MAX}, {.start = UINT64_MAX}, {.start = UINT64_MAX}, range(args[1], sizeof(geometry.plane)),
        range(args[2], sizeof(input)), range(args[3], sizeof(output)), range(input.xyz_indices, index_bytes),
        range(input.uv_indices, index_bytes), range(SCRATCH, sizeof(scratch))};
    if (!clip_read_geometry(uc, &guest_image, &input, &geometry, sources)
        || !bounded_floats(geometry.plane, sizeof(geometry.plane))
        || !bounded_floats(geometry.xyz, geometry.count * sizeof(geometry.xyz[0]))
        || !bounded_floats(geometry.uv, geometry.count * sizeof(geometry.uv[0]))
        || !bounded_floats(geometry.light, geometry.count * sizeof(geometry.light[0]))) {
        return reject_call(REJECT_INPUT);
    }
    const size_t source_count = sizeof(sources) / sizeof(sources[0]);
    for (size_t i = 0; i + 1 < source_count; ++i) {
        if (overlaps(sources[i], sources[source_count - 1])) {
            return reject_call(REJECT_ALIAS);
        }
    }
    const uint16_t condition = clip_lift(&geometry, &result);
    if (result.count > CLIP_OUTPUT_LIMIT || !prepare_writes(&output, sources, source_count)) {
        return reject_call(REJECT_OUTPUT);
    }
    expected_x87 = (status & ~X87_COMPARE_FLAGS) | (condition & X87_COMPARE_FLAGS);
    const uint32_t scratch_values[] = {result.status, input.uv, output.uv, output.light, output.xyz,
        input.xyz_indices, input.xyz, input.light, input.uv_indices};
    memcpy(scratch, scratch_values, sizeof(scratch));
    return true;
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    pending = false;
    const bool use_arm = activate && !failed;
    if (!(use_arm || validating) || !prepare_call(uc)) {
        ++x86_calls;
        rejected += use_arm || validating;
        set_gate(uc, 0);
        return;
    }
    if (validating) {
        pending = true;
        ++x86_calls;
        set_gate(uc, 0);
        return;
    }
    // This call site overwrites the arithmetic flags and uses EAX as the return value.
    // The callee-saved integer registers and empty x87 stack are unchanged by either path.
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_FPSW};
    void *values[] = {&result.count, &expected_x87};
    if (!set_gate(uc, 1)) {
        return;
    }
    if (uc_reg_write_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK) {
        fputs("clip_live_error=register_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
        return;
    }
    if (result.count != 0) {
        for (unsigned i = 0; i < 3; ++i) {
            memcpy(writes[i].data, writes[i].value, writes[i].range.end - writes[i].range.start);
        }
    }
    memcpy(guest_scratch, scratch, sizeof(scratch));
    ++arm_calls;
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
    uint32_t count = UINT32_MAX;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&count, &status, &tags};
    const bool read = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK;
    const bool state_ok = read && tags == 0xffff && status == expected_x87;
    const bool scratch_ok = memcmp(guest_scratch, scratch, sizeof(scratch)) == 0;
    bool output_ok = count == result.count;
    if (output_ok && count != 0) {
        for (unsigned i = 0; i < 3; ++i) {
            output_ok &= memcmp(writes[i].data, writes[i].value, writes[i].range.end - writes[i].range.start) == 0;
        }
    }
    if (!state_ok || !scratch_ok || !output_ok) {
        fprintf(report, "clip_live_verify=FAIL cases=%u counts=%" PRIu32 "/%" PRIu32
            " x87=0x%04x/0x%04x tags=0x%04x scratch=%d output=%d\n",
            verified, count, result.count, status, expected_x87, tags, scratch_ok, output_ok);
        failed = true;
        validating = false;
        fflush(report);
    } else if (++verified == VALIDATION_CALLS) {
        fprintf(report, "clip_live_verify=PASS cases=%u rejected=%u\n", verified, rejected);
        validating = false;
        fflush(report);
    }
}

bool clip_live_install(uc_engine *uc, FILE *log, ClipImage image)
{
    guest_image = image;
    writable_data = (ClipImage){clip_image_pointer(&image, DATA_BEGIN, DATA_END - DATA_BEGIN), DATA_BEGIN, DATA_END - DATA_BEGIN};
    if (!writable_data.bytes) {
        return false;
    }
    guest_scratch = clip_image_pointer(&writable_data, SCRATCH, sizeof(scratch));
    report = log;

    // The single GOG caller goes through the gate. The original routine remains callable for comparisons.
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 6, 0x9d, 0xe9, 0, 0, 0, 0, 0x9d, 0xc3};
    uint8_t original[5], call[] = {0xe8, 0, 0, 0, 0};
    const uint32_t mode_address = GATE_MODE, original_jump = CLIP_ENTRY - (GATE_CODE + 16);
    const uint32_t target = GATE_CODE - (CLIP_CALL + sizeof(call));
    const uint32_t expected_call = CLIP_ENTRY - (CLIP_CALL + sizeof(call));
    memcpy(gate + 3, &mode_address, sizeof(mode_address));
    memcpy(gate + 12, &original_jump, sizeof(original_jump));
    memcpy(call + 1, &target, sizeof(target));
    uc_hook entry, exit;
    return guest_scratch && uc_mem_read(uc, CLIP_CALL, original, sizeof(original)) == UC_ERR_OK
        && original[0] == 0xe8 && memcmp(original + 1, &expected_call, sizeof(expected_call)) == 0
        && uc_mem_map(uc, GATE_CODE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, GATE_MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE_CODE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, CLIP_CALL, call, sizeof(call)) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_gate, NULL, GATE_CODE, GATE_CODE) == UC_ERR_OK
        && uc_hook_add(uc, &exit, UC_HOOK_CODE, on_return, NULL, CLIP_RETURN, CLIP_RETURN) == UC_ERR_OK;
}

void clip_live_race_start(void)
{
    if (race_started == 0) {
        race_started = sceKernelGetProcessTimeWide();
    }
}

void clip_live_presented(void)
{
    if (race_started == 0 || failed || block == BLOCKS) {
        return;
    }
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (!measuring) {
        if (!VITA_GOG_CLIP_CONTINUOUS && now - race_started < UINT64_C(65000000)) {
            return;
        }
        if (VITA_GOG_CLIP_CONTINUOUS) {
            activate = true;
            block = BLOCKS;
            fputs("clip_live=active\n", report);
            fflush(report);
            return;
        }
        if (verified < VALIDATION_CALLS) {
            validating = true;
            if (now - race_started > UINT64_C(120000000)) {
                fprintf(report, "clip_live_verify=INCOMPLETE cases=%u rejected=%u\n", verified, rejected);
                fflush(report);
                failed = true;
                validating = false;
            }
            return;
        }
        if (now - race_started < UINT64_C(75000000)) {
            return;
        }
        measuring = true;
    } else if (++frames > WARMUP_FRAMES) {
        fprintf(report, "clip_live_frame block=%u mode=%s elapsed_us=%" PRIu64 " x86=%u arm=%u rejected=%u\n",
            block + 1, activate ? "arm" : "x86", now - previous_present, x86_calls, arm_calls, rejected);
        if (frames == WARMUP_FRAMES + MEASURED_FRAMES) {
            frames = 0;
            ++block;
            activate = (block & 1) != 0 || block == BLOCKS;
            if (block == BLOCKS) {
                fputs("clip_live_benchmark=complete\n", report);
            }
        }
        fflush(report);
    }
    previous_present = now;
    x86_calls = arm_calls = rejected = 0;
}

bool clip_live_active(void)
{
    return activate && !failed;
}
