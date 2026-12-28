#include "load_paths.h"
#include "race_tick.h"
#include "race_tick_cpu.h"
#include "win32_files.h"

#include <inttypes.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

enum {
    TILE_DONE = 0x418b40, CONVERT_DONE = 0x44629e,
    MATERIAL_PATH = 0x4b48cc, PLATFORM = 0xecc428, PLATFORM_ALLOC = 0x20, MATERIAL_BYTES = 0x94,
    MAKER_16_BIT = 0x445cec, MAKER_CONVERTED = 0x445f24,  // where the two makers go on after rdMaterial_Load
    TILE_SHIFT_UP = 0x50c96c, PAGE = 4096,
};

static FILE *report;
static bool materials_on, pictures_on;
static uint32_t material_stack;  // esp at the entry of the call that waits for its malloc; 0: none
static struct {
    unsigned materials, tiles, converted, declined;
    uint64_t tile_us, convert_us;
} counts;

void load_paths_start(FILE *log)
{
    report = log;
    materials_on = sceIoRemove("ux0:/data/SW_RACER/load-materials-old.txt") < 0;
    pictures_on = sceIoRemove("ux0:/data/SW_RACER/load-tga-convert-old.txt") < 0;
    fprintf(log, "load_paths materials=%u pictures=%u\n", materials_on, pictures_on);
}

void load_paths_report(void)
{
    if (counts.materials + counts.tiles + counts.converted + counts.declined)
        fprintf(report, "load_paths_time materials=%u tiles=%u tile_us=%" PRIu64 " converted=%u convert_us=%" PRIu64 " declined=%u\n",
            counts.materials, counts.tiles, counts.tile_us, counts.converted, counts.convert_us, counts.declined);
    memset(&counts, 0, sizeof(counts));
}

// ---- without the guest ----------------------------------------------------------
static uint16_t pixel_bgr24(const uint8_t *p) { return (uint16_t)(0x8000 | (p[2] >> 3) << 10 | (p[1] >> 3) << 5 | p[0] >> 3); }
static uint16_t pixel_bgra32(const uint8_t *p) { return (uint16_t)((p[3] >> 4) << 12 | (p[2] >> 4) << 8 | (p[1] >> 4) << 4 | p[0] >> 4); }

static void row_bgr24(const uint8_t *in, uint16_t *out, uint32_t width)
{
    uint32_t x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    const uint8x8_t top = vdup_n_u8(0xf8);
    for (; x + 8 <= width; x += 8) {
        const uint8x8x3_t p = vld3_u8(in + 3 * x);
        const uint16x8_t red = vshll_n_u8(vand_u8(p.val[2], top), 7), green = vshll_n_u8(vand_u8(p.val[1], top), 2);
        vst1q_u16(out + x, vorrq_u16(vorrq_u16(vdupq_n_u16(0x8000), red), vorrq_u16(green, vmovl_u8(vshr_n_u8(p.val[0], 3)))));
    }
#endif
    for (; x < width; ++x) out[x] = pixel_bgr24(in + 3 * x);
}

static void row_bgra32(const uint8_t *in, uint16_t *out, uint32_t width)
{
    uint32_t x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    const uint8x8_t top = vdup_n_u8(0xf0);
    for (; x + 8 <= width; x += 8) {
        const uint8x8x4_t p = vld4_u8(in + 4 * x);
        const uint8x8x2_t bytes = {{vorr_u8(vand_u8(p.val[1], top), vshr_n_u8(p.val[0], 4)),
            vorr_u8(vand_u8(p.val[3], top), vshr_n_u8(p.val[2], 4))}};
        vst2_u8((uint8_t *)(out + x), bytes);
    }
#endif
    for (; x < width; ++x) out[x] = pixel_bgra32(in + 4 * x);
}

void load_paths_convert(const uint8_t *pixels, unsigned pixel_bytes, uint32_t width, uint32_t height, uint16_t *out, uint32_t out_width,
    uint32_t out_height)
{
    for (uint32_t y = 0; y < height; ++y, pixels += pixel_bytes * width) {
        if (pixel_bytes == 3) row_bgr24(pixels, out, width);
        else row_bgra32(pixels, out, width);
        out += width;
        if (out_width > width) {
            const uint16_t last = out[-1];
            for (uint32_t x = width; x < out_width; ++x) *out++ = last;
        }
    }
    // 0x446276: one pixel after the other from the place a picture width before, also where that is in the edge of the row above.
    for (uint32_t y = height; y < out_height; ++y)
        for (uint32_t x = 0; x < out_width; ++x, ++out) *out = out[-(ptrdiff_t)width];
}

