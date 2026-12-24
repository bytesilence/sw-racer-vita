#include "model_color.h"

#include <string.h>
#include <unicorn/x86.h>

enum {
    COLOR_CALL = 0x0044ce32, COLOR_ENTRY = 0x00432b80,
    COLOR_RETURN = 0x00432cbd, COLOR_RETURN_FLAT = 0x00432d2f,
    GATE_CODE = 0x12006000, GATE_MODE = 0x12007000, PAGE = 4096,
    DATA_BEGIN = 0x004b2000, DATA_END = 0x00ecd61c,
    HEAP_BEGIN = 0x61000000, HEAP_END = 0x63000000,
    MAX_VERTICES = 512, VALIDATION_CALLS = 64, COLOR_VARIANTS = 12,
};

typedef struct {
    uint32_t address;
    void *mapped;
} ColorOutput;

typedef struct {
    unsigned verified;
    bool failed;
} ColorValidation;

static FILE *report;
static ClipImage image, writable_data;
static ColorOutput outputs[2];
static float converted[MAX_VERTICES][4], observed[MAX_VERTICES][4];
static uint8_t source[MAX_VERTICES][16];
static size_t output_size;
static uint16_t expected_status;
static uint8_t gate_mode;
static unsigned checked, arm_count, x86_count, vertices;
static ColorValidation validation[COLOR_VARIANTS];
static ColorValidation *pending;
static bool race, active;

static bool overlaps(uint32_t a, size_t a_size, uint32_t b, size_t b_size)
{
    return (uint64_t)a < (uint64_t)b + b_size && (uint64_t)b < (uint64_t)a + a_size;
}

static bool prepare(uc_engine *uc, unsigned *points, unsigned *variant)
{
    uint32_t sp, frame[3], mesh[0x8c / 4], model[14], material[4];
    uint16_t control, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&sp, &control, &expected_status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || tags != 0xffff || (control & 0x0f00) != 0x0200 || sp < 44
        || uc_mem_read(uc, sp, frame, sizeof(frame)) != UC_ERR_OK || frame[0] != COLOR_CALL + 5
        || !clip_read_guest(uc, &image, frame[1], mesh, sizeof(mesh))
        || !clip_read_guest(uc, &image, frame[2], model, sizeof(model)) || model[0] == 0
        || !clip_read_guest(uc, &image, model[0], material, sizeof(material))) {
        return false;
    }

    const unsigned mode = mesh[0x88 / 4], count = mesh[0x74 / 4];
    const bool flat = (material[0] & 0x11) != 0 || (mode & 4) != 0;
    const bool uses_vertices = !flat || (mode & 4) != 0;
    // Verify each color formula separately, including the RGB and alpha tint switches.
    *variant = (mode & 3) + ((mode & 4) != 0 ? 8 : flat ? 4 : 0);
    if (validation[*variant].failed || count == 0 || count > MAX_VERTICES) {
        return false;
    }
    output_size = count * sizeof(converted[0]);
    const size_t source_size = uses_vertices ? count * sizeof(source[0]) : 0;
    uint32_t tint_address = material[3];
    uint8_t rgba[4];
    if (tint_address && (mode & 3) != 0) {
        if (tint_address > UINT32_MAX - 0x26
            || !clip_read_guest(uc, &image, tint_address + 0x22, rgba, sizeof(rgba))) {
            return false;
        }
    }
    if (uses_vertices && (!model[13] || !clip_read_guest(uc, &image, model[13], source, source_size))) {
        return false;
    }
    if (mesh[0x54 / 4] != mesh[0x58 / 4]
        && overlaps(mesh[0x54 / 4], output_size, mesh[0x58 / 4], output_size)) {
        return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t address = mesh[0x54 / 4 + i];
        if (overlaps(address, output_size, sp - 44, 44 + sizeof(frame))
            || overlaps(address, output_size, frame[1], sizeof(mesh))
            || overlaps(address, output_size, frame[2], sizeof(model))
            || overlaps(address, output_size, model[0], sizeof(material))
            || (tint_address && overlaps(address, output_size, tint_address, 0x26))
            || (uses_vertices && overlaps(address, output_size, model[13], source_size))) {
            return false;
        }
        outputs[i] = (ColorOutput){address, clip_image_pointer(&writable_data, address, output_size)};
        if (!outputs[i].mapped && (address < HEAP_BEGIN || address > HEAP_END - output_size
            || uc_mem_read(uc, address, observed, output_size) != UC_ERR_OK)) {
            return false;
        }
    }

    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (fpscr & UINT32_C(0x00c00000)) {
        return false;
    }
    const float scale = 0x1.010102p-8f;
    float tint[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    for (unsigned channel = 0; channel < 4; ++channel) {
        if (tint_address && (mode & (channel == 3 ? 2 : 1))) {
            tint[channel] = rgba[channel] * scale;
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned channel = 0; channel < 4; ++channel) {
            // The original rounds the tint to float, then uses two x87 double-precision multiplies.
            converted[i][channel] = !flat || (channel == 3 && (mode & 4))
                ? (float)((double)source[i][12 + channel] * tint[channel] * scale) : tint[channel];
        }
    }
    *points = count;
    return true;
}

