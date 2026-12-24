#include "race_rotation_live.h"

#include <inttypes.h>
#include <string.h>
#include <psp2/kernel/processmgr.h>
#include <unicorn/x86.h>

#include "cpu.h"

enum {
    ANIMATION = 0x00425ba0, ROTATION = 0x00431150, CONSTANTS = 0x004ac000,
    GATE = 0x1201e000, MODE = 0x1201f000, PAGE = 4096,
    X87_FLAGS = 0x4700, CPU_FLAGS = 0x08d5, VERIFY_CALLS = 128,
    ANIM_FRAMES = 0x104 / 4, ANIM_TIMES = 0x11c / 4, ANIM_VALUES = 0x120 / 4,
    STACK_WORDS = 128,
};

typedef struct {
    uint32_t entry, gate, mode;
    uint32_t results[3];
    uint64_t arm_us, x86_us, reference_start;
    unsigned checked, arm, x86, samples, rejected;
    uint8_t gate_mode;
    bool pending, failed;
} RotationPath;

typedef struct {
    uint32_t guest;
    const void *host;
    size_t size;
} Relocation;

static RotationPath paths[] = {
    {.entry = ANIMATION, .gate = GATE, .mode = MODE},
    {.entry = ROTATION, .gate = GATE + 64, .mode = MODE + 1},
};
static FILE *report;
static ClipImage image;
static const uint8_t *constants;
static bool driving;
static uint32_t output_address, output[16], flags, guest_stack;
static uint16_t status;

void L_00425BA0(CPU *cpu, const uint8_t *constants);
void L_00431150(CPU *cpu, const uint8_t *constants);

static bool valid_range(uint32_t address, size_t size)
{
    return address && !(address & 3) && (uint64_t)address + size <= UINT32_MAX;
}

static bool read_guest(uc_engine *uc, uint32_t address, void *dst, size_t size)
{
    return valid_range(address, size) && clip_read_guest(uc, &image, address, dst, size);
}

static uint32_t guest_pointer(uint32_t value, const Relocation *maps, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t offset = value - (uintptr_t)maps[i].host;
        if (offset < maps[i].size) {
            return maps[i].guest + offset;
        }
    }
    return value;
}

