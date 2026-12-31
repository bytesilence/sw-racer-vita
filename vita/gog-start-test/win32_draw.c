#include "win32_draw.h"
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST
#include "face_pack_live.h"
#endif
#include <inttypes.h>
#if VITA_GOG_MESH_GROUP_WORKER
#include "mesh_face_batch.h"
#endif
#if VITA_GOG_RACE_PLAY
#include "static_track.h"
#if VITA_GOG_WORLD_CULL
#include "world_renderer.h"
#endif
#include "gog_start.h"
#include "gpu_timing.h"
#include "render_thread.h"
#include "font_pages.h"
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#endif
#if VITA_GOG_RACE_PLAY || VITA_GOG_HUD_CAPTURE
#include "movie_start.h"
#include "race_drive.h"
#include "race_tick.h"
#include "texture_watch.h"
#endif

#include <malloc.h>
#include <math.h>
#include <stddef.h>
#include <stdarg.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <stdlib.h>
#include <string.h>

enum {
    DRAW_DATA = 0x33000000,
    DRAW_PAGE_SIZE = 4096,
    DRAW_DEVICE_BASE = DRAW_DATA + 0x400,
    DRAW_DEVICE_STRIDE = 16,
    ADAPTER_DESCRIPTION = DRAW_DATA + 0x600,
    ADAPTER_NAME = DRAW_DATA + 0x640,
    D3D_DEVICE_OBJECTS = DRAW_DATA + 0x680,
    D3D_VIEWPORT_OBJECTS = DRAW_DATA + 0x6c0,
    D3D_VIEWPORT_VTABLE = DRAW_DATA + 0x700,
    DISPLAY_MODE = DRAW_DATA + 0x800,
    D3D_DEVICE_GUID = DRAW_DATA + 0x900,
    D3D_DEPTH_FORMAT = DRAW_DATA + 0x940,
    D3D_TEXTURE_FORMATS = DRAW_DATA + 0x980,
    D3D_HAL_DESC = DRAW_DATA + 0xa00,
    D3D_HEL_DESC = DRAW_DATA + 0xb00,
    SURFACE_OBJECTS = 0x33100000,
    SURFACE_OBJECT_BYTES = WIN32_DRAW_SURFACE_COUNT * sizeof(uint32_t),
    TEXTURE_OBJECTS = SURFACE_OBJECTS + SURFACE_OBJECT_BYTES,
    TEXTURE_VTABLE = TEXTURE_OBJECTS + SURFACE_OBJECT_BYTES,
    PALETTE_VTABLE = DRAW_DATA + 0xd00,
    PALETTE_OBJECTS = DRAW_DATA + 0xe00,
    D3D_DEVICE_VTABLE = DRAW_DATA + 0xf00,
    SURFACE_MEMORY = 0x63000000,
    SURFACE_MEMORY_END = 0x70000000,
    SURFACE_SLAB_BYTES = 1024 * 1024,
    MAX_TEXTURE_WIDTH = 512,
    MODE_WIDTH = 640, MODE_HEIGHT = 480, MODE_DEPTH = 16, MODE_REFRESH = 60,
    MODE_PITCH = MODE_WIDTH * (MODE_DEPTH / 8),
    // 17. Dezember: 32 instead of 8 MB, closer to the PC; checked with 10.80 (Baroo Coast, Boonta Training,
    // Scrapper's Run, normal game, shop: same speed, no surface_allocate_failed).
    DRAW_MEMORY_BYTES = 32 * 1024 * 1024,
    DRAW_CAPS_BYTES = 380,
    D3D_CAPS_BYTES = 252,
    SURFACE_DESC_BYTES = 124,
    DDSD_CAPS = 1, DDSD_HEIGHT = 2, DDSD_WIDTH = 4, DDSD_PITCH = 8, DDSD_BACKBUFFERCOUNT = 0x20,
    DDSD_LPSURFACE = 0x800, DDSD_PIXELFORMAT = 0x1000, DDSD_REFRESHRATE = 0x40000,
    DDSCL_NORMAL = 8, DDSCL_EXCLUSIVE_FULLSCREEN = 0x11,
    DDPF_ALPHAPIXELS = 1, DDPF_RGB = 0x40, DDPF_ZBUFFER = 0x400, DDCAPS_3D = 1,
    DDSCAPS_BACKBUFFER = 4, DDSCAPS_COMPLEX = 8, DDSCAPS_FLIP = 0x10, DDSCAPS_FRONTBUFFER = 0x20,
    DDSCAPS_OFFSCREENPLAIN = 0x40, DDSCAPS_PRIMARYSURFACE = 0x200, DDSCAPS_SYSTEMMEMORY = 0x800,
    DDSCAPS_TEXTURE = 0x1000, DDSCAPS_ALLOCONLOAD = 0x04000000,
    DDSCAPS_3DDEVICE = 0x2000, DDSCAPS_VIDEOMEMORY = 0x4000,
    DDSCAPS_VISIBLE = 0x8000, DDSCAPS_ZBUFFER = 0x20000,
    BLT_EFFECT_BYTES = 100, DDBLT_COLORFILL = 0x400, DDBLT_WAIT = 0x01000000,
    DDBLT_DEPTHFILL = 0x02000000, DDFLIP_WAIT = 1, DDLOCK_WAIT = 1,
    DDPCAPS_8BIT = 4, DDPCAPS_INITIALIZE = 8, DDPCAPS_ALLOW256 = 0x40,
};

enum {
    PIXEL_RGB565 = VITA_PIXELS_RGB565, PIXEL_ARGB1555 = VITA_PIXELS_ARGB1555,
    PIXEL_ARGB4444 = VITA_PIXELS_ARGB4444, PIXEL_ARGB8888 = VITA_PIXELS_ARGB8888,
    PIXEL_DEPTH16, PIXEL_FORMATS,
};

_Static_assert(SURFACE_MEMORY_END - SURFACE_MEMORY == WIN32_DRAW_SURFACE_SLABS * SURFACE_SLAB_BYTES,
    "DirectDraw surface memory range");
_Static_assert((int)SURFACE_SLOTS == (int)WIN32_DRAW_SURFACE_COUNT && (int)SURFACE_SLABS == (int)WIN32_DRAW_SURFACE_SLABS
    && (int)SURFACE_SLAB == (int)SURFACE_SLAB_BYTES, "surface_slots.h");

static const uint32_t pixel_formats[PIXEL_FORMATS][8] = {
    [PIXEL_RGB565] = {32, DDPF_RGB, 0, 16, 0xf800, 0x07e0, 0x001f, 0},
    [PIXEL_ARGB1555] = {32, DDPF_RGB | DDPF_ALPHAPIXELS, 0, 16, 0x7c00, 0x03e0, 0x001f, 0x8000},
    [PIXEL_ARGB4444] = {32, DDPF_RGB | DDPF_ALPHAPIXELS, 0, 16, 0x0f00, 0x00f0, 0x000f, 0xf000},
    [PIXEL_ARGB8888] = {32, DDPF_RGB | DDPF_ALPHAPIXELS, 0, 32, 0xff0000, 0xff00, 0xff, 0xff000000},
    [PIXEL_DEPTH16] = {32, DDPF_ZBUFFER, 0, 16, 0, 0xffff, 0, 0},
};

enum {
    D3DSTATE_TEXTUREHANDLE = 1, D3DSTATE_ANTIALIAS = 2, D3DSTATE_TEXTUREPERSPECTIVE = 4, D3DSTATE_ZENABLE = 7,
    D3DSTATE_FILLMODE = 8, D3DSTATE_SHADEMODE = 9, D3DSTATE_MONOENABLE = 11,
    D3DSTATE_ZWRITEENABLE = 14, D3DSTATE_ALPHATESTENABLE = 15, D3DSTATE_SRCBLEND = 19,
    D3DSTATE_DESTBLEND = 20, D3DSTATE_TEXTUREMAPBLEND = 21, D3DSTATE_CULLMODE = 22,
    D3DSTATE_ZFUNC = 23, D3DSTATE_ALPHAREF = 24, D3DSTATE_ALPHAFUNC = 25,
    D3DSTATE_DITHERENABLE = 26, D3DSTATE_ALPHABLENDENABLE = 27, D3DSTATE_FOGENABLE = 28,
    D3DSTATE_SPECULARENABLE = 29, D3DSTATE_SUBPIXEL = 31, D3DSTATE_STIPPLEDALPHA = 33,
    D3DSTATE_FOGCOLOR = 34, D3DSTATE_FOGTABLEMODE = 35, D3DSTATE_FOGSTART = 36,
    D3DSTATE_FOGEND = 37, D3DSTATE_FOGDENSITY = 38, D3DSTATE_COLORKEYENABLE = 41,
    D3DTSS_COLOROP = 1, D3DTSS_COLORARG1 = 2, D3DTSS_COLORARG2 = 3, D3DTSS_ALPHAOP = 4,
    D3DTSS_ALPHAARG1 = 5, D3DTSS_ALPHAARG2 = 6, D3DTSS_ADDRESS = 12, D3DTSS_ADDRESSU = 13,
    D3DTSS_ADDRESSV = 14, D3DTSS_MAGFILTER = 16, D3DTSS_MINFILTER = 17, D3DTSS_MIPFILTER = 18,
};

static const uint32_t ok = 0;
static const uint32_t invalid_argument = UINT32_C(0x80070057);
static const uint32_t no_interface = UINT32_C(0x80004002);
static const uint32_t out_of_memory = UINT32_C(0x8007000e);
static const uint32_t invalid_mode = UINT32_C(0x88760078);
static const char adapter_description[] = "PS Vita display";
static const char adapter_name[] = "display";

static const uint8_t interface_iids[WIN32_DIRECTDRAW_SURFACE4][16] = {
    [WIN32_DIRECTDRAW] = {0x80, 0xdb, 0x14, 0x6c, 0x33, 0xa7, 0xce, 0x11,
        0xa5, 0x21, 0x00, 0x20, 0xaf, 0x0b, 0xe5, 0x60},
    [WIN32_DIRECTDRAW4] = {0x9a, 0x50, 0x59, 0x9c, 0xbd, 0x39, 0xd1, 0x11,
        0x8c, 0x4a, 0x00, 0xc0, 0x4f, 0xd9, 0x30, 0xc5},
    [WIN32_DIRECT3D3] = {0x40, 0x32, 0x22, 0xbb, 0x2b, 0xe7, 0xd0, 0x11,
        0xa9, 0xb4, 0x00, 0xaa, 0x00, 0xc0, 0x99, 0x3e},
};

static const uint8_t unknown_iid[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};
static const uint8_t surface_iid[16] = {0x30, 0x86, 0x2b, 0x0b, 0x35, 0xad, 0xd0, 0x11,
    0x8e, 0xa6, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b};
static const uint8_t palette_iid[16] = {0x84, 0xdb, 0x14, 0x6c, 0x33, 0xa7, 0xce, 0x11,
    0xa5, 0x21, 0x00, 0x20, 0xaf, 0x0b, 0xe5, 0x60};
static const uint8_t device3_iid[16] = {0x60, 0x3b, 0xab, 0xb0, 0xd7, 0x33, 0xd1, 0x11,
    0xa9, 0x81, 0x00, 0xc0, 0x4f, 0xd7, 0xb1, 0x74};
static const uint8_t viewport3_iid[16] = {0x61, 0x3b, 0xab, 0xb0, 0xd7, 0x33, 0xd1, 0x11,
    0xa9, 0x81, 0x00, 0xc0, 0x4f, 0xd7, 0xb1, 0x74};
static const uint8_t texture2_iid[16] = {0x02, 0x15, 0x28, 0x93, 0xf8, 0x8c, 0xd0, 0x11,
    0x89, 0xab, 0x00, 0xa0, 0xc9, 0x05, 0x41, 0x29};
static const uint8_t d3d_hal_guid[16] = {0xe0, 0x3d, 0xe6, 0x84, 0xaa, 0x46, 0xcf, 0x11,
    0x81, 0x6f, 0x00, 0x00, 0xc0, 0x20, 0x15, 0x6e};

typedef struct {
    const char *name;
    unsigned arguments;
} DrawMethod;

static const DrawMethod draw_methods[WIN32_DRAW_METHOD_SLOTS] = {
    [0] = {"QueryInterface", 3},
    [1] = {"AddRef", 1},
    [2] = {"Release", 1},
    [4] = {"CreateClipper", 0},
    [5] = {"CreatePalette", 5},
    [6] = {"CreateSurface", 4},
    [7] = {"DuplicateSurface", 0},
    [8] = {"EnumDisplayModes", 5},
    [11] = {"GetCaps", 3},
    [12] = {"GetDisplayMode", 2},
    [19] = {"RestoreDisplayMode", 1},
    [20] = {"SetCooperativeLevel", 3},
    [21] = {"SetDisplayMode", 6},
    [23] = {"GetAvailableVidMem", 4},
    [27] = {"GetDeviceIdentifier", 3},
};

static const DrawMethod surface_methods[WIN32_DRAW_METHOD_SLOTS] = {
    [0] = {"QueryInterface", 3},
    [1] = {"AddRef", 1},
    [2] = {"Release", 1},
    [3] = {"AddAttachedSurface", 2},
    [5] = {"Blt", 6},
    [8] = {"DeleteAttachedSurface", 3},
    [11] = {"Flip", 3},
    [12] = {"GetAttachedSurface", 3},
    [22] = {"GetSurfaceDesc", 2},
    [25] = {"Lock", 5},
    [32] = {"Unlock", 2},
};

static const DrawMethod palette_methods[WIN32_DRAW_METHOD_SLOTS] = {
    [0] = {"QueryInterface", 3},
    [1] = {"AddRef", 1},
    [2] = {"Release", 1},
    [3] = {"GetCaps", 2},
    [4] = {"GetEntries", 5},
    [5] = {"Initialize", 0},
    [6] = {"SetEntries", 5},
};

static const DrawMethod d3d_methods[WIN32_DRAW_METHOD_SLOTS] = {
    [0] = {"QueryInterface", 3},
    [1] = {"AddRef", 1},
    [2] = {"Release", 1},
    [3] = {"EnumDevices", 3},
    [4] = {"CreateLight", 0},
    [5] = {"CreateMaterial", 0},
    [6] = {"CreateViewport", 3},
    [7] = {"FindDevice", 0},
    [8] = {"CreateDevice", 5},
    [9] = {"CreateVertexBuffer", 0},
    [10] = {"EnumZBufferFormats", 4},
    [11] = {"EvictManagedTextures", 0},
};

static const DrawMethod d3d_device_methods[WIN32_DRAW_METHOD_SLOTS] = {
    [0] = {"QueryInterface", 3},
    [1] = {"AddRef", 1},
    [2] = {"Release", 1},
    [3] = {"GetCaps", 3},
    [5] = {"AddViewport", 2},
    [6] = {"DeleteViewport", 2},
    [8] = {"EnumTextureFormats", 3},
    [9] = {"BeginScene", 1},
    [10] = {"EndScene", 1},
    [11] = {"GetDirect3D", 2},
    [12] = {"SetCurrentViewport", 2},
    [13] = {"GetCurrentViewport", 2},
    [15] = {"GetRenderTarget", 2},
    [21] = {"GetRenderState", 3},
    [22] = {"SetRenderState", 3},
    [25] = {"SetTransform", 3},
    [26] = {"GetTransform", 3},
    [28] = {"DrawPrimitive", 6},
    [29] = {"DrawIndexedPrimitive", 8},
    [37] = {"GetTexture", 3},
    [38] = {"SetTexture", 3},
    [39] = {"GetTextureStageState", 4},
    [40] = {"SetTextureStageState", 4},
};

static const DrawMethod d3d_viewport_methods[WIN32_DRAW_METHOD_SLOTS] = {
    [0] = {"QueryInterface", 3},
    [1] = {"AddRef", 1},
    [2] = {"Release", 1},
    [16] = {"GetViewport2", 2},
    [17] = {"SetViewport2", 2},
    [20] = {"Clear2", 0},
};

static const DrawMethod d3d_texture_methods[WIN32_DRAW_METHOD_SLOTS] = {
    [0] = {"QueryInterface", 3},
    [1] = {"AddRef", 1},
    [2] = {"Release", 1},
    [3] = {"GetHandle", 0},
    [4] = {"PaletteChanged", 0},
    [5] = {"Load", 2},
};

static const DrawMethod *const interface_methods[WIN32_DRAW_INTERFACE_COUNT] = {
    [WIN32_DIRECTDRAW] = draw_methods,
    [WIN32_DIRECTDRAW4] = draw_methods,
    [WIN32_DIRECT3D3] = d3d_methods,
    [WIN32_DIRECTDRAW_SURFACE4] = surface_methods,
    [WIN32_DIRECTDRAW_PALETTE] = palette_methods,
    [WIN32_D3D_DEVICE3] = d3d_device_methods,
    [WIN32_D3D_VIEWPORT3] = d3d_viewport_methods,
    [WIN32_D3D_TEXTURE2] = d3d_texture_methods,
};

const char *win32_draw_interface_name(unsigned interface)
{
    static const char *const names[] = {"IDirectDraw", "IDirectDraw4", "IDirect3D3", "IDirectDrawSurface4",
        "IDirectDrawPalette", "IDirect3DDevice3", "IDirect3DViewport3", "IDirect3DTexture2"};
    return names[interface];
}

const char *win32_draw_method_name(unsigned interface, unsigned slot)
{
    return interface_methods[interface][slot].name;
}

unsigned win32_draw_method_args(unsigned interface, unsigned slot)
{
    if (interface == WIN32_DIRECTDRAW && (slot == 6 || slot >= 23)) {
        return 0;
    }
    if (interface == WIN32_DIRECTDRAW && slot == 21) {
        return 4;
    }
    return interface_methods[interface][slot].arguments;
}

static uint32_t vtable_address(unsigned interface)
{
    switch (interface) {
    case WIN32_DIRECTDRAW_PALETTE:
        return PALETTE_VTABLE;
    case WIN32_D3D_DEVICE3:
        return D3D_DEVICE_VTABLE;
    case WIN32_D3D_VIEWPORT3:
        return D3D_VIEWPORT_VTABLE;
    case WIN32_D3D_TEXTURE2:
        return TEXTURE_VTABLE;
    default:
        return DRAW_DATA + interface * WIN32_DRAW_METHOD_SLOTS * sizeof(uint32_t);
    }
}

static uint32_t device_address(unsigned device, unsigned interface)
{
    return DRAW_DEVICE_BASE + device * DRAW_DEVICE_STRIDE + interface * sizeof(uint32_t);
}

static uint32_t surface_address(unsigned surface)
{
    return SURFACE_OBJECTS + surface * sizeof(uint32_t);
}

static uint32_t palette_address(unsigned index)
{
    return PALETTE_OBJECTS + index * sizeof(uint32_t);
}

static uc_err draw_guest_read(uc_engine *uc, uint32_t address, void *target, size_t bytes)
{
#if VITA_GOG_RACE_PLAY
    const bool scene = race_tick_scene_tail_producer();
    const void *private = scene ? race_tick_mapped_read(address, bytes) : race_tick_view_stack_at(address, bytes);
    if (private) {
        memcpy(target, private, bytes);
        return UC_ERR_OK;
    }
    if (scene) return UC_ERR_READ_UNMAPPED;
#endif
    return uc_mem_read(uc, address, target, bytes);
}

static uc_err draw_guest_write(uc_engine *uc, uint32_t address, const void *source, size_t bytes)
{
#if VITA_GOG_RACE_PLAY
    const bool scene = race_tick_scene_tail_producer();
    void *private = scene ? race_tick_mapped_write(address, bytes) : race_tick_view_stack_at(address, bytes);
    if (private) {
        memcpy(private, source, bytes);
        return UC_ERR_OK;
    }
    if (scene) return UC_ERR_WRITE_UNMAPPED;
#endif
    return uc_mem_write(uc, address, source, bytes);
}

static bool write_guest_u32(uc_engine *uc, uint32_t address, uint32_t value)
{
    return address != 0 && draw_guest_write(uc, address, &value, sizeof(value)) == UC_ERR_OK;
}

static uc_err map_draw_page(uc_engine *uc)
{
#if VITA_GOG_RACE_PLAY
    return race_tick_map_draw_page(uc, DRAW_DATA, DRAW_PAGE_SIZE);
#else
    return uc_mem_map(uc, DRAW_DATA, DRAW_PAGE_SIZE, UC_PROT_READ | UC_PROT_WRITE);
#endif
}

#if VITA_GOG_RACE_PLAY
enum { DEPTH_OFF, DEPTH_AUDIT, DEPTH_SPARSE };
enum { DEPTH_READ_TRACE_CAPACITY = 160 };
enum { TEXTURE_TRACE_FIRST = 256, TEXTURE_TRACE_TAIL = 256 };

typedef enum {
    TEXTURE_LOAD_COPY, TEXTURE_LOAD_CONVERT, TEXTURE_LOAD_CACHE_HIT,
    TEXTURE_UPLOAD_DRAW, TEXTURE_UPLOAD_WORLD, TEXTURE_UPLOAD_CACHE,
} TextureTraceKind;

typedef struct {
    unsigned slot, generation, format;
    uint32_t pixels;
} TextureTraceSurface;

typedef struct {
    TextureTraceSurface source;
    unsigned target_generation, sequence, render_frame, race_load;
    uint32_t caller;
} TextureTraceOrigin;

typedef struct {
    uint64_t at_us;
    TextureTraceOrigin origin;
    TextureTraceSurface target;
    TextureTraceKind kind;
    unsigned render_frame, gpu_frame, race_frame, race_load, width, height;
    uint32_t caller, texture;
    bool renderer;
} TextureTraceEvent;

struct Win32TextureTrace {
    TextureTraceOrigin origins[WIN32_DRAW_SURFACE_COUNT];
    TextureTraceEvent events[TEXTURE_TRACE_FIRST + TEXTURE_TRACE_TAIL];
    unsigned loads, events_seen;
};

static void open_texture_trace(Win32Draw *draw)
{
    SceIoStat marker;
    if (sceIoGetstat("ux0:/data/SW_RACER/race-scene-verify-texture.txt", &marker) < 0) return;
    draw->texture_trace = calloc(1, sizeof(*draw->texture_trace));
    fprintf(draw->log, "race_texture_trace=%s bytes=%u first=%u tail=%u race_only=1\n",
        draw->texture_trace ? "enabled" : "unavailable", (unsigned)sizeof(*draw->texture_trace),
        TEXTURE_TRACE_FIRST, TEXTURE_TRACE_TAIL);
}

static void take_depth_mode(Win32Draw *draw)
{
    static const char path[] = "ux0:/data/SW_RACER/depth-probes.txt";
    // Use calibrated occlusion during normal play. Headless comparisons
    // explicitly opt in so old timing baselines retain their rendering path.
    draw->depth_mode = !gog_headless_benchmark || gog_benchmark_play_defaults ? DEPTH_SPARSE : DEPTH_OFF;
    FILE *file = fopen(path, "rb");
    if (!file) {
        if (draw->depth_mode) fprintf(draw->log, "depth_probe_mode=%u\n", draw->depth_mode);
        return;
    }
    char mode[16];
    const bool read = fgets(mode, sizeof(mode), file) && fgetc(file) == EOF;
    fclose(file);
    if (!read || sceIoRemove(path) < 0) return;
    if (!strcmp(mode, "off\n")) draw->depth_mode = DEPTH_OFF;
    if (!strcmp(mode, "audit\n")) draw->depth_mode = DEPTH_AUDIT;
    if (!strcmp(mode, "sparse\n")) draw->depth_mode = DEPTH_SPARSE;
    fprintf(draw->log, "depth_probe_mode=%u\n", draw->depth_mode);
}
#endif

#if VITA_GOG_RACE_PLAY
static Win32Draw *surface_owner;
#endif

// 10.97 (Punkt 55, marker modulate-vertex-alpha): Direct3D's MODULATE (texture blend 2) takes the alpha of the texture, and of the
// vertices when the texture has none. The port's shader took the texture's alpha in every case: a texture without alpha (RGB565)
// drew opaque. With the marker such draws use MODULATEALPHA (4), which is the same for them (texture alpha 1 times vertex alpha).
static bool modulate_vertex_alpha;
static unsigned modulate_vertex_alpha_draws, modulate_opaque_draws;  // with the marker / blend 2 with an RGB565 texture in all

