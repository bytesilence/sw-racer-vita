#include "face_geometry_live.h"
#include "projection_math.h"

#include <inttypes.h>
#include <unicorn/x86.h>

enum {
    FRUSTUM_CALL = 0x00493d98, FRUSTUM_ENTRY = 0x0049c810,
    DRAW_CLIP_RETURN = 0x0048f788, DRAW_PROJECT_RETURN = 0x0048f8a9, DRAW_DISCARD = 0x0048fa9a,
    PROJECT_SQUARE = 0x00490310, CAMERA_REF = 0x00df7f2c, MIRROR_FLAG = 0x00ecc434,
    STREAM_IN = 0x00ecc4a0, STREAM_OUT = 0x00ecc480, PROJECTED_REF = 0x00ecc49c,
    CLIP_SCRATCH = 0x00dfaa04, X87_COMPARE_FLAGS = 0x4500,
    DATA_BEGIN = 0x004b2000, DATA_END = 0x00ecd61c,
    GATE_CODE = 0x1200a000, GATE_MODE = 0x1200b000, PAGE = 4096,
    VALIDATION_CALLS = 256, MAX_WRITES = 7,
};

typedef enum { ORIGINAL, DISCARD, PROJECT } GeometryMode;

// The frustum call sits inside the clipping wrapper, which saved the draw routine's registers.
typedef struct {
    uint32_t return_to, frustum, input;
    uint32_t edi, esi, ebp, ebx, locals[3];
    uint32_t outer_return, outer_frustum, outer_input, output, uv_offset;
} ClipFrame;

typedef struct {
    uint32_t address;
    const void *bytes;
    void *mapped;
    size_t size;
} GeometryWrite;

static FILE *report;
static ClipImage image, writable_data;
static ClipGeometry geometry;
static ClipResult clipped;
static float projected[CLIP_OUTPUT_LIMIT][3];
static GeometryWrite writes[MAX_WRITES];
static ClipFrame frame;
static uint32_t stack, count, scratch[9], color[4], source_end, output_end, last_depth;
static uint16_t expected_status;
static unsigned write_count, checked[3], arm_project, arm_discard, fallback, projected_vertices;
static uint8_t gate_mode;
static GeometryMode pending;
static bool race, failed[3];

static ClipRange range(uint32_t address, size_t size)
{
    return (ClipRange){address, (uint64_t)address + size};
}

static bool overlaps(ClipRange a, ClipRange b)
{
    return a.start < b.end && b.start < a.end;
}

static bool bounded(const void *data, size_t bytes)
{
    const uint8_t *values = data;
    for (size_t i = 0; i < bytes; i += sizeof(uint32_t)) {
        uint32_t bits;
        memcpy(&bits, values + i, sizeof(bits));
        const unsigned exponent = (bits >> 23) & 255;
        if ((bits & UINT32_C(0x7fffffff)) != 0 && (exponent < 107 || exponent > 147)) {
            return false;
        }
    }
    return true;
}

static bool add_write(uint32_t address, const void *bytes, size_t size, const ClipRange *sources, size_t source_count)
{
    void *mapped = clip_image_pointer(&writable_data, address, size);
    if (!mapped || write_count == MAX_WRITES) {
        return false;
    }
    const ClipRange destination = range(address, size);
    for (size_t i = 0; i < source_count; ++i) {
        if (overlaps(destination, sources[i])) {
            return false;
        }
    }
    for (unsigned i = 0; i < write_count; ++i) {
        if (overlaps(destination, range(writes[i].address, writes[i].size))) {
            return false;
        }
    }
    writes[write_count++] = (GeometryWrite){address, bytes, mapped, size};
    return true;
}