bool load_paths_material(const uint8_t *file, uint32_t size, const char *name, uint32_t material[LOAD_MATERIAL_WORDS])
{
    enum { HEADER = 0x4c, CEL = 0x18, CEL_LONG = 0x10, TEXTURE = 0x18, VERSION = 0x32, FORMAT = 0x14, FORMAT_BYTES = 0x38, NAME = 0x40 };
    uint32_t header[HEADER / 4], cel, texture[TEXTURE / 4];
    if (size < HEADER + CEL + TEXTURE) return false;
    memcpy(header, file, sizeof(header));
    memcpy(&cel, file + HEADER, sizeof(cel));
    const uint32_t at = HEADER + CEL + (cel & 8 ? CEL_LONG : 0);
    // Type 2 without a palette, as many cels as textures, and one of them.
    if (memcmp(file, "MAT ", 4) || header[1] != VERSION || header[2] & 1 || header[3] != 1 || header[4] != 1 || size < at + TEXTURE) return false;
    memcpy(texture, file + at, sizeof(texture));
    memset(material, 0, MATERIAL_BYTES);
    strncpy((char *)material, name, NAME - 1);
    memcpy(material + 0x44 / 4, file + FORMAT, FORMAT_BYTES);
    const uint32_t alpha_bits = material[0x70 / 4];
    material[0x7c / 4] = alpha_bits < 2 ? alpha_bits : 2;
    material[0x80 / 4] = texture[0];
    material[0x84 / 4] = texture[1];
    material[0x88 / 4] = header[3];
    // The pixels of the first level have to be there, or the loader would have failed.
    return texture[5] >= 1 && size >= at + TEXTURE + texture[0] * texture[1] * (header[6] / 8);
}

// ---- in the guest ---------------------------------------------------------------
// A range of the game memory in one piece. The heap consists of several mappings, race_tick_mapped_* finds a range in one of them only;
// page by page the pieces show whether they follow each other. The pages of a written range are noted that way, too.
static void *range(uint32_t address, uint32_t bytes, bool write)
{
    if (!bytes || address > UINT32_MAX - bytes) return NULL;
    uint8_t *first = NULL;
    for (uint32_t at = address; at < address + bytes;) {
        const uint32_t page_end = (at | (PAGE - 1)) + 1, end = page_end < address + bytes ? page_end : address + bytes;
        uint8_t *piece = write ? race_tick_mapped_write(at, end - at) : (uint8_t *)(uintptr_t)race_tick_mapped_read(at, end - at);
        if (!piece) return NULL;
        if (!first) first = piece;
        else if (piece != first + (at - address)) return NULL;
        at = end;
    }
    return first;
}

static bool material_begin(CPU *c)
{
    // [esp] return into rdMaterial_Load, path, material; above it the saved esi and the return of rdMaterial_Load.
    if (rd32(c->esp + 4) != MATERIAL_PATH) return false;
    const uint32_t maker = rd32(c->esp + 0x10);
    if (maker != MAKER_16_BIT && maker != MAKER_CONVERTED) return false;  // rdMaterial_GetOrCreateDefaultMaterial keeps the texture
    uint32_t size, material[LOAD_MATERIAL_WORDS];
    const uint8_t *const file = win32_files_default_material(&size);
    if (!file || !load_paths_material(file, size, "", material)) return false;
    material_stack = c->esp;
    push32(c, MATERIAL_BYTES);
    push32(c, LOAD_MATERIAL_ALLOCATED);
    race_tick_call(c, rd32(rd32(PLATFORM) + PLATFORM_ALLOC));
    return true;
}

static bool material_finish(CPU *c)
{
    if (!material_stack || c->esp != material_stack - 4) return false;
    uint32_t size, material[LOAD_MATERIAL_WORDS];
    const uint8_t *const file = win32_files_default_material(&size);
    const uint32_t textures = c->eax, target = rd32(material_stack + 8);
    c->esp = material_stack;
    material_stack = 0;
    c->eax = 1;  // as the loader: failed, the caller releases the material
    if (textures && file && load_paths_material(file, size, "default.mat", material)) {
        const uint32_t empty[MATERIAL_BYTES / 4] = {0};
        material[LOAD_MATERIAL_TEXTURE] = textures;
        race_tick_write(textures, empty, sizeof(empty));
        race_tick_write(target, material, sizeof(material));
        c->eax = 0;
        ++counts.materials;
    }
    race_tick_ret(c, 0);
    return true;
}