static bool prepare(uc_engine *uc, RotationPath *path)
{
    uint16_t cw = 0, tags = 0;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_EFLAGS, UC_X86_REG_FPSW, UC_X86_REG_FPCW, UC_X86_REG_FPTAG};
    void *values[] = {&guest_stack, &flags, &status, &cw, &tags};
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    const bool animation = path->entry == ANIMATION;
    const size_t args_size = (animation ? 5 : 6) * sizeof(uint32_t);
    uint32_t scratch[STACK_WORDS + 6] = {0}, *frame = scratch + STACK_WORDS;
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(*regs)) != UC_ERR_OK
        || (cw & 0x0f00) != 0x0200 || tags != 0xffff || (status & 0x3800) || (fpscr & 0x00c00000)
        || guest_stack < STACK_WORDS * sizeof(uint32_t) || !read_guest(uc, guest_stack, frame, args_size)) {
        return false;
    }
    const size_t output_size = animation ? 16 : sizeof(output);
    output_address = frame[1];
    if (!valid_range(output_address, output_size)
        || ((uint64_t)output_address + output_size > guest_stack - STACK_WORDS * sizeof(uint32_t)
            && (uint64_t)guest_stack + args_size > output_address)
        || !read_guest(uc, output_address, output, output_size)) {
        return false;
    }
    frame[1] = (uintptr_t)output;
    Relocation maps[5] = {
        {output_address, output, output_size},
        {guest_stack - STACK_WORDS * sizeof(uint32_t), scratch, STACK_WORDS * sizeof(uint32_t) + args_size},
    };
    unsigned map_count = 2;
    uint32_t anim[ANIM_VALUES + 1] = {0};
    float key_times[2], key_values[2][4];
    if (animation) {
        const uint32_t key = frame[4];
        if (key >= 0x10000 || !valid_range(frame[2], sizeof(anim))
            || !read_guest(uc, frame[2] + ANIM_FRAMES * 4, anim + ANIM_FRAMES,
                (ANIM_VALUES - ANIM_FRAMES + 1) * sizeof(uint32_t))
            || key + 1 >= anim[ANIM_FRAMES]
            || !valid_range(anim[ANIM_TIMES], (key + 2) * sizeof(float))
            || !valid_range(anim[ANIM_VALUES], (key + 2) * sizeof(key_values[0]))) {
            return false;
        }
        const uint32_t times = anim[ANIM_TIMES] + key * sizeof(float);
        const uint32_t keys = anim[ANIM_VALUES] + key * sizeof(key_values[0]);
        float time;
        memcpy(&time, &frame[3], sizeof(time));
        if (!read_guest(uc, times, key_times, sizeof(key_times))
            || !read_guest(uc, keys, key_values, sizeof(key_values))
            || !(time > key_times[0] && time < key_times[1])) {
            return false;
        }
        for (unsigned i = 0; i < 2; ++i) {
            for (unsigned j = 0; j < 4; ++j) {
                if (!(fabsf(key_values[i][j]) <= 4096.0f)) {
                    return false;
                }
            }
        }
        maps[map_count++] = (Relocation){frame[2], anim, sizeof(anim)};
        maps[map_count++] = (Relocation){times, key_times, sizeof(key_times)};
        maps[map_count++] = (Relocation){keys, key_values, sizeof(key_values)};
        anim[ANIM_TIMES] = (uintptr_t)key_times;
        anim[ANIM_VALUES] = (uintptr_t)key_values;
        frame[2] = (uintptr_t)anim;
        frame[4] = 0;
    } else {
        for (unsigned i = 2; i < 6; ++i) {
            float value;
            memcpy(&value, &frame[i], sizeof(value));
            if (!(fabsf(value) <= 4096.0f)) {
                return false;
            }
        }
    }

    CPU cpu = {.esp = (uintptr_t)frame, .fpu_sw = status & X87_FLAGS};
    if (animation) {
        L_00425BA0(&cpu, constants);
    } else {
        L_00431150(&cpu, constants);
    }
    if (cpu.esp != (uintptr_t)(frame + 1) || cpu.fpu_top) {
        return false;
    }
    const uint32_t result[] = {cpu.eax, cpu.ecx, cpu.edx};
    for (unsigned i = 0; i < 3; ++i) {
        path->results[i] = guest_pointer(result[i], maps, map_count);
    }
    status = (status & ~X87_FLAGS) | (cpu.fpu_sw & X87_FLAGS);
    if (cpu.eip == 0x00481608) {
        // Normalization leaves the upper half of the destination pointer in EAX.
        // FNSTSW filled AX while the vector length was on top of the x87 stack.
        path->results[0] = (output_address & 0xffff0000u) | status | 0x3800u;
    }
    const uint32_t local_bytes = animation ? 0x50 : 0x20;
    flags_add32(&cpu, guest_stack - local_bytes, local_bytes);
    flags = (flags & ~CPU_FLAGS) | (eflags_pack(&cpu) & CPU_FLAGS);
    return true;
}

static const int result_regs[] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EFLAGS, UC_X86_REG_FPSW};

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)address;
    (void)size;
    RotationPath *path = user;
    path->reference_start = 0;
    const uint64_t begin = driving ? sceKernelGetProcessTimeWide() : 0;
    const bool ready = driving && !path->failed && prepare(uc, path);
    const bool validated = ready && path->checked >= VERIFY_CALLS;
    const bool sample = validated && ++path->samples % 16 == 0;
    const uint8_t use_native = validated && !sample;
    path->pending = ready && !use_native;
    if (use_native != path->gate_mode && uc_mem_write(uc, path->mode, &use_native, 1) != UC_ERR_OK) {
        goto error;
    }
    path->gate_mode = use_native;
    if (!use_native) {
        path->rejected += driving && !ready;
        path->reference_start = sample ? sceKernelGetProcessTimeWide() : 0;
        return;
    }
    void *values[] = {&path->results[0], &path->results[1], &path->results[2], &flags, &status};
    if (uc_reg_write_batch(uc, result_regs, values, sizeof(result_regs) / sizeof(*result_regs)) != UC_ERR_OK
        || uc_mem_write(uc, output_address, output, path->entry == ANIMATION ? 16 : sizeof(output)) != UC_ERR_OK) {
        goto error;
    }
    ++path->arm;
    path->arm_us += sceKernelGetProcessTimeWide() - begin;
    return;

error:
    fputs("race_rotation_error=state_write\n", report);
    fflush(report);
    uc_emu_stop(uc);
}