static GeometryMode prepare(uc_engine *uc)
{
    uint16_t status, control, tags;
    const int regs[] = {UC_X86_REG_ESP, UC_X86_REG_FPCW, UC_X86_REG_FPSW, UC_X86_REG_FPTAG};
    void *values[] = {&stack, &control, &status, &tags};
    if (uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) != UC_ERR_OK
        || (control & 0x0f00) != 0x0200 || tags != 0xffff
        || uc_mem_read(uc, stack, &frame, sizeof(frame)) != UC_ERR_OK
        || frame.return_to != FRUSTUM_CALL + 5 || frame.outer_return != DRAW_CLIP_RETURN
        || frame.input != STREAM_IN || frame.outer_input != STREAM_IN || frame.output != STREAM_OUT
        || frame.frustum != frame.outer_frustum) {
        return ORIGINAL;
    }
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (fpscr & UINT32_C(0x00c00000)) {
        return ORIGINAL;
    }
    ClipStreams input, output;
    ClipFrustum frustum;
    uint32_t indices[CLIP_INPUT_LIMIT];
    ClipRange sources[] = {{.start = UINT64_MAX}, {.start = UINT64_MAX}, {.start = UINT64_MAX},
        range(frame.frustum, sizeof(frustum)), range(STREAM_IN, sizeof(input)), {0}, {0}, {0}, {0}};
    if (!clip_read_guest(uc, &image, frame.frustum, &frustum, sizeof(frustum))
        || !clip_read_guest(uc, &image, STREAM_IN, &input, sizeof(input))
        || !clip_read_guest(uc, &image, STREAM_OUT, &output, sizeof(output))
        || !clip_read_positions(uc, &image, &input, &geometry, indices, &sources[0])
        || !bounded(geometry.xyz, geometry.count * sizeof(geometry.xyz[0]))
        || !bounded(&frustum.near_y, sizeof(float) * 2)
        || !bounded(&frustum.min_z, sizeof(float) * 5)) {
        return ORIGINAL;
    }
    sources[5] = range(input.xyz_indices, input.count * sizeof(*indices));
    sources[6] = range(input.uv_indices, input.count * sizeof(*indices));
    write_count = count = 0;
    uint16_t compare;
    if (clip_frustum_keeps_face(&geometry, &frustum, &compare)) {
        if (!clip_read_attributes(uc, &image, &input, &geometry, indices, &sources[1])
            || !bounded(geometry.uv, geometry.count * sizeof(geometry.uv[0]))
            || !bounded(geometry.light, geometry.count * sizeof(geometry.light[0]))) {
            return ORIGINAL;
        }
        memcpy(&geometry.plane[0], &frustum.far_enabled, sizeof(float));
        geometry.plane[1] = frustum.near_y;
        compare = clip_lift(&geometry, &clipped);
        count = clipped.count;
        if (count > CLIP_OUTPUT_LIMIT) {
            return ORIGINAL;
        }
        const uint32_t values[] = {clipped.status, input.uv, output.uv, output.light, output.xyz,
            input.xyz_indices, input.xyz, input.light, input.uv_indices};
        memcpy(scratch, values, sizeof(scratch));
        if (!add_write(CLIP_SCRATCH, scratch, sizeof(scratch), sources, 7)) {
            return ORIGINAL;
        }
    } else {
        scratch[5] = input.xyz_indices;
        scratch[6] = input.xyz;
        if (!add_write(CLIP_SCRATCH + 5 * sizeof(uint32_t), &scratch[5], 2 * sizeof(uint32_t), sources, 7)) {
            return ORIGINAL;
        }
    }
    expected_status = (status & ~X87_COMPARE_FLAGS) | (compare & X87_COMPARE_FLAGS);
    if (!add_write(STREAM_OUT, &count, sizeof(count), sources, 7)) {
        return ORIGINAL;
    }
    if (count != 0 && (!add_write(output.xyz, clipped.xyz, count * sizeof(clipped.xyz[0]), sources, 7)
        || !add_write(output.uv, clipped.uv, count * sizeof(clipped.uv[0]), sources, 7)
        || !add_write(output.light, clipped.light, count * sizeof(clipped.light[0]), sources, 7))) {
        return ORIGINAL;
    }
    if (count < 3) {
        return DISCARD;
    }

    uint32_t projection, camera, canvas, project_function, lighting, mirror;
    float focal, center[2];
    if (frame.esi > UINT32_MAX - 0x34 || frame.edi > UINT32_MAX - 0x3c || frame.uv_offset != frame.edi + 0x24
        || !clip_read_guest(uc, &image, frame.esi + 4, &lighting, sizeof(lighting)) || lighting == 2
        || !clip_read_guest(uc, &image, PROJECTED_REF, &projection, sizeof(projection))
        || !clip_read_guest(uc, &image, MIRROR_FLAG, &mirror, sizeof(mirror)) || mirror == 1
        || !clip_read_guest(uc, &image, CAMERA_REF, &camera, sizeof(camera)) || camera > UINT32_MAX - 0x54
        || !clip_read_guest(uc, &image, camera + 0x50, &project_function, sizeof(project_function)) || project_function != PROJECT_SQUARE
        || !clip_read_guest(uc, &image, camera + 4, &canvas, sizeof(canvas)) || canvas > UINT32_MAX - 0x10
        || !clip_read_guest(uc, &image, camera + 0x3c, &focal, sizeof(focal))
        || !clip_read_guest(uc, &image, canvas + 8, center, sizeof(center))
        || !projection_regular_value(focal) || !bounded(center, sizeof(center))
        || !clip_read_guest(uc, &image, frame.edi + 0x2c, color, sizeof(color))) {
        return ORIGINAL;
    }
    sources[7] = range(frame.edi, 0x3c);
    sources[8] = range(frame.esi, 0x24);
    for (unsigned i = 0; i < count; ++i) {
        if (!project_square_point(clipped.xyz[i], focal, center, false, 0, projected[i])) {
            return ORIGINAL;
        }
    }
    const size_t bytes = count * sizeof(projected[0]);
    if (!add_write(frame.esi + 0x24, color, sizeof(color), sources, 9)
        || !add_write(projection, projected, bytes, sources, 9)) {
        return ORIGINAL;
    }
    source_end = output.xyz + bytes;
    output_end = projection + bytes;
    memcpy(&last_depth, &clipped.xyz[count - 1][1], sizeof(last_depth));
    return PROJECT;
}

