#include "pod_contact_live.h"
#include "pod_contact_state.h"

#include <inttypes.h>
#include <string.h>
#include <unicorn/x86.h>

#include "cpu.h"

enum {
    CONTACT_START = 0x00479f78, CONTACT_DONE = 0x0047a053,
    CONSTANTS = 0x004ac000, CONSTANT_BYTES = 0x2000, DELTA = 0x00e22a40, SLOPE_ANGLE = 0x00e2712c,
    GATE = 0x12016000, MODE = 0x12017000, PAGE = 4096, X87_FLAGS = 0x4700,
    POD_SIZE = 0x314, POD_FLAGS = 0x60, POD_SCRAPE = 0x16c, MAGNET = 0x400, LOCAL = 0x20,
    STACK_PREFIX = 128, FRAME_WORDS = 0xe4 / 4,
    VERIFY_CALLS = 128, VERIFY_LOCAL = 8, VERIFY_AI = 8,
};

typedef struct {
    unsigned local, ai;
    bool failed, active;
} ContactCheck;

typedef struct {
    uint32_t stack, pod, position, normal, distance;
    uint16_t status;
    uint32_t frame[STACK_PREFIX + FRAME_WORDS];
    uint32_t pod_data[POD_SIZE / 4], position_data[3], normal_data[3];
    PodContactState state;
    bool local;
} ContactStep;

static FILE *report;
static ClipImage image;
static ContactStep step;
static ContactCheck checks[2], *pending;
static uint8_t gate_mode;
static uc_hook reference;
static bool racing;
static unsigned native_calls, fallback_calls, deferred_events;

void L_00479F78(CPU *cpu, PodContactState *state);

static bool ranges_overlap(uint32_t a, size_t a_size, uint32_t b, size_t b_size)
{
    return (uint64_t)a < (uint64_t)b + b_size && (uint64_t)b < (uint64_t)a + a_size;
}

static ContactCheck *prepare(uc_engine *uc)
{
    uint32_t flags1;
    uint16_t status, control, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_ESI, UC_X86_REG_EDI, UC_X86_REG_EBX,
        UC_X86_REG_EAX, UC_X86_REG_FPSW, UC_X86_REG_FPCW, UC_X86_REG_FPTAG};
    void *values[] = {&step.stack, &step.pod, &step.position, &step.normal, &flags1, &status, &control, &tags};
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff || (status & 0x3800) || (fpscr & 0x00c00000)
        || ((step.stack | step.pod | step.position | step.normal) & 3)
        || step.pod > UINT32_MAX - POD_SIZE
        || ranges_overlap(step.pod, POD_SIZE, step.position, sizeof(step.position_data))
        || ranges_overlap(step.pod, POD_SIZE, step.normal, sizeof(step.normal_data))
        || ranges_overlap(step.pod, POD_SIZE, step.stack, FRAME_WORDS * sizeof(uint32_t))
        || ranges_overlap(step.position, sizeof(step.position_data), step.normal, sizeof(step.normal_data))
        || ranges_overlap(step.position, sizeof(step.position_data), step.stack, FRAME_WORDS * sizeof(uint32_t))
        || ranges_overlap(step.normal, sizeof(step.normal_data), step.stack, FRAME_WORDS * sizeof(uint32_t))) {
        return NULL;
    }
    ContactCheck *check = &checks[(flags1 & MAGNET) != 0];
    uint32_t *frame = step.frame + STACK_PREFIX;
    if (check->failed || uc_mem_read(uc, step.stack, frame, FRAME_WORDS * sizeof(*frame)) != UC_ERR_OK
        || frame[0xd4 / 4] != step.pod || frame[0xd8 / 4] != step.position
        || frame[0xdc / 4] != step.pod + POD_SCRAPE || frame[0xe0 / 4] != step.normal
        || !clip_read_guest(uc, &image, step.pod, step.pod_data, sizeof(step.pod_data))
        || !clip_read_guest(uc, &image, step.position, step.position_data, sizeof(step.position_data))
        || !clip_read_guest(uc, &image, step.normal, step.normal_data, sizeof(step.normal_data))
        || !clip_read_guest(uc, &image, DELTA, &step.state.delta, sizeof(step.state.delta))
        || !clip_read_guest(uc, &image, SLOPE_ANGLE, &step.state.slope_angle, sizeof(step.state.slope_angle))
        || !(step.state.delta >= 0 && step.state.delta <= 0.25)) {
        return NULL;
    }

    step.local = (step.pod_data[POD_FLAGS / 4] & LOCAL) != 0;
    // The original callee receives these pointers into the pod and its caller's frame.
    frame[0xd4 / 4] = (uintptr_t)step.pod_data;
    frame[0xd8 / 4] = (uintptr_t)step.position_data;
    frame[0xdc / 4] = (uintptr_t)step.pod_data + POD_SCRAPE;
    frame[0xe0 / 4] = (uintptr_t)step.normal_data;
    CPU cpu = {
        .esp = (uintptr_t)frame, .esi = (uintptr_t)step.pod_data, .edi = (uintptr_t)step.position_data,
        .ebx = (uintptr_t)step.normal_data, .eax = flags1, .fpu_sw = status & X87_FLAGS,
    };
    step.state.has_event = false;
    L_00479F78(&cpu, &step.state);
    if (step.state.has_event) {
        ++deferred_events;
        return NULL;
    }
    if (cpu.esp != (uintptr_t)(frame + 1) || cpu.fpu_top != 0
        || cpu.esi != (uintptr_t)step.pod_data || cpu.edi != (uintptr_t)step.position_data
        || cpu.ebx != (uintptr_t)step.normal_data) {
        return NULL;
    }
    step.distance = cpu.ebp;
    step.status = (status & ~X87_FLAGS) | (cpu.fpu_sw & X87_FLAGS);
    return check;
}