static void on_reference(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    (void)address;
    (void)size;
    RotationPath *path = user;
    if (!path->pending) {
        return;
    }
    path->pending = false;
    if (path->reference_start) {
        ++path->x86;
        path->x86_us += sceKernelGetProcessTimeWide() - path->reference_start;
    }
    uint32_t observed[3] = {0}, read_flags = 0, actual[16] = {0};
    uint16_t read_status = 0, tags = 0;
    void *values[] = {&observed[0], &observed[1], &observed[2], &read_flags, &read_status};
    const size_t bytes = path->entry == ANIMATION ? 16 : sizeof(output);
    const bool result = read_guest(uc, output_address, actual, bytes) && !memcmp(actual, output, bytes);
    const bool registers = uc_reg_read_batch(uc, result_regs, values, sizeof(result_regs) / sizeof(*result_regs)) == UC_ERR_OK
        && uc_reg_read(uc, UC_X86_REG_FPTAG, &tags) == UC_ERR_OK && tags == 0xffff
        && read_status == status && !((read_flags ^ flags) & CPU_FLAGS)
        && !memcmp(observed, path->results, sizeof(observed));
    if (!result || !registers) {
        path->failed = true;
        fprintf(report, "race_rotation_verify=FAIL pc=%08" PRIx32 " checked=%u output=%d regs=%d"
            " eax=%08" PRIx32 "/%08" PRIx32 " ecx=%08" PRIx32 "/%08" PRIx32 " edx=%08" PRIx32 "/%08" PRIx32
            " x87=%04x/%04x flags=%03" PRIx32 "/%03" PRIx32 "\n", path->entry, path->checked,
            result, registers, observed[0], path->results[0], observed[1], path->results[1], observed[2],
            path->results[2], read_status, status, read_flags & CPU_FLAGS, flags & CPU_FLAGS);
        for (unsigned i = 0; !result && i < bytes / sizeof(*actual); ++i) {
            if (actual[i] != output[i]) {
                fprintf(report, "race_rotation_difference word=%u actual=%08" PRIx32 " expected=%08" PRIx32 "\n",
                    i, actual[i], output[i]);
                break;
            }
        }
    } else if (++path->checked == VERIFY_CALLS) {
        fprintf(report, "race_rotation_verify=PASS pc=%08" PRIx32 " checked=%u\n", path->entry, path->checked);
    }
}

static bool install_path(uc_engine *uc, RotationPath *path, const uint8_t displaced[7], uint32_t ret)
{
    uint8_t original[7], jump[] = {0xe9, 0, 0, 0, 0};
    uint8_t gate[] = {0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 13, 0x9d,
        0, 0, 0, 0, 0, 0, 0, 0xe9, 0, 0, 0, 0, 0x9d, 0xc3};
    const uint32_t to_gate = path->gate - (path->entry + sizeof(jump));
    const uint32_t to_original = path->entry + sizeof(original) - (path->gate + 23);
    memcpy(gate + 3, &path->mode, sizeof(path->mode));
    memcpy(gate + 11, displaced, sizeof(original));
    memcpy(gate + 19, &to_original, sizeof(to_original));
    memcpy(jump + 1, &to_gate, sizeof(to_gate));
    uc_hook hook;
    return uc_mem_read(uc, path->entry, original, sizeof(original)) == UC_ERR_OK
        && !memcmp(original, displaced, sizeof(original))
        && uc_mem_read(uc, ret, original, 1) == UC_ERR_OK && original[0] == 0xc3
        && uc_mem_write(uc, path->gate, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, path->entry, jump, sizeof(jump)) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_gate, path, path->gate, path->gate) == UC_ERR_OK
        && uc_hook_add(uc, &hook, UC_HOOK_CODE, on_reference, path, ret, ret) == UC_ERR_OK;
}

bool race_rotation_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    static const uint8_t animation_prologue[] = {0x83, 0xec, 0x50, 0xd9, 0x44, 0x24, 0x5c};
    static const uint8_t rotation_prologue[] = {0x8b, 0x54, 0x24, 0x08, 0x83, 0xec, 0x20};
    image = mapped_image;
    report = log;
    constants = clip_image_pointer(&image, CONSTANTS, 0x2008);
    return constants && uc_mem_map(uc, GATE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && install_path(uc, &paths[0], animation_prologue, 0x00425d08)
        && install_path(uc, &paths[1], rotation_prologue, 0x0043138b);
}

void race_rotation_present(bool active, bool detailed)
{
    for (unsigned i = 0; i < sizeof(paths) / sizeof(*paths); ++i) {
        RotationPath *path = &paths[i];
        if (driving && detailed) {
            fprintf(report, "race_rotation_frame pc=%08" PRIx32 " arm=%u x86=%u checked=%u rejected=%u"
                " arm_us=%" PRIu64 " x86_us=%" PRIu64 "\n", path->entry, path->arm, path->x86,
                path->checked, path->rejected, path->arm_us, path->x86_us);
        }
        path->arm = path->x86 = path->rejected = 0;
        path->arm_us = path->x86_us = 0;
    }
    driving = active;
}