bool win32_draw_setup(uc_engine *uc, Win32Draw *draw)
{
#if VITA_GOG_RACE_PLAY
    surface_owner = draw;
    font_pages_load(uc, draw->log);
    take_depth_mode(draw);
    draw->depth_ahead = sceIoRemove("ux0:/data/SW_RACER/depth-ahead.txt") >= 0;
    if (draw->depth_ahead) fputs("depth_ahead=enabled\n", draw->log);
    modulate_vertex_alpha = sceIoRemove("ux0:/data/SW_RACER/modulate-vertex-alpha.txt") >= 0;
    if (modulate_vertex_alpha) fputs("modulate_vertex_alpha=on\n", draw->log);
    draw->fill_at_once = sceIoRemove("ux0:/data/SW_RACER/backbuffer-fill-old.txt") >= 0;
    if (draw->fill_at_once) fputs("backbuffer_fill=at_once\n", draw->log);
    draw->fill_keeps_frame = sceIoRemove("ux0:/data/SW_RACER/fill-keeps-frame.txt") >= 0;
    if (draw->fill_keeps_frame) fputs("backbuffer_fill=keeps_frame\n", draw->log);
#if VITA_GOG_RACE_PLAY
    draw->menu_clear_off = sceIoRemove("ux0:/data/SW_RACER/menu-clear-off.txt") >= 0;
    if (draw->menu_clear_off) fputs("menu_clear=off\n", draw->log);
#endif
    draw->depth_linear = draw->depth_mode == DEPTH_SPARSE;
    const bool same_frame = sceIoRemove("ux0:/data/SW_RACER/depth-same-frame.txt") >= 0;
    if (gog_isolated_saves) {
        open_texture_trace(draw);
        draw->probe_surface_heap = sceIoRemove("ux0:/data/SW_RACER/surface-heap-probe.txt") >= 0;
        const bool atlas_reference = sceIoRemove("ux0:/data/SW_RACER/depth-atlas-reference.txt") >= 0;
        sceIoRemove("ux0:/data/SW_RACER/depth-linear.txt");
        const bool audit = sceIoRemove("ux0:/data/SW_RACER/depth-linear-audit.txt") >= 0;
        draw->depth_linear &= !atlas_reference;
        draw->depth_linear_audit = draw->depth_linear && audit;
        if (sceIoRemove("ux0:/data/SW_RACER/depth-after-scene-span.txt") >= 0)
            draw->deferred_depth_frames = calloc(2, sizeof(*draw->deferred_depth_frames));
        if (sceIoRemove("ux0:/data/SW_RACER/depth-read-trace.txt") >= 0)
            draw->depth_trace = calloc(DEPTH_READ_TRACE_CAPACITY, sizeof(*draw->depth_trace));
        draw->sun_depth_trace = sceIoRemove("ux0:/data/SW_RACER/sun-depth-trace.txt") >= 0;
        // Diagnostic: engine depth points with race progress every 16 race frames.
        draw->depth_points_trace = sceIoRemove("ux0:/data/SW_RACER/depth-points-trace.txt") >= 0;
        if (draw->depth_points_trace) fputs("depth_points_trace=enabled\n", draw->log);
        if (draw->sun_depth_trace) fputs("sun_depth_trace=enabled\n", draw->log);
    }
    if (race_tick_scene_parallel_requested() && !draw->deferred_depth_frames)
        draw->deferred_depth_frames = calloc(2, sizeof(*draw->deferred_depth_frames));
    if (draw->depth_mode == DEPTH_SPARSE) {
        fprintf(draw->log, "depth_reader=%s\n", draw->depth_linear ? "linear_default" : "atlas_reference");
    }
    draw->depth_previous = draw->depth_linear && !draw->depth_linear_audit && !draw->sun_depth_trace && !same_frame;
    fprintf(draw->log, "depth_previous_frame=%s\n", draw->depth_previous ? "enabled" : "disabled");
    draw->depth_new_wait = sceIoRemove("ux0:/data/SW_RACER/depth-new-points-wait.txt") >= 0;
    if (draw->depth_new_wait) fputs("depth_new_points=wait\n", draw->log);
#endif
    draw->surfaces = calloc(WIN32_DRAW_SURFACE_COUNT, sizeof(*draw->surfaces));
    draw->buffers = calloc(WIN32_DRAW_SURFACE_COUNT, sizeof(*draw->buffers));
    draw->slots = calloc(1, sizeof(*draw->slots));
    if (draw->surfaces == NULL || draw->buffers == NULL || draw->slots == NULL
        || map_draw_page(uc) != UC_ERR_OK
        // Shared memory: CPU2 reads the surface objects too when it draws a whole picture (frame_image.c).
        || race_tick_map(uc, SURFACE_OBJECTS, 2 * SURFACE_OBJECT_BYTES + DRAW_PAGE_SIZE,
            UC_PROT_READ | UC_PROT_WRITE) != UC_ERR_OK
        || uc_mem_map(uc, WIN32_DRAW_THUNK_BASE, DRAW_PAGE_SIZE, UC_PROT_READ | UC_PROT_EXEC) != UC_ERR_OK
        || draw_guest_write(uc, ADAPTER_DESCRIPTION, adapter_description, sizeof(adapter_description)) != UC_ERR_OK
        || draw_guest_write(uc, ADAPTER_NAME, adapter_name, sizeof(adapter_name)) != UC_ERR_OK
        || draw_guest_write(uc, D3D_DEVICE_GUID, d3d_hal_guid, sizeof(d3d_hal_guid)) != UC_ERR_OK) {
        return false;
    }
    for (unsigned interface = 0; interface < WIN32_DRAW_INTERFACE_COUNT; ++interface) {
        uint32_t vtable[WIN32_DRAW_METHOD_SLOTS];
        for (unsigned slot = 0; slot < WIN32_DRAW_METHOD_SLOTS; ++slot) {
            uint32_t index = interface * WIN32_DRAW_METHOD_SLOTS + slot;
            vtable[slot] = WIN32_DRAW_THUNK_BASE + index * WIN32_DRAW_THUNK_STRIDE;
            unsigned arguments = win32_draw_method_args(interface, slot);
            const uint8_t stub[] = {arguments == 0 ? 0xf4 : 0xc2, (uint8_t)(4 * arguments), 0};
            if (draw_guest_write(uc, vtable[slot], stub, sizeof(stub)) != UC_ERR_OK) {
                return false;
            }
        }
        if (draw_guest_write(uc, vtable_address(interface), vtable, sizeof(vtable)) != UC_ERR_OK) {
            return false;
        }
    }
    for (unsigned i = 0; i < WIN32_DRAW_DEVICE_COUNT; ++i) {
        for (unsigned interface = 0; interface < WIN32_DIRECTDRAW_SURFACE4; ++interface) {
            if (!write_guest_u32(uc, device_address(i, interface), vtable_address(interface))) {
                return false;
            }
        }
    }
    for (unsigned i = 0; i < WIN32_DRAW_SURFACE_COUNT; ++i) {
        if (!write_guest_u32(uc, surface_address(i), vtable_address(WIN32_DIRECTDRAW_SURFACE4))
            || !write_guest_u32(uc, TEXTURE_OBJECTS + i * sizeof(uint32_t), TEXTURE_VTABLE)) {
            return false;
        }
    }
    for (unsigned index = 0; index < WIN32_DRAW_PALETTE_COUNT; ++index) {
        if (!write_guest_u32(uc, palette_address(index), vtable_address(WIN32_DIRECTDRAW_PALETTE))) {
            return false;
        }
    }
    for (unsigned index = 0; index < WIN32_D3D_DEVICE_COUNT; ++index) {
        if (!write_guest_u32(uc, D3D_DEVICE_OBJECTS + index * sizeof(uint32_t), D3D_DEVICE_VTABLE)) {
            return false;
        }
    }
    for (unsigned index = 0; index < WIN32_D3D_VIEWPORT_COUNT; ++index) {
        if (!write_guest_u32(uc, D3D_VIEWPORT_OBJECTS + index * sizeof(uint32_t), D3D_VIEWPORT_VTABLE)) {
            return false;
        }
    }
    return true;
}

uint32_t win32_draw_enumerate(uc_engine *uc, const uint32_t *args, Win32GuestCallback *callback)
{
    (void)uc;
    if (args[0] == 0) {
        return invalid_argument;
    }
    *callback = (Win32GuestCallback){.address = args[0], .count = 4,
        .args = {0, ADAPTER_DESCRIPTION, ADAPTER_NAME, args[1]}};
    return ok;
}

uint32_t win32_draw_create(uc_engine *uc, Win32Draw *draw, const uint32_t *args)
{
    if (args[0] != 0 || args[2] != 0 || args[1] == 0) {
        return invalid_argument;
    }
    for (unsigned i = 0; i < WIN32_DRAW_DEVICE_COUNT; ++i) {
        Win32DrawDevice *device = &draw->devices[i];
        if (device->references[WIN32_DIRECTDRAW] == 0
            && device->references[WIN32_DIRECTDRAW4] == 0 && device->references[WIN32_DIRECT3D3] == 0) {
            if (!write_guest_u32(uc, args[1], device_address(i, WIN32_DIRECTDRAW))) {
                return invalid_argument;
            }
            *device = (Win32DrawDevice){.references = {[WIN32_DIRECTDRAW] = 1}, .cooperative_level = DDSCL_NORMAL};
            ++draw->created_count;
            return ok;
        }
    }
    return out_of_memory;
}

static uint32_t query_interface(uc_engine *uc, Win32DrawDevice *device, unsigned index, const uint32_t *args)
{
    uint8_t iid[16];
    if (args[1] == 0 || draw_guest_read(uc, args[1], iid, sizeof(iid)) != UC_ERR_OK
        || !write_guest_u32(uc, args[2], 0)) {
        return invalid_argument;
    }
    for (unsigned interface = 0; interface < WIN32_DIRECTDRAW_SURFACE4; ++interface) {
        if (memcmp(iid, interface_iids[interface], sizeof(iid)) == 0
            || (interface == WIN32_DIRECTDRAW && memcmp(iid, unknown_iid, sizeof(iid)) == 0)) {
            if (!write_guest_u32(uc, args[2], device_address(index, interface))) {
                return invalid_argument;
            }
            ++device->references[interface];
            return ok;
        }
    }
    return no_interface;
}

static bool write_caps(uc_engine *uc, uint32_t address)
{
    if (address == 0) {
        return true;
    }
    uint32_t size;
    if (draw_guest_read(uc, address, &size, sizeof(size)) != UC_ERR_OK || size != DRAW_CAPS_BYTES) {
        return false;
    }
    const uint32_t caps[DRAW_CAPS_BYTES / 4] = {
        [0] = DRAW_CAPS_BYTES,
        [1] = DDCAPS_3D,
        [15] = DRAW_MEMORY_BYTES,
        [16] = DRAW_MEMORY_BYTES,
    };
    return draw_guest_write(uc, address, caps, sizeof(caps)) == UC_ERR_OK;
}

static bool write_display_mode(uc_engine *uc, unsigned interface, uint32_t address)
{
    // DDSURFACEDESC2 keeps the original descriptor's pixel format at offset 72.
    uint32_t size = interface == WIN32_DIRECTDRAW ? 108 : SURFACE_DESC_BYTES;
    const uint32_t desc[SURFACE_DESC_BYTES / 4] = {
        [0] = size,
        [1] = DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE,
        [2] = MODE_HEIGHT, [3] = MODE_WIDTH, [4] = MODE_PITCH, [6] = MODE_REFRESH,
        [18] = 32, [19] = DDPF_RGB, [21] = MODE_DEPTH,
        [22] = 0xf800, [23] = 0x07e0, [24] = 0x001f,
    };
    return address != 0 && draw_guest_write(uc, address, desc, size) == UC_ERR_OK;
}

static unsigned pixel_bytes(unsigned format)
{
    return format == PIXEL_ARGB8888 ? 4 : 2;
}

#if VITA_GOG_RACE_PLAY
static TextureTraceSurface texture_trace_surface(const Win32Draw *draw, const Win32DrawSurface *surface)
{
    return (TextureTraceSurface){.slot = (unsigned)(surface - draw->surfaces),
        .generation = surface->generation, .format = surface->format, .pixels = draw->buffers[surface->buffer].address};
}

static unsigned texture_trace_index(unsigned sequence)
{
    return sequence < TEXTURE_TRACE_FIRST ? sequence
        : TEXTURE_TRACE_FIRST + (sequence - TEXTURE_TRACE_FIRST) % TEXTURE_TRACE_TAIL;
}

static void record_texture_event(Win32Draw *draw, const Win32DrawSurface *target, TextureTraceKind kind,
    TextureTraceOrigin origin, uint32_t caller, uint32_t texture)
{
    const unsigned race_frame = race_tick_boonta_frame();
    if (!race_frame) return;
    struct Win32TextureTrace *trace = draw->texture_trace;
    const bool renderer = render_thread_producer();
    const unsigned index = texture_trace_index(trace->events_seen++);
    trace->events[index] = (TextureTraceEvent){.at_us = sceKernelGetSystemTimeWide(), .origin = origin,
        .target = texture_trace_surface(draw, target), .kind = kind,
        .render_frame = renderer ? render_thread_last_frame() + 1 : 0,
        .gpu_frame = draw->gpu_frames + 1, .race_frame = race_frame, .race_load = race_drive_load_count(),
        .width = target->width, .height = target->height, .caller = caller, .texture = texture, .renderer = renderer};
}

static void trace_texture_load(Win32Draw *draw, const Win32DrawSurface *target, const Win32DrawSurface *source,
    TextureTraceKind kind, uint32_t caller)
{
    struct Win32TextureTrace *trace = draw->texture_trace;
    if (!trace || race_tick_scene_tail_producer()) return;
    const TextureTraceOrigin origin = {.source = texture_trace_surface(draw, source),
        .target_generation = target->generation, .sequence = ++trace->loads, .caller = caller,
        .render_frame = render_thread_producer() ? render_thread_last_frame() + 1 : 0,
        .race_load = race_drive_load_count()};
    trace->origins[target - draw->surfaces] = origin;
    record_texture_event(draw, target, kind, origin, caller,
        kind == TEXTURE_LOAD_CACHE_HIT ? target->boonta_texture : 0);
}

static void trace_texture_upload(Win32Draw *draw, const Win32DrawSurface *target, TextureTraceKind kind,
    uint32_t caller, uint32_t texture)
{
    struct Win32TextureTrace *trace = draw->texture_trace;
    if (!trace || race_tick_scene_tail_producer()) return;
    TextureTraceOrigin origin = trace->origins[target - draw->surfaces];
    if (origin.target_generation != target->generation) origin = (TextureTraceOrigin){0};
    record_texture_event(draw, target, kind, origin, caller, texture);
}

static void invalidate_texture_origin(Win32Draw *draw, const Win32DrawSurface *surface)
{
    if (draw->texture_trace && (surface->caps & DDSCAPS_TEXTURE) && !race_tick_scene_tail_producer())
        draw->texture_trace->origins[surface - draw->surfaces].target_generation = 0;
}

static void print_texture_event(FILE *log, unsigned sequence, const TextureTraceEvent *event)
{
    static const char *const kinds[] = {"load_copy", "load_convert", "load_cache_hit",
        "upload_draw", "upload_world", "upload_cache"};
    const TextureTraceOrigin *origin = &event->origin;
    const TextureTraceSurface *source = &origin->source, *target = &event->target;
    const uint32_t area = event->width * event->height;
    const uint32_t source_bytes = source->generation ? area * pixel_bytes(source->format) : 0;
    const uint32_t target_bytes = area * pixel_bytes(target->format);
    const uint32_t upload_bytes = event->kind >= TEXTURE_UPLOAD_DRAW ? target_bytes : 0;
    fprintf(log, "race_texture_event seq=%u kind=%s at_us=%" PRIu64 " render=%u gpu=%u race=%u load=%u"
        " caller=%08" PRIx32 " renderer=%u texture=%08" PRIx32 " width=%u height=%u"
        " load_seq=%u load_render=%u load_generation=%u load_caller=%08" PRIx32
        " source=%08" PRIx32 " source_slot=%u source_gen=%u source_pixels=%08" PRIx32
        " source_format=%u source_bytes=%" PRIu32 " target=%08" PRIx32 " target_slot=%u target_gen=%u"
        " target_pixels=%08" PRIx32 " target_format=%u target_bytes=%" PRIu32 " upload_bytes=%" PRIu32 "\n",
        sequence, kinds[event->kind], event->at_us, event->render_frame, event->gpu_frame, event->race_frame,
        event->race_load, event->caller, (unsigned)event->renderer, event->texture, event->width, event->height,
        origin->sequence, origin->render_frame, origin->race_load, origin->caller,
        (uint32_t)(source->generation ? TEXTURE_OBJECTS + source->slot * 4 : 0), source->slot, source->generation,
        source->pixels, source->format, source_bytes, (uint32_t)(TEXTURE_OBJECTS + target->slot * 4), target->slot,
        target->generation, target->pixels, target->format, target_bytes, upload_bytes);
}

static void close_texture_trace(Win32Draw *draw)
{
    struct Win32TextureTrace *trace = draw->texture_trace;
    if (!trace) return;
    const unsigned first = trace->events_seen < TEXTURE_TRACE_FIRST ? trace->events_seen : TEXTURE_TRACE_FIRST;
    const unsigned tail = trace->events_seen - first < TEXTURE_TRACE_TAIL ? trace->events_seen - first : TEXTURE_TRACE_TAIL;
    for (unsigned index = 0; index < first; ++index)
        print_texture_event(draw->log, index, &trace->events[index]);
    for (unsigned index = trace->events_seen - tail; index < trace->events_seen; ++index)
        print_texture_event(draw->log, index, &trace->events[texture_trace_index(index)]);
    fprintf(draw->log, "race_texture_trace_totals loads=%u race_events=%u retained=%u lost=%u\n",
        trace->loads, trace->events_seen, first + tail, trace->events_seen - first - tail);
    free(trace);
    draw->texture_trace = NULL;
}
#endif

enum { SURFACE_HISTORY = 96 };
static struct {
    const char *event;
    unsigned index, generation, references, caps, buffer;
} surface_history[SURFACE_HISTORY];
static unsigned surface_events;

static void remember_surface(const char *event, unsigned index, const Win32DrawSurface *surface)
{
    unsigned slot = surface_events++ % SURFACE_HISTORY;
    surface_history[slot].event = event;
    surface_history[slot].index = index;
    surface_history[slot].generation = surface->generation;
    surface_history[slot].references = surface->references;
    surface_history[slot].caps = surface->caps;
    surface_history[slot].buffer = surface->buffer;
}

static unsigned surface_allocation_failed(Win32Draw *draw, const char *reason, unsigned bytes,
    unsigned width, unsigned height, unsigned caps, unsigned slab, uc_err error)
{
    unsigned active = 0, mapped = 0, occupied_bytes = 0;
    for (unsigned i = 0; i < WIN32_DRAW_SURFACE_COUNT; ++i) {
        active += draw->surfaces[i].references != 0;
        occupied_bytes += draw->buffers[i].bytes;
    }
    for (unsigned i = 0; i < WIN32_DRAW_SURFACE_SLABS; ++i) mapped += draw->surface_slabs[i] != NULL;
    const struct mallinfo heap = mallinfo();
    fprintf(draw->log, "surface_allocate_failed reason=%s request=%u width=%u height=%u caps=%08x"
        " live=%u occupied=%u mapped_slabs=%u slab=%u unicorn=%d newlib_used=%d newlib_free=%d\n",
        reason, bytes, width, height, caps, active, occupied_bytes, mapped, slab, error,
        heap.uordblks, heap.fordblks);
    return WIN32_DRAW_SURFACE_COUNT;
}

static void release_surface_storage(void *storage, SceUID block)
{
    if (block >= 0) sceKernelFreeMemBlock(block);
    else free(storage);
}

static unsigned allocate_surface(uc_engine *uc, Win32Draw *draw, uint32_t caps, unsigned width, unsigned height,
    unsigned format)
{
    uint32_t bytes = (width * height * pixel_bytes(format) + 15) & ~UINT32_C(15);
    // 11.45: the lowest free numbers and the first gap as before, without the search from the start (surface_slots.h).
    const unsigned index = slot_set_lowest(&draw->used_surfaces);
    SurfacePlace place;
    const SurfacePlaceResult found = surface_slots_find(draw->slots, bytes, &place);
    if (index == WIN32_DRAW_SURFACE_COUNT || found == SURFACE_PLACE_NO_SLOT) {
        return surface_allocation_failed(draw, "size_or_slot", bytes, width, height, caps, 0, UC_ERR_OK);
    }
    if (found == SURFACE_PLACE_NO_GAP) {
        return surface_allocation_failed(draw, "guest_space", bytes, width, height, caps, WIN32_DRAW_SURFACE_SLABS, UC_ERR_OK);
    }
    const unsigned buffer = place.slot, slab = place.offset / SURFACE_SLAB_BYTES;
    const uint32_t address = SURFACE_MEMORY + place.offset, base = SURFACE_MEMORY + slab * SURFACE_SLAB_BYTES;
    if (draw->surface_slabs[slab] == NULL) {
        bool probe = false;
#if VITA_GOG_RACE_PLAY
        probe = draw->probe_surface_heap && (caps & DDSCAPS_TEXTURE) != 0;
        if (probe) draw->probe_surface_heap = false;
#endif
        void *storage = probe ? NULL : memalign(DRAW_PAGE_SIZE, SURFACE_SLAB_BYTES);
        SceUID block = -1;
        if (!storage) {
            // The CPU-only guest pixels can use ordinary user RAM. Pending GPU uploads
            // already own copies or consume the source synchronously.
            block = sceKernelAllocMemBlock("RacerSurface", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, SURFACE_SLAB_BYTES, NULL);
            if (block < 0 || sceKernelGetMemBlockBase(block, &storage) < 0 || !storage) {
                if (block >= 0) sceKernelFreeMemBlock(block);
                return surface_allocation_failed(draw, "host_memory", bytes, width, height, caps, slab, UC_ERR_OK);
            }
        }
        const uc_err map = uc_mem_map_ptr(uc, base, SURFACE_SLAB_BYTES, UC_PROT_READ | UC_PROT_WRITE, storage);
        if (map != UC_ERR_OK) {
            release_surface_storage(storage, block);
            return surface_allocation_failed(draw, "guest_mapping", bytes, width, height, caps, slab, map);
        }
        draw->surface_slabs[slab] = storage;
        draw->surface_slab_blocks[slab] = block;
#if VITA_GOG_RACE_PLAY
        race_tick_surface_memory(base, SURFACE_SLAB_BYTES, storage);
#endif
        if (block >= 0) fprintf(draw->log, "surface_heap_fallback slab=%u request=%u caps=%08x probe=%u\n",
            slab, bytes, caps, (unsigned)probe);
    }
    void *pixels = (uint8_t *)draw->surface_slabs[slab] + (address - base);
    memset(pixels, 0, bytes);
    draw->buffers[buffer] = (Win32DrawBuffer){.pixels = pixels, .address = address, .bytes = bytes};
    surface_slots_take(draw->slots, &place, bytes);
    slot_set_change(&draw->used_surfaces, index, true);
    draw->surfaces[index] = (Win32DrawSurface){.references = 1, .caps = caps, .format = format, .dirty = true,
        .generation = ++draw->surface_generation,
        .attached = WIN32_DRAW_SURFACE_COUNT, .buffer = buffer, .width = width, .height = height};
    ++draw->live_surfaces;
    if (draw->peak_surfaces < draw->live_surfaces) draw->peak_surfaces = draw->live_surfaces;
    remember_surface("create", index, &draw->surfaces[index]);
    return index;
}

#if VITA_GOG_RACE_PLAY
// Surface pixels are mapped for Unicorn only. CPU2 reads the depth surface in them while it draws a whole picture.
void *win32_draw_surface_bytes(uint32_t address, size_t bytes)
{
    if (!surface_owner || address < SURFACE_MEMORY || address >= SURFACE_MEMORY_END) return NULL;
    const uint32_t slab = (address - SURFACE_MEMORY) / SURFACE_SLAB_BYTES, offset = (address - SURFACE_MEMORY) % SURFACE_SLAB_BYTES;
    uint8_t *memory = surface_owner->surface_slabs[slab];
    return memory && bytes <= SURFACE_SLAB_BYTES - offset ? memory + offset : NULL;
}
#endif