static void stop_on_error(uc_engine *uc, const char *message)
{
    fprintf(report, "pod_contact_error=%s\n", message);
    fflush(report);
    uc_emu_stop(uc);
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    pending = racing ? prepare(uc) : NULL;
    const uint8_t use_native = pending && pending->active;
    if (use_native != gate_mode && uc_mem_write(uc, MODE, &use_native, sizeof(use_native)) != UC_ERR_OK) {
        stop_on_error(uc, "gate_write");
        return;
    }
    gate_mode = use_native;
    if (!use_native) {
        ++fallback_calls;
        return;
    }
    pending = NULL;
    const int regs[] = {UC_X86_REG_EBP, UC_X86_REG_FPSW};
    void *values[] = {&step.distance, &step.status};
    const uint32_t *frame = step.frame + STACK_PREFIX;
    if (uc_reg_write_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || uc_mem_write(uc, step.pod, step.pod_data, sizeof(step.pod_data)) != UC_ERR_OK
        || uc_mem_write(uc, step.position, step.position_data, sizeof(step.position_data)) != UC_ERR_OK
        || uc_mem_write(uc, step.normal, step.normal_data, sizeof(step.normal_data)) != UC_ERR_OK
        || uc_mem_write(uc, step.stack + 0x10, frame + 0x10 / 4, sizeof(uint32_t)) != UC_ERR_OK
        || uc_mem_write(uc, step.stack + 0x2c, frame + 0x2c / 4, 6 * sizeof(uint32_t)) != UC_ERR_OK
        || uc_mem_write(uc, SLOPE_ANGLE, &step.state.slope_angle, sizeof(step.state.slope_angle)) != UC_ERR_OK) {
        stop_on_error(uc, "state_write");
        return;
    }
    ++native_calls;
}

static bool verify_words(uc_engine *uc, const char *name, uint32_t address, const void *expected, size_t bytes)
{
    uint32_t actual[POD_SIZE / 4];
    if (!clip_read_guest(uc, &image, address, actual, bytes)) {
        return false;
    }
    if (memcmp(actual, expected, bytes) == 0) {
        return true;
    }
    for (size_t offset = 0; offset < bytes; offset += sizeof(uint32_t)) {
        uint32_t word;
        memcpy(&word, (const uint8_t *)expected + offset, sizeof(word));
        if (actual[offset / sizeof(word)] != word) {
            fprintf(report, "pod_contact_difference area=%s offset=%zx got=%08" PRIx32 " expected=%08" PRIx32 "\n",
                name, offset, actual[offset / sizeof(word)], word);
            break;
        }
    }
    return false;
}

