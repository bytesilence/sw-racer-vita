#include "light_live.h"

#include "light_geometry.h"

#include <inttypes.h>
#include <math.h>
#include <string.h>
#include <unicorn/x86.h>

enum {
    LIGHT_CALL = 0x0048f4cb, GATE_CODE = 0x12004000, GATE_MODE = 0x12005000, PAGE = 4096,
    DATA_BEGIN = 0x004b2000, DATA_END = 0x00ecd61c, HEAP_BEGIN = 0x61000000, HEAP_END = 0x63000000,
    X87_COMPARE_FLAGS = 0x4500, VALIDATION_CALLS = 512,
};

static FILE *report;
static ClipImage image, writable_data;
static LightMesh mesh;
static LightCall guest;
static void *output;
static size_t output_bytes;
static uint16_t expected_status;
static uint8_t gate_mode;
static unsigned verified, arm_count, fallback_count, vertex_count;
static bool race, pending, failed, reported;

static bool overlaps_output(uint32_t address, size_t size)
{
    return (uint64_t)address < (uint64_t)guest.out + output_bytes && (uint64_t)guest.out < (uint64_t)address + size;
}

static bool separate_buffers(uint32_t sp)
{
    const size_t points = guest.count, lights = guest.light_count;
    if (overlaps_output(sp - 4, sizeof(guest) + 4)
        || overlaps_output(guest.normals, points * sizeof(mesh.normals[0]))
        || overlaps_output(guest.xyz, points * sizeof(mesh.xyz[0]))
        || overlaps_output(guest.base_color, points * sizeof(mesh.base_color[0]))
        || overlaps_output(guest.lights, lights * sizeof(uint32_t))
        || overlaps_output(guest.vectors, lights * sizeof(mesh.vectors[0]))
        || overlaps_output(CAMERA_REF, sizeof(uint32_t))
        || overlaps_output(mesh.camera_address + CAMERA_AMBIENT, 12)) {
        return false;
    }
    for (size_t i = 0; i < lights; ++i) {
        if (overlaps_output(mesh.light_addresses[i], sizeof(mesh.light[0]))) {
            return false;
        }
    }
    return true;
}

static bool prepare(uc_engine *uc)
{
    uint32_t sp;
    uint16_t control, status, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&sp, &control, &status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff || sp < 4
        || uc_mem_read(uc, sp, &guest, sizeof(guest)) != UC_ERR_OK || guest.reference != LIGHT_CALL + 5
        || !light_read_mesh(uc, &image, &guest, &mesh)) {
        return false;
    }
    output_bytes = guest.count * sizeof(mesh.native[0]);
    output = clip_image_pointer(&writable_data, guest.out, output_bytes);
    // The Win32 shim commits all heap chunks as read/write. A successful read
    // also proves that this complete output range has already been committed.
    if (!output && (guest.out < HEAP_BEGIN || guest.out > HEAP_END - output_bytes
        || uc_mem_read(uc, guest.out, mesh.original, output_bytes) != UC_ERR_OK)) {
        return false;
    }
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if ((fpscr & UINT32_C(0x00c00000)) != 0 || !separate_buffers(sp)) {
        return false;
    }
    const uint16_t compare = light_render_mesh(&mesh, status);
    for (uint32_t i = 0; i < mesh.count; ++i) {
        for (unsigned j = 0; j < 4; ++j) {
            if (!isfinite(mesh.native[i][j])) {
                return false;
            }
        }
    }
    expected_status = (status & ~X87_COMPARE_FLAGS) | (compare & X87_COMPARE_FLAGS);
    return true;
}

static bool set_gate(uc_engine *uc, uint8_t mode)
{
    if (gate_mode != mode && uc_mem_write(uc, GATE_MODE, &mode, sizeof(mode)) != UC_ERR_OK) {
        fputs("light_live_error=gate_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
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
    pending = false;
    if (!race || failed || !prepare(uc)) {
        ++fallback_count;
        set_gate(uc, 0);
        return;
    }
    if (verified < VALIDATION_CALLS) {
        pending = true;
        set_gate(uc, 0);
        return;
    }
    if (!set_gate(uc, 1)) {
        return;
    }
    // The only caller reloads all three volatile integer registers immediately.
    if (uc_reg_write(uc, UC_X86_REG_FPSW, &expected_status) != UC_ERR_OK
        || (!output && uc_mem_write(uc, guest.out, mesh.native, output_bytes) != UC_ERR_OK)) {
        fputs("light_live_error=guest_write\n", report);
        fflush(report);
        uc_emu_stop(uc);
        return;
    }
    if (output) {
        memcpy(output, mesh.native, output_bytes);
    }
    ++arm_count;
    vertex_count += mesh.count;
    if (!reported) {
        reported = true;
        fputs("light_live=active\n", report);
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
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&status, &tags};
    const bool fpu = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && tags == 0xffff && status == expected_status;
    const bool copied = output || uc_mem_read(uc, guest.out, mesh.original, output_bytes) == UC_ERR_OK;
    const bool matches = copied && memcmp(output ? output : mesh.original, mesh.native, output_bytes) == 0;
    if (!fpu || !matches) {
        fprintf(report, "light_live_verify=FAIL cases=%u points=%" PRIu32 " lights=%" PRIu32
            " output=%d x87=%04x/%04x tags=%04x\n", verified, mesh.count, mesh.light_count,
            matches, status, expected_status, tags);
        failed = true;
        fflush(report);
    } else if (++verified == VALIDATION_CALLS) {
        fprintf(report, "light_live_verify=PASS cases=%u\n", verified);
        fflush(report);
    }
}

bool light_live_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    writable_data = (ClipImage){clip_image_pointer(&image, DATA_BEGIN, DATA_END - DATA_BEGIN), DATA_BEGIN, DATA_END - DATA_BEGIN};
    if (!writable_data.bytes) {
        return false;
    }
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 6, 0x9d, 0xe9, 0, 0, 0, 0, 0x9d, 0xc3};
    uint8_t original[5], call[] = {0xe8, 0, 0, 0, 0};
    const uint32_t mode_address = GATE_MODE, original_jump = LIGHT_ENTRY - (GATE_CODE + 16);
    const uint32_t target = GATE_CODE - (LIGHT_CALL + sizeof(call));
    const uint32_t expected_call = LIGHT_ENTRY - (LIGHT_CALL + sizeof(call));
    memcpy(gate + 3, &mode_address, sizeof(mode_address));
    memcpy(gate + 12, &original_jump, sizeof(original_jump));
    memcpy(call + 1, &target, sizeof(target));
    uc_hook entry, exit;
    return uc_mem_read(uc, LIGHT_CALL, original, sizeof(original)) == UC_ERR_OK
        && original[0] == 0xe8 && memcmp(original + 1, &expected_call, sizeof(expected_call)) == 0
        && uc_mem_map(uc, GATE_CODE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, GATE_MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE_CODE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, LIGHT_CALL, call, sizeof(call)) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_gate, NULL, GATE_CODE, GATE_CODE) == UC_ERR_OK
        && uc_hook_add(uc, &exit, UC_HOOK_CODE, on_return, NULL, LIGHT_RETURN, LIGHT_RETURN) == UC_ERR_OK;
}

void light_live_start(void)
{
    race = true;
}

void light_live_present(bool driving)
{
    if (driving) {
        fprintf(report, "light_live_frame arm=%u x86=%u vertices=%u checked=%u\n",
            arm_count, fallback_count, vertex_count, verified);
    }
    arm_count = fallback_count = vertex_count = 0;
}