static void stop_on_error(uc_engine *uc, const char *reason)
{
    fprintf(report, "face_geometry_error=%s\n", reason);
    fflush(report);
    uc_emu_stop(uc);
}

static bool set_gate(uc_engine *uc, GeometryMode mode)
{
    const uint8_t value = mode;
    if (mode != gate_mode && uc_mem_write(uc, GATE_MODE, &value, sizeof(value)) != UC_ERR_OK) {
        stop_on_error(uc, "gate_write");
        return false;
    }
    gate_mode = value;
    return true;
}

static void on_gate(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)address;
    (void)size;
    (void)unused;
    pending = ORIGINAL;
    const GeometryMode mode = race ? prepare(uc) : ORIGINAL;
    if (mode == ORIGINAL || failed[mode] || checked[mode] < VALIDATION_CALLS) {
        ++fallback;
        if (set_gate(uc, ORIGINAL) && !failed[mode] && checked[mode] < VALIDATION_CALLS) {
            pending = mode;
        }
        return;
    }
    if (!set_gate(uc, mode)) {
        return;
    }
    const int regs[] = {UC_X86_REG_FPSW, UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX};
    void *values[] = {&expected_status, &source_end, &output_end, &last_depth};
    if (uc_reg_write_batch(uc, regs, values, mode == PROJECT ? 4 : 1) != UC_ERR_OK) {
        stop_on_error(uc, "register_write");
        return;
    }
    for (unsigned i = 0; i < write_count; ++i) {
        memcpy(writes[i].mapped, writes[i].bytes, writes[i].size);
    }
    if (mode == PROJECT) {
        ++arm_project;
        projected_vertices += count;
    } else {
        ++arm_discard;
    }
}

static void on_reference(uc_engine *uc, uint64_t address, uint32_t size, void *unused)
{
    (void)size;
    (void)unused;
    if (pending == ORIGINAL) {
        return;
    }
    const GeometryMode mode = pending;
    pending = ORIGINAL;
    const bool drew = address == DRAW_PROJECT_RETURN;
    const bool route_ok = drew == (mode == PROJECT);
    unsigned differences = 0;
    for (unsigned i = 0; i < write_count; ++i) {
        if (memcmp(writes[i].mapped, writes[i].bytes, writes[i].size) != 0) {
            differences |= 1u << i;
        }
    }
    uint32_t sp = 0, eax = 0, ecx = 0, edx = 0, ebx = 0, ebp = 0;
    uint16_t status = 0, tags = 0;
    const int regs[] = {UC_X86_REG_FPSW, UC_X86_REG_FPTAG, UC_X86_REG_ESP, UC_X86_REG_EAX,
        UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX, UC_X86_REG_EBP};
    void *values[] = {&status, &tags, &sp, &eax, &ecx, &edx, &ebx, &ebp};
    const bool state_ok = uc_reg_read_batch(uc, regs, values, sizeof(regs) / sizeof(regs[0])) == UC_ERR_OK
        && tags == 0xffff && status == expected_status && ebp == 3 && sp == stack + (drew ? 48 : 60)
        && (!drew || (eax == source_end && ecx == output_end && edx == last_depth && ebx == frame.esi + 0x24));
    if (!route_ok || differences || !state_ok) {
        failed[mode] = true;
        fprintf(report, "face_geometry_verify=FAIL mode=%u cases=%u route=%d writes=0x%x state=%d"
            " status=%04x/%04x tags=%04x sp=%" PRIu32 " ebp=%" PRIu32 "\n",
            mode, checked[mode], route_ok, differences, state_ok, status, expected_status, tags, sp - stack, ebp);
        fflush(report);
    } else if (++checked[mode] == VALIDATION_CALLS) {
        fprintf(report, "face_geometry_verify=PASS mode=%u cases=%u\n", mode, checked[mode]);
        fflush(report);
    }
}