static bool set_gate(uc_engine *uc, uint8_t mode)
{
    if (mode == gate_mode || uc_mem_write(uc, GATE_MODE, &mode, sizeof(mode)) == UC_ERR_OK) {
        gate_mode = mode;
        return true;
    }
    fputs("model_color_error=gate_write\n", report);
    fflush(report);
    uc_emu_stop(uc);
    return false;
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    unsigned count, variant;
    if (!race || !prepare(uc, &count, &variant)) {
        ++x86_count;
        set_gate(uc, 0);
        return;
    }
    if (validation[variant].verified < VALIDATION_CALLS) {
        ++x86_count;
        if (set_gate(uc, 0)) {
            pending = &validation[variant];
        }
        return;
    }
    if (!set_gate(uc, 1)) {
        return;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (outputs[i].mapped) {
            memcpy(outputs[i].mapped, converted, output_size);
        } else if (uc_mem_write(uc, outputs[i].address, converted, output_size) != UC_ERR_OK) {
            fputs("model_color_error=guest_write\n", report);
            fflush(report);
            uc_emu_stop(uc);
            return;
        }
    }
    // The sole caller overwrites the volatile integer registers and arithmetic flags.
    ++arm_count;
    vertices += count;
    if (!active) {
        active = true;
        fputs("model_color=active\n", report);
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
    ColorValidation *result = pending;
    pending = NULL;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&status, &tags};
    bool matches = true;
    for (unsigned i = 0; i < 2; ++i) {
        matches = matches && clip_read_guest(uc, &writable_data, outputs[i].address, observed, output_size)
            && memcmp(observed, converted, output_size) == 0;
    }
    if (!matches || uc_reg_read_batch(uc, regs, values, 2) != UC_ERR_OK || status != expected_status || tags != 0xffff) {
        result->failed = true;
        fprintf(report, "model_color_verify=FAIL variant=%u cases=%u bytes=%zu output=%d x87=%04x/%04x tags=%04x\n",
            (unsigned)(result - validation), result->verified, output_size, matches, status, expected_status, tags);
        fflush(report);
    } else {
        ++checked;
        if (++result->verified == VALIDATION_CALLS) {
            fprintf(report, "model_color_verify=PASS variant=%u cases=%u\n",
                (unsigned)(result - validation), result->verified);
            fflush(report);
        }
    }
}

bool model_color_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    writable_data = (ClipImage){clip_image_pointer(&image, DATA_BEGIN, DATA_END - DATA_BEGIN), DATA_BEGIN, DATA_END - DATA_BEGIN};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 6, 0x9d, 0xe9, 0, 0, 0, 0, 0x9d, 0xc3};
    uint8_t original[5], call[] = {0xe8, 0, 0, 0, 0};
    const uint32_t mode = GATE_MODE, jump = COLOR_ENTRY - (GATE_CODE + 16);
    const uint32_t target = GATE_CODE - (COLOR_CALL + sizeof(call));
    const uint32_t expected = COLOR_ENTRY - (COLOR_CALL + sizeof(call));
    memcpy(gate + 3, &mode, sizeof(mode));
    memcpy(gate + 12, &jump, sizeof(jump));
    memcpy(call + 1, &target, sizeof(target));
    uc_hook entry, per_vertex_return, flat_return;
    return writable_data.bytes && uc_mem_read(uc, COLOR_CALL, original, sizeof(original)) == UC_ERR_OK
        && original[0] == 0xe8 && memcmp(original + 1, &expected, sizeof(expected)) == 0
        && uc_mem_map(uc, GATE_CODE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, GATE_MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE_CODE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, COLOR_CALL, call, sizeof(call)) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_gate, NULL, GATE_CODE, GATE_CODE) == UC_ERR_OK
        && uc_hook_add(uc, &per_vertex_return, UC_HOOK_CODE, on_return, NULL, COLOR_RETURN, COLOR_RETURN) == UC_ERR_OK
        && uc_hook_add(uc, &flat_return, UC_HOOK_CODE, on_return, NULL, COLOR_RETURN_FLAT, COLOR_RETURN_FLAT) == UC_ERR_OK;
}

void model_color_race_start(void)
{
    race = true;
}

void model_color_present(bool driving)
{
    if (driving) {
        fprintf(report, "model_color_frame arm=%u x86=%u vertices=%u checked=%u\n",
            arm_count, x86_count, vertices, checked);
    }
    arm_count = x86_count = vertices = 0;
}