static uint32_t release_surface(uc_engine *uc, Win32Draw *draw, unsigned index)
{
    Win32DrawSurface *surface = &draw->surfaces[index];
    uint32_t references = --surface->references;
    remember_surface("release", index, surface);
    if (references == 0) {
        if (surface->attached < WIN32_DRAW_SURFACE_COUNT) {
            release_surface(uc, draw, surface->attached);
        }
#if VITA_GOG_RACE_PLAY
        if (surface->caps & DDSCAPS_ALLOCONLOAD) texture_watch_released();
#endif
        draw->buffers[surface->buffer] = (Win32DrawBuffer){0};
        surface_slots_give(draw->slots, surface->buffer);
        slot_set_change(&draw->used_surfaces, index, false);
        vita_graphics_texture_close(surface->texture);
        *surface = (Win32DrawSurface){0};
        --draw->live_surfaces;
    }
    return references;
}

#if VITA_GOG_RACE_PLAY
enum { BOONTA_TEXTURE_VARIANTS = 32 };
typedef struct {
    unsigned width, height, source_format, target_format;
    void *source, *converted;
    uint32_t texture;
} BoontaTexture;

struct BoontaTextureCache {
    BoontaTexture textures[BOONTA_TEXTURE_VARIANTS];
    unsigned count, hits, uploads, fallback_loads, fallback_uploads;
    size_t source_bytes, converted_bytes;
    uint64_t copy_us;
    bool warming;
};

bool win32_draw_boonta_texture_pass(Win32Draw *draw, unsigned pass)
{
    if (!draw->boonta_textures) {
        draw->boonta_textures = calloc(1, sizeof(*draw->boonta_textures));
        if (!draw->boonta_textures) return false;
    }
    struct BoontaTextureCache *cache = draw->boonta_textures;
    cache->warming = pass == 0;
    cache->hits = cache->uploads = cache->fallback_loads = cache->fallback_uploads = 0;
    cache->copy_us = 0;
    return true;
}

void win32_draw_boonta_texture_report(Win32Draw *draw, unsigned pass)
{
    const struct BoontaTextureCache *cache = draw->boonta_textures;
    fprintf(draw->log, "boonta_texture_pass=%u cache=%u hits=%u uploads=%u fallback_loads=%u"
        " fallback_uploads=%u source_bytes=%" PRIu32 " converted_bytes=%" PRIu32 " copy_us=%" PRIu64 "\n",
        pass, cache->count, cache->hits, cache->uploads, cache->fallback_loads, cache->fallback_uploads,
        (uint32_t)cache->source_bytes, (uint32_t)cache->converted_bytes, cache->copy_us);
}

static void close_boonta_textures(Win32Draw *draw)
{
    struct BoontaTextureCache *cache = draw->boonta_textures;
    if (!cache) return;
    for (unsigned i = 0; i < cache->count; ++i) {
        BoontaTexture *item = &cache->textures[i];
        vita_graphics_texture_close(item->texture);
        free(item->source);
        free(item->converted);
    }
    free(cache);
    draw->boonta_textures = NULL;
}
#endif

#if VITA_GOG_RACE_PLAY
static void sun_depth_note(FILE *log, char *record, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    if (record) vsnprintf(record, sizeof(((Win32Draw *)0)->sun_trace_record[0].source), format, arguments);
    else vfprintf(log, format, arguments);
    va_end(arguments);
}
#endif

void win32_draw_close(Win32Draw *draw)
{
#if VITA_GOG_RACE_PLAY
    close_texture_trace(draw);
    close_boonta_textures(draw);
#endif
#if VITA_GOG_RACE_PLAY
    if (draw->depth_mode || draw->depth_linear) vita_graphics_depth_close();
    for (unsigned i = 0; i < draw->sun_trace_count; ++i) {
        fputs(draw->sun_trace_record[i].source, draw->log);
        fputs(draw->sun_trace_record[i].consumer, draw->log);
        if (draw->sun_trace_record[i].valid_camera) {
            fprintf(draw->log, "sun_depth_camera gpu_frame=%u near=%.9g far=%.9g matrix=",
                draw->sun_trace_record[i].frame, (double)draw->sun_trace_record[i].planes[0],
                (double)draw->sun_trace_record[i].planes[1]);
            for (unsigned j = 0; j < 12; ++j) fprintf(draw->log, "%s%.9g", j ? "," : "",
                (double)draw->sun_trace_record[i].pose[j]);
            fputc('\n', draw->log);
        }
    }
    if (draw->depth_ahead) fprintf(draw->log, "depth_ahead totals prepared=%u hit=%u changed=%u pending=%u"
        " consumed_prefetch_us=%" PRIu64 "\n", draw->depth_prepared, draw->depth_hits,
        draw->depth_different, draw->depth_pending, draw->depth_prefetch_hit_us);
    if (draw->depth_linear) fprintf(draw->log, "depth_linear_totals queued=%u hits=%u invalid=%u fallback=%u"
        " audit=%u unequal=%u owner_issue_us=%" PRIu64 " cpu_submission_wait_us=%" PRIu64
        " cpu_fragment_wait_us=%" PRIu64 "\n", draw->depth_linear_queued, draw->depth_linear_hit,
        draw->depth_linear_invalid, draw->depth_linear_fallback, draw->depth_linear_checks, draw->depth_linear_different,
        draw->depth_linear_issue_us, draw->depth_linear_submit_wait_us, draw->depth_linear_fence_wait_us);
    if (draw->deferred_depth_frames)
        fprintf(draw->log, "depth_scene_span queued=%u hits=%u\n", draw->deferred_depth_queued, draw->deferred_depth_hits);
    if (draw->depth_previous)
        fprintf(draw->log, "depth_previous_totals hits=%u missing=%u stale=%u new_pictures=%u new_points=%u"
            " kept_pictures=%u kept_points=%u\n", draw->depth_previous_hits, draw->depth_previous_missing, draw->depth_previous_stale,
            draw->depth_new_pictures, draw->depth_new_points, draw->depth_kept_pictures, draw->depth_kept_points);
    for (unsigned i = 0; i < draw->depth_trace_count; ++i) {
        fprintf(draw->log, "depth_read render=%u source_frame=%u fbo=%u points=%u source=%u"
            " begin_us=%" PRIu64 " elapsed_us=%" PRIu64 " submit_wait_us=%" PRIu64 " fence_wait_us=%" PRIu64 "\n",
            draw->depth_trace[i].render_frame, draw->depth_trace[i].depth_frame, draw->depth_trace[i].framebuffer,
            draw->depth_trace[i].points, draw->depth_trace[i].source, draw->depth_trace[i].began,
            draw->depth_trace[i].elapsed, draw->depth_trace[i].submit_wait, draw->depth_trace[i].fence_wait);
    }
    free(draw->depth_trace);
    free(draw->deferred_depth_frames);

#endif
    fprintf(draw->log, "surface_lifetime live=%u peak=%u capacity=%u material_borrows=%u\n",
        draw->live_surfaces, draw->peak_surfaces, WIN32_DRAW_SURFACE_COUNT, draw->material_surface_borrows);
#if VITA_GOG_RACE_PLAY
    fprintf(draw->log, "course_textures_edited_later=%u\n", draw->early_edits);
#endif
    const unsigned retained_events = surface_events < SURFACE_HISTORY ? surface_events : SURFACE_HISTORY;
    for (unsigned i = surface_events - retained_events; i < surface_events; ++i) {
        const unsigned slot = i % SURFACE_HISTORY;
        fprintf(draw->log, "surface_history seq=%u event=%s slot=%u generation=%u refs=%u caps=%08x buffer=%u\n",
            i, surface_history[slot].event, surface_history[slot].index, surface_history[slot].generation,
            surface_history[slot].references, surface_history[slot].caps, surface_history[slot].buffer);
    }
    for (unsigned index = 0; index < WIN32_D3D_DEVICE_COUNT; ++index) {
        vita_graphics_target_close(&draw->d3d_devices[index].target);
    }
    if (draw->surfaces != NULL && draw->buffers != NULL) {
        for (unsigned index = 0; index < WIN32_DRAW_SURFACE_COUNT; ++index) {
            vita_graphics_texture_close(draw->surfaces[index].texture);
        }
    }
    for (unsigned slab = 0; slab < WIN32_DRAW_SURFACE_SLABS; ++slab) {
        if (draw->surface_slabs[slab]) {
            release_surface_storage(draw->surface_slabs[slab], draw->surface_slab_blocks[slab]);
        }
    }
    free(draw->surfaces);
    free(draw->buffers);
    free(draw->slots);
    free(draw->vertices);
    free(draw->indices);
}

static uint32_t create_single_surface(uc_engine *uc, Win32Draw *draw, uint32_t output,
    uint32_t caps, unsigned width, unsigned height, unsigned format)
{
    unsigned surface = allocate_surface(uc, draw, caps, width, height, format);
    if (surface == WIN32_DRAW_SURFACE_COUNT) {
        return out_of_memory;
    }
    if (!write_guest_u32(uc, output, surface_address(surface))) {
        release_surface(uc, draw, surface);
        return invalid_argument;
    }
    ++draw->created_surfaces;
    return ok;
}

#if VITA_GOG_RACE_PLAY
static uint64_t texture_began;  // 11.83: the last CreateSurface of a texture, the first step of 0x48aa80 (texture_watch.c)
#endif

static uint32_t create_surface(uc_engine *uc, Win32Draw *draw, const Win32DrawDevice *device, const uint32_t *args)
{
    uint32_t desc[SURFACE_DESC_BYTES / 4];
    if (!device->mode_set || args[1] == 0 || args[3] != 0 || !write_guest_u32(uc, args[2], 0)
        || draw_guest_read(uc, args[1], desc, sizeof(desc)) != UC_ERR_OK || desc[0] != sizeof(desc)) {
        return invalid_argument;
    }
    if (desc[26] == (DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY)) {
        if (desc[1] != (DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT)
            || desc[2] != MODE_HEIGHT || desc[3] != MODE_WIDTH
            || desc[18] != 32 || desc[19] != DDPF_ZBUFFER || desc[21] != MODE_DEPTH) {
            return invalid_argument;
        }
        return create_single_surface(uc, draw, args[2], desc[26], MODE_WIDTH, MODE_HEIGHT, PIXEL_DEPTH16);
    }
    if (desc[26] == (DDSCAPS_TEXTURE | DDSCAPS_SYSTEMMEMORY)
        || desc[26] == (DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY | DDSCAPS_ALLOCONLOAD)) {
        if (desc[1] != (DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT)
            || desc[2] == 0 || desc[3] == 0 || desc[2] > MAX_TEXTURE_WIDTH || desc[3] > MAX_TEXTURE_WIDTH) {
            return invalid_argument;
        }
#if VITA_GOG_RACE_PLAY
        texture_began = sceKernelGetSystemTimeWide();
#endif
        for (unsigned format = PIXEL_RGB565; format < PIXEL_DEPTH16; ++format) {
            if (memcmp(desc + 18, pixel_formats[format], sizeof(pixel_formats[format])) == 0) {
                return create_single_surface(uc, draw, args[2], desc[26], desc[3], desc[2], format);
            }
        }
        return invalid_argument;
    }
    if ((desc[26] & DDSCAPS_SYSTEMMEMORY) && !(desc[26] & ~(DDSCAPS_SYSTEMMEMORY | DDSCAPS_OFFSCREENPLAIN))) {
        if (desc[1] != (DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH) || desc[2] == 0 || desc[3] == 0
            || desc[2] > MODE_HEIGHT || desc[3] > MODE_WIDTH) {
            return invalid_argument;
        }
        return create_single_surface(uc, draw, args[2], desc[26], desc[3], desc[2], PIXEL_RGB565);
    }
    if (desc[1] != (DDSD_CAPS | DDSD_BACKBUFFERCOUNT) || desc[5] != 1
        || desc[26] != (DDSCAPS_PRIMARYSURFACE | DDSCAPS_COMPLEX | DDSCAPS_FLIP | DDSCAPS_3DDEVICE)) {
        return invalid_argument;
    }
    for (unsigned i = 0; i < WIN32_DRAW_SURFACE_COUNT; ++i) {
        if (draw->surfaces[i].references != 0 && (draw->surfaces[i].caps & DDSCAPS_PRIMARYSURFACE)) {
            return invalid_argument;
        }
    }
    unsigned front = allocate_surface(uc, draw, desc[26] | DDSCAPS_FRONTBUFFER | DDSCAPS_VISIBLE | DDSCAPS_VIDEOMEMORY,
        MODE_WIDTH, MODE_HEIGHT, PIXEL_RGB565);
    if (front == WIN32_DRAW_SURFACE_COUNT) {
        return out_of_memory;
    }
    unsigned back = allocate_surface(uc, draw, DDSCAPS_BACKBUFFER | DDSCAPS_FLIP | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY,
        MODE_WIDTH, MODE_HEIGHT, PIXEL_RGB565);
    if (back == WIN32_DRAW_SURFACE_COUNT) {
        release_surface(uc, draw, front);
        return out_of_memory;
    }
    draw->surfaces[front].attached = back;
    if (!write_guest_u32(uc, args[2], surface_address(front))) {
        release_surface(uc, draw, front);
        return invalid_argument;
    }
    draw->created_surfaces += 2;
    return ok;
}

static bool write_surface_desc(uc_engine *uc, const Win32Draw *draw, const Win32DrawSurface *surface,
    uint32_t address, bool lock)
{
    uint32_t size;
    if (address == 0 || draw_guest_read(uc, address, &size, sizeof(size)) != UC_ERR_OK || size != SURFACE_DESC_BYTES) {
        return false;
    }
    uint32_t desc[SURFACE_DESC_BYTES / 4] = {
        [0] = SURFACE_DESC_BYTES,
        [1] = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT,
        [2] = surface->height, [3] = surface->width, [4] = surface->width * pixel_bytes(surface->format),
        [26] = surface->caps,
    };
    memcpy(desc + 18, pixel_formats[surface->format], sizeof(pixel_formats[0]));
    if ((surface->caps & DDSCAPS_PRIMARYSURFACE) && surface->attached < WIN32_DRAW_SURFACE_COUNT) {
        desc[1] |= DDSD_BACKBUFFERCOUNT;
        desc[5] = 1;
    }
    if (lock) {
        desc[1] |= DDSD_LPSURFACE;
        desc[9] = draw->buffers[surface->buffer].address;
    }
    return draw_guest_write(uc, address, desc, sizeof(desc)) == UC_ERR_OK;
}

typedef struct {
    int32_t left, top, right, bottom;
} DrawRect;

static bool read_surface_rect(uc_engine *uc, uint32_t address, const Win32DrawSurface *surface,
    DrawRect *rect, bool allow_empty)
{
    *rect = (DrawRect){0, 0, (int32_t)surface->width, (int32_t)surface->height};
    if (address != 0 && draw_guest_read(uc, address, rect, sizeof(*rect)) != UC_ERR_OK) {
        return false;
    }
    return rect->left >= 0 && rect->top >= 0 && rect->right <= (int32_t)surface->width
        && rect->bottom <= (int32_t)surface->height && rect->right >= rect->left && rect->bottom >= rect->top
        && (allow_empty || (rect->right > rect->left && rect->bottom > rect->top));
}

static void fill_pixels(uint16_t *pixels, size_t count, uint16_t color)
{
    for (size_t i = 0; i < count; ++i) pixels[i] = color;
}

// 11.50: the game clears the back buffer at the start of every picture (stdDisplay_BackBufferFill, 640 x 480 pixels, 0.57 ms while CPU2
// waits), but a picture of the 3D device is drawn and shown on the GPU: nobody reads those pixels. The fill of a whole visible surface
// is only noted, and whoever asks for the pixels (a lock, a copy, the 2D present) gets them filled here. The depth buffer is not put
// off, CPU2 reads it by address. Marker backbuffer-fill-old: as until 11.49.
static void *buffer_pixels(Win32Draw *draw, unsigned index)
{
    Win32DrawBuffer *buffer = &draw->buffers[index];
    if (buffer->fill_waits) {
        buffer->fill_waits = false;
        ++draw->fills_made_good;
        fill_pixels(buffer->pixels, buffer->fill_count, buffer->fill_color);
    }
    return buffer->pixels;
}

// 11.64 (Punkt 70): a 3D picture is drawn into the back buffer. Filled whole after that, it is gone, and the flip shows the colour. The
// game does so before every film (Window_PlayCinematic 4252a0: fill, flip, fill): at the start the first menu picture is drawn, but its
// flip is left out (50b5cc) and the fill covers it. Until 11.63 the port still held it ready and showed it for a moment before the
// first film. The colour of the next picture has to be cleared again as well. Marker fill-keeps-frame: as until 11.63.
static void cover_frame(Win32Draw *draw, const Win32DrawSurface *surface)
{
    const unsigned index = (unsigned)(surface - draw->surfaces);
    if (draw->fill_keeps_frame) return;
#if VITA_GOG_RACE_PLAY
    if (draw->deferred_flip.active) return;  // CPU2 is drawing the picture of the coming flip
#endif
    for (unsigned i = 0; i < WIN32_D3D_DEVICE_COUNT; ++i) {
        Win32Device3 *const device = &draw->d3d_devices[i];
        if (!device->references || device->surface != index || !device->frame_ready || device->scene_open) continue;
        device->frame_ready = false;
#if VITA_GOG_RACE_PLAY
        device->race_color_frame = 0;
#endif
        if (!draw->frames_covered++) fputs("backbuffer_fill_covers_frame=first\n", draw->log);
    }
}

#if VITA_GOG_RACE_PLAY
// 11.94 (point 85): the 3D picture has its own colours on the GPU, and the fill has to clear them too. Until 11.93 only the race did so
// (race_drive_backbuffer_color); in the menus a hole in the scene, as between the walls and the ceiling of the hangar, showed what
// earlier pictures had left there. First scene of a picture outside the race: true if the game has filled its back buffer for it.
static bool begin_menu_color(Win32Draw *draw, const Win32Device3 *device, unsigned frame, uint32_t *rgb)
{
    if (!draw->scene_fill_due || draw->menu_clear_off || draw->scene_fill_surface != device->surface || device->frame_ready
        || device->race_color_frame == frame) return false;
    *rgb = draw->scene_fill_rgb;
    if (!draw->menu_color_clears++) fprintf(draw->log, "menu_color_begin gpu_frame=%u rgb=%06" PRIx32 "\n", frame, *rgb);
    return true;
}
#endif

static uint32_t fill_surface(uc_engine *uc, Win32Draw *draw, Win32DrawSurface *surface, const uint32_t *args)
{
    uint32_t effects[BLT_EFFECT_BYTES / 4];
    DrawRect rect;
    uint32_t fill = surface->caps & DDSCAPS_ZBUFFER ? DDBLT_DEPTHFILL : DDBLT_COLORFILL;
    if (surface->locked || pixel_bytes(surface->format) != 2
        || args[2] != 0 || args[3] != 0 || (args[4] & ~DDBLT_WAIT) != fill
        || args[5] == 0 || draw_guest_read(uc, args[5], effects, sizeof(effects)) != UC_ERR_OK
        || effects[0] != sizeof(effects) || !read_surface_rect(uc, args[1], surface, &rect, false)) {
        return invalid_argument;
    }
    const uint16_t color = (uint16_t)effects[20];
    Win32DrawBuffer *buffer = &draw->buffers[surface->buffer];
    const bool whole = !rect.left && !rect.top && rect.right == (int32_t)surface->width && rect.bottom == (int32_t)surface->height;
    if (whole && !draw->fill_at_once && (surface->caps & (DDSCAPS_BACKBUFFER | DDSCAPS_PRIMARYSURFACE))
        && !(surface->caps & (DDSCAPS_ZBUFFER | DDSCAPS_TEXTURE))) {
        buffer->fill_waits = true;  // a fill before it is covered whole
        buffer->fill_color = color;
        buffer->fill_count = surface->width * surface->height;
        ++draw->fills_put_off;
    } else {
        uint16_t *const pixels = buffer_pixels(draw, surface->buffer);
        for (int32_t y = rect.top; y < rect.bottom; ++y)
            fill_pixels(pixels + y * surface->width + rect.left, rect.right - rect.left, color);
    }
    if (whole && fill == DDBLT_COLORFILL) cover_frame(draw, surface);
#if VITA_GOG_RACE_PLAY
    if (whole && fill == DDBLT_COLORFILL && (surface->caps & DDSCAPS_BACKBUFFER) && surface->format == PIXEL_RGB565) {
        const unsigned red = color >> 11, green = color >> 5 & 63, blue = color & 31;
        draw->scene_fill_rgb = (red << 3 | red >> 2) << 16 | (green << 2 | green >> 4) << 8 | (blue << 3 | blue >> 2);
        draw->scene_fill_surface = (unsigned)(surface - draw->surfaces);
        draw->scene_fill_due = true;
    }
#endif
    surface->dirty = true;
#if VITA_GOG_RACE_PLAY
    surface->boonta_texture = 0;
#endif
    return ok;
}

#if VITA_GOG_RACE_PLAY
static VitaDepthFrame *prefetch_world_depth(uc_engine *uc, Win32Draw *draw, const VitaGraphicsTarget *target);
static void pack_deferred_depth(uc_engine *uc, Win32Draw *draw, const Win32Device3 *device);

bool win32_draw_deferred_flip_begin(uc_engine *uc, Win32Draw *draw)
{
    enum { FULLSCREEN = 0x0052d458, SKIP_FLIP = 0x0050b5cc, PRIMARY_SURFACE = 0x00ec8d00 };
    uint32_t fullscreen, skip, front;
    ++draw->deferred_flip.tried;
    if (draw->deferred_flip.active || draw->boonta_capture || draw->sun_trace_capture
        || uc_mem_read(uc, FULLSCREEN, &fullscreen, sizeof(fullscreen)) != UC_ERR_OK || !fullscreen
        || uc_mem_read(uc, SKIP_FLIP, &skip, sizeof(skip)) != UC_ERR_OK || skip == 1
        || uc_mem_read(uc, PRIMARY_SURFACE, &front, sizeof(front)) != UC_ERR_OK) {
        ++draw->deferred_flip.state;
        return false;
    }

    for (unsigned i = 0; i < WIN32_DRAW_SURFACE_COUNT; ++i) {
        const Win32DrawSurface *surface = &draw->surfaces[i];
        if (surface_address(i) != front || !(surface->caps & DDSCAPS_PRIMARYSURFACE)) continue;
        if (surface->locked || surface->attached >= WIN32_DRAW_SURFACE_COUNT
            || draw->surfaces[surface->attached].locked) {
            ++draw->deferred_flip.surfaces;
            return false;
        }
        for (unsigned j = 0; j < WIN32_D3D_DEVICE_COUNT; ++j) {
            const Win32Device3 *device = &draw->d3d_devices[j];
            if (!device->references || device->surface != surface->attached
                || device->scene_open || !device->viewport_current
                || !device->target.framebuffer || !device->target.depth_linear) continue;
            const unsigned frame = draw->gpu_frames + 1;
            // The final opaque flush can start the first scene for this
            // image. CPU0 sees its begin and color clear before the flip.
            draw->deferred_flip.clear_color = !device->frame_ready && device->race_color_frame != frame
                && (draw->surfaces[surface->attached].caps & DDSCAPS_BACKBUFFER)
                && race_drive_backbuffer_color(uc, &draw->deferred_flip.color);
            draw->deferred_flip.fresh_target += !device->frame_ready;
            draw->deferred_flip.device = j;
            draw->deferred_flip.frame = frame;
            draw->deferred_flip.active = true;
            ++draw->deferred_flip.admitted;
            return true;
        }
        ++draw->deferred_flip.target;
        return false;
    }
    ++draw->deferred_flip.surfaces;
    return false;
}

void win32_draw_deferred_flip_commit(Win32Draw *draw)
{
    // 11.98: only now CPU2 has taken the picture and clears it (clear_color). Every menu picture is offered to it as well and comes back
    // to CPU1; until 11.97 the offer alone used up the fill, so begin_menu_color never saw it.
    draw->scene_fill_due = false;
    const unsigned frame = draw->deferred_flip.frame;
    VitaDepthFrame *depth = &draw->depth_frames[frame % 2];
    const VitaGraphicsTarget *target = &draw->d3d_devices[draw->deferred_flip.device].target;
    if (depth->frame == frame && depth->source == target && depth->packed) depth->eligible = false;
}