bool face_geometry_install(uc_engine *uc, FILE *log, ClipImage mapped_image)
{
    report = log;
    image = mapped_image;
    writable_data = (ClipImage){clip_image_pointer(&image, DATA_BEGIN, DATA_END - DATA_BEGIN), DATA_BEGIN, DATA_END - DATA_BEGIN};
    // The native branches unwind the clipping wrapper, then rejoin the caller with its expected ESP.
    uint8_t gate[] = {
        0x9c, 0x80, 0x3d, 0, 0, 0, 0, 0, 0x75, 6, 0x9d, 0xe9, 0, 0, 0, 0,
        0x80, 0x3d, 0, 0, 0, 0, DISCARD, 0x75, 21,
        0x9d, 0x83, 0xc4, 12, 0x5f, 0x5e, 0x5d, 0x5b, 0x83, 0xc4, 32,
        0xbd, 3, 0, 0, 0, 0xe9, 0, 0, 0, 0,
        0x9d, 0x83, 0xc4, 12, 0x5f, 0x5e, 0x5d, 0x5b, 0x83, 0xc4, 20,
        0xbd, 3, 0, 0, 0, 0x8d, 0x5e, 0x24, 0xe9, 0, 0, 0, 0,
    };
    const uint32_t mode_address = GATE_MODE, original_jump = FRUSTUM_ENTRY - (GATE_CODE + 16);
    const uint32_t discard_jump = DRAW_DISCARD - (GATE_CODE + 46), project_jump = DRAW_PROJECT_RETURN - (GATE_CODE + sizeof(gate));
    const uint32_t target = GATE_CODE - (FRUSTUM_CALL + 5), expected = FRUSTUM_ENTRY - (FRUSTUM_CALL + 5);
    uint8_t original[5], call[] = {0xe8, 0, 0, 0, 0};
    memcpy(gate + 3, &mode_address, sizeof(mode_address));
    memcpy(gate + 12, &original_jump, sizeof(original_jump));
    memcpy(gate + 18, &mode_address, sizeof(mode_address));
    memcpy(gate + 42, &discard_jump, sizeof(discard_jump));
    memcpy(gate + sizeof(gate) - 4, &project_jump, sizeof(project_jump));
    memcpy(call + 1, &target, sizeof(target));
    uc_hook entry, discard, project;
    return writable_data.bytes && uc_mem_read(uc, FRUSTUM_CALL, original, sizeof(original)) == UC_ERR_OK
        && original[0] == 0xe8 && memcmp(original + 1, &expected, sizeof(expected)) == 0
        && uc_mem_map(uc, GATE_CODE, PAGE, UC_PROT_READ | UC_PROT_EXEC) == UC_ERR_OK
        && uc_mem_map(uc, GATE_MODE, PAGE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK
        && uc_mem_write(uc, GATE_CODE, gate, sizeof(gate)) == UC_ERR_OK
        && uc_mem_write(uc, FRUSTUM_CALL, call, sizeof(call)) == UC_ERR_OK
        && uc_hook_add(uc, &entry, UC_HOOK_CODE, on_gate, NULL, GATE_CODE, GATE_CODE) == UC_ERR_OK
        && uc_hook_add(uc, &discard, UC_HOOK_CODE, on_reference, NULL, DRAW_DISCARD, DRAW_DISCARD) == UC_ERR_OK
        && uc_hook_add(uc, &project, UC_HOOK_CODE, on_reference, NULL, DRAW_PROJECT_RETURN, DRAW_PROJECT_RETURN) == UC_ERR_OK;
}

void face_geometry_race_start(void)
{
    race = true;
}

void face_geometry_present(bool driving)
{
    if (driving) {
        fprintf(report, "face_geometry_frame projected=%u discarded=%u fallback=%u vertices=%u checked=%u/%u\n",
            arm_project, arm_discard, fallback, projected_vertices, checked[PROJECT], checked[DISCARD]);
    }
    arm_project = arm_discard = fallback = projected_vertices = 0;
}
