#include "camera_projection.h"
#include "projection_math.h"

#include <string.h>
#include <unicorn/x86.h>

enum {
    ENTRY = 0x00490310, EPILOGUE = 0x00490396, RETURN = 0x00490399,
    CAMERA_REF = 0x00df7f2c, MIRROR_REF = 0x00ecc42c,
    DATA_BEGIN = 0x004b2000, DATA_END = 0x00ecd61c,
    HEAP_BEGIN = 0x61000000, HEAP_END = 0x63000000,
    GATE_CODE = 0x12008000, GATE_MODE = 0x12009000, PAGE = 4096,
    MAX_POINTS = 512, VALIDATION_CALLS = 128,
};

typedef struct {
    uint32_t destination, source, count;
} ProjectionCall;

typedef struct {
    uint32_t width, reserved, enabled;
} MirrorSettings;

static FILE *report;
static ClipImage image, writable_data;
static ProjectionCall guest;
static float input[MAX_POINTS][3], projected[MAX_POINTS][3], observed[MAX_POINTS][3];
static void *output;
static size_t output_size;
static uint32_t source_end, output_end, last_depth, stack;
static uint16_t initial_status;
static uint8_t gate_mode;
static unsigned checked[2], pending_mode, arm_calls, x86_calls, vertices;
static bool race, pending, failed[2], active;

static bool overlaps(uint32_t a, size_t a_size, uint32_t b, size_t b_size)
{
    return (uint64_t)a < (uint64_t)b + b_size && (uint64_t)b < (uint64_t)a + a_size;
}

static bool prepare(uc_engine *uc, unsigned *mode)
{
    uint16_t control, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&stack, &control, &initial_status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff || stack < 20 || stack > UINT32_MAX - 16
        || uc_mem_read(uc, stack + 4, &guest, sizeof(guest)) != UC_ERR_OK
        || guest.count == 0 || guest.count > MAX_POINTS) {
        return false;
    }
    MirrorSettings mirror;
    uint32_t camera, canvas;
    float focal, center[2];
    if (!clip_read_guest(uc, &image, MIRROR_REF, &mirror, sizeof(mirror))
        || !clip_read_guest(uc, &image, CAMERA_REF, &camera, sizeof(camera)) || camera > UINT32_MAX - 0x40
        || !clip_read_guest(uc, &image, camera + 4, &canvas, sizeof(canvas)) || canvas > UINT32_MAX - 0x10
        || !clip_read_guest(uc, &image, camera + 0x3c, &focal, sizeof(focal))
        || !clip_read_guest(uc, &image, canvas + 8, center, sizeof(center))
        || !projection_regular_value(focal) || !projection_regular_value(center[0]) || !projection_regular_value(center[1])) {
        return false;
    }
    *mode = mirror.enabled == 1;
    if (failed[*mode]) {
        return false;
    }
    output_size = guest.count * sizeof(input[0]);
    if (guest.source > UINT32_MAX - output_size || guest.destination > UINT32_MAX - output_size
        || overlaps(guest.source, output_size, stack - 20, 20)
        || overlaps(guest.destination, output_size, guest.source, output_size)
        || overlaps(guest.destination, output_size, stack - 20, 36)
        || overlaps(guest.destination, output_size, CAMERA_REF, sizeof(camera))
        || overlaps(guest.destination, output_size, MIRROR_REF, sizeof(mirror))
        || overlaps(guest.destination, output_size, camera, 0x40)
        || overlaps(guest.destination, output_size, canvas, 0x10)
        || !clip_read_guest(uc, &image, guest.source, input, output_size)) {
        return false;
    }
    output = clip_image_pointer(&writable_data, guest.destination, output_size);
    if (!output && (guest.destination < HEAP_BEGIN || guest.destination > HEAP_END - output_size
        || uc_mem_read(uc, guest.destination, observed, output_size) != UC_ERR_OK)) {
        return false;
    }
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (fpscr & UINT32_C(0x00c00000)) {
        return false;
    }
    const double width = (int32_t)mirror.width;
    for (uint32_t i = 0; i < guest.count; ++i) {
        if (!project_square_point(input[i], focal, center, *mode, width, projected[i])) {
            return false;
        }
    }
    source_end = guest.source + output_size;
    output_end = guest.destination + output_size;
    memcpy(&last_depth, &input[guest.count - 1][1], sizeof(last_depth));
    return true;
}