static void on_reference(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    ContactCheck *check = pending;
    pending = NULL;
    if (!check) {
        return;
    }
    uint32_t stack = 0, pod = 0, position = 0, normal = 0, distance = 0;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_ESI, UC_X86_REG_EDI, UC_X86_REG_EBX,
        UC_X86_REG_EBP, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&stack, &pod, &position, &normal, &distance, &status, &tags};
    const bool registers = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && stack == step.stack && pod == step.pod && position == step.position && normal == step.normal
        && distance == step.distance && status == step.status && tags == 0xffff;
    const uint32_t *frame = step.frame + STACK_PREFIX;
    unsigned differences = 0;
    differences |= !verify_words(uc, "pod", pod, step.pod_data, sizeof(step.pod_data)) ? 1 : 0;
    differences |= !verify_words(uc, "position", position, step.position_data, sizeof(step.position_data)) ? 2 : 0;
    differences |= !verify_words(uc, "normal", normal, step.normal_data, sizeof(step.normal_data)) ? 4 : 0;
    differences |= !verify_words(uc, "distance", stack + 0x10, frame + 0x10 / 4, sizeof(uint32_t)) ? 8 : 0;
    differences |= !verify_words(uc, "slope", stack + 0x2c, frame + 0x2c / 4, 6 * sizeof(uint32_t)) ? 16 : 0;
    differences |= !verify_words(uc, "angle", SLOPE_ANGLE, &step.state.slope_angle, sizeof(float)) ? 32 : 0;
    const unsigned magnet = check == &checks[1];
    if (differences || !registers) {
        check->failed = true;
        fprintf(report, "pod_contact_verify=FAIL magnet=%u local=%u ai=%u memory=0x%x regs=%d"
            " distance=%08" PRIx32 "/%08" PRIx32 " x87=%04x/%04x tags=%04x\n",
            magnet, check->local, check->ai, differences, registers, distance, step.distance, status, step.status, tags);
        fflush(report);
        return;
    }
    check->local += step.local;
    check->ai += !step.local;
    if (check->local + check->ai >= VERIFY_CALLS && check->local >= VERIFY_LOCAL && check->ai >= VERIFY_AI) {
        check->active = true;
        fprintf(report, "pod_contact_verify=PASS magnet=%u local=%u ai=%u\n", magnet, check->local, check->ai);
        fflush(report);
    }
}

bool pod_contact_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    step.state.constants = clip_image_pointer(&image, CONSTANTS, CONSTANT_BYTES);
    const uint8_t displaced[] = {0xf6, 0xc4, 0x04, 0x89, 0x46, 0x64};
    uint8_t original[sizeof(displaced)], jump[] = {0xe9, 0, 0, 0, 0, 0x90};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 12, 0x9d,
        0, 0, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0, 0x9d, 0xe9, 0, 0, 0, 0};
    const uint32_t mode = MODE, start = GATE - (CONTACT_START + 5);
    const uint32_t original_path = CONTACT_START + sizeof(displaced) - (GATE + 22);
    const uint32_t native_path = CONTACT_DONE - (GATE + sizeof(gate));
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 11, displaced, sizeof(displaced));
    memcpy(gate + 18, &original_path, sizeof(original_path));
    memcpy(gate + 24, &native_path, sizeof(native_path));
    memcpy(jump + 1, &start, sizeof(start));
    uc_hook hook;
    return step.state.constants
        && uc_mem_read(uc, CONTACT_START, original, sizeof(original)) == UC_ERR_OK
        && memcmp(original, displaced, sizeof(displaced)) == 0
        && uc_mem_map(uc, GATE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, CONTACT_START, jump, sizeof(jump)) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_gate, NULL, GATE, GATE) == UC_ERR_OK
        && uc_hook_add(uc, &reference, UC_HOOK_CODE, on_reference, NULL, CONTACT_DONE, CONTACT_DONE) == UC_ERR_OK;
}

void pod_contact_race_start(void)
{
    racing = true;
}

void pod_contact_present(bool driving)
{
    if (driving) {
        fprintf(report, "pod_contact_frame arm=%u fallback=%u events=%u checked=%u/%u/%u/%u\n",
            native_calls, fallback_calls, deferred_events, checks[0].local, checks[0].ai, checks[1].local, checks[1].ai);
    }
    native_calls = fallback_calls = deferred_events = 0;
}