void win32_draw_deferred_flip_report(const Win32Draw *draw)
{
    fprintf(draw->log, "backbuffer_fills put_off=%u made_good=%u at_once=%u covered_frames=%u menu_color_clears=%u\n", draw->fills_put_off,
        draw->fills_made_good, draw->fill_at_once, draw->frames_covered, draw->menu_color_clears);
    if (!draw->deferred_flip.tried) return;
    fprintf(draw->log, "race_scene_parallel_graphics tried=%u admitted=%u state=%u surfaces=%u target=%u fresh=%u\n",
        draw->deferred_flip.tried, draw->deferred_flip.admitted, draw->deferred_flip.state,
        draw->deferred_flip.surfaces, draw->deferred_flip.target, draw->deferred_flip.fresh_target);
}

void win32_draw_deferred_flip_end(Win32Draw *draw)
{
    draw->deferred_flip.active = false;
}

static bool deferred_flip_target(const Win32Draw *draw, const Win32Device3 *device)
{
    return draw->deferred_flip.active && device == &draw->d3d_devices[draw->deferred_flip.device];
}
#endif

#if VITA_GOG_RACE_PLAY
// 17. Dezember (Punkt 13 f): the flat pages of the front end (profile, main menu) stay in the picture for a few frames after the
// screen number has changed to the 3D hangar. The strips beside them stay black exactly that long.
static struct {
    FlatPageMode mode;
    float area;                  // near plane triangles of this picture, in game pixels
    unsigned pictures, photos;   // since the change; marker menu-transition-photos: the first pictures as 98NN
} flat_page;

void win32_draw_flat_page(FlatPageMode mode)
{
    static bool asked;
    if (!asked) {
        asked = true;
        flat_page.photos = sceIoRemove("ux0:/data/SW_RACER/menu-transition-photos.txt") >= 0 ? 24 : 0;
    }
    if (mode != flat_page.mode) {
        flat_page.pictures = 0;
        flat_page.area = 0.0f;
    }
    flat_page.mode = mode;
    if (mode == FLAT_PAGE_OFF) vita_graphics_side_strips(false);
}

static unsigned object_index(uint32_t address, uint32_t base, unsigned count);

static struct {
    uint32_t objects[8];
    unsigned count, lines;
} watched_textures;

static bool hide_watched;

void win32_draw_hide_watched(bool hide)
{
    hide_watched = hide;
}

// 11.00 (Punkt 55, marker dust-soft): the ground dust's texture is fully opaque (ARGB4444, alpha 15 everywhere, 11.00 logs it as
// dust_texture), so each cloud showed its polygons as hard grey wedges, on the PC as well. With the marker its draws take the
// texture's brightness as coverage (times the vertex alpha), as the N64's intensity textures did.
static bool soften_watched;
// 11.01 (Punkt 55, marker dust-depth-off): the dust material's N64 render mode (0x001049d8: Z_CMP and ZMODE_XLU, no Z_UPD) tests
// depth but does not write it; the PC version draws the clouds with depth writes, so each cloud cuts the ones behind it off.
static bool watched_depth_off;

void win32_draw_soften_watched(bool soften)
{
    soften_watched = soften;
}

void win32_draw_watched_depth_off(bool off)
{
    watched_depth_off = off;
}

static bool texture_watched(uint32_t texture)
{
    for (unsigned k = 0; k < watched_textures.count; ++k)
        if (watched_textures.objects[k] == texture) return true;
    return false;
}

bool win32_draw_texture_watched(uint32_t object)
{
    return texture_watched(object);
}

void win32_draw_watch_textures(const uint32_t *objects, unsigned count)
{
    watched_textures.count = objects && count < 8 ? count : objects ? 8 : 0;
    if (watched_textures.count) memcpy(watched_textures.objects, objects, watched_textures.count * sizeof(*objects));
}

// 11.02: the draw lines below only with marker dust-watch or dust-test; the normal game finds the textures quietly.
static bool log_watched;

void win32_draw_log_watched(bool log)
{
    log_watched = log;
}