static void stop_on_error(uc_engine *uc, const char *reason)
{
    fprintf(report, "camera_projection_error=%s\n", reason);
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
    (void)address;
    (void)size;
    (void)unused;
    unsigned mode;
    if (!race || !prepare(uc, &mode)) {
        ++x86_calls;
        set_gate(uc, 0);
        return;
    }
    if (checked[mode] < VALIDATION_CALLS) {
        ++x86_calls;
        pending_mode = mode;
        pending = set_gate(uc, 0);
        return;
    }
    if (!set_gate(uc, 1)) {
        return;
    }
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX};
    void *values[] = {&source_end, &output_end, &last_depth};
    if (uc_reg_write_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (!output && uc_mem_write(uc, guest.destination, projected, output_size) != UC_ERR_OK)) {
        stop_on_error(uc, "guest_write");
        return;
    }
    if (output) {
        memcpy(output, projected, output_size);
    }
    ++arm_calls;
    vertices += guest.count;
    if (!active) {
        active = true;
        fputs("camera_projection=active\n", report);
        fflush(report);
    }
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
    uint32_t eax = 0, ecx = 0, edx = 0, sp = 0;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_ESP,
        UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&eax, &ecx, &edx, &sp, &status, &tags};
    const bool read = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK;
    const bool matches = clip_read_guest(uc, &writable_data, guest.destination, observed, output_size)
        && memcmp(projected, observed, output_size) == 0;
    const bool integers = read && eax == source_end && ecx == output_end && edx == last_depth && sp == stack;
    if (!matches || !integers || tags != 0xffff || status != initial_status) {
        failed[pending_mode] = true;
        fprintf(report, "camera_projection_verify=FAIL mirror=%u cases=%u output=%d regs=%d x87=%04x/%04x tags=%04x\n",
            pending_mode, checked[pending_mode], matches, integers, status, initial_status, tags);
        fflush(report);
    } else if (++checked[pending_mode] == VALIDATION_CALLS) {
        fprintf(report, "camera_projection_verify=PASS mirror=%u cases=%u\n", pending_mode, checked[pending_mode]);
        fflush(report);
    }
}

bool camera_projection_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    writable_data = (ClipImage){clip_image_pointer(&image, DATA_BEGIN, DATA_END - DATA_BEGIN), DATA_BEGIN, DATA_END - DATA_BEGIN};
    // Fallback replays the copied prologue. The ARM path rejoins the original epilogue so ESP and flags agree.
    const uint8_t original[] = {0x83, 0xec, 0x08, 0xa1, 0x2c, 0x7f, 0xdf, 0x00};
    uint8_t installed[sizeof(original)], patch[] = {0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 14, 0x9d,
        0, 0, 0, 0, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0, 0x9d, 0x83, 0xec, 0x08, 0xe9, 0, 0, 0, 0};
    const uint32_t mode = GATE_MODE, target = GATE_CODE - (ENTRY + 5);
    const uint32_t fallback = ENTRY + sizeof(original) - (GATE_CODE + 24), epilogue = EPILOGUE - (GATE_CODE + sizeof(gate));
    memcpy(patch + 1, &target, sizeof(target));
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 11, original, sizeof(original));
    memcpy(gate + 20, &fallback, sizeof(fallback));
    memcpy(gate + 29, &epilogue, sizeof(epilogue));
    uc_hook entry, exit;
    return writable_data.bytes && uc_mem_read(uc, ENTRY, installed, sizeof(installed)) == UC_ERR_OK
        && memcmp(installed, original, sizeof(original)) == 0
        && uc_mem_map(uc, GATE_CODE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, GATE_MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE_CODE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, ENTRY, patch, sizeof(patch)) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_gate, NULL, GATE_CODE, GATE_CODE) == UC_ERR_OK
        && uc_hook_add(uc, &exit, UC_HOOK_CODE, on_return, NULL, RETURN, RETURN) == UC_ERR_OK;
}

void camera_projection_race_start(void)
{
    race = true;
}

void camera_projection_present(bool driving)
{
    if (driving) {
        fprintf(report, "camera_projection_frame arm=%u x86=%u vertices=%u checked=%u/%u\n",
            arm_calls, x86_calls, vertices, checked[0], checked[1]);
    }
    arm_calls = x86_calls = vertices = 0;
}