static bool cut_tile(CPU *c)
{
    // swrModel_ExtractTextureTile after its malloc: ebp bytes per pixel, esi width of the tile rounded up to even, edi all bytes.
    const uint32_t frame = c->esp + 4, tile = c->eax, bytes = c->edi, pixel = c->ebp;
    const uint32_t source = rd32(frame + 0x20), left = rd32(frame + 0x24), width = rd32(frame + 0x2c), rows = rd32(frame + 0x30);
    const uint32_t stride = rd32(frame + 0x38);
    uint32_t top = rd32(frame + 0x28);
    if (rd32(TILE_SHIFT_UP) && (int32_t)top > 0) --top;
    enum { MOST = 1024 };
    if (!tile || !rows || pixel < 1 || pixel > 4 || !width || width > MOST || rows > MOST || stride > MOST || left > MOST || top > MOST
        || bytes != c->esi * pixel * rows) return false;
    const uint32_t line = stride * pixel, row = width * pixel, tile_line = c->esi * pixel;
    const uint8_t *in = range(source + (top * stride + left) * pixel, line * (rows - 1) + row, false);
    uint8_t *out = in ? range(tile, bytes, true) : NULL;
    if (!out || (out < in + line * rows && in < out + bytes)) return false;
    for (uint32_t y = 0; y < rows; ++y, in += line, out += tile_line) {
        memcpy(out, in, row);
        memset(out + row, 0, tile_line - row);
    }
    wr32(frame + 0x10, tile_line);
    wr32(frame + 0x14, tile);
    wr32(frame + 0x28, 0);
    wr32(frame + 0x34, line);
    c->esp = frame;
    c->ecx = 0;
    c->edx = tile;
    c->eip = TILE_DONE;
    return true;
}

static bool convert(CPU *c, unsigned pixel)
{
    // swrModel_ConvertTextureDataToRdMaterial at the head of a loop over the rows: edi rows, edx the 16 bit pixels.
    const uint32_t source = pixel == 3 ? c->esi : c->ebp, target = c->edx, height = c->edi, width = rd32(c->esp + 0x11c);
    const uint32_t out_width = rd32(c->esp + 0x124), out_height = rd32(c->esp + 0x128);
    enum { MOST = 1024 };
    if (!width || !height || width > MOST || height > MOST || out_width < width || out_height < height || out_width > MOST || out_height > MOST
        || (target & 1)) return false;
    const uint32_t in_bytes = width * height * pixel, out_bytes = 2 * out_width * out_height;
    const uint8_t *in = range(source, in_bytes, false);
    uint8_t *out = in ? range(target, out_bytes, true) : NULL;
    if (!out || (out < in + in_bytes && in < out + out_bytes)) return false;
    load_paths_convert(in, pixel, width, height, (uint16_t *)(void *)out, out_width, out_height);
    wr32(c->esp + 0x10, 0);
    wr32(c->esp + 0x14, height);
    c->edx = target + out_bytes;
    c->eax = out_width;
    c->ebx = width;
    c->esi = out_height > height ? 2 * width : out_height;
    c->eip = CONVERT_DONE;
    return true;
}

bool load_paths_step(void *cpu)
{
    CPU *const c = cpu;
    switch (c->eip) {
    case LOAD_MATERIAL_ENTRY:
        material_stack = 0;  // a call that never came back must not be taken for this one
        return materials_on && !c->fpu_valid && material_begin(c);
    case LOAD_MATERIAL_ALLOCATED:
        return material_finish(c);
    case LOAD_TILE_ALLOCATED: case LOAD_CONVERT_BGR24: case LOAD_CONVERT_BGRA32: {
        if (!pictures_on) return false;
        const uint64_t began = sceKernelGetSystemTimeWide();
        const bool tile = c->eip == LOAD_TILE_ALLOCATED;
        if (!(tile ? cut_tile(c) : convert(c, c->eip == LOAD_CONVERT_BGR24 ? 3 : 4))) {
            ++counts.declined;
            return false;
        }
        *(tile ? &counts.tile_us : &counts.convert_us) += sceKernelGetSystemTimeWide() - began;
        ++*(tile ? &counts.tiles : &counts.converted);
        return true;
    }
    default:
        return false;
    }
}