static void watch_texture_draw(Win32Draw *draw, const Win32Device3 *device, const VitaGraphicsState *state,
    const VitaGraphicsVertex *vertices, unsigned vertex_count)
{
    unsigned k = 0;
    while (k < watched_textures.count && watched_textures.objects[k] != device->texture) ++k;
    if (k == watched_textures.count || watched_textures.lines >= 80) return;
    ++watched_textures.lines;
    const unsigned index = object_index(device->texture, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    const Win32DrawSurface *surface = index < WIN32_DRAW_SURFACE_COUNT ? &draw->surfaces[index] : NULL;
    unsigned alpha_min = 255, alpha_max = 0;
    for (unsigned i = 0; i < vertex_count; ++i) {
        const unsigned alpha = vertices[i].diffuse >> 24;
        if (alpha < alpha_min) alpha_min = alpha;
        if (alpha > alpha_max) alpha_max = alpha;
    }
    unsigned texel_alpha_min = 15, texel_alpha_max = 0;
    if (surface && surface->format == VITA_PIXELS_ARGB4444) {
        const uint16_t *pixels = draw->buffers[surface->buffer].pixels;
        for (unsigned i = 0; i < surface->width * surface->height; ++i) {
            const unsigned alpha = pixels[i] >> 12;
            if (alpha < texel_alpha_min) texel_alpha_min = alpha;
            if (alpha > texel_alpha_max) texel_alpha_max = alpha;
        }
    }
    if (watched_textures.lines == 1 && surface && surface->format == VITA_PIXELS_ARGB4444 && surface->width <= 64
        && surface->height <= 64) {
        const uint16_t *pixels = draw->buffers[surface->buffer].pixels;
        for (unsigned y = 0; y < surface->height; ++y) {
            fprintf(draw->log, "dust_texture row=%02u ", y);
            for (unsigned x = 0; x < surface->width; ++x) fprintf(draw->log, "%04x", pixels[y * surface->width + x]);
            fputc('\n', draw->log);
        }
    }
    fprintf(draw->log, "dust_draw object=%08" PRIx32 " format=%u size=%ux%u texel_alpha=%u..%u vertices=%u alpha=%u..%u"
        " color0=%08" PRIx32 " blend=%u src=%u dst=%u texture_blend=%u alpha_func=%u alpha_ref=%u depth=%u/%u cull=%u"
        " filter=%u/%u modulate_rgb565=%u modulated=%u\n", device->texture, surface ? surface->format : 99u, surface ? surface->width : 0,
        surface ? surface->height : 0, texel_alpha_min, texel_alpha_max, vertex_count, alpha_min, alpha_max,
        vertex_count ? vertices[0].diffuse : 0, state->blend, state->src_blend, state->dst_blend, state->texture_blend,
        state->alpha_func, state->alpha_ref, state->depth_test, state->depth_write, state->cull, state->min_filter,
        state->mag_filter, modulate_opaque_draws, modulate_vertex_alpha_draws);
}

static void flat_page_add(const VitaGraphicsVertex *vertices, unsigned vertex_count, const uint16_t *indices, unsigned count)
{
    for (unsigned i = 0; i + 2 < (indices ? count : vertex_count); i += 3) {
        const VitaGraphicsVertex *a = &vertices[indices ? indices[i] : i], *b = &vertices[indices ? indices[i + 1] : i + 1],
            *c = &vertices[indices ? indices[i + 2] : i + 2];
        flat_page.area += 0.5f * fabsf((b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y));
    }
}

// Before a picture is shown; returns the number of its diagnostic photo or 0.
static unsigned flat_page_show(FILE *log)
{
    if (flat_page.mode == FLAT_PAGE_OFF) return 0;
    const bool black = flat_page.mode == FLAT_PAGE_ALWAYS || flat_page.area >= 0.9f * MODE_WIDTH * MODE_HEIGHT;
    vita_graphics_side_strips(black);
    unsigned photo = 0;
    if (flat_page.mode == FLAT_PAGE_WATCH) {
        ++flat_page.pictures;
        if (flat_page.pictures <= 40) fprintf(log, "side_strips picture=%u flat_area=%.0f black=%u\n", flat_page.pictures,
            (double)flat_page.area, black);
        if (flat_page.pictures <= flat_page.photos) photo = 9800 + flat_page.pictures;
        else flat_page.photos = flat_page.pictures > 24 ? 0 : flat_page.photos;
    }
    flat_page.area = 0.0f;
    return photo;
}
#endif

static uint32_t flip_surface(uc_engine *uc, Win32Draw *draw, Win32DrawSurface *front, const uint32_t *args)
{
#if !VITA_GOG_RACE_PLAY
    (void)uc;
#endif
    if (!(front->caps & DDSCAPS_PRIMARYSURFACE) || front->attached >= WIN32_DRAW_SURFACE_COUNT
        || (args[1] != 0 && args[1] != surface_address(front->attached)) || (args[2] & ~DDFLIP_WAIT) != 0) {
        return invalid_argument;
    }
    Win32DrawSurface *back = &draw->surfaces[front->attached];
    if (front->locked || back->locked) {
        return invalid_argument;
    }
    Win32Device3 *ready = NULL;
#if VITA_GOG_RACE_PLAY
    if (draw->deferred_flip.active && draw->deferred_flip.frame == draw->gpu_frames + 1
        && draw->d3d_devices[draw->deferred_flip.device].surface == front->attached)
        ready = &draw->d3d_devices[draw->deferred_flip.device];
#endif
    for (unsigned i = 0; !ready && i < WIN32_D3D_DEVICE_COUNT; ++i) {
        Win32Device3 *device = &draw->d3d_devices[i];
        if (device->references != 0 && device->surface == front->attached && device->frame_ready) {
            ready = device;
            break;
        }
    }
    if (ready != NULL) {
#if VITA_GOG_RACE_PLAY
        movie_start_before_present();
        const unsigned producer_trace = render_thread_producer_sample();
        if (producer_trace) render_thread_producer_span(producer_trace, PRODUCER_FLIP, 0);
        // Keep the diagnostic capture behind the same ordered depth command as normal play.
        pack_deferred_depth(uc, draw, ready);
        const unsigned flat_photo = flat_page_show(draw->log), wanted = race_drive_take_graphics_capture();
        const unsigned capture = wanted ? wanted : flat_photo;
        const bool active_capture = capture && render_thread_producer() && gpu_timing_capture_active_enabled();
        if (capture && !active_capture) {
            fprintf(draw->log, "race_capture_target id=%u gpu_frame=%u cleared_frame=%u total=%u\n",
                capture, draw->gpu_frames + 1, ready->race_color_frame, ready->race_color_clears);
            vita_graphics_capture_frame(draw->log, &ready->target, MODE_WIDTH, MODE_HEIGHT, capture);
        }
        if (draw->boonta_capture) {
            vita_graphics_capture_frame(draw->log, &ready->target, MODE_WIDTH, MODE_HEIGHT, draw->boonta_capture);
            draw->boonta_capture = 0;
        }
        if (draw->sun_trace_capture) {
            enum { SUN_COVERAGE = 0x00e9a3c0, SUN_PROJECTED = 0x00e99c20 };
            int32_t coverage[2] = {-1, -1}, projected[4] = {-1, -1, -1, -1};
            const unsigned id = draw->sun_trace_capture;
            if (draw_guest_read(uc, SUN_COVERAGE, coverage, sizeof(coverage)) == UC_ERR_OK
                && draw_guest_read(uc, SUN_PROJECTED, projected, sizeof(projected)) == UC_ERR_OK) {
                char *record = draw->sun_trace_capture_record
                    ? draw->sun_trace_record[draw->sun_trace_capture_record - 1].consumer : NULL;
                sun_depth_note(draw->log, record, "sun_depth_consumer id=%u tick=%u gpu_frame=%u sampled_frame=%u "
                    "coverage=%" PRId32 ",%" PRId32 " sun_0=%" PRId32 ",%" PRId32 " sun_1=%" PRId32 ",%" PRId32 "\n",
                    id, race_tick_boonta_frame(), draw->gpu_frames + 1, draw->depth_frame,
                    coverage[0], coverage[1], projected[0], projected[2], projected[1], projected[3]);
            }
            vita_graphics_capture_frame(draw->log, &ready->target, MODE_WIDTH, MODE_HEIGHT, id);
            draw->sun_trace_capture = 0;
            draw->sun_trace_capture_record = 0;
        }
        VitaDepthFrame *after_present = prefetch_world_depth(uc, draw, &ready->target);
#endif
#if VITA_GOG_HUD_CAPTURE
        const unsigned sample = race_drive_capture_frame();
        if (sample) {
            vita_graphics_target_capture(draw->log, &ready->target, MODE_WIDTH, MODE_HEIGHT,
                race_tick_hud_capture_mode(), sample);
        }
#endif
#if VITA_GOG_MESH_GROUP_WORKER
        mesh_group_trace(MESH_TRACE_PRESENT, true);
#endif
#if VITA_GOG_RACE_PLAY
        const bool presented = (after_present || active_capture) ? render_thread_run((RenderCommand){
            .operation = RENDER_PRESENT, .graphics = draw->graphics, .log = draw->log, .target = &ready->target,
            .width = MODE_WIDTH, .height = MODE_HEIGHT, .depth_frame = after_present,
            .side_strips = vita_graphics_side_strips_black(),
            .count = active_capture ? capture : 0, .world_scene = active_capture ? render_thread_last_frame() + 1 : 0}) :
#else
        const bool presented =
#endif
            vita_graphics_target_present(draw->graphics, draw->log, &ready->target, MODE_WIDTH, MODE_HEIGHT);
#if VITA_GOG_MESH_GROUP_WORKER
        mesh_group_trace(MESH_TRACE_PRESENT, false);
#endif
        if (!presented) {
            return invalid_argument;
        }
        ready->frame_ready = false;
        if (++draw->gpu_frames == 1) {
            fputs("d3d_first_frame=presented\n", draw->log);
            fflush(draw->log);
        }
    } else if (!vita_graphics_present(draw->graphics, draw->log,
        buffer_pixels(draw, back->buffer), MODE_WIDTH, MODE_HEIGHT)) {
        return invalid_argument;
    }
    unsigned old_front = front->buffer;
    front->buffer = back->buffer;
    back->buffer = old_front;
    ++draw->presented_frames;
    return ok;
}

#if VITA_GOG_RACE_PLAY
bool win32_draw_boonta_begin(Win32Draw *draw)
{
    for (unsigned i = 0; i < WIN32_D3D_DEVICE_COUNT; ++i) {
        Win32Device3 *device = &draw->d3d_devices[i];
        if (!device->references || !device->scene_open) continue;
        if (!vita_graphics_target_begin(&device->target, MODE_WIDTH, MODE_HEIGHT)) return false;
    }
    return true;
}

bool win32_draw_boonta_present(Win32Draw *draw, unsigned image)
{
    for (unsigned i = 0; i < WIN32_D3D_DEVICE_COUNT; ++i) {
        Win32Device3 *device = &draw->d3d_devices[i];
        if (!device->references) continue;
#if VITA_GOG_WORLD_CULL
        if (device->scene_open && !world_renderer_flush_alpha(device)) return false;
#endif
        if (!device->frame_ready && !device->scene_changed) continue;
        if (device->scene_open && !vita_graphics_target_end()) return false;
        device->scene_open = device->frame_ready = false;
        if (image) vita_graphics_capture_frame(draw->log, &device->target, MODE_WIDTH, MODE_HEIGHT, image);
        if (!vita_graphics_target_present(draw->graphics, draw->log, &device->target, MODE_WIDTH, MODE_HEIGHT)) return false;
        ++draw->gpu_frames;
        return true;
    }
    fputs("boonta_replay_error=no_render_target\n", draw->log);
    return false;
}
#endif

static unsigned object_index(uint32_t address, uint32_t base, unsigned count)
{
    uint32_t offset = address - base;
    unsigned index = offset / sizeof(uint32_t);
    return offset % sizeof(uint32_t) == 0 && index < count ? index : count;
}

static unsigned surface_index(uint32_t address)
{
    return object_index(address, SURFACE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
}

static bool present_primary(Win32Draw *draw, const Win32DrawSurface *surface)
{
    if (!(surface->caps & DDSCAPS_PRIMARYSURFACE) || draw->loading_bar_open) {
        return true;
    }
    for (unsigned index = 0; index < WIN32_D3D_DEVICE_COUNT; ++index) {
        if (draw->d3d_devices[index].scene_open) {
            return true;
        }
    }
    uint64_t now = sceKernelGetProcessTimeWide();
    if (draw->primary_frames != 0 && now - draw->last_primary_present_us < 100000) {
        return true;
    }
    if (!vita_graphics_present(draw->graphics, draw->log, buffer_pixels(draw, surface->buffer),
        surface->width, surface->height)) {
        return false;
    }
    draw->last_primary_present_us = now;
    ++draw->primary_frames;
    return true;
}

#if VITA_GOG_RACE_PLAY
// 11.77: the start films covered the game's own pictures. They are over: show the one the game has on the screen now.
bool win32_draw_show_primary(Win32Draw *draw)
{
    for (unsigned i = 0; i < WIN32_DRAW_SURFACE_COUNT; ++i) {
        const Win32DrawSurface *const surface = &draw->surfaces[i];
        if (!surface->references || !(surface->caps & DDSCAPS_PRIMARYSURFACE) || surface->locked) continue;
        const unsigned before = draw->primary_frames;
        draw->last_primary_present_us = 0;
        return present_primary(draw, surface) && draw->primary_frames != before;
    }
    return false;
}
#endif

static uint32_t copy_surface(uc_engine *uc, Win32Draw *draw, Win32DrawSurface *destination, const uint32_t *args)
{
    unsigned index = surface_index(args[2]);
    if (destination->locked || destination->format != PIXEL_RGB565
        || index == WIN32_DRAW_SURFACE_COUNT || (args[4] & ~DDBLT_WAIT)) {
        return invalid_argument;
    }
    const Win32DrawSurface *source = &draw->surfaces[index];
    DrawRect from, to;
    if (source->references == 0 || source->locked || source->format != PIXEL_RGB565
        || !read_surface_rect(uc, args[3], source, &from, false)
        || !read_surface_rect(uc, args[1], destination, &to, true)) {
        return invalid_argument;
    }
    size_t src_stride = source->width;
    unsigned src_width = from.right - from.left, src_height = from.bottom - from.top;
    unsigned dst_width = to.right - to.left, dst_height = to.bottom - to.top;
    if (dst_width == 0 || dst_height == 0) {
        return ok;
    }
    const uint16_t *src = (uint16_t *)buffer_pixels(draw, source->buffer) + from.top * src_stride + from.left;
    uint16_t *dst = (uint16_t *)buffer_pixels(draw, destination->buffer) + to.top * destination->width + to.left;
    uint16_t *snapshot = NULL;
    if (source->buffer == destination->buffer) {
        snapshot = malloc(src_width * src_height * sizeof(*snapshot));
        if (snapshot == NULL) {
            return out_of_memory;
        }
        for (unsigned y = 0; y < src_height; ++y) {
            memcpy(snapshot + y * src_width, src + y * src_stride, src_width * sizeof(*src));
        }
        src = snapshot;
        src_stride = src_width;
    }
    for (unsigned y = 0; y < dst_height; ++y) {
        const uint16_t *row = src + (y * src_height / dst_height) * src_stride;
        if (src_width == dst_width) {
            memcpy(dst, row, dst_width * sizeof(*dst));
        } else {
            for (unsigned x = 0; x < dst_width; ++x) {
                dst[x] = row[x * src_width / dst_width];
            }
        }
        dst += destination->width;
    }
    free(snapshot);
    destination->dirty = true;
#if VITA_GOG_RACE_PLAY
    destination->boonta_texture = 0;
    invalidate_texture_origin(draw, destination);
#endif
    ++draw->surface_copies;
    return present_primary(draw, destination) ? ok : invalid_argument;
}

// The loading bar (0x408640) is five copies onto the visible surface: four lines of its frame and the filled part. The limit of
// one image per 100 ms in present_primary showed the first line only when the game draws the bar once (after a race), and the
// surface still held the fill color of the last course (red after Mon Gazza). So: black first, shown after the last copy.
enum { LOADING_BAR_FIRST = 0x00408698, LOADING_BAR_LAST = 0x004087f6 };  // return addresses of the first and the last copy

static uint32_t copy_loading_bar(uc_engine *uc, Win32Draw *draw, Win32DrawSurface *surface, uint32_t return_to,
    const uint32_t *args)
{
    if (return_to == LOADING_BAR_FIRST && (surface->caps & DDSCAPS_PRIMARYSURFACE) && !surface->locked)
        memset(buffer_pixels(draw, surface->buffer), 0, (size_t)surface->width * surface->height * pixel_bytes(surface->format));
    draw->loading_bar_open = true;
    const uint32_t result = copy_surface(uc, draw, surface, args);
    draw->loading_bar_open = false;
    if (result != ok || return_to != LOADING_BAR_LAST) return result;
    draw->last_primary_present_us = 0;
    return present_primary(draw, surface) ? ok : invalid_argument;
}

static uint32_t query_single_interface(uc_engine *uc, uint32_t *references, const uint8_t *expected,
    const uint32_t *args)
{
    uint8_t iid[16];
    if (args[1] == 0 || draw_guest_read(uc, args[1], iid, sizeof(iid)) != UC_ERR_OK
        || !write_guest_u32(uc, args[2], 0)) {
        return invalid_argument;
    }
    if (memcmp(iid, expected, sizeof(iid)) != 0 && memcmp(iid, unknown_iid, sizeof(iid)) != 0) {
        return no_interface;
    }
    if (!write_guest_u32(uc, args[2], args[0])) {
        return invalid_argument;
    }
    ++*references;
    return ok;
}

static bool material_surface_query(uint32_t return_to)
{
    // These GOG material editors use the interface only for Lock and Unlock.
    // The local pointer never escapes and the source texture stays owned.
    // 11.37: no leading zeros. generate_native_functions.py takes 0x00… for addresses of the dispatcher and left the rest of these
    // functions (the pixel loops) to Unicorn.
    switch (return_to) {
    case 0x431d47: // Invert R4G4B4A4 alpha.
    case 0x431e47: // Invert R4G4B4A4 color.
    case 0x431f45: // Remove R5G5B5A1 alpha.
    case 0x432025: // Remove R4G4B4A4 alpha.
    case 0x432105: // Saturate R4G4B4A4.
        return true;
    default:
        return false;
    }
}

static uint32_t query_surface_interface(uc_engine *uc, Win32Draw *draw, unsigned index,
    const uint32_t *args, uint32_t material_return)
{
    uint8_t iid[16];
    if (args[1] == 0 || draw_guest_read(uc, args[1], iid, sizeof(iid)) != UC_ERR_OK
        || !write_guest_u32(uc, args[2], 0)) {
        return invalid_argument;
    }
    Win32DrawSurface *surface = &draw->surfaces[index];
    uint32_t address;
    if (memcmp(iid, surface_iid, sizeof(iid)) == 0 || memcmp(iid, unknown_iid, sizeof(iid)) == 0) {
        address = surface_address(index);
    } else if ((surface->caps & DDSCAPS_TEXTURE) && memcmp(iid, texture2_iid, sizeof(iid)) == 0) {
        address = TEXTURE_OBJECTS + index * sizeof(uint32_t);
    } else {
        return no_interface;
    }
    if (!write_guest_u32(uc, args[2], address)) {
        return invalid_argument;
    }
    const bool borrow = material_return && memcmp(iid, surface_iid, sizeof(iid)) == 0;
    if (borrow) {
#if VITA_GOG_RACE_PLAY
        texture_watch_edited();
#endif
        if (draw->material_surface_borrows++ == 0) {
            fprintf(draw->log, "surface_material_borrow return=%08" PRIx32 " slot=%u generation=%u refs=%u\n",
                material_return, index, surface->generation, surface->references);
        }
    } else {
        ++surface->references;
    }
    remember_surface(borrow ? "material_borrow" : "interface", index, surface);
    return ok;
}

#if VITA_GOG_RACE_PLAY
static unsigned add_depth_points(uc_engine *uc, VitaDepthPoint *points, uint8_t *ids, unsigned first_id,
    uint32_t x_address, uint32_t y_address, unsigned count)
{
    int32_t x[40], y[40];
    if (count > sizeof(x) / sizeof(*x)
        || draw_guest_read(uc, x_address, x, count * sizeof(*x)) != UC_ERR_OK
        || draw_guest_read(uc, y_address, y, count * sizeof(*y)) != UC_ERR_OK) return 0;
    unsigned added = 0;
    for (unsigned i = 0; i < count; ++i) {
        if ((unsigned)x[i] < MODE_WIDTH && (unsigned)y[i] < MODE_HEIGHT) {
            if (ids) ids[added] = (uint8_t)(first_id + i);
            points[added++] = (VitaDepthPoint){(uint16_t)x[i], (uint16_t)y[i]};
        }
    }
    return added;
}

// Point identities: sun cells 0-127, pods 128-147, streaks 148-187, sprites 188-219.
enum { DEPTH_ID_POD = 128, DEPTH_ID_STREAK = 148, DEPTH_ID_SPRITE = 188, DEPTH_ID_COUNT = 220 };
// The first three keep their number for a whole race: the pod its place in the object pool (not its rank), the streak its place in the
// list of the course model. Sprites are numbered anew in each picture, so their last value is not kept.
_Static_assert(DEPTH_ID_SPRITE == (int)WIN32_DRAW_DEPTH_KEPT, "every point with a fixed number has a last value");

static unsigned depth_points(uc_engine *uc, VitaDepthPoint *points, int32_t sun_x[2], int32_t sun_y[2],
    unsigned sun_end[2], unsigned *pod_end, uint8_t *ids)
{
    enum { SUN_ENABLE = 0x004b94c8, SUN_X = 0x00e9a480, SUN_Y = 0x00e9a488,
        POD_X = 0x00e9a720, POD_Y = 0x00e9a780, STREAK_X = 0x00e99ce0, STREAK_Y = 0x00e99c40,
        SPRITE_X = 0x00e9a8a0, SPRITE_Y = 0x00e9a920, SPRITE_COUNT = 0x0050c088 };
    int32_t sun_enable[2];
    if (draw_guest_read(uc, SUN_ENABLE, sun_enable, sizeof(sun_enable)) != UC_ERR_OK
        || draw_guest_read(uc, SUN_X, sun_x, 2 * sizeof(*sun_x)) != UC_ERR_OK
        || draw_guest_read(uc, SUN_Y, sun_y, 2 * sizeof(*sun_y)) != UC_ERR_OK) return 0;
    unsigned count = 0;
    for (unsigned sun = 0; sun < 2; ++sun) {
        if (sun_enable[sun] >= 0 && sun_x[sun] >= -4 && sun_x[sun] < MODE_WIDTH + 4
            && sun_y[sun] >= -4 && sun_y[sun] < MODE_HEIGHT + 4) {
            for (int dy = -4; dy < 4; ++dy) {
                for (int dx = -4; dx < 4; ++dx) {
                    const int x = sun_x[sun] + dx, y = sun_y[sun] + dy;
                    if ((unsigned)x < MODE_WIDTH && (unsigned)y < MODE_HEIGHT) {
                        if (ids) ids[count] = (uint8_t)(sun * 64 + (dy + 4) * 8 + dx + 4);
                        points[count++] = (VitaDepthPoint){(uint16_t)x, (uint16_t)y};
                    }
                }
            }
        }
        sun_end[sun] = count;
    }
    count += add_depth_points(uc, points + count, ids ? ids + count : NULL, DEPTH_ID_POD, POD_X, POD_Y, 20);
    *pod_end = count;
    count += add_depth_points(uc, points + count, ids ? ids + count : NULL, DEPTH_ID_STREAK, STREAK_X, STREAK_Y, 40);
    unsigned sprites;
    if (draw_guest_read(uc, SPRITE_COUNT, &sprites, sizeof(sprites)) == UC_ERR_OK && sprites <= 32) {
        count += add_depth_points(uc, points + count, ids ? ids + count : NULL, DEPTH_ID_SPRITE, SPRITE_X, SPRITE_Y, sprites);
    }
    return count;
}

static VitaDepthFrame *prefetch_world_depth(uc_engine *uc, Win32Draw *draw, const VitaGraphicsTarget *target)
{
    if (!draw->depth_ahead || draw->depth_mode != DEPTH_SPARSE || !target->depth_verified || !render_thread_producer()) return NULL;
    if (target->depth_linear) return NULL;
    const unsigned number = draw->gpu_frames + 1;
    VitaDepthFrame *frame = &draw->depth_frames[number % 2];
    frame->packed = false;
    int32_t sun_x[2], sun_y[2];
    unsigned sun_end[2], pod_end;
    frame->count = depth_points(uc, frame->points, sun_x, sun_y, sun_end, &pod_end, frame->ids);
    frame->frame = number;
    atomic_store_explicit(&frame->status, 0, memory_order_relaxed);
    if (!frame->count) return NULL;
    if (render_thread_depth_after_present()) {
        ++draw->depth_prepared;
        return frame;
    }
    if (render_thread_run((RenderCommand){.operation = RENDER_DEPTH_PREFETCH, .target = target,
            .width = MODE_WIDTH, .height = MODE_HEIGHT, .depth_frame = frame})) ++draw->depth_prepared;
    return NULL;
}

static bool pack_depth_frame(uc_engine *uc, Win32Draw *draw, const VitaGraphicsTarget *target,
    VitaDepthFrame *frame, unsigned number)
{
    // Each producer owns a separate descriptor. CPU0 orders the atlas writes
    // for the same frame and keeps the last fence with the matching points.
    if (frame->frame == number) return false;
    int32_t sun_x[2], sun_y[2];
    unsigned sun_end[2], pod_end;
    frame->count = depth_points(uc, frame->points, sun_x, sun_y, sun_end, &pod_end, frame->ids);
    if (!frame->count) return false;
    frame->frame = number;
    frame->source = target;
    frame->packed = frame->eligible = true;
    atomic_store_explicit(&frame->status, 0, memory_order_relaxed);
    const bool queued = render_thread_producer()
        ? render_thread_run((RenderCommand){.operation = RENDER_DEPTH_PREFETCH, .target = target,
            .width = MODE_WIDTH, .height = MODE_HEIGHT, .depth_frame = frame})
        : vita_graphics_depth_submit(target, MODE_WIDTH, MODE_HEIGHT, frame);
    if (queued) ++draw->depth_linear_queued;
    else frame->eligible = false;
    return queued;
}

static void pack_early_depth(uc_engine *uc, Win32Draw *draw, const VitaGraphicsTarget *target)
{
    if (!target->depth_linear || draw->depth_mode != DEPTH_SPARSE) return;
    const unsigned number = draw->gpu_frames + 1;
    pack_depth_frame(uc, draw, target, &draw->depth_frames[number % 2], number);
}

static void pack_deferred_depth(uc_engine *uc, Win32Draw *draw, const Win32Device3 *device)
{
    if (!draw->deferred_depth_frames || !deferred_flip_target(draw, device)
        || !device->target.depth_linear || draw->depth_mode != DEPTH_SPARSE) return;
    const unsigned number = draw->gpu_frames + 1;
    if (number != draw->deferred_flip.frame) return;
    // The reserved CPU2 span is already in CPU0's queue. Append after its
    // last write to this target, before present or reuse of the target.
    if (pack_depth_frame(uc, draw, &device->target, &draw->deferred_depth_frames[number % 2], number))
        ++draw->deferred_depth_queued;
}

static void trace_sun_depth(uc_engine *uc, Win32Draw *draw, const VitaGraphicsTarget *target, const Win32DrawSurface *surface,
    unsigned index, const VitaDepthPoint *points, const uint16_t *values, const int32_t sun_x[2],
    const int32_t sun_y[2], const unsigned sun_end[2], bool packed)
{
    const unsigned tick = race_tick_boonta_frame();
    const unsigned load = race_drive_load_count();
    if (!load || !tick) return;
    if (load != draw->sun_trace_load) {
        draw->sun_trace_load = load;
        draw->sun_trace_cases = 0;
        draw->sun_trace_streak = 0;
    }
    unsigned covered[2] = {0, 0};
    uint16_t nearest[2] = {UINT16_MAX, UINT16_MAX};
    const uint16_t *pixels = draw->buffers[surface->buffer].pixels;
    unsigned old[2] = {0, 0};
    for (unsigned i = 0; i < sun_end[1]; ++i) {
        const unsigned sun = i >= sun_end[0];
        covered[sun] += values[i] != UINT16_MAX;
        old[sun] += pixels[points[i].y * MODE_WIDTH + points[i].x] != UINT16_MAX;
        if (values[i] < nearest[sun]) nearest[sun] = values[i];
    }
    const unsigned progress = race_drive_race_progress();
    const bool canyon = progress >= 4700 && progress < 8000;
    const bool both = sun_end[0] == 64 && sun_end[1] == 128;
    const unsigned state = !both ? 0 : (covered[0] == 64 && covered[1] == 64) ? 2 : !(covered[0] || covered[1]);
    const unsigned number = draw->depth_frame;
    if (state && state == draw->sun_trace_state && number == draw->sun_trace_previous + 1) {
        ++draw->sun_trace_streak;
    } else {
        draw->sun_trace_streak = 1;
    }
    draw->sun_trace_state = state;
    draw->sun_trace_previous = number;
    const unsigned image_case = state + (canyon ? 2 : 0);
    const bool capture = state && draw->sun_trace_streak >= 2 && !(draw->sun_trace_cases & (1u << image_case));
    char *record = NULL;
    if (capture) {
        draw->sun_trace_cases |= 1u << image_case;
        const unsigned capacity = sizeof(draw->sun_trace_record) / sizeof(draw->sun_trace_record[0]);
        if (draw->sun_trace_count < capacity) {
            enum { CURRENT_CAMERA = 0x00df7f2c };
            const unsigned slot = draw->sun_trace_count++;
            uint32_t camera, frustum;
            record = draw->sun_trace_record[slot].source;
            draw->sun_trace_capture_record = slot + 1;
            draw->sun_trace_record[slot].frame = number;
            draw->sun_trace_record[slot].valid_camera =
                draw_guest_read(uc, CURRENT_CAMERA, &camera, sizeof(camera)) == UC_ERR_OK && camera
                && draw_guest_read(uc, camera + 8, draw->sun_trace_record[slot].pose, sizeof(draw->sun_trace_record[slot].pose)) == UC_ERR_OK
                && draw_guest_read(uc, camera + 0x48, &frustum, sizeof(frustum)) == UC_ERR_OK && frustum
                && draw_guest_read(uc, frustum + 4, draw->sun_trace_record[slot].planes, sizeof(draw->sun_trace_record[slot].planes)) == UC_ERR_OK;
        }
    }
    if (capture || tick <= 8 || tick % 32 == 0) {
        sun_depth_note(draw->log, record, "sun_depth_source load=%u tick=%u gpu_frame=%u progress_bp=%u fbo=%u slot=%u pitch=%u packed=%u "
            "state=%u sun_0=%" PRId32 ",%" PRId32 ",%u/%u/%u,%" PRIu16
            " sun_1=%" PRId32 ",%" PRId32 ",%u/%u/%u,%" PRIu16 "\n",
            load, tick, number, progress, target->framebuffer, index, surface->width * 2u, packed, state,
            sun_x[0], sun_y[0], covered[0], old[0], sun_end[0], nearest[0],
            sun_x[1], sun_y[1], covered[1], old[1], sun_end[1] - sun_end[0], nearest[1]);
    }
    if (capture) {
        const unsigned id = 45000 + 8 * (load - 1) + 2 * (image_case - 1);
        vita_graphics_capture_frame(draw->log, target, MODE_WIDTH, MODE_HEIGHT, id);
        draw->sun_trace_capture = id + 1;
    }
}

static void sample_world_depth(uc_engine *uc, Win32Draw *draw, const Win32DrawSurface *surface, unsigned index)
{
    if (!draw->depth_mode || surface->format != PIXEL_DEPTH16 || !draw->gpu_frames
        || draw->depth_frame == draw->gpu_frames) return;
    // CPU2 builds the picture of a frame whose flip CPU1 has already counted; its depth values were taken after the last tick.
    if (race_tick_scene_tail_producer()) return;
    const VitaGraphicsTarget *target = NULL;
    for (unsigned i = 0; i < WIN32_D3D_DEVICE_COUNT; ++i) {
        const Win32Device3 *device = &draw->d3d_devices[i];
        if (device->references && !device->scene_open && device->target.depth_view
            && (device->target.depth_verified || draw->depth_mode == DEPTH_AUDIT)
            && draw->surfaces[device->surface].attached == index) {
            target = &device->target;
            break;
        }
    }
    if (!target) return;
    draw->depth_frame = draw->gpu_frames;
    enum { CURRENT_CAMERA = 0x00df7f2c };
    const uint64_t begin = sceKernelGetSystemTimeWide();
    VitaDepthPoint points[VITA_DEPTH_SAMPLES];
    uint16_t values[VITA_DEPTH_SAMPLES];
    uint8_t ids[VITA_DEPTH_SAMPLES];
    int32_t sun_x[2], sun_y[2];
    unsigned sun_end[2], pod_end;
    const unsigned count = depth_points(uc, points, sun_x, sun_y, sun_end, &pod_end, ids);
    if (!count) {
        draw->depth_unanswered = 0;
        return;
    }
    // A load hands out the numbers anew.
    if (draw->depth_last.load != race_drive_load_count() || draw->depth_last.target != target) {
        memset(&draw->depth_last, 0, sizeof(draw->depth_last));
        draw->depth_last.load = race_drive_load_count();
        draw->depth_last.target = target;
    }
    bool sampled = false, packed = false, fresh[VITA_DEPTH_SAMPLES];
    memset(fresh, true, sizeof(fresh));
    unsigned source = 0;
    const uint64_t previous_submit = draw->depth_linear_submit_wait_us;
    const uint64_t previous_fence = draw->depth_linear_fence_wait_us;
    if (target->depth_linear && draw->depth_mode == DEPTH_SPARSE) {
        const unsigned slot = draw->depth_frame % 2;
        const VitaDepthFrame *frame = &draw->depth_frames[slot];
        const VitaDepthFrame *deferred = draw->deferred_depth_frames ? &draw->deferred_depth_frames[slot] : NULL;
        if (deferred && deferred->frame == draw->depth_frame && deferred->eligible && deferred->source == target)
            frame = deferred;
        if (draw->depth_previous) {
            // Use the finished query of the previous frame instead of waiting for
            // this scene. Each point takes the value of the same sun cell, pod,
            // streak or sprite one frame earlier.
            // 11.53: a point that has just come onto the screen has no value yet.
            // It counts as hidden until a query has it, as in the original for its
            // first picture. That takes one picture, or two when CPU2 builds the
            // picture (the flip then asks for the points of the picture before).
            // Waiting for this scene took about 9 ms in each of these pictures.
            // A point that had a value in one of the last two pictures keeps it, so
            // that nothing visible goes off when a whole query is missing.
            if (frame->eligible && frame->packed && frame->frame == draw->depth_frame && frame->source == target)
                (void)render_thread_depth_publish(frame);
            const unsigned number = draw->depth_frame - 1, older = number % 2;
            const VitaDepthFrame *before = &draw->depth_frames[older];
            const VitaDepthFrame *before_deferred = draw->deferred_depth_frames ? &draw->deferred_depth_frames[older] : NULL;
            if (before_deferred && before_deferred->frame == number && before_deferred->eligible
                && before_deferred->source == target) before = before_deferred;
            const bool known = before->eligible && before->packed && before->frame == number && before->source == target;
            uint8_t where[DEPTH_ID_COUNT];
            memset(where, 0xff, sizeof(where));
            for (unsigned i = 0; known && i < before->count; ++i)
                if (before->ids[i] < DEPTH_ID_COUNT) where[before->ids[i]] = (uint8_t)i;
            unsigned found = 0;
            for (unsigned i = 0; i < count; ++i) found += ids[i] < DEPTH_ID_COUNT && where[ids[i]] != 0xff;
            // If no query fits for longer than that, the current frame is read as before.
            draw->depth_unanswered = known ? 0 : draw->depth_unanswered + 1;
            const bool hide = !draw->depth_new_wait && draw->depth_unanswered <= 2;
            uint16_t earlier[VITA_DEPTH_SAMPLES];
            if ((found == count || hide) && (!found || vita_graphics_depth_collect(before, earlier, &draw->depth_linear_submit_wait_us,
                    &draw->depth_linear_fence_wait_us))) {
                unsigned kept = 0;
                for (unsigned i = 0; i < count; ++i) {
                    const unsigned id = ids[i];
                    const uint8_t at = id < DEPTH_ID_COUNT ? where[id] : 0xff;
                    fresh[i] = at != 0xff;
                    const bool keep = !fresh[i] && id < WIN32_DRAW_DEPTH_KEPT && draw->depth_last.frame[id]
                        && draw->depth_frame - draw->depth_last.frame[id] <= 2;
                    kept += keep;
                    values[i] = fresh[i] ? earlier[at] : keep ? draw->depth_last.value[id] : 0;
                }
                sampled = packed = true;
                source = 3;
                draw->depth_previous_hits += found == count;
                draw->depth_kept_pictures += kept != 0;
                draw->depth_kept_points += kept;
                draw->depth_new_pictures += found + kept < count;
                draw->depth_new_points += count - found - kept;
            } else if (known) ++draw->depth_previous_missing;
            else ++draw->depth_previous_stale;
        }
        if (!sampled && frame->eligible && frame->packed && frame->frame == draw->depth_frame && frame->source == target
            && frame->count == count && !memcmp(frame->points, points, count * sizeof(*points))) {
            sampled = render_thread_depth_publish(frame)
                && vita_graphics_depth_collect(frame, values, &draw->depth_linear_submit_wait_us,
                &draw->depth_linear_fence_wait_us);
            if (sampled) {
                ++draw->depth_linear_hit;
                draw->depth_linear_issue_us += frame->elapsed;
                if (draw->depth_linear_audit) {
                    uint16_t expected[VITA_DEPTH_SAMPLES];
                    const bool equal = vita_graphics_depth_sample(target, MODE_WIDTH, MODE_HEIGHT, points, expected, count)
                        && !memcmp(values, expected, count * sizeof(*values));
                    ++draw->depth_linear_checks;
                    draw->depth_linear_different += !equal;
                    fprintf(draw->log, "depth_linear_audit frame=%u points=%u equal=%u fence=%" PRIu32 "\n",
                        frame->frame, count, equal, frame->packed_fence);
                    if (!equal) sampled = false;
                }
                packed = sampled;
                if (packed) {
                    source = frame == deferred ? 2 : 1;
                    if (source == 2) ++draw->deferred_depth_hits;
                }
                const unsigned load = race_drive_load_count();
                if (sampled && load && load != draw->depth_linear_reported_load) {
                    draw->depth_linear_reported_load = load;
                    fprintf(draw->log, "depth_linear_race load=%u frame=%u points=%u\n", load, frame->frame, count);
                }
            }
        }
        draw->depth_linear_fallback += !sampled;
    } else if (draw->depth_ahead && draw->depth_mode == DEPTH_SPARSE) {
        const VitaDepthFrame *frame = &draw->depth_frames[draw->depth_frame % 2];
        if (frame->frame == draw->depth_frame) {
            int status = atomic_load_explicit(&frame->status, memory_order_acquire);
            if (!status && frame->count == count && !memcmp(frame->points, points, count * sizeof(*points))
                && render_thread_depth_pending()) {
                status = atomic_load_explicit(&frame->status, memory_order_acquire);
            }
            if (!status) ++draw->depth_pending;
            else if (status > 0) {
                if (frame->count == count && !memcmp(frame->points, points, count * sizeof(*points))) {
                    memcpy(values, frame->values, count * sizeof(*values));
                    ++draw->depth_hits;
                    draw->depth_prefetch_hit_us += frame->elapsed;
                    sampled = true;
                } else ++draw->depth_different;
            }
        }
    }
    if (!sampled) sampled = vita_graphics_depth_sample(target, MODE_WIDTH, MODE_HEIGHT, points, values, count);
    const uint64_t elapsed = sceKernelGetSystemTimeWide() - begin;
    if (draw->depth_trace && race_tick_boonta_frame() && draw->depth_trace_count < DEPTH_READ_TRACE_CAPACITY) {
        const unsigned trace = draw->depth_trace_count++;
        draw->depth_trace[trace].began = begin;
        draw->depth_trace[trace].elapsed = elapsed;
        draw->depth_trace[trace].submit_wait = draw->depth_linear_submit_wait_us - previous_submit;
        draw->depth_trace[trace].fence_wait = draw->depth_linear_fence_wait_us - previous_fence;
        draw->depth_trace[trace].render_frame = render_thread_last_frame() + 1;
        draw->depth_trace[trace].depth_frame = draw->depth_frame;
        draw->depth_trace[trace].framebuffer = target->framebuffer;
        draw->depth_trace[trace].points = count;
        draw->depth_trace[trace].source = source;
    }
    if (!sampled) {
        if (draw->depth_frame <= 16 || draw->depth_frame % 32 == 0) {
            fprintf(draw->log, "gpu_depth_sample=unavailable frame=%u points=%u elapsed_us=%" PRIu64 "\n",
                draw->depth_frame, count, elapsed);
        }
        return;
    }
    for (unsigned i = 0; draw->depth_previous && i < count; ++i) {
        if (!fresh[i] || ids[i] >= WIN32_DRAW_DEPTH_KEPT) continue;
        draw->depth_last.frame[ids[i]] = draw->depth_frame;
        draw->depth_last.value[ids[i]] = values[i];
    }
    uint16_t *pixels = draw->buffers[surface->buffer].pixels;
    if (draw->depth_mode == DEPTH_AUDIT) {
        unsigned covered[2] = {0}, original[2] = {0};
        for (unsigned i = 0; i < sun_end[1]; ++i) {
            const unsigned sun = i >= sun_end[0];
            covered[sun] += values[i] != UINT16_MAX;
            original[sun] += pixels[points[i].y * MODE_WIDTH + points[i].x] != UINT16_MAX;
        }
        fprintf(draw->log, "gpu_depth_sample frame=%u pitch=%u samples=%u elapsed_us=%" PRIu64
            " sun_0=%" PRId32 ",%" PRId32 ",%u/%u/%u sun_1=%" PRId32 ",%" PRId32 ",%u/%u/%u\n",
            draw->depth_frame, MODE_WIDTH * 2, count, elapsed,
            sun_x[0], sun_y[0], covered[0], original[0], sun_end[0],
            sun_x[1], sun_y[1], covered[1], original[1], sun_end[1] - sun_end[0]);
        uint32_t camera, frustum;
        float pose[12], near_far[2];
        if (draw_guest_read(uc, CURRENT_CAMERA, &camera, sizeof(camera)) == UC_ERR_OK && camera
            && draw_guest_read(uc, camera + 8, pose, sizeof(pose)) == UC_ERR_OK
            && draw_guest_read(uc, camera + 0x48, &frustum, sizeof(frustum)) == UC_ERR_OK && frustum
            && draw_guest_read(uc, frustum + 4, near_far, sizeof(near_far)) == UC_ERR_OK) {
            fprintf(draw->log, "depth_camera frame=%u near=%.7g far=%.7g matrix=", draw->depth_frame,
                (double)near_far[0], (double)near_far[1]);
            for (unsigned i = 0; i < 12; ++i) fprintf(draw->log, "%s%.7g", i ? "," : "", (double)pose[i]);
            fputc('\n', draw->log);
        }
        for (unsigned i = sun_end[1]; i < pod_end; ++i) {
            fprintf(draw->log, "depth_pod frame=%u pixel=%u,%u dx=%u gpu=%u\n", draw->depth_frame,
                points[i].x, points[i].y, pixels[points[i].y * MODE_WIDTH + points[i].x], values[i]);
        }
        for (unsigned sun = 0; sun < 2 && draw->depth_captures < 12; ++sun) {
            const unsigned total = sun_end[sun] - (sun ? sun_end[0] : 0);
            if (total != 64) continue;
            const unsigned state = covered[sun] == 0 ? 1 : covered[sun] == 64 ? 3 : 2;
            if (state == draw->depth_sun_case[sun]) continue;
            draw->depth_sun_case[sun] = state;
            ++draw->depth_captures;
            vita_graphics_capture_frame(draw->log, target, MODE_WIDTH, MODE_HEIGHT, 40000 + draw->depth_frame);
            break;
        }
    } else {
        if (draw->sun_depth_trace) trace_sun_depth(uc, draw, target, surface, index, points, values,
            sun_x, sun_y, sun_end, packed);
        const unsigned race_frame = draw->depth_points_trace ? race_tick_boonta_frame() : 0;
        if (race_frame && race_frame % 16 == 0) {
            fprintf(draw->log, "depth_pod_points tick=%u progress_bp=%u sun=%u pods=%u other=%u source=%u",
                race_frame, race_drive_race_progress(), sun_end[1], pod_end - sun_end[1], count - pod_end, source);
            for (unsigned i = sun_end[1]; i < pod_end && i < sun_end[1] + 6; ++i)
                fprintf(draw->log, " p%u=%u,%u:%u/%u", (unsigned)ids[i] - DEPTH_ID_POD, points[i].x, points[i].y, values[i],
                    pixels[points[i].y * MODE_WIDTH + points[i].x]);
            fputc('\n', draw->log);
        }
        for (unsigned i = 0; i < count; ++i) pixels[points[i].y * MODE_WIDTH + points[i].x] = values[i];
        if (draw->depth_frame % 32 == 0) {
            fprintf(draw->log, "gpu_depth_sample frame=%u points=%u elapsed_us=%" PRIu64 "\n",
                draw->depth_frame, count, elapsed);
        }
    }
}
#endif

static uint32_t load_texture(Win32Draw *draw, Win32DrawSurface *destination, uint32_t address, uint32_t return_to);

#if VITA_GOG_RACE_PLAY
static void renew_early_copy(Win32Draw *draw, Win32DrawSurface *source, unsigned index, uint32_t return_to)
{
    const unsigned copy = source->early_copy - 1;
    Win32DrawSurface *const target = &draw->surfaces[copy];
    uint32_t texture;
    if (!target->references || target->generation != source->early_generation) {
        source->early_copy = 0;  // released since then; the next copy is made from the new picture anyway
        return;
    }
    ++draw->early_edits;
    if (load_texture(draw, target, TEXTURE_OBJECTS + index * sizeof(uint32_t), return_to) == ok)
        win32_draw_world_texture(draw, TEXTURE_OBJECTS + copy * sizeof(uint32_t), &texture);
}
#endif

static uint32_t call_surface(uc_engine *uc, Win32Draw *draw, unsigned slot, uint32_t return_to, const uint32_t *args)
{
    unsigned index = surface_index(args[0]);
    if (index == WIN32_DRAW_SURFACE_COUNT) {
        return invalid_argument;
    }
    Win32DrawSurface *surface = &draw->surfaces[index];
    if (surface->references == 0) {
        return invalid_argument;
    }
    switch (slot) {
    case 0:
        return query_surface_interface(uc, draw, index, args, 0);
    case 1:
        return ++surface->references;
    case 2:
        return release_surface(uc, draw, index);
    case 3: {
        unsigned attached = surface_index(args[1]);
        if (!(surface->caps & DDSCAPS_3DDEVICE) || surface->attached < WIN32_DRAW_SURFACE_COUNT
            || attached == WIN32_DRAW_SURFACE_COUNT || draw->surfaces[attached].references == 0
            || !(draw->surfaces[attached].caps & DDSCAPS_ZBUFFER)) {
            return invalid_argument;
        }
        surface->attached = attached;
        ++draw->surfaces[attached].references;
        return ok;
    }
    case 5: {
        if (args[2] != 0 && return_to >= LOADING_BAR_FIRST && return_to <= LOADING_BAR_LAST)
            return copy_loading_bar(uc, draw, surface, return_to, args);
        if (args[2] != 0) return copy_surface(uc, draw, surface, args);
        const uint32_t result = fill_surface(uc, draw, surface, args);
#if VITA_GOG_RACE_PLAY
        if (result == ok) invalidate_texture_origin(draw, surface);
        race_tick_handoff_mark(HANDOFF_FILL);
#endif
        return result;
    }
    case 8: {
        const unsigned attached = surface_index(args[2]);
        if (args[1] || !(surface->caps & DDSCAPS_3DDEVICE) || attached >= WIN32_DRAW_SURFACE_COUNT
            || attached != surface->attached || !draw->surfaces[attached].references
            || !(draw->surfaces[attached].caps & DDSCAPS_ZBUFFER)) return invalid_argument;
        surface->attached = WIN32_DRAW_SURFACE_COUNT;
        release_surface(uc, draw, attached);
        return ok;
    }
    case 11:
        return flip_surface(uc, draw, surface, args);
    case 12: {
        uint32_t caps[4];
        if (args[1] == 0 || draw_guest_read(uc, args[1], caps, sizeof(caps)) != UC_ERR_OK
            || !write_guest_u32(uc, args[2], 0) || surface->attached >= WIN32_DRAW_SURFACE_COUNT
            || caps[1] != 0 || caps[2] != 0 || caps[3] != 0) {
            return invalid_argument;
        }
        Win32DrawSurface *attached = &draw->surfaces[surface->attached];
        if ((attached->caps & caps[0]) != caps[0] || !write_guest_u32(uc, args[2], surface_address(surface->attached))) {
            return invalid_argument;
        }
        ++attached->references;
        return ok;
    }
    case 22:
        return write_surface_desc(uc, draw, surface, args[1], false) ? ok : invalid_argument;
    case 25:
        if (surface->locked || args[1] != 0 || (args[3] & ~DDLOCK_WAIT) != 0 || args[4] != 0
            || !write_surface_desc(uc, draw, surface, args[2], true)) {
            return invalid_argument;
        }
        buffer_pixels(draw, surface->buffer);  // the game reads and writes them through the address in the description
#if VITA_GOG_RACE_PLAY
        sample_world_depth(uc, draw, surface, index);
        race_tick_handoff_mark(HANDOFF_LOCK);
#endif
        surface->locked = true;
        return ok;
    case 32:
        if (!surface->locked || args[1] != 0) {
            return invalid_argument;
        }
        surface->locked = false;
        surface->dirty = true;
#if VITA_GOG_RACE_PLAY
        surface->boonta_texture = 0;
        invalidate_texture_origin(draw, surface);
        if (surface->early_copy) renew_early_copy(draw, surface, index, return_to);
#endif
        return ok;
    default:
        return invalid_argument;
    }
}

static uint16_t pack_argb(uint32_t argb, unsigned format)
{
    unsigned a = argb >> 24, r = (argb >> 16) & 255, g = (argb >> 8) & 255, b = argb & 255;
    switch (format) {
    case PIXEL_ARGB1555:
        return (uint16_t)(((a >> 7) << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
    case PIXEL_ARGB4444:
        return (uint16_t)(((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
    default:
        return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }
}

static uint32_t unpack_argb(uint16_t pixel, unsigned format)
{
    unsigned a = 255, r, g, b;
    if (format == PIXEL_ARGB4444) {
        a = ((pixel >> 12) & 15) * 17;
        r = ((pixel >> 8) & 15) * 17;
        g = ((pixel >> 4) & 15) * 17;
        b = (pixel & 15) * 17;
    } else {
        unsigned red_shift = format == PIXEL_RGB565 ? 11 : 10;
        unsigned green_mask = format == PIXEL_RGB565 ? 63 : 31;
        if (format == PIXEL_ARGB1555) {
            a = pixel & 0x8000 ? 255 : 0;
        }
        r = ((pixel >> red_shift) & 31) * 255 / 31;
        g = ((pixel >> 5) & green_mask) * 255 / green_mask;
        b = (pixel & 31) * 255 / 31;
    }
    return (a << 24) | (r << 16) | (g << 8) | b;
}

#if VITA_GOG_RACE_PLAY
static bool cache_boonta_texture(struct BoontaTextureCache *cache, const Win32DrawSurface *source,
    Win32DrawSurface *target, const void *input, const void *converted, size_t source_bytes, size_t target_bytes)
{
    if (!cache->warming || cache->count == BOONTA_TEXTURE_VARIANTS) return false;
    BoontaTexture item = {.width = source->width, .height = source->height,
        .source_format = source->format, .target_format = target->format,
        .source = malloc(source_bytes), .converted = malloc(target_bytes)};
    if (!item.source || !item.converted
        || !vita_graphics_texture_upload(&item.texture, (VitaPixelFormat)target->format, converted, item.width, item.height)) {
        vita_graphics_texture_close(item.texture);
        free(item.source);
        free(item.converted);
        return false;
    }
    memcpy(item.source, input, source_bytes);
    memcpy(item.converted, converted, target_bytes);
    cache->textures[cache->count++] = item;
    cache->source_bytes += source_bytes;
    cache->converted_bytes += target_bytes;
    ++cache->uploads;
    target->boonta_texture = item.texture;
    return true;
}
#endif

static uint32_t load_texture(Win32Draw *draw, Win32DrawSurface *destination, uint32_t address, uint32_t return_to)
{
    (void)return_to;
    unsigned index = object_index(address, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    if (destination->locked || index == WIN32_DRAW_SURFACE_COUNT) {
        return invalid_argument;
    }
    const Win32DrawSurface *source = &draw->surfaces[index];
    if (source->references == 0 || source->locked || !(source->caps & DDSCAPS_TEXTURE)
        || source->width != destination->width || source->height != destination->height) {
        return invalid_argument;
    }
    if (source == destination) {
        return ok;
    }
    size_t pixels = source->width * source->height;
    const void *input = draw->buffers[source->buffer].pixels;
    void *output = draw->buffers[destination->buffer].pixels;
#if VITA_GOG_RACE_PLAY
    struct BoontaTextureCache *cache = draw->boonta_textures;
    size_t source_bytes = 0, target_bytes = 0;
    if (cache) {
        const uint64_t began = sceKernelGetSystemTimeWide();
        source_bytes = pixels * pixel_bytes(source->format);
        target_bytes = pixels * pixel_bytes(destination->format);
        for (unsigned i = 0; i < cache->count; ++i) {
            const BoontaTexture *item = &cache->textures[i];
            if (item->width != source->width || item->height != source->height
                || item->source_format != source->format || item->target_format != destination->format
                || memcmp(item->source, input, source_bytes)) continue;
            memcpy(output, item->converted, target_bytes);
            destination->dirty = true;
            destination->texture_opacity = 0;
            destination->boonta_texture = item->texture;
            ++cache->hits;
            cache->copy_us += sceKernelGetSystemTimeWide() - began;
            trace_texture_load(draw, destination, source, TEXTURE_LOAD_CACHE_HIT, return_to);
            return ok;
        }
    }
#endif
    if (source->format == destination->format) {
        memcpy(output, input, pixels * pixel_bytes(source->format));
    } else if (source->format == PIXEL_ARGB8888) {
        const uint32_t *argb = input;
        uint16_t *packed = output;
        for (size_t i = 0; i < pixels; ++i) {
            packed[i] = pack_argb(argb[i], destination->format);
        }
    } else if (destination->format == PIXEL_ARGB8888) {
        const uint16_t *packed = input;
        uint32_t *argb = output;
        for (size_t i = 0; i < pixels; ++i) {
            argb[i] = unpack_argb(packed[i], source->format);
        }
    } else {
        const uint16_t *src = input;
        uint16_t *dst = output;
        for (size_t i = 0; i < pixels; ++i) {
            dst[i] = pack_argb(unpack_argb(src[i], source->format), destination->format);
        }
    }
    destination->dirty = true;
#if VITA_GOG_RACE_PLAY
    trace_texture_load(draw, destination, source,
        source->format == destination->format ? TEXTURE_LOAD_COPY : TEXTURE_LOAD_CONVERT, return_to);
    if (cache) {
        destination->texture_opacity = 0;
        destination->boonta_texture = 0;
        if (cache_boonta_texture(cache, source, destination, input, output, source_bytes, target_bytes))
            trace_texture_upload(draw, destination, TEXTURE_UPLOAD_CACHE, return_to, destination->boonta_texture);
        else ++cache->fallback_loads;
    }
#endif
    ++draw->loaded_textures;
    return ok;
}

static uint32_t call_texture(uc_engine *uc, Win32Draw *draw, unsigned slot, uint32_t return_to, const uint32_t *args)
{
    unsigned index = object_index(args[0], TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    if (index == WIN32_DRAW_SURFACE_COUNT) {
        return invalid_argument;
    }
    Win32DrawSurface *surface = &draw->surfaces[index];
    if (surface->references == 0 || !(surface->caps & DDSCAPS_TEXTURE)) {
        return invalid_argument;
    }
    switch (slot) {
    case 0:
        return query_surface_interface(uc, draw, index, args, material_surface_query(return_to) ? return_to : 0);
    case 1:
        return ++surface->references;
    case 2:
        return release_surface(uc, draw, index);
    case 5: {
        const uint32_t result = load_texture(draw, surface, args[1], return_to);
#if VITA_GOG_RACE_PLAY
        if (result == ok && (surface->caps & DDSCAPS_ALLOCONLOAD))
            texture_watch_loaded(args[0], (uint32_t)(sceKernelGetSystemTimeWide() - texture_began),
                surface->width * surface->height * pixel_bytes(surface->format));
#endif
        return result;
    }
    default:
        return invalid_argument;
    }
}

static uint32_t create_palette(uc_engine *uc, Win32Draw *draw, const uint32_t *args)
{
    uint32_t caps = args[1];
    if (!(caps & DDPCAPS_8BIT) || (caps & ~(DDPCAPS_8BIT | DDPCAPS_INITIALIZE | DDPCAPS_ALLOW256))
        || args[2] == 0 || args[4] != 0 || !write_guest_u32(uc, args[3], 0)) {
        return invalid_argument;
    }
    for (unsigned index = 0; index < WIN32_DRAW_PALETTE_COUNT; ++index) {
        Win32DrawPalette *palette = &draw->palettes[index];
        if (palette->references != 0) {
            continue;
        }
        if (draw_guest_read(uc, args[2], palette->entries, sizeof(palette->entries)) != UC_ERR_OK
            || !write_guest_u32(uc, args[3], palette_address(index))) {
            return invalid_argument;
        }
        palette->caps = caps;
        palette->references = 1;
        return ok;
    }
    return out_of_memory;
}

static uint32_t call_palette(uc_engine *uc, Win32Draw *draw, unsigned slot, const uint32_t *args)
{
    unsigned index = (args[0] - PALETTE_OBJECTS) / sizeof(uint32_t);
    if (index >= WIN32_DRAW_PALETTE_COUNT || args[0] != palette_address(index)) {
        return invalid_argument;
    }
    Win32DrawPalette *palette = &draw->palettes[index];
    if (palette->references == 0) {
        return invalid_argument;
    }
    switch (slot) {
    case 0:
        return query_single_interface(uc, &palette->references, palette_iid, args);
    case 1:
        return ++palette->references;
    case 2:
        return --palette->references;
    case 3:
        return write_guest_u32(uc, args[1], palette->caps) ? ok : invalid_argument;
    case 4:
    case 6: {
        if (args[1] != 0 || args[2] >= WIN32_DRAW_PALETTE_ENTRIES
            || args[3] > WIN32_DRAW_PALETTE_ENTRIES - args[2] || args[4] == 0) {
            return invalid_argument;
        }
        uint32_t *entries = palette->entries + args[2];
        size_t bytes = args[3] * sizeof(*entries);
        if (slot == 4) {
            return draw_guest_write(uc, args[4], entries, bytes) == UC_ERR_OK ? ok : invalid_argument;
        }
        uint32_t replacement[WIN32_DRAW_PALETTE_ENTRIES];
        if (draw_guest_read(uc, args[4], replacement, bytes) != UC_ERR_OK) {
            return invalid_argument;
        }
        memcpy(entries, replacement, bytes);
        return ok;
    }
    default:
        return invalid_argument;
    }
}

static bool write_device_identifier(uc_engine *uc, uint32_t address)
{
    uint8_t identifier[1064] = {0};
    memcpy(identifier, adapter_name, sizeof(adapter_name));
    memcpy(identifier + 512, adapter_description, sizeof(adapter_description));
    return address != 0 && draw_guest_write(uc, address, identifier, sizeof(identifier)) == UC_ERR_OK;
}

static bool valid_d3d_caps_size(uc_engine *uc, uint32_t address)
{
    uint32_t size;
    return address == 0 || (draw_guest_read(uc, address, &size, sizeof(size)) == UC_ERR_OK && size == D3D_CAPS_BYTES);
}

// Point 22 (09.58): the game fogs the race itself (colour, start and far plane from the ground under the pod, full at 70 % of
// the far plane). That hides that it drops whole groups beyond the far plane. It only does so when the device reports
// table fog. Until 09.57 the port reported none and distant objects popped in. Standard since 09.60 (user, 12 December);
// marker world-fog-off: no fog and the short far plane as until 09.57.
#if VITA_GOG_RACE_PLAY
static int fog_state = -1;

// The race profile asks: with fog the game's draw distance option has to stay at its normal step (it only sets the fog).
bool win32_draw_fog_reported(void)
{
    return fog_state > 0;
}
#endif

static bool fog_reported(const Win32Draw *draw)
{
#if VITA_GOG_RACE_PLAY
    if (fog_state < 0) {
        fog_state = sceIoRemove("ux0:/data/SW_RACER/world-fog-off.txt") < 0;
        fprintf(draw->log, "world_fog=%s\n", fog_state ? "on" : "off");
    }
    return fog_state > 0;
#else
    (void)draw;
    return false;
#endif
}

#if VITA_GOG_RACE_PLAY
void win32_draw_fog(const Win32Device3 *device, VitaGraphicsState *state)
{
    const uint32_t *render = device->render_state;
    state->fog_color = 0;
    state->fog_start = state->fog_end = 0.0f;
    if (render[D3DSTATE_FOGTABLEMODE] != 3) return;
    float range[2];
    memcpy(&range[0], &render[D3DSTATE_FOGSTART], sizeof(range[0]));
    memcpy(&range[1], &render[D3DSTATE_FOGEND], sizeof(range[1]));
    if (!isfinite(range[0]) || !isfinite(range[1]) || range[0] < 0.0f || range[1] <= range[0]) return;
    state->fog_color = render[D3DSTATE_FOGCOLOR] & UINT32_C(0xffffff);
    state->fog_start = range[0];
    state->fog_end = range[1];
}
#endif

static bool write_d3d_caps(uc_engine *uc, const Win32Draw *draw, uint32_t hardware, uint32_t software)
{
    enum {
        PRIMITIVE_CAPS_SIZE = 56,
        D3DDD_COLORMODEL = 1, D3DDD_DEVCAPS = 2, D3DDD_TRICAPS = 0x40,
        D3DDD_DEVICERENDERBITDEPTH = 0x80, D3DDD_DEVICEZBUFFERBITDEPTH = 0x100,
        D3DCOLOR_RGB = 2, D3DDEVCAPS_HWRASTERIZATION = 0x80000, DDBD_16 = 0x400,
        D3DPSHADECAPS_ALPHAGOURAUDBLEND = 0x4000, D3DPTEXTURECAPS_PERSPECTIVE = 1,
        D3DPTEXTURECAPS_ALPHA = 4, D3DPTBLENDCAPS_MODULATEALPHA = 8, D3DPRASTERCAPS_FOGTABLE = 0x100,
    };
    // The primitive caps start at byte 44 (line) and byte 100 (triangle).
    const uint32_t hal[D3D_CAPS_BYTES / 4] = {
        [0] = D3D_CAPS_BYTES,
        [1] = D3DDD_COLORMODEL | D3DDD_DEVCAPS | D3DDD_TRICAPS
            | D3DDD_DEVICERENDERBITDEPTH | D3DDD_DEVICEZBUFFERBITDEPTH,
        [2] = D3DCOLOR_RGB, [3] = D3DDEVCAPS_HWRASTERIZATION,
        [4] = 8, [7] = 16,
        [11] = PRIMITIVE_CAPS_SIZE, [25] = PRIMITIVE_CAPS_SIZE,
        [27] = fog_reported(draw) ? D3DPRASTERCAPS_FOGTABLE : 0,
        [32] = D3DPSHADECAPS_ALPHAGOURAUDBLEND,
        [33] = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA,
        [35] = D3DPTBLENDCAPS_MODULATEALPHA,
        [39] = DDBD_16, [40] = DDBD_16, [42] = 65535,
        [43] = 1, [44] = 1, [45] = MAX_TEXTURE_WIDTH, [46] = MAX_TEXTURE_WIDTH,
    };
    const uint32_t hel[D3D_CAPS_BYTES / 4] = {[0] = D3D_CAPS_BYTES};
    return (hardware == 0 || draw_guest_write(uc, hardware, hal, sizeof(hal)) == UC_ERR_OK)
        && (software == 0 || draw_guest_write(uc, software, hel, sizeof(hel)) == UC_ERR_OK);
}

static bool is_d3d_hal(uc_engine *uc, uint32_t address)
{
    uint8_t guid[16];
    return address != 0 && draw_guest_read(uc, address, guid, sizeof(guid)) == UC_ERR_OK
        && memcmp(guid, d3d_hal_guid, sizeof(guid)) == 0;
}

static const uint32_t render_state_limits[64] = {
    [D3DSTATE_ANTIALIAS] = 2, [D3DSTATE_TEXTUREPERSPECTIVE] = 1, [D3DSTATE_ZENABLE] = 2,
    [D3DSTATE_FILLMODE] = 3, [D3DSTATE_SHADEMODE] = 3, [D3DSTATE_MONOENABLE] = 1,
    [D3DSTATE_ZWRITEENABLE] = 1, [D3DSTATE_ALPHATESTENABLE] = 1, [D3DSTATE_SRCBLEND] = 13,
    [D3DSTATE_DESTBLEND] = 13, [D3DSTATE_TEXTUREMAPBLEND] = 8, [D3DSTATE_CULLMODE] = 3,
    [D3DSTATE_ZFUNC] = 8, [D3DSTATE_ALPHAREF] = UINT8_MAX, [D3DSTATE_ALPHAFUNC] = 8,
    [D3DSTATE_DITHERENABLE] = 1, [D3DSTATE_ALPHABLENDENABLE] = 1, [D3DSTATE_FOGENABLE] = 1,
    [D3DSTATE_SPECULARENABLE] = 1, [D3DSTATE_SUBPIXEL] = 1, [D3DSTATE_STIPPLEDALPHA] = 1,
    [D3DSTATE_FOGCOLOR] = UINT32_MAX, [D3DSTATE_FOGTABLEMODE] = 3, [D3DSTATE_FOGSTART] = UINT32_MAX,
    [D3DSTATE_FOGEND] = UINT32_MAX, [D3DSTATE_FOGDENSITY] = UINT32_MAX, [D3DSTATE_COLORKEYENABLE] = 1,
};

static const uint32_t stage_state_limits[19] = {
    [D3DTSS_COLOROP] = 24, [D3DTSS_COLORARG1] = 0x34, [D3DTSS_COLORARG2] = 0x34,
    [D3DTSS_ALPHAOP] = 24, [D3DTSS_ALPHAARG1] = 0x34, [D3DTSS_ALPHAARG2] = 0x34,
    [D3DTSS_ADDRESS] = 4, [D3DTSS_ADDRESSU] = 4, [D3DTSS_ADDRESSV] = 4,
    [D3DTSS_MAGFILTER] = 5, [D3DTSS_MINFILTER] = 3, [D3DTSS_MIPFILTER] = 3,
};

static uint32_t create_d3d_device(uc_engine *uc, Win32Draw *draw, unsigned parent, const uint32_t *args)
{
    unsigned surface = surface_index(args[2]);
    if (!is_d3d_hal(uc, args[1]) || args[4] != 0 || !write_guest_u32(uc, args[3], 0)
        || surface == WIN32_DRAW_SURFACE_COUNT || draw->graphics->color_program == 0) {
        return invalid_argument;
    }
    Win32DrawSurface *color = &draw->surfaces[surface];
    if (color->references == 0 || !(color->caps & DDSCAPS_3DDEVICE) || color->attached >= WIN32_DRAW_SURFACE_COUNT
        || !(draw->surfaces[color->attached].caps & DDSCAPS_ZBUFFER)) {
        return invalid_argument;
    }
    for (unsigned index = 0; index < WIN32_D3D_DEVICE_COUNT; ++index) {
        Win32Device3 *device = &draw->d3d_devices[index];
        if (device->references != 0) {
            continue;
        }
        device->target.wide = vita_graphics_widescreen();
        if (!vita_graphics_target_open(&device->target, draw->log, MODE_WIDTH, MODE_HEIGHT)) {
            return out_of_memory;
        }
#if VITA_GOG_RACE_PLAY
        if (draw->depth_mode && !vita_graphics_depth_enable(draw->graphics, &device->target, draw->log, MODE_WIDTH, MODE_HEIGHT, draw->depth_linear)) {
            draw->depth_mode = DEPTH_OFF;
        }
        if (draw->depth_linear) {
            const VitaGraphicsTarget *target = &device->target;
            const char *reader = "unavailable";
            if (target->depth_verified) {
                reader = target->depth_linear ? "linear" : target->depth_cpu ? "legacy_cpu" : "legacy_atlas";
            }
            fprintf(draw->log, "depth_reader_effective=%s\n", reader);
        }
#endif
        if (!write_guest_u32(uc, args[3], D3D_DEVICE_OBJECTS + index * sizeof(uint32_t))) {
            vita_graphics_target_close(&device->target);
            return invalid_argument;
        }
        ++color->references;
        ++draw->devices[parent].references[WIN32_DIRECT3D3];
        device->references = 1;
        device->parent = parent;
        device->surface = surface;
        device->render_state[D3DSTATE_ZENABLE] = 1;
        device->render_state[D3DSTATE_ZWRITEENABLE] = 1;
        device->render_state[D3DSTATE_ZFUNC] = 4;
        device->render_state[D3DSTATE_ALPHAFUNC] = 8;
        device->render_state[D3DSTATE_SRCBLEND] = 2;
        device->render_state[D3DSTATE_DESTBLEND] = 1;
        device->render_state[D3DSTATE_FILLMODE] = 3;
        device->render_state[D3DSTATE_SHADEMODE] = 2;
        device->render_state[D3DSTATE_CULLMODE] = 3;
        device->texture_stage[D3DTSS_COLOROP] = 4;
        device->texture_stage[D3DTSS_COLORARG1] = 2;
        device->texture_stage[D3DTSS_COLORARG2] = 1;
        device->texture_stage[D3DTSS_ALPHAOP] = 2;
        device->texture_stage[D3DTSS_ALPHAARG1] = 2;
        device->texture_stage[D3DTSS_ALPHAARG2] = 1;
        device->texture_stage[D3DTSS_ADDRESSU] = 1;
        device->texture_stage[D3DTSS_ADDRESSV] = 1;
        device->texture_stage[D3DTSS_MAGFILTER] = 1;
        device->texture_stage[D3DTSS_MINFILTER] = 1;
        device->texture_stage[D3DTSS_MIPFILTER] = 1;
        for (unsigned i = 0; i < 3; ++i) {
            for (unsigned element = 0; element < 16; element += 5) {
                device->transforms[i][element] = 1.0f;
            }
        }
        ++draw->created_d3d_devices;
        return ok;
    }
    return out_of_memory;
}

static uint32_t create_d3d_viewport(uc_engine *uc, Win32Draw *draw, const uint32_t *args)
{
    if (args[2] != 0 || !write_guest_u32(uc, args[1], 0)) {
        return invalid_argument;
    }
    for (unsigned index = 0; index < WIN32_D3D_VIEWPORT_COUNT; ++index) {
        Win32Viewport *viewport = &draw->viewports[index];
        if (viewport->references != 0) {
            continue;
        }
        if (!write_guest_u32(uc, args[1], D3D_VIEWPORT_OBJECTS + index * sizeof(uint32_t))) {
            return invalid_argument;
        }
        *viewport = (Win32Viewport){.references = 1};
        return ok;
    }
    return out_of_memory;
}

static Win32Viewport *live_viewport(Win32Draw *draw, uint32_t address)
{
    unsigned index = object_index(address, D3D_VIEWPORT_OBJECTS, WIN32_D3D_VIEWPORT_COUNT);
    if (index >= WIN32_D3D_VIEWPORT_COUNT || draw->viewports[index].references == 0) {
        return NULL;
    }
    return &draw->viewports[index];
}

static uint32_t call_d3d_viewport(uc_engine *uc, Win32Draw *draw, unsigned slot, const uint32_t *args)
{
    Win32Viewport *viewport = live_viewport(draw, args[0]);
    if (viewport == NULL) {
        return invalid_argument;
    }
    switch (slot) {
    case 0:
        return query_single_interface(uc, &viewport->references, viewport3_iid, args);
    case 1:
        return ++viewport->references;
    case 2:
        return --viewport->references;
    case 16: {
        uint32_t size;
        return viewport->desc.size != 0 && args[1] != 0
            && draw_guest_read(uc, args[1], &size, sizeof(size)) == UC_ERR_OK && size == sizeof(viewport->desc)
            && draw_guest_write(uc, args[1], &viewport->desc, sizeof(viewport->desc)) == UC_ERR_OK
            ? ok : invalid_argument;
    }
    case 17: {
        Win32ViewportDesc desc;
        if (args[1] == 0 || draw_guest_read(uc, args[1], &desc, sizeof(desc)) != UC_ERR_OK
            || desc.size != sizeof(desc) || desc.width == 0 || desc.height == 0
            || desc.x >= MODE_WIDTH || desc.y >= MODE_HEIGHT
            || desc.width > MODE_WIDTH - desc.x || desc.height > MODE_HEIGHT - desc.y
            || !(desc.min_depth >= 0 && desc.max_depth <= 1 && desc.min_depth <= desc.max_depth)) {
            return invalid_argument;
        }
        viewport->desc = desc;
        return ok;
    }
    default:
        return invalid_argument;
    }
}

static uint32_t enum_d3d_textures(uc_engine *uc, const uint32_t *args, Win32GuestCallback *callback)
{
    if (args[1] == 0 || draw_guest_write(uc, D3D_TEXTURE_FORMATS, pixel_formats,
        PIXEL_ARGB8888 * sizeof(pixel_formats[0])) != UC_ERR_OK) {
        return invalid_argument;
    }
    *callback = (Win32GuestCallback){.address = args[1], .count = 2, .args = {D3D_TEXTURE_FORMATS, args[2]},
        .repeats = PIXEL_ARGB8888, .first_arg_stride = sizeof(pixel_formats[0])};
    return ok;
}

#if VITA_GOG_HUD_CAPTURE
static unsigned retain_screen_triangles(Win32Draw *draw, bool indexed, unsigned count)
{
    unsigned kept = 0;
    for (unsigned i = 0; i < count; i += 3) {
        const unsigned a = indexed ? draw->indices[i] : i;
        const unsigned b = indexed ? draw->indices[i + 1] : i + 1;
        const unsigned c = indexed ? draw->indices[i + 2] : i + 2;
        // Screen-aligned UI is emitted at the near plane. Keep the normal
        // triangle order and blend settings over the constant backdrop.
        if (draw->vertices[a].z <= 0.02f && draw->vertices[b].z <= 0.02f && draw->vertices[c].z <= 0.02f) {
            if (indexed) {
                draw->indices[kept] = a;
                draw->indices[kept + 1] = b;
                draw->indices[kept + 2] = c;
            } else {
                memmove(draw->vertices + kept, draw->vertices + i, 3 * sizeof(*draw->vertices));
            }
            kept += 3;
        }
    }
    return kept;
}
#endif

#if VITA_GOG_RACE_PLAY
bool win32_draw_world_texture(Win32Draw *draw, uint32_t object, uint32_t *texture)
{
    *texture = 0;
    if (!object) return true;
    const unsigned index = object_index(object, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    if (index >= WIN32_DRAW_SURFACE_COUNT) return false;
    Win32DrawSurface *surface = &draw->surfaces[index];
    if (!surface->references) return false;
    if (surface->boonta_texture) {
        *texture = surface->boonta_texture;
        return true;
    }
    if (surface->dirty || !surface->texture) {
        if (!vita_graphics_texture_upload(&surface->texture, (VitaPixelFormat)surface->format,
            draw->buffers[surface->buffer].pixels, surface->width, surface->height)) return false;
        trace_texture_upload(draw, surface, TEXTURE_UPLOAD_WORLD, 0, surface->texture);
        surface->dirty = false;
        surface->texture_opacity = 0;
    }
    *texture = surface->texture;
    return true;
}

bool win32_draw_early_texture(Win32Draw *draw, uint32_t source, uint32_t copy)
{
    const unsigned from = object_index(source, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    const unsigned to = object_index(copy, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    uint32_t texture;
    if (from >= WIN32_DRAW_SURFACE_COUNT || to >= WIN32_DRAW_SURFACE_COUNT) return false;
    draw->surfaces[from].early_copy = (uint16_t)(to + 1);  // also if the GPU does not take it now: the copy exists and has to follow
    draw->surfaces[from].early_generation = draw->surfaces[to].generation;
    return win32_draw_world_texture(draw, copy, &texture);
}

bool win32_draw_retained_texture(const Win32Draw *draw, uint32_t object, uint32_t texture)
{
    if (!object) return texture == 0;
    const unsigned index = object_index(object, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    if (!draw || index >= WIN32_DRAW_SURFACE_COUNT) return false;
    const Win32DrawSurface *surface = &draw->surfaces[index];
    return surface->references && !surface->dirty && surface->texture == texture;
}

bool win32_draw_retained_opaque(Win32Draw *draw, uint32_t object)
{
    if (!object) return true;
    const unsigned index = object_index(object, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    if (index >= WIN32_DRAW_SURFACE_COUNT) return false;
    Win32DrawSurface *surface = &draw->surfaces[index];
    if (surface->format == VITA_PIXELS_RGB565) return true;
    if (surface->texture_opacity) return surface->texture_opacity == WIN32_TEXTURE_OPAQUE;
    const Win32DrawBuffer *buffer = &draw->buffers[surface->buffer];
    const unsigned count = surface->width * surface->height;
    bool opaque = true, holes = true;  // holes: every pixel is there or not, nothing in between
    if (surface->format == VITA_PIXELS_ARGB8888 && count <= buffer->bytes / 4) {
        const uint32_t *pixels = buffer->pixels;
        for (unsigned i = 0; holes && i < count; ++i) {
            const unsigned alpha = pixels[i] >> 24;
            opaque &= alpha == 255;
            holes = !alpha || alpha == 255;
        }
    } else if ((surface->format == VITA_PIXELS_ARGB1555 || surface->format == VITA_PIXELS_ARGB4444)
            && count <= buffer->bytes / 2) {
        const uint16_t *pixels = buffer->pixels;
        const uint16_t mask = surface->format == VITA_PIXELS_ARGB1555 ? 0x8000 : 0xf000;
        for (unsigned i = 0; holes && i < count; ++i) {
            const unsigned alpha = pixels[i] & mask;
            opaque &= alpha == mask;
            holes = !alpha || alpha == mask;
        }
    } else {
        opaque = holes = false;
    }
    surface->texture_opacity = !holes ? WIN32_TEXTURE_GRADED : opaque ? WIN32_TEXTURE_OPAQUE : WIN32_TEXTURE_HOLES;
    return surface->texture_opacity == WIN32_TEXTURE_OPAQUE;
}

// 12.03: every pixel of the texture is opaque or not there at all.
bool win32_draw_retained_cutout(Win32Draw *draw, uint32_t object)
{
    if (win32_draw_retained_opaque(draw, object)) return true;
    const unsigned index = object_index(object, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
    return index < WIN32_DRAW_SURFACE_COUNT && draw->surfaces[index].texture_opacity == WIN32_TEXTURE_HOLES;
}
#endif

#if VITA_GOG_RACE_PLAY && !VITA_GOG_HUD_CAPTURE
enum { GOG_RENDER_VERTICES = 0x00b6b0e8, GOG_RENDER_INDICES = 0x00af30e8 };
#endif

#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
enum { HUD_BATCHES = 128, HUD_VERTICES = 4096, HUD_ELEMENTS = 8192 };
typedef struct {
    VitaGraphicsState state;
    unsigned surface, first_vertex, vertex_count, first_index, element_count;
    bool indexed, screen_hud, tagged;
    int32_t cache_index;  // face cache position of the draw, -1 outside the cache (09.53)
    uint32_t generation;
} HudBatch;

static struct {
    Win32Device3 *device;
    HudBatch batches[HUD_BATCHES];
    VitaGraphicsVertex vertices[HUD_VERTICES];
    uint16_t indices[HUD_ELEMENTS];
    uint8_t tags[HUD_VERTICES];
    unsigned batch_count, vertex_count, element_count;
} hud_draws;

static struct {
    unsigned draws, omitted, elements, protected_depth, partial;
    uint64_t us;
} hud_output;

static bool emit_screen_hud(Win32Draw *draw, const VitaGraphicsState *state,
    const VitaGraphicsVertex *vertices, unsigned count, const uint16_t *indices, unsigned elements, const uint8_t *tags)
{
    static uint16_t retained[3 * 8192];
    unsigned keep = 0;
    const bool may_omit = race_tick_hud_output_omit() && !(state->depth_test && state->depth_write);
    if (tags && indices && elements <= sizeof(retained) / sizeof(*retained)) {
        // Preserve the order and entries of triangles from every other producer.
        for (unsigned i = 0; i < elements; i += 3) {
            if (tags[indices[i]] && tags[indices[i + 1]] && tags[indices[i + 2]]) continue;
            if (may_omit) memcpy(retained + keep, indices + i, 3 * sizeof(*indices));
            keep += 3;
        }
    }
    if (keep < elements) {
        if (state->depth_test && state->depth_write) ++hud_output.protected_depth;
        else {
            ++hud_output.draws;
            hud_output.elements += elements - keep;
            if (may_omit) {
                if (!keep) {
                    ++hud_output.omitted;
                    return true;
                }
                ++hud_output.partial;
                indices = retained;
                elements = keep;
            }
        }
    }
    const uint64_t began = sceKernelGetProcessTimeWide();
    const bool ok = vita_graphics_draw(draw->graphics, state, MODE_WIDTH, MODE_HEIGHT, vertices, count, indices, elements);
    hud_output.us += sceKernelGetProcessTimeWide() - began;
    return ok;
}

static void report_screen_hud(Win32Draw *draw)
{
    if (!hud_output.draws && !hud_output.protected_depth) return;
    if (race_tick_boonta_frame() <= 128)
        fprintf(draw->log, "race_hud_output_frame frame=%u draws=%u omitted=%u elements=%u protected_depth=%u partial=%u us=%" PRIu64 "\n",
            race_tick_boonta_frame(), hud_output.draws, hud_output.omitted, hud_output.elements,
            hud_output.protected_depth, hud_output.partial, hud_output.us);
    memset(&hud_output, 0, sizeof(hud_output));
}

static bool screen_space_draw(const VitaGraphicsVertex *vertices, unsigned count)
{
    // The original sprites use the near-plane depth, unlike its sky and world.
    for (unsigned i = 0; i < count; ++i) {
        if (!(vertices[i].z >= 0.0f && vertices[i].z <= 0.02f)) return false;
    }
    return true;
}

static bool queue_hud(Win32Draw *draw, Win32Device3 *device, const VitaGraphicsState *state,
    const VitaGraphicsVertex *vertices, unsigned count, const uint16_t *indices, unsigned elements, bool screen_hud, const uint8_t *tags,
    uint32_t vertex_buffer)
{
    if ((hud_draws.device && hud_draws.device != device) || hud_draws.batch_count == HUD_BATCHES
        || count > HUD_VERTICES - hud_draws.vertex_count
        || (indices && elements > HUD_ELEMENTS - hud_draws.element_count)) return false;

    unsigned surface = WIN32_DRAW_SURFACE_COUNT;
    if (device->texture) {
        surface = object_index(device->texture, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
        ++draw->surfaces[surface].references;
    }
    hud_draws.device = device;
    hud_draws.batches[hud_draws.batch_count++] = (HudBatch){
        .state = *state, .surface = surface,
        .first_vertex = hud_draws.vertex_count, .vertex_count = count,
        .first_index = hud_draws.element_count, .element_count = elements,
        .indexed = indices != NULL, .screen_hud = screen_hud, .tagged = tags != NULL,
    };
    HudBatch *queued = &hud_draws.batches[hud_draws.batch_count - 1];
    world_renderer_cache_position(vertex_buffer, &queued->cache_index, &queued->generation);
    if (tags) memcpy(hud_draws.tags + hud_draws.vertex_count, tags, count);
    memcpy(hud_draws.vertices + hud_draws.vertex_count, vertices, count * sizeof(*vertices));
    hud_draws.vertex_count += count;
    if (indices) {
        memcpy(hud_draws.indices + hud_draws.element_count, indices, elements * sizeof(*indices));
        hud_draws.element_count += elements;
    }
    return true;
}

// Draws (submit) and releases the first `count` queued batches; the rest move to the front of the queue. Before each
// batch the own pod's deferred groups that come earlier in the face cache go out (09.53).
static bool drain_hud_batches(uc_engine *uc, Win32Draw *draw, Win32Device3 *device, bool submit, unsigned count)
{
    bool drawn = true;
    for (unsigned i = 0; i < count; ++i) {
        const HudBatch *batch = &hud_draws.batches[i];
        if (submit) {
            if (!world_renderer_pods_before(device, batch->cache_index, batch->generation)) drawn = false;
            const VitaGraphicsVertex *vertices = hud_draws.vertices + batch->first_vertex;
            const uint16_t *indices = batch->indexed ? hud_draws.indices + batch->first_index : NULL;
            if (batch->screen_hud || batch->tagged) {
                const uint8_t *tags = batch->tagged ? hud_draws.tags + batch->first_vertex : NULL;
                if (!emit_screen_hud(draw, &batch->state, vertices, batch->vertex_count, indices, batch->element_count, tags))
                    drawn = false;
            } else if (render_thread_producer()) {
                if (!render_thread_run((RenderCommand){.operation = RENDER_DRAW, .graphics = draw->graphics,
                    .state = batch->state, .width = MODE_WIDTH, .height = MODE_HEIGHT, .vertices = vertices,
                    .vertex_count = batch->vertex_count, .indices = indices, .count = batch->element_count,
                    .screen_hud = true})) drawn = false;
            } else if (!vita_graphics_draw(draw->graphics, &batch->state, MODE_WIDTH, MODE_HEIGHT,
                vertices, batch->vertex_count, indices, batch->element_count)) drawn = false;
        }
        if (batch->surface != WIN32_DRAW_SURFACE_COUNT) release_surface(uc, draw, batch->surface);
    }
    if (count < hud_draws.batch_count) {
        // Vertex and index ranges keep their places in the arrays; only the batch list moves.
        memmove(hud_draws.batches, hud_draws.batches + count, (hud_draws.batch_count - count) * sizeof(hud_draws.batches[0]));
        hud_draws.batch_count -= count;
        return drawn;
    }
    hud_draws.device = NULL;
    hud_draws.batch_count = hud_draws.vertex_count = hud_draws.element_count = 0;
    return drawn;
}

static bool finish_hud(uc_engine *uc, Win32Draw *draw, Win32Device3 *device, bool submit)
{
    if (hud_draws.device != device) return true;
    const unsigned batches = hud_draws.batch_count, vertex_count = hud_draws.vertex_count;
    const unsigned element_count = hud_draws.element_count;
    const bool drawn = drain_hud_batches(uc, draw, device, submit, batches);
    if (submit && race_tick_boonta_frame() <= 128) {
        fprintf(draw->log, "world_hud_composite frame=%u batches=%u vertices=%u indices=%u drawn=%u\n",
            race_tick_boonta_frame(), batches, vertex_count, element_count, drawn);
    }
    return drawn;
}

// 09.53: the queue goes out once the native opaque content is on the GPU (world_renderer_set_native_done): in the
// middle of the scene all of it, at its end the draws ahead of a deferred pod group. The pod's later groups then cover
// the near-plane sprites (the shadow) as in the original.
static uc_engine *hud_queue_uc;
static Win32Draw *hud_queue_draw;

// See world_renderer_abandon: the open scene and the queued sprites of a stopped picture end here.
void win32_draw_abandon_picture(void)
{
    hud_draws.device = NULL;
    hud_draws.batch_count = hud_draws.vertex_count = hud_draws.element_count = 0;
    if (!surface_owner) return;
    for (unsigned i = 0; i < WIN32_D3D_DEVICE_COUNT; ++i)
        surface_owner->d3d_devices[i].scene_open = surface_owner->d3d_devices[i].scene_changed = false;
}

static bool drain_hud_queue(Win32Device3 *device, bool all)
{
    if (hud_draws.device != device || !hud_queue_draw) return true;
    unsigned count = hud_draws.batch_count;
    if (!all) {
        count = 0;
        // Sprites outside the face cache (-1) are the HUD, it stays on top: the times after the finish hid behind the own pod (10.00).
        while (count < hud_draws.batch_count && hud_draws.batches[count].cache_index >= 0
            && world_renderer_pod_after(hud_draws.batches[count].cache_index, hud_draws.batches[count].generation)) ++count;
    }
    world_renderer_note_hud_queue(count, true);
    return !count || drain_hud_batches(hud_queue_uc, hud_queue_draw, device, true, count);
}

static bool finish_hud_at_end(uc_engine *uc, Win32Draw *draw, Win32Device3 *device)
{
    if (hud_draws.device == device) {
        // What is left here belongs behind the pod. Only a sprite of the face cache from before its last group would be the shadow.
        unsigned misplaced = 0;
        for (unsigned i = 0; i < hud_draws.batch_count; ++i)
            misplaced += world_renderer_pod_covers(hud_draws.batches[i].cache_index, hud_draws.batches[i].generation);
        world_renderer_note_hud_queue(hud_draws.batch_count, false);
        world_renderer_note_misplaced(misplaced);
    }
    return finish_hud(uc, draw, device, true);
}
#endif

static uint32_t draw_triangles(uc_engine *uc, Win32Draw *draw, Win32Device3 *device, uint32_t return_to,
    const uint32_t *args, bool indexed)
{
    (void)return_to;
    enum { TRIANGLELIST = 4, FVF_TLVERTEX = 0x1c4 };
    unsigned vertices = args[4], count = indexed ? args[6] : vertices;
    if (!device->scene_open || args[1] != TRIANGLELIST || args[2] != FVF_TLVERTEX
        || args[3] == 0 || vertices == 0 || vertices > UINT16_MAX
        || count == 0 || count > UINT16_MAX || count % 3 != 0 || (indexed && args[5] == 0)) {
        fprintf(draw->log, "unsupported_d3d_draw primitive=%lu format=0x%lx vertices=%u count=%u\n",
            (unsigned long)args[1], (unsigned long)args[2], vertices, count);
        return invalid_argument;
    }
    const VitaGraphicsVertex *vertex_data = NULL;
    const uint16_t *index_data = NULL;
    bool worker_geometry = false;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST && !VITA_GOG_HUD_CAPTURE
    const bool original_buffers = indexed && args[3] == GOG_RENDER_VERTICES && args[5] == GOG_RENDER_INDICES;
    bool allow_worker_screen = !static_track_scene_pending();
#if VITA_GOG_WORLD_CULL
    allow_worker_screen &= !world_renderer_hud_pending() && hud_draws.device != device;
#endif
#if VITA_GOG_WORLD_CULL
    // Photo frames under pod-branch-trace keep the vertex data on this thread for the draw log.
    const bool traced_draw = world_renderer_draw_traced();
#else
    const bool traced_draw = false;
#endif
    const RenderFaceList *worker_list = face_list_worker_draw(original_buffers && !traced_draw, vertices, count,
        allow_worker_screen);
    worker_geometry = worker_list != NULL;
#endif
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL && !VITA_GOG_HUD_CAPTURE
    if (args[3] == GOG_RENDER_VERTICES && device->render_state[D3DSTATE_ZENABLE] != 0) {
        world_renderer_old_draw();
    }
#endif
#if VITA_GOG_RACE_PLAY && !VITA_GOG_HUD_CAPTURE
    // Draw consumes these streams synchronously. Only borrow the two known face-list buffers.
    if (!worker_geometry && race_tick_direct_draw_stream() && args[3] == GOG_RENDER_VERTICES && vertices <= 8192) {
        vertex_data = race_tick_mapped_read(args[3], vertices * sizeof(*vertex_data));
        if (indexed && args[5] == GOG_RENDER_INDICES && count <= 24576) {
            index_data = race_tick_mapped_read(args[5], count * sizeof(*index_data));
        }
        if (vertex_data) race_tick_note_direct_draw_stream(index_data != NULL);
    }
#endif
    if (!worker_geometry && !vertex_data) {
        if (vertices > draw->vertex_capacity) {
            size_t capacity = (vertices + 63) & ~63u;
            VitaGraphicsVertex *buffer = realloc(draw->vertices, capacity * sizeof(*buffer));
            if (!buffer) return out_of_memory;
            draw->vertices = buffer;
            draw->vertex_capacity = capacity;
        }
        if (draw_guest_read(uc, args[3], draw->vertices, vertices * sizeof(*vertex_data)) != UC_ERR_OK) {
            return invalid_argument;
        }
        vertex_data = draw->vertices;
    }
    if (indexed && !worker_geometry && !index_data) {
        if (count > draw->index_capacity) {
            size_t capacity = (count + 63) & ~63u;
            uint16_t *buffer = realloc(draw->indices, capacity * sizeof(*buffer));
            if (!buffer) return out_of_memory;
            draw->indices = buffer;
            draw->index_capacity = capacity;
        }
        if (draw_guest_read(uc, args[5], draw->indices, count * sizeof(*index_data)) != UC_ERR_OK) {
            return invalid_argument;
        }
        index_data = draw->indices;
    }
    for (unsigned i = 0; index_data && i < count; ++i) {
        if (index_data[i] >= vertices) return invalid_argument;
    }
    uint32_t texture = 0;
    bool texture_alpha = true;
    if (device->texture != 0) {
        unsigned index = object_index(device->texture, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
        Win32DrawSurface *surface = &draw->surfaces[index];
        texture_alpha = surface->format != VITA_PIXELS_RGB565;
#if VITA_GOG_RACE_PLAY
        texture = surface->boonta_texture;
#endif
        if (!texture) {
            if (surface->dirty || surface->texture == 0) {
#if VITA_GOG_RACE_PLAY
                if (draw->boonta_textures) ++draw->boonta_textures->fallback_uploads;
#endif
                if (!vita_graphics_texture_upload(&surface->texture, (VitaPixelFormat)surface->format,
                    draw->buffers[surface->buffer].pixels, surface->width, surface->height)) {
                    fputs("error=upload_d3d_texture\n", draw->log);
                    return invalid_argument;
                }
                surface->dirty = false;
#if VITA_GOG_RACE_PLAY
                trace_texture_upload(draw, surface, TEXTURE_UPLOAD_DRAW, return_to, surface->texture);
                surface->texture_opacity = 0;
#endif
            }
            texture = surface->texture;
        }
    }
    const uint32_t *render = device->render_state;
    const uint32_t *stage = device->texture_stage;
    unsigned alpha_function = render[D3DSTATE_ALPHATESTENABLE] != 0 ? render[D3DSTATE_ALPHAFUNC] : 0;
    unsigned blend = render[D3DSTATE_TEXTUREMAPBLEND];
    if (blend == 2 && !texture_alpha && texture) {
        ++modulate_opaque_draws;
        if (modulate_vertex_alpha) {
            blend = 4;
            ++modulate_vertex_alpha_draws;
        }
    }
    VitaGraphicsState state = {
        .texture = texture, .texture_blend = blend == 0 ? 4 : blend,
        .depth_test = render[D3DSTATE_ZENABLE] != 0, .depth_write = render[D3DSTATE_ZWRITEENABLE] != 0,
        .depth_func = render[D3DSTATE_ZFUNC], .alpha_func = alpha_function, .alpha_ref = render[D3DSTATE_ALPHAREF],
        .cull = render[D3DSTATE_CULLMODE], .blend = render[D3DSTATE_ALPHABLENDENABLE] != 0,
        .src_blend = render[D3DSTATE_SRCBLEND], .dst_blend = render[D3DSTATE_DESTBLEND],
        .address_u = stage[D3DTSS_ADDRESSU], .address_v = stage[D3DTSS_ADDRESSV],
        .min_filter = stage[D3DTSS_MINFILTER], .mag_filter = stage[D3DTSS_MAGFILTER],
    };
#if VITA_GOG_RACE_PLAY
    if (render[D3DSTATE_FOGENABLE]) win32_draw_fog(device, &state);
    if (flat_page.mode == FLAT_PAGE_WATCH && !worker_geometry && vertex_data && screen_space_draw(vertex_data, vertices))
        flat_page_add(vertex_data, vertices, index_data, count);
    if (hide_watched && watched_textures.count && device->texture && texture_watched(device->texture)) {
        // 18. Dezember (Punkt 55, marker ground-dust-off): the ground dust clouds are not drawn, the engine heat stays.
        return ok;
    }
    if ((soften_watched || watched_depth_off) && watched_textures.count && texture && texture_watched(device->texture)) {
        if (soften_watched) state.texture_blend = 9;
        if (watched_depth_off) state.depth_write = false;
    }
#if VITA_GOG_WORLD_CULL
    if (state.blend && state.depth_write && world_renderer_plume_texture(device->texture)) {
        state.depth_write = world_renderer_plume_depth();
        state.plume = race_drive_before_start();
        unsigned opacity = 0;
        for (unsigned i = 0; vertex_data && i < vertices; ++i)
            if (vertex_data[i].diffuse >> 24 > opacity) opacity = vertex_data[i].diffuse >> 24;
        world_renderer_note_plume(opacity, state.plume);
    }
#endif
    if (log_watched && watched_textures.count && device->texture && vertex_data) watch_texture_draw(draw, device, &state, vertex_data, vertices);
#endif
#if VITA_GOG_HUD_CAPTURE
    const unsigned sample = race_drive_capture_frame();
    if (sample) {
        static unsigned cleared;
        if (sample != cleared) {
            vita_graphics_hud_backdrop();
            cleared = sample;
        }
        count = retain_screen_triangles(draw, indexed, count);
        if (count == 0) {
            device->scene_changed = true;
            return ok;
        }
        if (!indexed) {
            vertices = count;
        }
    }
#endif
    bool deferred = false;
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
    const bool screen_hud = !worker_geometry && race_tick_screen_hud_draw() && !render_thread_producer()
        && screen_space_draw(vertex_data, vertices);
    const uint8_t *tags = NULL;
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_LIST && !VITA_GOG_HUD_CAPTURE
    if (race_tick_hud_output_audit() && indexed && args[3] == GOG_RENDER_VERTICES && args[5] == GOG_RENDER_INDICES
        && !render_thread_producer()) tags = face_pack_hud_take(vertices, count);
#endif
    if (!worker_geometry && (world_renderer_hud_pending() || hud_draws.device == device)
        && screen_space_draw(vertex_data, vertices)) {
        hud_queue_uc = uc;
        hud_queue_draw = draw;
        world_renderer_set_native_done(drain_hud_queue);
        deferred = queue_hud(draw, device, &state, vertex_data, vertices, index_data, count, screen_hud, tags,
            args[3]);
        if (!deferred && (!world_renderer_flush_alpha(device) || !finish_hud_at_end(uc, draw, device)))
            return invalid_argument;
    }
    if (!deferred && !world_renderer_before_draw(device, state.depth_test, state.depth_write, state.blend,
            state.texture, args[3]))
        return invalid_argument;
    if (!deferred && !worker_geometry && state.blend && !state.depth_write && world_renderer_shadow_suspect(args[3])
        && screen_space_draw(vertex_data, vertices)) world_renderer_note_shadow();
    if (!deferred) world_renderer_trace_draw(&state, vertex_data, vertices, count, worker_geometry);
#endif
#if VITA_GOG_RACE_PLAY
    if (!deferred && !worker_geometry) static_track_observe(&state, device->texture, vertex_data, vertices, index_data, count);
    if (!static_track_flush(draw, device, MODE_WIDTH, MODE_HEIGHT)) return invalid_argument;
    const int model_list = deferred || worker_geometry ? 0 : static_track_model_list(device, &state, vertex_data, vertices, index_data, count);
    if (model_list < 0) return invalid_argument;
#else
    const int model_list = 0;
#endif
#if VITA_GOG_FACE_LIST_BATCH && VITA_GOG_RACE_PLAY && VITA_GOG_RACE_LIST && !VITA_GOG_HUD_CAPTURE
    if (worker_list) {
        const int partition = static_track_scene_worker_list(device, &state, worker_list);
        if (partition < 0 || (!partition && !render_thread_run((RenderCommand){.operation = RENDER_FACE_LIST,
                .graphics = draw->graphics, .state = state, .width = MODE_WIDTH, .height = MODE_HEIGHT,
                .pixels = worker_list, .vertex_count = vertices, .count = count,
                .screen_hud = worker_list->screen_hud}))) return invalid_argument;
    }
#endif
    if (!deferred && !worker_geometry && !model_list && !(
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
        (screen_hud || tags) ? emit_screen_hud(draw, &state, vertex_data, vertices, index_data, count, tags) :
        (render_thread_producer() && world_renderer_is_hud() && screen_space_draw(vertex_data, vertices))
            ? render_thread_run((RenderCommand){.operation = RENDER_DRAW, .graphics = draw->graphics, .state = state,
                .width = MODE_WIDTH, .height = MODE_HEIGHT, .vertices = vertex_data,
                .indices = index_data, .vertex_count = vertices, .count = count, .screen_hud = true}) :
#endif
        vita_graphics_draw(draw->graphics, &state, MODE_WIDTH, MODE_HEIGHT, vertex_data, vertices, index_data, count))) {
        fputs("error=draw_d3d_triangles\n", draw->log);
        return invalid_argument;
    }
    device->scene_changed = true;
    draw->drawn_triangles += count / 3;
    if (++draw->drawn_batches == 1) {
        fprintf(draw->log, "d3d_first_draw=triangles vertices=%u elements=%u textured=%u\n",
            vertices, count, texture != 0);
        fflush(draw->log);
    }
    return ok;
}

static uint32_t call_d3d_device(uc_engine *uc, Win32Draw *draw, unsigned slot, uint32_t return_to,
    const uint32_t *args, Win32GuestCallback *callback)
{
    unsigned index = object_index(args[0], D3D_DEVICE_OBJECTS, WIN32_D3D_DEVICE_COUNT);
    if (index >= WIN32_D3D_DEVICE_COUNT || draw->d3d_devices[index].references == 0) {
        return invalid_argument;
    }
    Win32Device3 *device = &draw->d3d_devices[index];
    switch (slot) {
    case 0:
        return query_single_interface(uc, &device->references, device3_iid, args);
    case 1:
        return ++device->references;
    case 2:
        if (--device->references == 0) {
            Win32Viewport *viewport = live_viewport(draw, device->viewport);
            if (viewport != NULL) {
                --viewport->references;
            }
            if (device->texture != 0) {
                release_surface(uc, draw, object_index(device->texture, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT));
            }
            if (device->scene_open) {
#if VITA_GOG_RACE_PLAY && VITA_GOG_WORLD_CULL
                finish_hud(uc, draw, device, false);
#endif
                vita_graphics_target_end();
            }
            vita_graphics_target_close(&device->target);
            release_surface(uc, draw, device->surface);
            --draw->devices[device->parent].references[WIN32_DIRECT3D3];
            *device = (Win32Device3){0};
        }
        return device->references;
    case 3:
        return (args[1] != 0 || args[2] != 0) && valid_d3d_caps_size(uc, args[1]) && valid_d3d_caps_size(uc, args[2])
            && write_d3d_caps(uc, draw, args[1], args[2]) ? ok : invalid_argument;
    case 5: {
        Win32Viewport *viewport = live_viewport(draw, args[1]);
        if (device->viewport != 0 || viewport == NULL) {
            return invalid_argument;
        }
        ++viewport->references;
        device->viewport = args[1];
        return ok;
    }
    case 6: {
        Win32Viewport *viewport = live_viewport(draw, args[1]);
        if (device->viewport != args[1] || viewport == NULL) {
            return invalid_argument;
        }
        --viewport->references;
        device->viewport = 0;
        device->viewport_current = false;
        return ok;
    }
    case 8:
        return enum_d3d_textures(uc, args, callback);
    case 9:
#if VITA_GOG_RACE_PLAY
        movie_start_before_scene();
#endif
        if (device->scene_open || !device->viewport_current
            || !vita_graphics_target_begin(&device->target, MODE_WIDTH, MODE_HEIGHT)) {
            return invalid_argument;
        }
        device->scene_open = true;
        device->scene_changed = false;
#if VITA_GOG_RACE_PLAY
        const bool deferred = deferred_flip_target(draw, device);
        const unsigned next_color_frame = deferred ? draw->deferred_flip.frame : draw->gpu_frames + 1;
        uint32_t rgb = deferred ? draw->deferred_flip.color : 0;
        const bool race_color = deferred
            ? draw->deferred_flip.clear_color && device->race_color_frame != next_color_frame
            : !device->frame_ready && device->race_color_frame != next_color_frame
                && (draw->surfaces[device->surface].caps & DDSCAPS_BACKBUFFER)
                && race_drive_backbuffer_color(uc, &rgb);
        const bool clear_color = race_color || (!deferred && begin_menu_color(draw, device, next_color_frame, &rgb));
        if (!deferred) draw->scene_fill_due = false;
        if (clear_color) {
            if (!vita_graphics_clear_race_color(&device->target, rgb)) return invalid_argument;
            device->race_color_frame = next_color_frame;
            if (race_color && ++device->race_color_clears <= 2) {
                fprintf(draw->log, "race_color_begin load=%u gpu_frame=%u rgb=%06" PRIx32 " fbo=%u\n",
                    race_drive_load_count(), next_color_frame, rgb, device->target.framebuffer);
            }
        }
        if (!deferred && device->target.depth_linear) {
            const unsigned number = draw->gpu_frames + 1;
            VitaDepthFrame *frame = &draw->depth_frames[number % 2];
            if (frame->frame == number && frame->source == &device->target && frame->eligible) {
                frame->eligible = false;
                ++draw->depth_linear_invalid;
            }
        }
        if (!deferred && race_drive_boonta_world() == BOONTA_WORLD_EMPTY) {
            const unsigned frame = race_tick_boonta_frame();
            if (frame && draw->boonta_clear_gpu_frame != draw->gpu_frames + 1) {
                const uint64_t began = sceKernelGetSystemTimeWide();
                if (!vita_graphics_clear_active_target()) return invalid_argument;
                draw->boonta_clear_gpu_frame = draw->gpu_frames + 1;
                if (frame <= 128) {
                    fprintf(draw->log, "boonta_empty_clear frame=%u elapsed_us=%" PRIu64 "\n",
                        frame, sceKernelGetSystemTimeWide() - began);
                }
            }
        }
#endif
        return ok;
    case 10:
        if (!device->scene_open) {
            return invalid_argument;
        }
#if VITA_GOG_RACE_PLAY
#if VITA_GOG_WORLD_CULL
        if (!world_renderer_flush_alpha(device)) return invalid_argument;
        world_renderer_draw_end();
#endif
        if (!static_track_model_end(device)) return invalid_argument;
        if (!static_track_flush(draw, device, MODE_WIDTH, MODE_HEIGHT)) return invalid_argument;
#if VITA_GOG_WORLD_CULL
        if (!finish_hud_at_end(uc, draw, device)) return invalid_argument;
        if (race_tick_hud_output_audit()) report_screen_hud(draw);
#endif
        static_track_end_scene();
#endif
        device->scene_open = false;
        if (!vita_graphics_target_end()) {
            return invalid_argument;
        }
#if VITA_GOG_RACE_PLAY
        if (deferred_flip_target(draw, device)) return ok;
#endif
        device->frame_ready = device->frame_ready || device->scene_changed;
#if VITA_GOG_RACE_PLAY
        if (device->scene_changed) pack_early_depth(uc, draw, &device->target);
#endif
        return ok;
    case 11:
        if (!write_guest_u32(uc, args[1], device_address(device->parent, WIN32_DIRECT3D3))) {
            return invalid_argument;
        }
        ++draw->devices[device->parent].references[WIN32_DIRECT3D3];
        return ok;
    case 12: {
        const Win32Viewport *viewport = live_viewport(draw, args[1]);
        if (device->viewport != args[1] || viewport == NULL || viewport->desc.size == 0) {
            return invalid_argument;
        }
        device->viewport_current = true;
        ++draw->active_viewports;
        return ok;
    }
    case 13: {
        Win32Viewport *viewport = live_viewport(draw, device->viewport);
        if (!device->viewport_current || viewport == NULL || !write_guest_u32(uc, args[1], device->viewport)) {
            return invalid_argument;
        }
        ++viewport->references;
        return ok;
    }
    case 15:
        if (!write_guest_u32(uc, args[1], surface_address(device->surface))) {
            return invalid_argument;
        }
        ++draw->surfaces[device->surface].references;
        return ok;
    case 21:
        return args[1] < sizeof(render_state_limits) / sizeof(render_state_limits[0])
            && render_state_limits[args[1]] != 0 && write_guest_u32(uc, args[2], device->render_state[args[1]])
            ? ok : invalid_argument;
    case 22:
        if (args[1] == D3DSTATE_TEXTUREHANDLE && args[2] == 0) {
            device->texture = 0;
            ++draw->render_state_changes;
            return ok;
        }
        if (args[1] >= sizeof(render_state_limits) / sizeof(render_state_limits[0])
            || render_state_limits[args[1]] == 0 || args[2] > render_state_limits[args[1]]) {
            fprintf(draw->log, "unsupported_render_state=%lu value=0x%08lx\n",
                (unsigned long)args[1], (unsigned long)args[2]);
            return invalid_argument;
        }
        device->render_state[args[1]] = args[2];
        ++draw->render_state_changes;
        return ok;
    case 25:
    case 26: {
        if (args[1] == 0 || args[1] > 3 || args[2] == 0) {
            return invalid_argument;
        }
        float *matrix = device->transforms[args[1] - 1];
        size_t bytes = sizeof(device->transforms[0]);
        if (slot == 25) {
            float values[16];
            if (draw_guest_read(uc, args[2], values, bytes) != UC_ERR_OK) {
                return invalid_argument;
            }
            memcpy(matrix, values, bytes);
            return ok;
        }
        return draw_guest_write(uc, args[2], matrix, bytes) == UC_ERR_OK ? ok : invalid_argument;
    }
    case 28:
    case 29:
        return draw_triangles(uc, draw, device, return_to, args, slot == 29);
    case 37:
        if (args[1] != 0 || !write_guest_u32(uc, args[2], device->texture)) {
            return invalid_argument;
        }
        if (device->texture != 0) {
            ++draw->surfaces[object_index(device->texture, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT)].references;
        }
        return ok;
    case 38: {
        if (args[1] != 0) {
            return invalid_argument;
        }
        if (args[2] != 0) {
            unsigned texture = object_index(args[2], TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT);
            if (texture == WIN32_DRAW_SURFACE_COUNT || draw->surfaces[texture].references == 0
                || !(draw->surfaces[texture].caps & DDSCAPS_TEXTURE) || draw->surfaces[texture].locked) {
                return invalid_argument;
            }
            ++draw->surfaces[texture].references;
        }
        if (device->texture != 0) {
            release_surface(uc, draw, object_index(device->texture, TEXTURE_OBJECTS, WIN32_DRAW_SURFACE_COUNT));
        }
        device->texture = args[2];
        return ok;
    }
    case 39:
        return args[1] == 0 && args[2] < sizeof(stage_state_limits) / sizeof(stage_state_limits[0])
            && stage_state_limits[args[2]] != 0 && write_guest_u32(uc, args[3], device->texture_stage[args[2]])
            ? ok : invalid_argument;
    case 40:
        if (args[1] != 0 || args[2] >= sizeof(stage_state_limits) / sizeof(stage_state_limits[0])
            || stage_state_limits[args[2]] == 0 || args[3] > stage_state_limits[args[2]]) {
            fprintf(draw->log, "unsupported_texture_stage=%lu state=%lu value=0x%08lx\n",
                (unsigned long)args[1], (unsigned long)args[2], (unsigned long)args[3]);
            return invalid_argument;
        }
        device->texture_stage[args[2]] = args[3];
        if (args[2] == D3DTSS_ADDRESS) {
            device->texture_stage[D3DTSS_ADDRESSU] = args[3];
            device->texture_stage[D3DTSS_ADDRESSV] = args[3];
        }
        ++draw->texture_stage_changes;
        return ok;
    default:
        return invalid_argument;
    }
}

static uint32_t call_d3d(uc_engine *uc, Win32Draw *draw, unsigned parent, unsigned slot,
    const uint32_t *args, Win32GuestCallback *callback)
{
    switch (slot) {
    case 3:
        if (args[1] == 0 || !write_d3d_caps(uc, draw, D3D_HAL_DESC, D3D_HEL_DESC)) {
            return invalid_argument;
        }
        *callback = (Win32GuestCallback){.address = args[1], .count = 6,
            .args = {D3D_DEVICE_GUID, ADAPTER_DESCRIPTION, ADAPTER_NAME, D3D_HAL_DESC, D3D_HEL_DESC, args[2]}};
        ++draw->d3d_callbacks;
        return ok;
    case 6:
        return create_d3d_viewport(uc, draw, args);
    case 8:
        return create_d3d_device(uc, draw, parent, args);
    case 10: {
        const uint32_t format[8] = {[0] = sizeof(format), [1] = DDPF_ZBUFFER, [3] = MODE_DEPTH, [5] = UINT16_MAX};
        if (!is_d3d_hal(uc, args[1]) || args[2] == 0
            || draw_guest_write(uc, D3D_DEPTH_FORMAT, format, sizeof(format)) != UC_ERR_OK) {
            return invalid_argument;
        }
        *callback = (Win32GuestCallback){.address = args[2], .count = 2, .args = {D3D_DEPTH_FORMAT, args[3]}};
        ++draw->depth_callbacks;
        return ok;
    }
    default:
        return invalid_argument;
    }
}

uint32_t win32_draw_call(uc_engine *uc, Win32Draw *draw, unsigned interface, unsigned slot,
    uint32_t return_to, const uint32_t *args, Win32GuestCallback *callback)
{
    if (interface == WIN32_DIRECTDRAW_SURFACE4) {
        return call_surface(uc, draw, slot, return_to, args);
    }
    if (interface == WIN32_DIRECTDRAW_PALETTE) {
        return call_palette(uc, draw, slot, args);
    }
    if (interface == WIN32_D3D_DEVICE3) {
        return call_d3d_device(uc, draw, slot, return_to, args, callback);
    }
    if (interface == WIN32_D3D_VIEWPORT3) {
        return call_d3d_viewport(uc, draw, slot, args);
    }
    if (interface == WIN32_D3D_TEXTURE2) {
        return call_texture(uc, draw, slot, return_to, args);
    }
    uint32_t index = (args[0] - DRAW_DEVICE_BASE) / DRAW_DEVICE_STRIDE;
    if (index >= WIN32_DRAW_DEVICE_COUNT || args[0] != device_address(index, interface)) {
        return invalid_argument;
    }
    Win32DrawDevice *device = &draw->devices[index];
    if (device->references[interface] == 0) {
        return invalid_argument;
    }
    if (interface == WIN32_DIRECT3D3 && slot >= 3) {
        return call_d3d(uc, draw, index, slot, args, callback);
    }
    switch (slot) {
    case 0:
        return query_interface(uc, device, index, args);
    case 1:
        return ++device->references[interface];
    case 2:
        return --device->references[interface];
    case 5:
        return create_palette(uc, draw, args);
    case 6:
        return create_surface(uc, draw, device, args);
    case 8:
        if (args[4] == 0 || args[1] != 0 || args[2] != 0 || !write_display_mode(uc, interface, DISPLAY_MODE)) {
            return invalid_argument;
        }
        *callback = (Win32GuestCallback){.address = args[4], .count = 2, .args = {DISPLAY_MODE, args[3]}};
        ++draw->mode_callbacks;
        return ok;
    case 11:
        return (args[1] != 0 || args[2] != 0) && write_caps(uc, args[1]) && write_caps(uc, args[2])
            ? ok : invalid_argument;
    case 12:
        return write_display_mode(uc, interface, args[1]) ? ok : invalid_argument;
    case 19:
        device->mode_set = false;
        return ok;
    case 20:
        if (args[1] == 0 || args[1] != draw->attached_window
            || (args[2] != DDSCL_NORMAL && args[2] != DDSCL_EXCLUSIVE_FULLSCREEN)) {
            return invalid_argument;
        }
        device->window = args[1];
        device->cooperative_level = args[2];
        return ok;
    case 21:
        if (device->cooperative_level != DDSCL_EXCLUSIVE_FULLSCREEN || args[1] != MODE_WIDTH
            || args[2] != MODE_HEIGHT || args[3] != MODE_DEPTH
            || (interface == WIN32_DIRECTDRAW4 && ((args[4] != 0 && args[4] != MODE_REFRESH) || args[5] != 0))) {
            return invalid_mode;
        }
        device->mode_set = true;
        ++draw->mode_changes;
        return ok;
    case 23:
        if ((args[2] != 0 && !write_guest_u32(uc, args[2], DRAW_MEMORY_BYTES))
            || (args[3] != 0 && !write_guest_u32(uc, args[3], DRAW_MEMORY_BYTES))) {
            return invalid_argument;
        }
        return ok;
    case 27:
        return write_device_identifier(uc, args[1]) ? ok : invalid_argument;
    default:
        return invalid_argument;
    }
}
